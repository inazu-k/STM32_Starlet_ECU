#include "engine_sweep.h"
#include <math.h>

enum { LOCK = 24, LAST = LOCK + 4 * 24, SEEDS = 16 };

typedef struct {
    unsigned events;
    double sum, worst;
} Errors;

typedef struct {
    Errors fuel, spark;
    unsigned trials, both, switches, late, overlap, rejected, duplicates;
    unsigned off_time, start_past, phase_errors;
} Stats;

/* 真の歯時刻は倍精度で保持。ジッタを加えた取得時刻は制御側にだけ渡す。 */
static double actual_angle(double elapsed, const double *truth)
{
    unsigned i = LOCK;
    while (i < LAST && elapsed > truth[i + 1]) ++i;
    assert(i < LAST && elapsed >= truth[i]);
    return 30.0 * (i - LOCK + (elapsed - truth[i]) / (truth[i + 1] - truth[i]));
}

static void add(Errors *e, double angle, unsigned target)
{
    double error = fabs(angle - target);
    ++e->events;
    e->sum += error;
    if (error > e->worst) e->worst = error;
}

static void print_errors(const Errors *e, unsigned goals)
{
    assert(e->events <= goals);
    printf(",%u,%u", e->events, goals - e->events);
    if (e->events) printf(",%.6f,%.6f", e->sum / e->events, e->worst);
    else printf(",,");
}

static void trial(unsigned rpm, unsigned after, unsigned jitter, uint32_t seed,
                  EngineSimTiming method, bool short_pulses, Stats *stats)
{
    Fixture f, checked;
    setup(&f, method, short_pulses);
    setup_checked(&checked, method, short_pulses, RATIO_REFERENCE);
    double truth[LAST + 1];
    uint32_t captured[LAST + 1];
    double time = 0;
    for (unsigned n = 0; n <= LAST; ++n) {
        time += 5000000.0 / (n < 31 ? rpm : after);
        truth[n] = time;
        seed = seed * UINT32_C(1664525) + UINT32_C(1013904223);
        int noise = (int)((seed >> 8) % (2 * jitter + 1)) - (int)jitter;
        captured[n] = (uint32_t)(time + 0.5 + noise);
    }

    unsigned target[2] = {0}, active[2] = {0}, sparks = 0, completed = 0;
    uint32_t started[3] = {0}, fired = 0;
    for (unsigned n = 0; n <= LAST; ++n) {
        InjectionFuel *fuel = &f.sim.fuel;
        InjectionMode before = fuel->sync.control.mode;
        uint32_t prev[] = {fuel->count[0].reserved, fuel->count[1].reserved};
        unsigned first = f.count;
        push(&f, n, captured[n] - (f.now - f.origin));
        run(&f);
        /* 追加検査で正常歯を棄却せず、仮想出力の種類・時刻・順序を変えない。 */
        checked.now = f.now;
        push_sample(&checked, n, false, n % 24 == 0, n % 24 == 12);
        run(&checked);
        assert(checked.service.core.state == f.service.core.state &&
               checked.service.core.tooth == f.service.core.tooth &&
               checked.service.core.period_ticks == f.service.core.period_ticks &&
               checked.service.core.fault == f.service.core.fault);
        assert(checked.count == f.count);
        for (unsigned i = first; i < f.count; ++i)
            check(&checked, i, f.log[i].tick, f.log[i].edge, f.log[i].index);
        if (n >= LOCK) {
            assert(f.service.core.state == SYNC_LOCKED);
            if (f.service.core.tooth != n % 24) ++stats->phase_errors;
        }
        InjectionMode mode = fuel->sync.control.mode;
        if (n > LOCK && before != mode) ++stats->switches;
        /* 予約時の目標を追跡し、未実行や次周期との取り違えを隠さない。 */
        unsigned old[] = {target[0], target[1]};
        for (unsigned g = 0; g < 2; ++g) {
            if (prev[g] == fuel->count[g].reserved) continue;
            target[g] = 0;
            if (mode == INJ_ANGLED) {
                target[g] = 168 + g * 360;
                while (target[g] <= (n - LOCK) * 30) target[g] += 720;
            }
        }
        for (unsigned i = first; i < f.count; ++i) {
            Record r = f.log[i];
            uint32_t t = r.tick - f.origin;
            unsigned g = r.index;
            switch (r.edge) {
            case SIM_INJ_START:
                assert(!started[g]);
                started[g] = t;
                active[g] = r.tick == f.now ? target[g] : old[g];
                break;
            case SIM_INJ_END:
                assert(started[g]);
                if (active[g]) {
                    assert(t - started[g] == (short_pulses ? 2000U : 5000U));
                    unsigned slot = (active[g] - 168) / 360;
                    assert(slot < 8 && slot % 2 == g);
                    if (completed & (1U << slot)) ++stats->duplicates;
                    else {
                        completed |= 1U << slot;
                        add(&stats->fuel, actual_angle(t, truth), active[g]);
                    }
                } else if (!g) ++stats->both;
                started[g] = 0;
                break;
            case SIM_DWELL_START:
                assert(!started[2] && (!fired || t - fired >= 1000));
                started[2] = t;
                break;
            case SIM_SPARK:
                assert(started[2] && t - started[2] == (short_pulses ? 1500U : 3000U));
                assert(g == (sparks + 1) % 4 && sparks < 16);
                add(&stats->spark, actual_angle(t, truth), 165 + sparks * 180);
                ++sparks;
                started[2] = 0;
                fired = t;
                break;
            }
        }
    }
    ++stats->trials;
    for (unsigned g = 0; g < 2; ++g) {
        stats->late += f.sim.fuel.count[g].late;
        stats->overlap += f.sim.fuel.count[g].overlap;
        stats->rejected += f.sim.fuel.count[g].rejected;
        assert(!f.sim.fuel.count[g].cycle_short);
    }
    switch (f.sim.ignition.issue) {
    case IGN_OK: break;
    case IGN_OFF_TIME: ++stats->off_time; break;
    case IGN_START_PAST: ++stats->start_past; break;
    default: assert(false);
    }
    assert(!stats->phase_errors && !f.sim.fuel.sync.control.policy_required);
    if (!jitter && rpm == after) {
        if (rpm == 300) assert(!completed && f.sim.fuel.sync.both_requests == 9);
        else assert(completed == (short_pulses || rpm <= 5000 ? 255U : 254U));
        if (short_pulses || rpm < 7500) assert(sparks == 16);
        if (!short_pulses && rpm == 8000) assert(!sparks && f.sim.ignition.issue == IGN_OFF_TIME);
    }
}

static void profile(unsigned rpm, unsigned after, unsigned jitter, bool csv)
{
    for (unsigned pulse = 0; pulse < 2; ++pulse) {
        for (EngineSimTiming m = SIM_FIXED; m <= SIM_MEDIAN3; ++m) {
            Stats stats = {0};
            unsigned runs = jitter ? SEEDS : 1;
            for (unsigned i = 0; i < runs; ++i)
                trial(rpm, after, jitter, 1 + i * 1009, m, pulse != 0, &stats);
            assert(!stats.duplicates);
            /* 未実行を誤差0として扱わない。現在の課題を入力条件ごとに再現する。 */
            if (rpm == 500 && jitter == 20) {
                assert(stats.switches == 1044 && stats.fuel.events == 71 && stats.both == 0);
            }
            if (!pulse && rpm == 7500 && jitter) assert(stats.off_time == runs);
            if (!pulse && rpm == 8000) assert(!stats.spark.events && stats.off_time == runs);
            if (!pulse && rpm == 5000 && after == 6500) {
                assert(stats.spark.events == (m == SIM_LATEST ? 16U : 2U));
                assert(stats.off_time == (m == SIM_MEDIAN3 ? 1U : 0U));
                assert(stats.start_past == (m == SIM_FIXED ? 1U : 0U));
            }
            if (pulse && rpm == 8000 && jitter == 20) {
                assert(stats.fuel.events == 8 * runs && stats.spark.events == 16 * runs);
                if (m == SIM_MEDIAN3) {
                    assert(fabs(stats.fuel.worst - 5.616) < 1e-6);
                    assert(fabs(stats.spark.worst - 5.496) < 1e-6);
                }
            }
            if (!csv) continue;
            printf("%u,%u,%u,%s,%s,%u", rpm, after, jitter, pulse ? "short" : "base",
                   method_name(m), stats.trials);
            print_errors(&stats.fuel, rpm < 500 ? 0 : 8 * runs);
            print_errors(&stats.spark, 16 * runs);
            printf(",%u,%u,%u,%u,%u,%u,%u,%u,%u\n", stats.both, stats.switches, stats.late,
                   stats.overlap, stats.rejected, stats.duplicates, stats.off_time,
                   stats.start_past, stats.phase_errors);
        }
    }
}

int main(int argc, char **argv)
{
    bool csv = argc == 2 && !strcmp(argv[1], "--csv");
    if (csv) puts("rpm,after_rpm,jitter_us,pulses,method,trials,inj_count,inj_missing,inj_mae_deg,"
                  "inj_max_deg,spark_count,spark_missing,spark_mae_deg,spark_max_deg,both_completed,"
                  "mode_changes,inj_late,inj_overlap,inj_rejected,inj_duplicates,off_time_runs,"
                  "start_past_runs,wrong_phase_teeth");
    for (size_t i = 0; i < SPEED_COUNT; ++i) {
        profile(speeds[i], speeds[i], 0, csv);
        profile(speeds[i], speeds[i], 5, csv);
        profile(speeds[i], speeds[i], 20, csv);
    }
    profile(1500, 1800, 0, csv);
    profile(1800, 1500, 0, csv);
    profile(5000, 6500, 0, csv);
    profile(6500, 5000, 0, csv);
    if (!csv) puts("engine_range: all checks passed");
    return 0;
}
