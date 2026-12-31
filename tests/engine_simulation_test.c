#include "engine_simulation.h"
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* 1 MHzの時計。入力や各校正値、停止期限は模擬試験専用。 */
enum { LOW = 12500, AT_500 = 10000, HIGH = 8000, STOP = 30000 };
typedef struct { uint32_t tick; EngineSimEdge edge; unsigned index; } Record;
typedef struct {
    EngineSyncService service;
    EcuMapStore maps;
    float ram[18];
    EngineSimulation sim;
    EcuFuelInput input;
    uint32_t now, origin, last_sample;
    unsigned samples, count;
    Record log[96];
    bool masked;
    const char *csv;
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
    assert(f->masked && !key);
    f->masked = false;
}

static uint32_t now(void *context)
{
    Fixture *f = context;
    assert(f->masked);
    return f->now;
}

static EcuFuelInput sample(void *context, uint32_t tick)
{
    Fixture *f = context;
    assert(!f->masked && (!f->samples || tick != f->last_sample));
    ++f->samples;
    f->last_sample = tick;
    return f->input;
}

static void trace(void *context, uint32_t tick, EngineSimEdge edge, unsigned index)
{
    Fixture *f = context;
    assert(!f->masked && f->count < sizeof f->log / sizeof *f->log);
    if (f->count) assert((uint32_t)(tick - f->log[f->count - 1].tick) < UINT32_C(0x80000000));
    assert((uint32_t)(f->now - tick) < UINT32_C(0x80000000));
    f->log[f->count++] = (Record){tick, edge, index};
    if (f->csv) {
        const char *names[] = {"inj_start", "inj_end", "dwell_start", "spark"};
        printf("%s,%" PRIu32 ",%s,%u,,,,,,\n", f->csv, tick - f->origin, names[edge], index);
    }
}

static void init(Fixture *f, float offset, float end_a)
{
    static const float volts[] = {12}, rpm[] = {500}, dead[] = {1}, dwell[] = {3};
    const EcuMapShape shapes[] = {{1,1}, {1,1}, {1,1}};
    const float data[][3] = {{500,60,100}, {500,60,1}, {500,60,15}};
    const EcuMapPermit permit = {true,true,true};
    *f = (Fixture){.now = UINT32_MAX - 303000 - STOP};
    assert(engine_sync_service_init(&f->service, (SyncConfig){500,20000,STOP},
                                    (SyncPlatform){enter,leave,now,f}));
    assert(ecu_maps_init(&f->maps, &f->service, shapes, f->ram, 18));
    engine_sync_service_push_isr(&f->service, f->now, true, false);
    f->now += STOP;
    engine_sync_service_run(&f->service);
    assert(ecu_maps_begin(&f->maps, permit));
    for (unsigned i = 0; i < ECU_MAP_COUNT; ++i)
        assert(ecu_maps_stage(&f->maps, permit, (EcuMapKind)i, data[i], 3));
    assert(ecu_maps_commit(&f->maps, permit));

    f->origin = f->now;
    f->input = (EcuFuelInput){.map_kpa = 60, .battery_v = 12, .air_mass_at_100_ve = 40, .valid = true};
    EcuPhase phase = {0};
    assert(ecu_phase_set(&phase, offset, true));
    f->sim = (EngineSimulation){
        .fuel.sync.timer_hz = 1000000,
        .fuel.config = {.maps = &f->maps, .phase = phase, .dead_ms = {volts,dead,1},
                        .stoich_afr = 10, .injector_mass_per_ms = 1, .crank_factor = 2,
                        .end_a_deg = end_a, .end_calibrated = true},
        .ignition.config = {.maps = &f->maps, .phase = phase, .timer_hz = 1000000,
                            .dwell_ms = {volts,rpm,dwell,1,1}, .max_dwell_ticks = 4000,
                            .min_off_ticks = 1000, .min_btdc = -20, .max_btdc = 40,
                            .limits_valid = true},
        .sample = sample, .trace = trace, .context = f
    };
}

static void run(Fixture *f)
{
    assert(engine_simulation_run(&f->sim, &f->service));
    assert(!f->masked && f->service.count == 0);
    if (f->csv) {
        const char *modes[] = {"stopped", "both", "angled"};
        const InjectionSync *fuel = &f->sim.fuel.sync;
        const char *state = f->sim.ignition.stopped ? "stopped" :
                            f->sim.ignition.issue != IGN_OK ? "fault" :
                            f->sim.ignition.stage == IGN_WAIT_SYNC ? "waiting" : "tracking";
        const InjectionPulse *b = &fuel->plan.group[1];
        const char *stage[] = {"waiting", "pending", "charging", "fired"};
        printf("%s,%" PRIu32 ",snapshot,,%.0f,%s,%s,%s,%" PRIu32 ",%s\n",
               f->csv, f->now - f->origin, fuel->rpm,
               fuel->control.policy_required ? "fault" : modes[fuel->control.mode], state,
               b->pending ? "pending" : "none", f->sim.fuel.count[1].rejected,
               stage[f->sim.ignition.stage]);
    }
}

static void push(Fixture *f, unsigned n, uint32_t dt)
{
    f->now += dt;
    engine_sync_service_push_isr(&f->service, f->now, n % 24 == 0, n % 24 == 12);
}

static void teeth(Fixture *f, unsigned first, unsigned last)
{
    for (unsigned n = first; n <= last; ++n) push(f, n, AT_500);
    run(f);
}

static void check(const Fixture *f, unsigned i, uint32_t tick, EngineSimEdge edge, unsigned index)
{
    assert(i < f->count && f->log[i].tick == tick);
    assert(f->log[i].edge == edge && f->log[i].index == index);
}

/* 歯間で噴射→通電→点火→噴射終了。最初の通電中に32bit時計が周回する。 */
static void interleaved(bool batch)
{
    Fixture f;
    init(&f, 0, 168);
    if (batch) teeth(&f, 0, 63);
    else for (unsigned n = 0; n <= 63; ++n) teeth(&f, n, n);
    assert(f.sim.ignition.issue == IGN_OK && f.sim.fuel.sync.rpm == 500);
    assert(f.samples == 8 && f.count == 22);
    for (unsigned g = 0; g < 2; ++g) {
        check(&f, g, f.origin + 140000, SIM_INJ_START, g);
        check(&f, g + 2, f.origin + 143000, SIM_INJ_END, g);
    }
    unsigned k = 4;
    for (unsigned i = 0; i < 6; ++i) {
        uint32_t ref = f.origin + 250000 + 60000 * i;
        if (!(i % 2)) check(&f, k++, ref + 51000, SIM_INJ_START, i / 2 % 2);
        check(&f, k++, ref + 52000, SIM_DWELL_START, (i + 1) % 4);
        check(&f, k++, ref + 55000, SIM_SPARK, (i + 1) % 4);
        if (!(i % 2)) check(&f, k++, ref + 56000, SIM_INJ_END, i / 2 % 2);
    }
    assert(k == f.count);
}

static void drive(Fixture *f, bool batch, bool csv)
{
    init(f, 0, 168);
    if (csv) f->csv = "drive";
    for (unsigned n = 0; n <= 71; ++n) {
        uint32_t period = n < 24 ? LOW : n < 31 ? AT_500 : n < 43 ? HIGH : n < 56 ? LOW : AT_500;
        push(f, n, period);
        if (!batch || n == 63 || n == 71) run(f);
        if (batch) continue;
        InjectionSync *s = &f->sim.fuel.sync;
        if (n == 13) assert(s->both_requests == 1 && s->rpm == 400);
        if (n == 24) assert(s->control.mode == INJ_ANGLED && s->rpm == 500);
        if (n == 31) assert(s->rpm == 625 && f->sim.ignition.stage == IGN_PENDING);
        /* 加速でBの終了角を先に通過する。未開始の旧予約を上書きしない。 */
        if (n == 42) {
            assert(f->sim.fuel.count[1].rejected == 1 && s->plan.group[1].pending);
            assert(s->plan.group[1].start == f->origin + 481000);
        }
        if (n == 43) {
            assert(s->control.mode == INJ_SIMULTANEOUS && !s->control.periods);
            assert(!s->plan.group[1].pending);
        }
        if (n == 55) assert(s->both_requests == 2 && s->plan.group[0].active);
        if (n == 56) assert(s->control.mode == INJ_ANGLED && f->service.core.state == SYNC_LOCKED);
    }
    assert(f->sim.ignition.issue == IGN_OK && f->sim.fuel.sync.both_requests == 2);
    assert(f->sim.fuel.sync.plan.group[0].pending);
    f->now += STOP;
    run(f);
    assert(f->sim.ignition.stopped && f->sim.fuel.sync.control.mode == INJ_STOPPED);
    assert(!f->sim.fuel.sync.plan.group[0].pending && f->sim.fuel.sync.plan.generation == 1);
}

static void compare_batches(bool csv)
{
    Fixture a, b;
    drive(&a, false, csv);
    drive(&b, true, false);
    assert(a.count == 28 && a.count == b.count && a.samples == b.samples);
    assert(a.sim.fuel.count[1].rejected == 1 && b.sim.fuel.count[1].rejected == 1);
    for (unsigned i = 0; i < a.count; ++i)
        check(&b, i, a.log[i].tick, a.log[i].edge, a.log[i].index);
    check(&a, 0, a.origin + 175000, SIM_INJ_START, 0);
    check(&a, 2, a.origin + 180000, SIM_INJ_END, 0);
    check(&a, 9, a.origin + 425000, SIM_SPARK, 2);
    check(&a, 11, a.origin + 462000, SIM_SPARK, 3);
    check(&a, 12, a.origin + 507000, SIM_DWELL_START, 0);
    check(&a, 16, a.origin + 628500, SIM_INJ_START, 0);
    check(&a, 22, a.origin + 729500, SIM_INJ_START, 1);
    check(&a, 25, a.origin + 734500, SIM_INJ_END, 1);
}

/* 通電開始と噴射開始が同時。停止期限との一致、開始直後の停止を比較する。 */
static void stops(bool charging, bool csv)
{
    Fixture f;
    init(&f, charging ? 111 : 114, 711);
    if (csv) f.csv = charging ? "stop_active" : "stop_pending";
    teeth(&f, 0, 24);
    uint32_t stop = f.now + STOP;
    assert(f.sim.ignition.event.start_tick == stop - (charging ? 1000 : 0));
    assert(f.sim.fuel.sync.plan.group[0].start == f.sim.ignition.event.start_tick);
    f.now = stop;
    run(&f);
    assert(f.sim.ignition.stopped && f.sim.fuel.sync.control.mode == INJ_STOPPED);
    if (charging) {
        check(&f, 4, stop - 1000, SIM_INJ_START, 0);
        check(&f, 5, stop - 1000, SIM_DWELL_START, 0);
        check(&f, 6, stop, SIM_INJ_END, 0);
        assert(f.sim.ignition.stage == IGN_CHARGING && f.sim.ignition.event.spark_tick == stop + 2000);
    } else {
        assert(f.sim.ignition.stage == IGN_WAIT_SYNC && !f.sim.ignition.event.spark_tick);
    }
    unsigned count = charging ? 7 : 4;
    assert(f.count == count);
    teeth(&f, 0, 24);
    assert(f.count == count + 4 && f.sim.ignition.stopped);
    check(&f, count, stop + 140000, SIM_INJ_START, 0);
    assert(f.sim.fuel.sync.control.mode == INJ_ANGLED);
}

static void faults(bool csv)
{
    Fixture f;
    init(&f, 0, 168);
    if (csv) f.csv = "lost_phase";
    teeth(&f, 0, 29);
    push(&f, 12, 3000); /* 予期しないG2、噴射・通電中 */
    run(&f);
    assert(f.sim.fuel.sync.control.policy_required && f.sim.ignition.issue == IGN_SYNC_LOST);
    assert(f.sim.ignition.stage == IGN_CHARGING && f.sim.fuel.sync.plan.group[0].active);
    uint32_t end = f.now + 3000;
    teeth(&f, 0, 30);
    assert(f.service.core.state == SYNC_LOCKED && f.count == 7);
    check(&f, 6, end, SIM_INJ_END, 0);

    init(&f, 0, 168);
    teeth(&f, 0, 29);
    f.now += 7000;
    engine_sync_service_loss_isr(&f.service);
    run(&f);
    assert(f.count == 4 && f.sim.ignition.issue == IGN_SYNC_LOST);
    assert(f.sim.fuel.sync.control.policy_required && !f.sim.fuel.sync.plan.group[0].pending);
    init(&f, 0, 168);
    teeth(&f, 0, 29);
    for (unsigned n = 30; n <= 30 + SYNC_QUEUE_CAPACITY; ++n) push(&f, n, AT_500);
    run(&f);
    assert(f.count == 4 && f.service.recoveries == 1 && f.sim.ignition.stopped);
    assert(f.sim.fuel.sync.plan.generation == 1 && f.sim.ignition.issue == IGN_SYNC_LOST);
}

/* 歯間のポーリングで同時刻の噴射終了と点火を一度ずつ再生する。 */
static void polling(void)
{
    Fixture f;
    init(&f, 0, 165);
    teeth(&f, 0, 29);
    check(&f, 4, f.now, SIM_INJ_START, 0);
    f.now += 2000;
    run(&f);
    check(&f, 5, f.now, SIM_DWELL_START, 1);
    f.now += 3000;
    run(&f);
    run(&f);
    assert(f.count == 8);
    check(&f, 6, f.now, SIM_INJ_END, 0);
    check(&f, 7, f.now, SIM_SPARK, 1);
}

static void inputs(void)
{
    Fixture f;
    init(&f, 0, 168);
    push(&f, 0, AT_500);
    EngineSimulation *s = &f.sim;
    s->ignition.config.phase.offset_deg = 1;
    assert(!engine_simulation_run(s, &f.service));
    s->ignition.config.phase = s->fuel.config.phase;
    ++s->fuel.sync.timer_hz;
    assert(!engine_simulation_run(s, &f.service));
    --s->fuel.sync.timer_hz;
    s->ignition.config.maps = NULL;
    assert(!engine_simulation_run(s, &f.service));
    assert(f.service.count == 1 && !f.samples);
    s->ignition.config.maps = &f.maps;
    f.input.valid = false;
    teeth(&f, 1, 24);
    assert(f.samples == 2 && !f.count && s->ignition.issue == IGN_INVALID_INPUT);
    assert(s->fuel.count[0].rejected == 2 && s->fuel.count[1].rejected == 2);

    /* 空気質量だけが無効な場合は、共通のMAP・電圧は点火計算に利用できる。 */
    init(&f, 0, 168);
    f.input.air_mass_at_100_ve = 0;
    teeth(&f, 0, 30);
    assert(f.count == 2 && s->ignition.issue == IGN_OK && s->fuel.count[0].rejected == 3);
    check(&f, 0, f.origin + 302000, SIM_DWELL_START, 1);
    check(&f, 1, f.origin + 305000, SIM_SPARK, 1);
}

int main(int argc, char **argv)
{
    bool csv = argc == 2 && !strcmp(argv[1], "--csv");
    if (csv) puts("scenario,elapsed_us,event,index,rpm,fuel_mode,ignition_state,b_reservation,b_rejected_total,ignition_stage");
    interleaved(false);
    interleaved(true);
    compare_batches(csv);
    stops(false, csv);
    stops(true, csv);
    faults(csv);
    polling();
    inputs();
    if (!csv) puts("engine_simulation: all checks passed");
    return 0;
}
