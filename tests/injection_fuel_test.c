#include "injection_fuel.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>

/* 時計は1 MHz。燃料・マップ・角度・停止時間は全て試験用。 */
enum { LOW = 12500, AT_500 = 10000, STOP = 30000 };
typedef struct { uint32_t tick; unsigned group; bool active; } Edge;
typedef struct {
    EngineSyncService service;
    EcuMapStore maps;
    float ram[32];
    InjectionFuel fuel;
    EcuFuelInput input;
    uint32_t now, sample_tick;
    unsigned edges, samples;
    Edge log[48];
} Fixture;

static uint32_t enter(void *context) { (void)context; return 0; }
static void leave(void *context, uint32_t key) { (void)context; (void)key; }
static uint32_t now(void *context) { return ((Fixture *)context)->now; }

static EcuFuelInput sample(void *context, uint32_t tick)
{
    Fixture *f = context;
    ++f->samples;
    f->sample_tick = tick;
    return f->input;
}

static void edge(void *context, uint32_t tick, unsigned g, bool active)
{
    Fixture *f = context;
    assert(f->edges < sizeof f->log / sizeof *f->log);
    f->log[f->edges++] = (Edge){tick, g, active};
}

static void check(const Fixture *f, unsigned i, uint32_t tick, unsigned g, bool active)
{
    assert(i < f->edges && f->log[i].tick == tick);
    assert(f->log[i].group == g && f->log[i].active == active);
}

static void run(Fixture *f)
{
    injection_fuel_run(&f->fuel, &f->service);
}

static void teeth(Fixture *f, unsigned first, unsigned last, uint32_t period)
{
    for (unsigned n = first; n <= last; ++n) {
        f->now += period;
        engine_sync_service_push_isr(&f->service, f->now, n % 24 == 0, n % 24 == 12);
    }
    run(f);
}

static const EcuMapPermit ready = {true, true, true};

static void init(Fixture *f, bool commit)
{
    static const float volts[] = {10, 14}, dead[] = {1.5f, 0.5f};
    const EcuMapShape shapes[] = {{2, 2}, {2, 1}, {1, 1}};
    const float ve[] = {400, 500, 40, 80, 80, 80, 120, 120};
    const float lambda[] = {400, 500, 60, 1, 1};
    const float spark[] = {400, 60, 0};
    *f = (Fixture){.now = UINT32_MAX - 300000};
    assert(engine_sync_service_init(&f->service, (SyncConfig){500, 20000, STOP},
                                    (SyncPlatform){enter, leave, now, f}));
    assert(ecu_maps_init(&f->maps, &f->service, shapes, f->ram, 32));
    engine_sync_service_push_isr(&f->service, f->now, true, false);
    f->now += STOP;
    engine_sync_service_run(&f->service);
    assert(ecu_maps_begin(&f->maps, ready));
    assert(ecu_maps_stage(&f->maps, ready, ECU_MAP_VE, ve, 8));
    assert(ecu_maps_stage(&f->maps, ready, ECU_MAP_LAMBDA, lambda, 5));
    assert(ecu_maps_stage(&f->maps, ready, ECU_MAP_IGNITION, spark, 3));
    if (commit) assert(ecu_maps_commit(&f->maps, ready));
    f->input = (EcuFuelInput){.map_kpa = 60, .battery_v = 12,
                              .air_mass_at_100_ve = 40, .valid = true};
    f->fuel.sync.timer_hz = 1000000;
    f->fuel.config = (InjectionFuelConfig){
        .maps = &f->maps, .dead_ms = {volts, dead, 2}, .stoich_afr = 10,
        .injector_mass_per_ms = 1, .crank_factor = 2,
        .end_a_deg = 60, .end_calibrated = true,
        .sample = sample, .edge = edge, .context = f
    };
    assert(ecu_phase_set(&f->fuel.config.phase, 0, true));
}

static void cycles(bool batch)
{
    Fixture f;
    init(&f, true);
    f.fuel.config.end_a_deg = 45;
    assert(ecu_phase_set(&f.fuel.config.phase, 15, true));
    f.now += 2500; /* Aの最初のパルス中に時計が周回 */
    uint32_t start = f.now + AT_500;
    if (batch) teeth(&f, 0, 63, AT_500);
    else for (unsigned n = 0; n <= 63; ++n) teeth(&f, n, n, AT_500);
    /* 500 rpm・初回位相未確定では半量+無効時間。24歯目で角度指定へ。 */
    assert(f.edges == 12 && f.samples == 6 && f.sample_tick == start + 62 * AT_500);
    for (unsigned g = 0; g < 2; ++g) {
        check(&f, g, start + 13 * AT_500, g, true);
        check(&f, g + 2, start + 13 * AT_500 + 3000, g, false);
        assert(f.fuel.count[g].reserved == 4 && f.fuel.count[g].rejected == 0);
    }
    /* 周回を跨ぐA、360度後のB、その次の720度分まで時刻・幅を照合。 */
    for (unsigned i = 0; i < 4; ++i) {
        uint32_t end = start + (26 + i * 12) * AT_500;
        check(&f, 4 + 2 * i, end - 5000, i % 2, true);
        check(&f, 5 + 2 * i, end, i % 2, false);
    }
}

/* 歯単位のTDCオフセットと1度刻みの終了角の全組合せ。
 * 整数角から求めた期待時刻で、初回見送りと2周期分の両組を確認する。 */
static void angle_sweep(void)
{
    for (unsigned offset = 0; offset < 720; offset += 30) {
        for (unsigned a = 0; a < 720; ++a) {
            Fixture f;
            init(&f, true);
            assert(ecu_phase_set(&f.fuel.config.phase, (float)offset, true));
            f.fuel.config.end_a_deg = (float)a;
            f.now += 2500;
            teeth(&f, 0, 24, AT_500);
            uint32_t anchor = f.now;
            teeth(&f, 25, 72, AT_500);
            for (unsigned g = 0; g < 2; ++g) {
                unsigned degrees = (offset + a + 360 * g) % 720;
                if (!degrees) degrees = 720;
                unsigned delay = degrees * AT_500 / 30;
                unsigned first = delay < 5000 ? 1U : 0U;
                unsigned starts = 0, ends = 0;
                for (unsigned i = 4; i < f.edges; ++i) {
                    Edge e = f.log[i];
                    if (e.group != g) continue;
                    uint32_t target = anchor + delay + (first + ends) * 240000;
                    if (e.active) {
                        assert(e.tick == target - 5000 && starts == ends);
                        ++starts;
                    } else {
                        assert(e.tick == target && starts == ends + 1);
                        ++ends;
                    }
                }
                assert(ends == 2 - first);
            }
        }
    }
}

static void restart(void)
{
    Fixture f;
    init(&f, true);
    teeth(&f, 0, 12, LOW);
    assert(!f.samples && !f.edges);
    teeth(&f, 13, 13, LOW);
    assert(f.edges == 2 && f.fuel.sync.rpm == 400);
    f.now += 5000;
    run(&f);
    check(&f, 2, f.now, 0, false);
    check(&f, 3, f.now, 1, false);
    f.now += STOP;
    run(&f);
    assert(f.fuel.sync.plan.generation == 1);
    /* 次回は停止中に確定した新しいλ表を使う。 */
    assert(ecu_maps_begin(&f.maps, ready));
    float value = 2;
    assert(ecu_maps_patch(&f.maps, ready, ECU_MAP_LAMBDA, ECU_MAP_CELLS, 0, &value, 1));
    assert(ecu_maps_commit(&f.maps, ready));
    teeth(&f, 0, 12, LOW);
    assert(f.edges == 4);
    teeth(&f, 13, 13, LOW);
    assert(f.fuel.sync.plan.group[0].active_end == f.now + 3000);
}

static void skip(bool overlap)
{
    Fixture f;
    init(&f, true);
    /* 旧パルス幅125ms。切替時点で残り15ms、新規開始は13ms後。 */
    if (overlap) f.input.air_mass_at_100_ve = 2480;
    f.fuel.config.end_a_deg = overlap ? 54 : 9;
    teeth(&f, 0, 23, AT_500);
    f.input.air_mass_at_100_ve = 40;
    teeth(&f, 24, 24, AT_500);
    uint32_t change = f.now;
    assert(f.fuel.count[0].overlap == (unsigned)overlap);
    assert(f.fuel.count[0].late == (unsigned)!overlap);
    assert(!f.fuel.sync.plan.group[0].pending && f.fuel.sync.plan.group[1].pending);
    f.input.air_mass_at_100_ve = 20;
    teeth(&f, 25, 50, AT_500);
    assert(f.edges == 8);
    if (overlap) check(&f, 2, change + 15000, 0, false);
    uint32_t target = change + (overlap ? 18000 : 3000);
    check(&f, 4, target + 120000 - 5000, 1, true);
    check(&f, 5, target + 120000, 1, false);
    check(&f, 6, target + 240000 - 3000, 0, true);
    check(&f, 7, target + 240000, 0, false);
}

static void transitions(void)
{
    Fixture f;
    init(&f, true);
    f.input.air_mass_at_100_ve = 140;
    teeth(&f, 0, 24, AT_500);
    uint32_t end = f.now + 20000;
    teeth(&f, 25, 25, LOW);
    assert(f.fuel.sync.control.mode == INJ_SIMULTANEOUS);
    assert(!f.fuel.sync.plan.group[1].pending && f.fuel.sync.plan.group[0].active);
    teeth(&f, 26, 37, LOW);
    check(&f, 5, end, 0, false);
    check(&f, 6, f.now, 0, true);
    check(&f, 7, f.now, 1, true);

    init(&f, true);
    f.fuel.config.end_a_deg = 180;
    f.input.air_mass_at_100_ve = 490;
    teeth(&f, 0, 24, AT_500);
    uint32_t stop = f.now + STOP;
    f.now += STOP + 500;
    teeth(&f, 0, 13, LOW);
    check(&f, 4, stop - 20000, 0, true);
    check(&f, 5, stop, 0, false);
    check(&f, 6, f.now, 0, true);
    assert(f.edges == 8 && f.fuel.sync.plan.generation == 1);

    init(&f, true);
    f.fuel.config.end_a_deg = 105; /* 開始と停止期限が一致 */
    teeth(&f, 0, 24, AT_500);
    f.now += STOP;
    run(&f);
    assert(f.edges == 4 && f.fuel.sync.control.mode == INJ_STOPPED);
}

/* Bだけが継続中。Aの即時開始を仮予約しても両組が揃わなければ破棄する。 */
static void both_or_neither(void)
{
    Fixture f;
    init(&f, true);
    f.fuel.config.end_a_deg = 240;
    teeth(&f, 0, 23, AT_500);
    f.input.air_mass_at_100_ve = 1940;
    teeth(&f, 24, 24, AT_500);
    uint32_t change = f.now;
    f.input.air_mass_at_100_ve = 40;
    teeth(&f, 25, 37, LOW);
    check(&f, 4, change + 5000, 1, true);
    assert(f.edges == 5 && f.fuel.count[0].overlap == 1 && f.fuel.count[1].overlap == 1);
    assert(!f.fuel.sync.plan.group[0].pending && !f.fuel.sync.plan.group[0].active);
    teeth(&f, 38, 49, LOW);
    check(&f, 5, change + 200000, 1, false);
    check(&f, 6, f.now, 0, true);
    check(&f, 7, f.now, 1, true);
    assert(f.fuel.sync.plan.group[1].active_end == f.now + 5000);
}

static void faults(void)
{
    Fixture f;
    for (unsigned i = 0; i < 5; ++i) {
        init(&f, i != 0);
        if (i == 1) f.input.valid = false;
        if (i == 2) f.input.map_kpa = NAN;
        if (i == 3) f.input.air_mass_at_100_ve = 1e10f;
        if (i == 4) f.fuel.config.sample = NULL;
        teeth(&f, 0, 24, AT_500);
        assert(!f.edges && f.fuel.count[0].rejected == 2 && f.fuel.count[1].rejected == 2);
    }
    for (unsigned i = 0; i < 3; ++i) {
        init(&f, true);
        if (i == 0) f.fuel.config.phase.calibrated = false;
        if (i == 1) f.fuel.config.end_calibrated = false;
        if (i == 2) f.fuel.config.end_a_deg = 720;
        teeth(&f, 0, 30, AT_500);
        assert(f.edges == 4 && f.fuel.count[0].rejected == 1);
    }
    init(&f, true);
    teeth(&f, 0, 24, AT_500);
    teeth(&f, 12, 12, AT_500); /* G2位置不整合 */
    teeth(&f, 0, 27, AT_500);
    assert(f.edges == 4 && f.fuel.sync.control.policy_required);
    assert(!f.fuel.sync.plan.group[1].pending);
    init(&f, true);
    teeth(&f, 0, 24, AT_500);
    engine_sync_service_loss_isr(&f.service);
    f.now += 22000;
    run(&f);
    assert(f.edges == 4 && f.fuel.sync.control.policy_required);
    f.now += STOP;
    run(&f);
    assert(!f.fuel.sync.control.policy_required && f.fuel.sync.plan.generation == 1);
}

int main(void)
{
    cycles(true);
    cycles(false);
    angle_sweep();
    restart();
    skip(false);
    skip(true);
    transitions();
    both_or_neither();
    faults();
    puts("injection_fuel: all checks passed");
    return 0;
}
