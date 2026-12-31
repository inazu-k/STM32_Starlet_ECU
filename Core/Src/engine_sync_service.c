#include "engine_sync_service.h"
#include <stddef.h>

static void increment(uint32_t *value)
{
    if (*value != UINT32_MAX) ++*value;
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
    s->input_quiet = false;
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
    if (platform.enter == NULL || platform.leave == NULL || platform.now == NULL)
        return false;
    s->initialized = engine_sync_init_checked(&s->core, config, checks);
    return s->initialized;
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
        s->input_quiet = false;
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
