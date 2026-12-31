#include "engine_sync_service.h"
#include <stddef.h>

static void increment(uint32_t *value)
{
    if (*value != UINT32_MAX) ++*value;
}

/* 以下の監視状態はplatformの排他内だけで更新する。操作間に一度でも
 * 停止報告が失効すれば、次の停止報告で元の編集を再開させない。 */
static void set_rotation(EngineSyncService *s, SyncRotation next)
{
    if (s->rotation == SYNC_ROTATION_STOPPED && next != SYNC_ROTATION_STOPPED)
        increment(&s->rotation_epoch);
    s->rotation = next;
}

static void expire_rotation(EngineSyncService *s, uint32_t now)
{
    if ((s->rotation == SYNC_ROTATION_STOPPED || s->rotation == SYNC_ROTATION_MOVING) &&
        now - s->rotation_tick >= s->rotation_valid_ticks)
        set_rotation(s, SYNC_ROTATION_EXPIRED);
}

static void clear_quiet(EngineSyncService *s)
{
    s->input_quiet = false;
    if (s->rotation == SYNC_ROTATION_STOPPED) set_rotation(s, SYNC_ROTATION_UNKNOWN);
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
    if (!core->have_ne && core->fault == SYNC_TIMEOUT && !core->capture_uncertain &&
        now - core->last_edge_tick >= core->config.stop_timeout_ticks)
        s->input_quiet = true;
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

void engine_sync_service_report_rotation(EngineSyncService *s, SyncRotation state)
{
    if (!s || !s->initialized || !s->rotation_valid_ticks) return;
    uint32_t key = s->platform.enter(s->platform.context);
    uint32_t now = s->platform.now(s->platform.context);
    expire_rotation(s, now);
    if (state == SYNC_ROTATION_STOPPED) {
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
    expire_rotation(s, s->platform.now(s->platform.context));
    return s->rotation == SYNC_ROTATION_STOPPED && epoch != UINT32_MAX &&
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
