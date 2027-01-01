#include "engine_sync_service.h"
#include <stddef.h>

static void increment(uint32_t *value)
{
    if (*value != UINT32_MAX) ++*value;
}

static bool stopped(SyncRotation state)
{
    return state == SYNC_ROTATION_STOPPED || state == SYNC_ROTATION_INITIAL_STOPPED;
}

/* 以下の監視状態はplatformの排他内だけで更新する。操作間に一度でも
 * 停止報告が失効すれば、次の停止報告で元の編集を再開させない。 */
static void set_rotation(EngineSyncService *s, SyncRotation next)
{
    if (stopped(s->rotation) && next != s->rotation)
        increment(&s->rotation_epoch);
    s->rotation = next;
}

static void expire_rotation(EngineSyncService *s, uint32_t now)
{
    /* 比較に必要な下限だけ残し、長時間停止中の時計周回をまたぐ。 */
    if (s->samples.enabled && now - s->samples.window.after_tick > s->rotation_valid_ticks)
        s->samples.window.after_tick = now - s->rotation_valid_ticks;
    if ((stopped(s->rotation) || s->rotation == SYNC_ROTATION_MOVING) &&
        now - s->rotation_tick >= s->rotation_valid_ticks)
        set_rotation(s, SYNC_ROTATION_EXPIRED);
}

void engine_sync_service_expire_rotation_locked(EngineSyncService *s, uint32_t now)
{
    if (!s || !s->initialized || !s->rotation_valid_ticks) return;
    set_rotation(s, SYNC_ROTATION_EXPIRED);
    if (s->samples.enabled) s->samples.window.after_tick = now;
}

static void clear_quiet(EngineSyncService *s)
{
    s->input_quiet = false;
    /* NEまたは取得欠落を一度でも処理したら次の起動まで初回用の経路を閉じる。 */
    s->samples.initial_blocked = true;
    if (stopped(s->rotation)) set_rotation(s, SYNC_ROTATION_UNKNOWN);
}

static void account(EngineSyncService *s, SyncState before, bool had_ne)
{
    if (before == SYNC_LOCKED && s->core.state != SYNC_LOCKED)
        increment(&s->sync_losses);
    if (had_ne && !s->core.have_ne && s->core.fault == SYNC_TIMEOUT)
        increment(&s->stops);
}

static bool poll(EngineSyncService *s, uint32_t tick)
{
    SyncState before = s->core.state;
    bool had_ne = s->core.have_ne;
    engine_sync_poll(&s->core, tick);
    account(s, before, had_ne);
    return had_ne && !s->core.have_ne;
}

/* 空キュー確認と同じ排他区間内で呼ぶ。最後の有効NEからの停止期限は
 * 変更しない。無入力確認後は次の入力まで保持し、長時間停止中の周回に備える。 */
static bool poll_empty(EngineSyncService *s)
{
    uint32_t now = s->platform.now(s->platform.context);
    expire_rotation(s, now);
    bool stopped = poll(s, now);
    const EngineSync *core = &s->core;
    if (!s->input_quiet && !core->have_ne && core->fault == SYNC_TIMEOUT &&
        !core->capture_uncertain && now - core->last_edge_tick >= core->config.stop_timeout_ticks) {
        s->input_quiet = true;
        if (s->samples.enabled) s->samples.window.after_tick = now;
    }
    return stopped;
}

/* Caller holds the platform critical section. Producer remains suspended. */
static bool recover(EngineSyncService *s)
{
    if (!s->loss_pending) return false;
    s->tail = s->head;
    s->count = 0;
    ++s->generation;
    SyncState before = s->core.state;
    clear_quiet(s);
    s->samples.motion_seen = false;
    engine_sync_capture_loss(&s->core);
    account(s, before, s->core.have_ne);
    increment(&s->recoveries);
    s->loss_pending = false;
    return true;
}

bool engine_sync_service_init(EngineSyncService *s, SyncConfig config,
                              SyncPlatform platform)
{
    return engine_sync_service_init_checked(s, config, platform, (SyncChecks){0});
}

bool engine_sync_service_init_checked(EngineSyncService *s, SyncConfig config,
                                      SyncPlatform platform, SyncChecks checks)
{
    if (s == NULL) return false;
    *s = (EngineSyncService){0};
    s->platform = platform;
    s->rotation = SYNC_ROTATION_DISABLED;
    if (platform.enter == NULL || platform.leave == NULL || platform.now == NULL)
        return false;
    s->initialized = engine_sync_init_checked(&s->core, config, checks);
    return s->initialized;
}

bool engine_sync_service_init_monitored(EngineSyncService *s, SyncConfig config,
                                        SyncPlatform platform, SyncChecks checks,
                                        uint32_t valid_ticks)
{
    if (!engine_sync_service_init_checked(s, config, platform, checks)) return false;
    if (!valid_ticks || valid_ticks > INT32_MAX) {
        *s = (EngineSyncService){0};
        return false;
    }
    s->rotation = SYNC_ROTATION_UNKNOWN;
    s->rotation_valid_ticks = valid_ticks;
    return true;
}

bool engine_sync_service_init_sampled(EngineSyncService *s, SyncConfig config,
                                      SyncPlatform platform, SyncChecks checks,
                                      uint32_t valid_ticks)
{
    if (!engine_sync_service_init_monitored(s, config, platform, checks, valid_ticks))
        return false;
    s->samples.enabled = true;
    uint32_t key = platform.enter(platform.context);
    s->samples.window.after_tick = platform.now(platform.context);
    platform.leave(platform.context, key);
    return true;
}

uint32_t engine_sync_service_init_boot(EngineSyncService *s, SyncConfig config,
                                       SyncPlatform platform, SyncChecks checks,
                                       uint32_t valid_ticks, SyncBootCounter *counter)
{
    if (!engine_sync_service_init_sampled(s, config, platform, checks, valid_ticks)) return 0;
    /* 許容する状態は確定済み、または1件の予約直後に電源断した場合だけ。 */
    uint32_t issued = counter ? ~counter->issued_inverse : 0;
    if (!counter || counter->reserved == UINT32_MAX || counter->reserved < issued ||
        counter->reserved - issued > 1) {
        *s = (EngineSyncService){0};
        return 0;
    }
    /* 途中の予約も消費し、次の予約と確定を終えてから番号を公開する。
     * 各代入を1語単位の不可分な記録と仮定するホスト評価用。 */
    volatile SyncBootCounter *record = counter;
    if (issued != record->reserved) record->issued_inverse = ~record->reserved;
    ++record->reserved;
    record->issued_inverse = ~record->reserved;
    s->boot_id = record->reserved;
    return s->boot_id;
}

static SyncRotation sample_locked(EngineSyncService *s, SyncRotationSample sample, uint32_t now)
{
    if (sample.state == SYNC_ROTATION_MOVING) s->samples.initial_blocked = true;
    SyncSampleResult result = sync_sample_check(&s->samples.window, now, s->rotation_valid_ticks,
                                                sample.observed_tick, sample.sequence);
    if (result == SYNC_SAMPLE_EXPIRED) return SYNC_ROTATION_EXPIRED;
    if (result != SYNC_SAMPLE_OK) return SYNC_ROTATION_FAULT;
    uint32_t age = now - sample.observed_tick;
    if (sample.state == SYNC_ROTATION_MOVING) {
        /* 同じ運転期間にNEと独立監視の両方で回転を観測する。 */
        uint32_t since_ne = now - s->core.last_tick;
        if (s->core.have_ne && s->core.period_ticks && !s->core.capture_uncertain &&
            !s->count && !s->loss_pending && age <= since_ne &&
            since_ne < s->core.config.stop_timeout_ticks)
            s->samples.motion_seen = true;
        s->samples.stopped_early = false;
        return SYNC_ROTATION_MOVING;
    }
    if (sample.state == SYNC_ROTATION_STOPPED) {
        if (s->boot_id && !s->samples.initial_blocked && !s->count && !s->loss_pending)
            return SYNC_ROTATION_INITIAL_STOPPED;
        if (!s->input_quiet || s->count || s->loss_pending) {
            s->samples.stopped_early = true;
            return SYNC_ROTATION_UNKNOWN;
        }
        return s->samples.motion_seen ? SYNC_ROTATION_STOPPED : SYNC_ROTATION_UNKNOWN;
    }
    return sample.state == SYNC_ROTATION_UNKNOWN ? SYNC_ROTATION_UNKNOWN : SYNC_ROTATION_FAULT;
}

SyncRotation engine_sync_service_report_sample(EngineSyncService *s, SyncRotationSample sample)
{
    return engine_sync_service_report_boot_sample(s, 0, sample);
}

SyncRotation engine_sync_service_report_boot_sample(EngineSyncService *s, uint32_t boot_id,
                                                    SyncRotationSample sample)
{
    if (!s || !s->initialized || !s->rotation_valid_ticks) return SYNC_ROTATION_DISABLED;
    uint32_t key = s->platform.enter(s->platform.context);
    uint32_t now = s->platform.now(s->platform.context);
    expire_rotation(s, now);
    /* 入力形式を混用した場合も、進行中の編集を失効させる。 */
    SyncRotation state = s->samples.enabled && boot_id == s->boot_id
                       ? sample_locked(s, sample, now) : SYNC_ROTATION_FAULT;
    set_rotation(s, state);
    /* 失効後は、拒否した時刻以前に取得された停止報告では復帰させない。 */
    if (stopped(state) || state == SYNC_ROTATION_MOVING) {
        s->rotation_tick = sample.observed_tick;
        s->samples.window.after_tick = sample.observed_tick;
    } else {
        s->samples.window.after_tick = now;
    }
    s->platform.leave(s->platform.context, key);
    return state;
}

void engine_sync_service_report_rotation(EngineSyncService *s, SyncRotation state)
{
    if (!s || !s->initialized || !s->rotation_valid_ticks) return;
    uint32_t key = s->platform.enter(s->platform.context);
    uint32_t now = s->platform.now(s->platform.context);
    expire_rotation(s, now);
    if (s->samples.enabled) {
        state = SYNC_ROTATION_FAULT;
        s->samples.window.after_tick = now;
    } else if (state == SYNC_ROTATION_STOPPED) {
        /* 以前の停止期間や未処理のNEより前の報告を次の編集に持ち越さない。 */
        if (!s->input_quiet || s->count || s->loss_pending) state = SYNC_ROTATION_UNKNOWN;
    } else if (state != SYNC_ROTATION_MOVING && state != SYNC_ROTATION_UNKNOWN) {
        state = SYNC_ROTATION_FAULT;
    }
    set_rotation(s, state);
    s->rotation_tick = now;
    s->platform.leave(s->platform.context, key);
}

bool engine_sync_service_rotation_allows_locked(EngineSyncService *s, uint32_t epoch)
{
    if (!s || !s->initialized) return false;
    if (!s->rotation_valid_ticks) return true;
    return engine_sync_service_rotation_allows_at_locked(s, epoch, s->platform.now(s->platform.context));
}

bool engine_sync_service_rotation_allows_at_locked(EngineSyncService *s, uint32_t epoch,
                                                   uint32_t now)
{
    if (!s || !s->initialized) return false;
    if (!s->rotation_valid_ticks) return true;
    expire_rotation(s, now);
    return s->rotation == SYNC_ROTATION_STOPPED && epoch != UINT32_MAX &&
           epoch == s->rotation_epoch;
}

bool engine_sync_service_initial_stop_locked(EngineSyncService *s, uint32_t epoch, uint32_t now)
{
    if (!s || !s->initialized || !s->boot_id || s->boot_read_only || !s->samples.enabled ||
        s->samples.initial_blocked || s->count || s->loss_pending || !s->core.configured ||
        s->core.have_ne || s->core.capture_uncertain || s->stops) return false;
    expire_rotation(s, now);
    return s->rotation == SYNC_ROTATION_INITIAL_STOPPED && epoch != UINT32_MAX &&
           epoch == s->rotation_epoch;
}

void engine_sync_service_loss_isr(EngineSyncService *s)
{
    if (s == NULL || !s->initialized) return;
    s->loss_pending = true;
    if (s->dropped_events != UINT32_MAX) ++s->dropped_events;
}

void engine_sync_service_push_isr(EngineSyncService *s, uint32_t tick,
                                  bool g1, bool g2)
{
    engine_sync_service_push_reference_isr(s, tick, g1, g2, SYNC_REF_UNKNOWN);
}

void engine_sync_service_push_reference_isr(EngineSyncService *s, uint32_t tick,
                                            bool g1, bool g2, SyncReference reference)
{
    if (s == NULL || !s->initialized) return;
    if (s->loss_pending || s->count == SYNC_QUEUE_CAPACITY) {
        engine_sync_service_loss_isr(s);
        return;
    }
    SyncMarker marker = g1 ? (g2 ? SYNC_G_INVALID : SYNC_G1) :
                            (g2 ? SYNC_G2 : SYNC_G_NONE);
    if (reference != SYNC_REF_LOW && reference != SYNC_REF_HIGH) reference = SYNC_REF_UNKNOWN;
    s->queue[s->head] = (SyncInputEvent){tick, s->generation, marker, reference};
    s->head = (s->head + 1U) % SYNC_QUEUE_CAPACITY;
    ++s->count;
    if (s->count > s->high_water) s->high_water = s->count;
}

void engine_sync_service_run(EngineSyncService *s)
{
    engine_sync_service_run_observed(s, NULL, NULL);
}

/* 停止期限は処理時刻や再始動歯の時刻によらない。 */
static void notify_stop(EngineSyncService *s, SyncObserver observer, void *context)
{
    if (observer)
        observer(context, SYNC_EVENT_STOP,
                 s->core.last_stop.deadline_tick, &s->core);
}

void engine_sync_service_run_observed(EngineSyncService *s,
                                      SyncObserver observer, void *context)
{
    if (s == NULL || !s->initialized) return;
    /* 最後の1回は欠落確認と空キューの停止判定だけを行う。 */
    for (unsigned n = 0; n <= SYNC_QUEUE_CAPACITY; ++n) {
        uint32_t key = s->platform.enter(s->platform.context);
        if (recover(s)) {
            uint32_t tick = s->platform.now(s->platform.context);
            s->platform.leave(s->platform.context, key);
            if (observer) observer(context, SYNC_EVENT_LOSS, tick, &s->core);
            return;
        }
        if (s->count == 0 || n == SYNC_QUEUE_CAPACITY) {
            /* Empty check, clock sample and poll cannot race with the ISR. */
            bool stopped = s->count == 0 && poll_empty(s);
            s->platform.leave(s->platform.context, key);
            if (stopped) notify_stop(s, observer, context);
            return;
        }
        SyncInputEvent event = s->queue[s->tail];
        s->tail = (s->tail + 1U) % SYNC_QUEUE_CAPACITY;
        --s->count;
        /* 取り出した再始動歯の直前にSTOP通知があっても無入力扱いにしない。 */
        clear_quiet(s);
        s->platform.leave(s->platform.context, key);

        if (event.generation != s->generation || s->loss_pending) continue;
        if (poll(s, event.tick)) notify_stop(s, observer, context);
        if (s->loss_pending) continue;
        SyncState before = s->core.state;
        bool had_ne = s->core.have_ne;
        /* 新たな運転期間と、停止報告後にもNEが届いた場合は再照合する。 */
        if (s->samples.enabled && (!had_ne || s->samples.stopped_early)) {
            s->samples.motion_seen = false;
            s->samples.stopped_early = false;
        }
        bool valid = engine_sync_tooth_with_reference(&s->core, event.tick,
                                                      event.marker, event.reference);
        account(s, before, had_ne);
        if (observer && !s->loss_pending) {
            SyncEventKind kind = !had_ne && valid
                               ? SYNC_EVENT_FIRST : SYNC_EVENT_NE;
            observer(context, kind, event.tick, &s->core);
        }
    }
}

SyncStatus engine_sync_service_get_status(EngineSyncService *s)
{
    SyncStatus status = {0};
    if (s == NULL || !s->initialized) return status;
    uint32_t key = s->platform.enter(s->platform.context);
    if (s->rotation_valid_ticks) expire_rotation(s, s->platform.now(s->platform.context));
    status.rotation = s->rotation;
    status.rotation_epoch = s->rotation_epoch;
    status.rotation_motion_seen = s->samples.motion_seen;
    status.core = s->core;
    status.dropped_events = s->dropped_events;
    status.recoveries = s->recoveries;
    status.stops = s->stops;
    status.sync_losses = s->sync_losses;
    status.generation = s->generation;
    status.queued = s->count;
    status.high_water = s->high_water;
    status.loss_pending = s->loss_pending;
    status.input_quiet = s->input_quiet && !status.queued && !status.loss_pending;
    if (s->loss_pending) engine_sync_capture_loss(&status.core);
    s->platform.leave(s->platform.context, key);
    return status;
}
