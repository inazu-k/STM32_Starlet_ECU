#include "injection_sync.h"
#include "ecu_model.h"
#include <assert.h>
#include <stdio.h>

/* 1 MHzの模擬時計。周期・停止期限・校正値は試験専用。 */
enum { LOW = 12500, AT_500 = 10000, STOP = 30000 };

typedef struct {
    SyncEventKind kind;
    uint32_t tick;
    InjectionAction action;
    InjectionMode mode;
    unsigned periods;
} Record;

typedef struct {
    EngineSyncService service;
    InjectionSync injection;
    uint32_t now;
    bool masked;
    bool lose_on_leave;
    Record trace[128];
    unsigned count;
} Fixture;

static uint32_t enter(void *context)
{
    Fixture *f = context;
    assert(!f->masked);
    f->masked = true;
    return 0;
}

static void leave(void *context, uint32_t key)
{
    Fixture *f = context;
    assert(f->masked && key == 0);
    f->masked = false;
    if (f->lose_on_leave) {
        f->lose_on_leave = false;
        engine_sync_service_loss_isr(&f->service);
    }
}

static uint32_t now(void *context)
{
    Fixture *f = context;
    assert(f->masked);
    return f->now;
}

static void init(Fixture *f)
{
    *f = (Fixture){.injection.timer_hz = 1000000, .now = UINT32_MAX - 5 * LOW};
    assert(engine_sync_service_init(&f->service, (SyncConfig){500, 20000, STOP},
                                    (SyncPlatform){enter, leave, now, f}));
}

static void observe(void *context, SyncEventKind kind, uint32_t tick, const EngineSync *core)
{
    Fixture *f = context;
    assert(!f->masked && f->count < sizeof f->trace / sizeof f->trace[0]);
    InjectionSync *s = &f->injection;
    injection_sync_event(s, kind, tick, core);
    f->trace[f->count++] = (Record){kind, tick, s->last_action,
                                    s->control.mode, s->control.periods};
}

static void run(Fixture *f)
{
    engine_sync_service_run_observed(&f->service, observe, f);
}

static void push(Fixture *f, uint32_t dt, unsigned tooth)
{
    f->now += dt;
    engine_sync_service_push_isr(&f->service, f->now, tooth % 24 == 0, tooth % 24 == 12);
}

/* 周回を含む同じ信号を1件ずつ、または停止・再始動も含む一括で渡す。 */
static void sequence(Fixture *f, bool single)
{
    init(f);
    for (unsigned n = 0; n <= 37; ++n) {
        push(f, n == 24 ? AT_500 : LOW, n);
        if (single) run(f);
    }
    uint32_t last = f->now;
    for (unsigned n = 0; n <= 13; ++n) {
        push(f, n == 0 ? STOP + 1000 : LOW, n);
        if (single) run(f);
    }
    run(f);
    assert(f->count == 53);
    const Record *r = f->trace;
    assert(r[0].kind == SYNC_EVENT_FIRST && r[0].mode == INJ_STOPPED);
    assert(r[1].action == INJ_MODE_CHANGED && r[1].periods == 0);
    assert(r[12].periods == 11 && r[13].action == INJ_BOTH_DUE);
    assert(r[24].mode == INJ_ANGLED && r[24].action == INJ_MODE_CHANGED);
    assert(r[25].mode == INJ_SIMULTANEOUS && r[25].periods == 0);
    assert(r[37].action == INJ_BOTH_DUE);
    assert(r[38].kind == SYNC_EVENT_STOP && r[38].tick == last + STOP);
    assert(r[39].kind == SYNC_EVENT_FIRST && r[39].mode == INJ_STOPPED);
    assert(r[40].periods == 0 && r[52].action == INJ_BOTH_DUE);
    assert(f->injection.both_requests == 3 && f->injection.last_both_tick == f->now);
    assert(f->injection.plan.generation == 1 && f->injection.rpm == 400);
}

static void compare_batches(void)
{
    Fixture a, b;
    sequence(&a, true);
    sequence(&b, false);
    for (unsigned i = 0; i < a.count; ++i) {
        Record x = a.trace[i], y = b.trace[i];
        assert(x.tick == y.tick && x.kind == y.kind && x.action == y.action);
        assert(x.periods == y.periods && x.mode == y.mode);
    }
}

/* 位相確定後に試験用の予約を作成。低回転復帰時は実行中の終了を保つ。 */
static void reservations(void)
{
    Fixture f;
    init(&f);
    EcuPhase phase = {0};
    assert(ecu_phase_set(&phase, 0, true));
    for (unsigned n = 0; n <= 24; ++n) push(&f, AT_500, n);
    run(&f);
    assert(f.injection.control.mode == INJ_ANGLED && f.injection.rpm == 500);
    float angle;
    uint32_t delay;
    const EngineSync *core = &f.service.core;
    assert(ecu_phase_angle(&phase, core, &angle));
    InjectionPlan *p = &f.injection.plan;
    for (unsigned g = 0; g < 2; ++g) {
        assert(injection_end_delay(angle, 60, g, core->period_ticks, &delay));
        assert(injection_reserve(p, g, f.now, delay, 15000) == INJ_RESERVED);
    }
    uint32_t end = f.now + 20000;
    assert(injection_plan_advance(p, f.now + 5000));
    assert(p->group[0].active && p->group[1].pending);
    push(&f, LOW, 25);
    run(&f);
    assert(f.service.core.state == SYNC_LOCKED && f.injection.control.cranking);
    assert(!p->group[1].pending && p->group[0].active && p->group[0].active_end == end);
    assert(injection_plan_advance(p, end) && !p->group[0].active);

    assert(injection_reserve(p, 0, end, STOP * 2, STOP * 2) == INJ_RESERVED);
    assert(injection_reserve(p, 1, end, STOP * 2, 1000) == INJ_RESERVED);
    assert(injection_plan_advance(p, end));
    f.now += STOP - 1;
    run(&f);
    assert(p->group[0].active && p->group[1].pending);
    ++f.now;
    run(&f);
    run(&f);
    assert(!p->group[0].active && !p->group[1].pending && p->generation == 1);
    assert(!f.injection.control.seen_phase && f.injection.rpm == 0);
}

/* 64件目まで処理してから時計を参照する。停止期限は32 bit境界を跨ぐ。 */
static void full_queue(void)
{
    Fixture f;
    init(&f);
    f.now = UINT32_MAX - SYNC_QUEUE_CAPACITY * LOW - 1;
    for (unsigned i = 0; i < SYNC_QUEUE_CAPACITY; ++i) push(&f, LOW, i);
    f.now += STOP;
    run(&f);
    assert(f.count == SYNC_QUEUE_CAPACITY + 1);
    assert(f.trace[SYNC_QUEUE_CAPACITY].kind == SYNC_EVENT_STOP);
    assert(f.trace[SYNC_QUEUE_CAPACITY].tick == f.now);
    assert(f.injection.both_requests == 5 && f.injection.plan.generation == 1);
    assert(f.injection.control.mode == INJ_STOPPED);
}

static void faults(void)
{
    Fixture f;
    init(&f);
    for (unsigned n = 0; n <= 24; ++n) push(&f, AT_500, n);
    push(&f, AT_500, 12); /* 予期しないG2 */
    for (unsigned n = 0; n <= 24; ++n) push(&f, AT_500, n);
    run(&f);
    assert(f.service.core.state == SYNC_LOCKED);
    assert(f.injection.control.policy_required && f.injection.last_action == INJ_NEEDS_POLICY);
    assert(f.injection.both_requests == 1);
    push(&f, STOP, 0);
    push(&f, LOW, 1);
    run(&f);
    assert(!f.injection.control.policy_required && f.injection.control.periods == 0);
    push(&f, 1, 2);
    run(&f);
    assert(f.injection.last_action == INJ_NEEDS_POLICY && f.injection.rpm == 0);

    init(&f);
    engine_sync_service_push_isr(&f.service, f.now, true, true);
    run(&f);
    assert(f.injection.control.policy_required); /* 不正な初回歯 */

    init(&f);
    for (unsigned n = 0; n <= 12; ++n) push(&f, LOW, n);
    run(&f);
    push(&f, LOW, 13);
    f.lose_on_leave = true; /* 要求直前、取出しと復号の間に欠落 */
    run(&f);
    assert(f.injection.both_requests == 0 && f.injection.control.policy_required);
    assert(f.trace[13].kind == SYNC_EVENT_LOSS);

    init(&f);
    for (unsigned n = 0; n <= SYNC_QUEUE_CAPACITY; ++n) push(&f, LOW, n);
    run(&f);
    assert(f.count == 1 && f.trace[0].kind == SYNC_EVENT_LOSS);
    assert(f.injection.control.policy_required && f.injection.both_requests == 0);
}

int main(void)
{
    compare_batches();
    reservations();
    full_queue();
    faults();
    puts("injection_sync: all checks passed");
    return 0;
}
