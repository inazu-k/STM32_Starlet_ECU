#include "engine_sweep.h"

static void locked(Fixture *f, uint32_t period)
{
    for (unsigned n = 0; n <= 24; ++n) push(f, n, period);
    run(f);
    assert(f->service.core.state == SYNC_LOCKED);
}

static void boundaries(void)
{
    Fixture f;
    for (unsigned extra = 0; extra <= 1; ++extra) {
        /* 8000 rpmで1周期15 ms。全周期と同じ幅、および1 ms超過。 */
        init(&f, 0, 0);
        for (unsigned n = 0; n < 24; ++n) push(&f, n, 625);
        run(&f);
        f.input.air_mass_at_100_ve = 140 + 10 * extra;
        push(&f, 24, 625);
        run(&f);
        InjectionFuel *fuel = &f.sim.fuel;
        assert(fuel->count[0].cycle_short == extra && fuel->count[1].cycle_short == extra);
        assert(fuel->count[0].late == extra && fuel->count[1].late == 1);
        assert(fuel->sync.plan.group[0].active == !extra);

        /* 位相確定前の全数同時は360度で判定。周期12 msを境に確認する。 */
        init(&f, 0, 168);
        f.input.air_mass_at_100_ve = 220 + 20 * extra;
        for (unsigned n = 0; n <= 25; ++n) {
            f.now += 1000;
            engine_sync_service_push_isr(&f.service, f.now, false, false);
        }
        run(&f);
        assert(fuel->count[0].cycle_short == 2 * extra);
        assert(fuel->count[1].overlap == extra && fuel->count[0].overlap == extra);
        assert(fuel->count[0].reserved == 2 - extra);

        /* 180度が3750 tick。通電3000に対し非通電750と751を比較。 */
        init(&f, 0, 168);
        f.sim.ignition.config.min_off_ticks = 750 + extra;
        locked(&f, 625);
        assert(f.sim.ignition.issue == (extra ? IGN_OFF_TIME : IGN_OK));
        assert(f.sim.ignition.stage == (extra ? IGN_WAIT_SYNC : IGN_PENDING));
    }
    /* 7500 rpmの理想NE周期は666と2/3 tick。位相による量子化差を確認する。 */
    init(&f, 0, 168);
    locked(&f, 666);
    assert(f.sim.ignition.issue == IGN_OFF_TIME);
    init(&f, 0, 168);
    locked(&f, 667);
    assert(f.sim.ignition.issue == IGN_OK);

    init(&f, 0, 168);
    f.sim.ignition.config.max_dwell_ticks = 2999;
    locked(&f, 1000);
    assert(f.sim.ignition.issue == IGN_DWELL_LIMIT);
    init(&f, 21, 168); /* 初回点火は6度後。1周期分の余裕はあっても開始が過去。 */
    locked(&f, 1000);
    assert(f.sim.ignition.issue == IGN_START_PAST);
}

static void sweep(unsigned rpm, bool csv)
{
    Fixture f;
    setup(&f, SIM_FIXED, false);
    for (unsigned n = 0; n <= 24; ++n) push(&f, n, tooth_time(n, rpm) - (f.now - f.origin));
    run(&f);
    const InjectionFuel *fuel = &f.sim.fuel;
    const IgnitionPlan *ign = &f.sim.ignition;
    assert(fuel->count[0].late == (rpm >= 6500) && !fuel->count[0].cycle_short);
    assert(ign->issue == (rpm == 8000 ? IGN_OFF_TIME : IGN_OK));
    /* 理想周期での余裕と、1 MHzで計測した1歯を6倍する時の両端を区別する。 */
    unsigned lower = 5000000 / rpm, upper = (5000000 + rpm - 1) / rpm;
    if (rpm == 7500) assert(6 * lower == 3996 && 6 * upper == 4002);
    if (csv) {
        printf("%u,%.3f,%d,%d,%.3f,", rpm, 30000000.0 / rpm - 4000,
               (int)(6 * lower) - 4000, (int)(6 * upper) - 4000,
               (rpm < 500 ? 60000000.0 : 120000000.0) / rpm - 5000);
        if (rpm >= 500) printf("%.3f", 28000000.0 / rpm - 5000);
        printf(",%" PRIu32 ",%s\n", fuel->count[0].late, issue_name(ign->issue));
    }
}

int main(int argc, char **argv)
{
    bool csv = argc == 2 && !strcmp(argv[1], "--csv");
    if (csv) puts("rpm,ign_margin_us,ign_floor_us,ign_ceil_us,fuel_cycle_margin_us,first_A_margin_us,first_A_late,first_ign_issue");
    boundaries();
    for (size_t i = 0; i < SPEED_COUNT; ++i) sweep(speeds[i], csv);
    if (!csv) puts("engine_budget: all checks passed");
    return 0;
}
