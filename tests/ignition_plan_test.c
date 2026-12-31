#include "ignition_plan.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>

/* 1 MHz、500 rpm。角度、通電時間と制約は全て試験専用。 */
enum { PERIOD = 10000, STOP = 30000 };
static const EcuMapPermit ready = {true, true, true};
static const float volts[] = {10, 14}, speed[] = {400, 600};
static const float dwell[] = {3, 1, 5, 3};

typedef struct {
    EngineSyncService sync;
    EcuMapStore maps;
    float ram[28];
    IgnitionPlan plan;
    IgnitionInput input;
    uint32_t now, sampled_at;
    unsigned samples, starts, sparks;
    IgnitionEvent events[16];
} Fixture;

static uint32_t enter(void *context) { (void)context; return 0; }
static void leave(void *context, uint32_t key) { (void)context; (void)key; }
static uint32_t now(void *context) { return ((Fixture *)context)->now; }

static IgnitionInput sample(void *context, uint32_t tick)
{
    Fixture *f = context;
    f->sampled_at = tick;
    ++f->samples;
    return f->input;
}

static void trace(void *context, IgnitionStage stage, const IgnitionEvent *event)
{
    Fixture *f = context;
    if (stage == IGN_CHARGING) {
        assert(f->starts == f->sparks && f->starts < 16);
        f->events[f->starts++] = *event;
    } else {
        assert(stage == IGN_FIRED && f->starts == f->sparks + 1);
        const IgnitionEvent *e = &f->events[f->sparks++];
        assert(e->start_tick == event->start_tick && e->spark_tick == event->spark_tick);
        assert(e->slot == event->slot);
    }
}

static void init(Fixture *f)
{
    const EcuMapShape shapes[] = {{1,1}, {1,1}, {2,2}};
    const float ve[] = {500, 60, 100}, lambda[] = {500, 60, 1};
    const float spark[] = {400, 600, 40, 80, 0, 10, 20, 30};
    *f = (Fixture){.now = UINT32_MAX - 303000 - STOP};
    assert(engine_sync_service_init(&f->sync, (SyncConfig){500, 20000, STOP},
                                    (SyncPlatform){enter, leave, now, f}));
    assert(ecu_maps_init(&f->maps, &f->sync, shapes, f->ram, 28));
    engine_sync_service_push_isr(&f->sync, f->now, true, false);
    f->now += STOP;
    engine_sync_service_run(&f->sync);
    assert(ecu_maps_begin(&f->maps, ready));
    assert(ecu_maps_stage(&f->maps, ready, ECU_MAP_VE, ve, 3));
    assert(ecu_maps_stage(&f->maps, ready, ECU_MAP_LAMBDA, lambda, 3));
    assert(ecu_maps_stage(&f->maps, ready, ECU_MAP_IGNITION, spark, 8));
    assert(ecu_maps_commit(&f->maps, ready));
    f->input = (IgnitionInput){60, 12, true};
    f->plan = (IgnitionPlan){
        .config = {.maps = &f->maps, .dwell_ms = {volts, speed, dwell, 2, 2},
                   .timer_hz = 1000000, .max_dwell_ticks = 5000, .min_off_ticks = 1000,
                   .min_btdc = -30, .max_btdc = 90, .limits_valid = true},
        .sample = sample, .trace = trace, .context = f
    };
    assert(ecu_phase_set(&f->plan.config.phase, 0, true));
}

static void run(Fixture *f)
{
    engine_sync_service_run_observed(&f->sync, ignition_sync_event, &f->plan);
    ignition_advance(&f->plan, f->now);
}

static void teeth(Fixture *f, unsigned first, unsigned last)
{
    for (unsigned i = first; i <= last; ++i) {
        f->now += PERIOD;
        engine_sync_service_push_isr(&f->sync, f->now, i % 24 == 0, i % 24 == 12);
    }
    run(f);
}

static void edit(Fixture *f, float value)
{
    const float cells[] = {value, value, value, value};
    assert(ecu_maps_begin(&f->maps, ready));
    assert(ecu_maps_patch(&f->maps, ready, ECU_MAP_IGNITION, ECU_MAP_CELLS, 0, cells, 4));
}

static void calculation(void)
{
    Fixture f;
    init(&f);
    IgnitionConfig *c = &f.plan.config;
    IgnitionTiming t;
    assert(ignition_calculate(c, f.input, 500, &t) == IGN_OK);
    assert(t.btdc == 15 && t.dwell_ms == 3 && t.dwell_ticks == 3000);
    assert(ignition_calculate(c, (IgnitionInput){90, 9, true}, 700, &t) == IGN_OK);
    assert(t.btdc == 30 && t.dwell_ticks == 5000);
    edit(&f, -15);
    assert(ignition_calculate(c, f.input, 500, &t) == IGN_OK && t.btdc == 15);
    assert(ecu_maps_commit(&f.maps, ready));
    assert(ignition_calculate(c, f.input, 500, &t) == IGN_OK && t.btdc == -15);
    c->min_btdc = -14;
    assert(ignition_calculate(c, f.input, 500, &t) == IGN_ANGLE_LIMIT);
    assert(t.btdc == 0 && t.dwell_ms == 0 && t.dwell_ticks == 0);
    c->min_btdc = -15;
    c->max_dwell_ticks = 2999;
    assert(ignition_calculate(c, f.input, 500, &t) == IGN_DWELL_LIMIT);
    c->max_dwell_ticks = 3000;
    assert(ignition_calculate(c, f.input, 500, &t) == IGN_OK);
    assert(ignition_calculate(c, f.input, NAN, &t) == IGN_INVALID_INPUT);
    assert(ignition_calculate(c, f.input, 500, NULL) == IGN_INVALID_INPUT);
    /* 即時参照しないセルも検査。 */
    float bad[] = {3, 1, 5, 0};
    c->dwell_ms.values = bad;
    assert(ignition_calculate(c, (IgnitionInput){40, 10, true}, 400, &t) == IGN_INVALID_INPUT);
    bad[3] = INFINITY;
    assert(ignition_calculate(c, f.input, 500, &t) == IGN_INVALID_INPUT);
}

static void cycles(bool batch)
{
    Fixture f;
    init(&f);
    uint32_t lock = f.now + 25 * PERIOD;
    if (batch) teeth(&f, 0, 63);
    else {
        teeth(&f, 0, 23);
        assert(f.plan.stage == IGN_WAIT_SYNC && !f.samples);
        for (unsigned i = 24; i <= 63; ++i) teeth(&f, i, i);
    }
    assert(f.plan.issue == IGN_OK && f.starts == 6 && f.sparks == 6);
    assert(f.samples == 7 && f.sampled_at == lock + 36 * PERIOD);
    for (unsigned i = 0; i < 6; ++i) {
        uint32_t spark = lock + 55000 + i * 60000;
        assert(f.events[i].slot == (i + 1) % 4);
        assert(f.events[i].start_tick == spark - 3000 && f.events[i].spark_tick == spark);
    }
}

/* TDCオフセット1度刻み。初回の点火が既に近すぎる場合も別のTDCに移さない。 */
static void sweep(void)
{
    for (unsigned offset = 0; offset < 720; ++offset) {
        Fixture f;
        init(&f);
        assert(ecu_phase_set(&f.plan.config.phase, (float)offset, true));
        teeth(&f, 0, 24);
        unsigned delta = (offset + 720 - 15) % 180;
        if (!delta) delta = 180;
        unsigned delay = delta * PERIOD / 30;
        if (delay < 3000) {
            assert(f.plan.issue == IGN_START_PAST && !f.starts);
            continue;
        }
        uint32_t lock = f.now;
        teeth(&f, 25, 48);
        assert(f.plan.issue == IGN_OK && f.sparks == 4);
        for (unsigned i = 0; i < 4; ++i) {
            unsigned tdc = (720 - offset + delta + 15 + 180 * i) % 720;
            assert(f.events[i].slot == tdc / 180);
            assert(f.events[i].spark_tick == lock + delay + i * 60000);
            assert(f.events[i].start_tick == f.events[i].spark_tick - 3000);
        }
    }
}

/* 予約後に500から625 rpmへ加速。旧期限を維持し、次のTDCだけ新周期で予測。 */
static void acceleration(void)
{
    Fixture f;
    init(&f);
    teeth(&f, 0, 24);
    uint32_t lock = f.now;
    f.input.map_kpa = 80;
    for (unsigned n = 25; n <= 31; ++n) {
        f.now += 8000;
        engine_sync_service_push_isr(&f.sync, f.now, false, false);
    }
    run(&f);
    assert(f.plan.issue == IGN_OK && f.sparks == 1 && f.samples == 2);
    assert(f.events[0].spark_tick == lock + 55000 && f.events[0].timing.btdc == 15);
    assert(f.plan.event.slot == 2 && f.plan.event.timing.btdc == 30);
    assert(f.plan.event.timing.dwell_ticks == 4000);
    /* 現在角210度、次の点火は330度。 */
    assert(f.plan.event.spark_tick == f.now + 32000 && f.plan.event.start_tick == f.now + 28000);
}

static void constraints(void)
{
    Fixture f;
    init(&f);
    edit(&f, -15);
    assert(ecu_maps_commit(&f.maps, ready));
    teeth(&f, 0, 24);
    assert(f.plan.event.slot == 0 && f.plan.event.spark_tick == f.now + 5000);
    assert(f.plan.event.start_tick == f.now + 2000);
    /* 次の歯では別の入力を参照。旧イベントの幅は不変。 */
    f.input.battery_v = 14;
    teeth(&f, 25, 25);
    assert(f.events[0].timing.dwell_ticks == 3000 && f.plan.event.timing.dwell_ticks == 2000);
    assert(f.plan.event.slot == 1 && f.plan.event.spark_tick == f.now + 55000);

    static const float constant[] = {3};
    init(&f);
    f.plan.config.dwell_ms = (EcuTable2){volts, speed, constant, 1, 1};
    f.plan.config.min_off_ticks = 57001;
    teeth(&f, 0, 24);
    assert(f.plan.issue == IGN_OFF_TIME && !f.starts);
    init(&f);
    f.plan.config.dwell_ms = (EcuTable2){volts, speed, constant, 1, 1};
    f.plan.config.min_off_ticks = 57000;
    teeth(&f, 0, 30);
    assert(f.plan.issue == IGN_OK && f.sparks == 1);
    /* 進角が10度増えて前回点火からの非通電時間が不足する。 */
    f.input.map_kpa = 80;
    teeth(&f, 31, 36);
    assert(f.plan.issue == IGN_OFF_TIME && f.starts == 2 && f.sparks == 2);
    assert(f.plan.stage == IGN_FIRED && f.plan.event.spark_tick == f.events[1].spark_tick);
}

static void boundaries(void)
{
    Fixture f;
    init(&f);
    /* 高回転時もドウェルを短縮せず、目標点火時刻を後ろへずらさない。 */
    f.plan.config.min_off_ticks = 2001;
    for (unsigned n = 0; n <= 24; ++n) {
        f.now += 1000;
        engine_sync_service_push_isr(&f.sync, f.now, n == 0 || n == 24, n == 12);
    }
    run(&f);
    assert(f.plan.issue == IGN_OFF_TIME && !f.starts);

    init(&f);
    IgnitionTiming t;
    IgnitionConfig *c = &f.plan.config;
    c->timer_hz = 100;
    assert(ignition_calculate(c, f.input, 500, &t) == IGN_DWELL_LIMIT);
    c->timer_hz = UINT32_MAX;
    const float huge[] = {1e30f};
    c->dwell_ms = (EcuTable2){volts, speed, huge, 1, 1};
    assert(ignition_calculate(c, f.input, 500, &t) == IGN_DWELL_LIMIT);

    init(&f);
    edit(&f, 720);
    assert(ecu_maps_commit(&f.maps, ready));
    f.plan.config.max_btdc = 720;
    assert(ignition_calculate(&f.plan.config, f.input, 500, &t) == IGN_ANGLE_LIMIT);

    init(&f);
    EngineSync core = {.configured = true, .have_ne = true, .state = SYNC_LOCKED,
                       .period_ticks = UINT32_C(400000000)};
    edit(&f, 0);
    assert(ecu_maps_commit(&f.maps, ready));
    ignition_sync_event(&f.plan, SYNC_EVENT_NE, 0, &core);
    assert(f.plan.issue == IGN_TIME_RANGE && !f.starts);
}

static void stops(void)
{
    for (unsigned i = 0; i < 4; ++i) {
        Fixture f;
        init(&f);
        /* 最後の歯から開始まで31,30,29,27ms。4番目は点火と停止が同時。 */
        const unsigned offsets[] = {117, 114, 111, 105};
        assert(ecu_phase_set(&f.plan.config.phase, (float)offsets[i], true));
        teeth(&f, 0, 24);
        uint32_t spark = f.plan.event.spark_tick;
        f.now += STOP;
        run(&f);
        assert(f.plan.stopped && f.sparks == 0);
        if (i < 2) {
            assert(!f.starts && f.plan.stage == IGN_WAIT_SYNC);
            assert(!f.plan.event.start_tick && !f.plan.event.spark_tick);
        } else {
            assert(f.starts == 1 && f.plan.stage == IGN_CHARGING);
            assert(f.plan.event.spark_tick == spark);
        }
        teeth(&f, 0, 40);
        assert(f.plan.stopped && f.samples == 1 && !f.sparks);
    }
}

static void faults(void)
{
    for (unsigned i = 0; i < 8; ++i) {
        Fixture f;
        init(&f);
        if (i == 0) f.plan.config.phase.calibrated = false;
        if (i == 1) f.plan.config.limits_valid = false;
        if (i == 2) f.input.valid = false;
        if (i == 3) f.input.battery_v = NAN;
        if (i == 4) f.input.map_kpa = 0;
        if (i == 5) f.plan.config.maps = NULL;
        if (i == 6) f.plan.config.min_off_ticks = 0;
        if (i == 7) f.plan.sample = NULL;
        teeth(&f, 0, 40);
        assert(f.plan.issue == IGN_INVALID_INPUT && !f.starts && !f.sparks);
    }
    Fixture f;
    init(&f);
    teeth(&f, 0, 24);
    teeth(&f, 12, 12); /* G2位置不整合 */
    teeth(&f, 0, 30);
    assert(f.plan.issue == IGN_SYNC_LOST && !f.starts && !f.sparks);
    init(&f);
    teeth(&f, 0, 29);
    f.now += 2000;
    run(&f);
    assert(f.plan.stage == IGN_CHARGING && f.starts == 1);
    f.now += 5000;
    engine_sync_service_loss_isr(&f.sync);
    run(&f);
    assert(f.plan.issue == IGN_SYNC_LOST && f.plan.stage == IGN_CHARGING && !f.sparks);
}

int main(void)
{
    calculation();
    cycles(true);
    cycles(false);
    sweep();
    acceleration();
    constraints();
    boundaries();
    stops();
    faults();
    puts("ignition_plan: all checks passed");
    return 0;
}
