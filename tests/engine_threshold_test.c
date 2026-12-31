#include "engine_sweep.h"

/* 同一の取得時刻で500 rpm判定の反復と追従遅れを比較する。
 * 現行方式だけが噴射を制御する。参考方式は回転状態の判定のみ。 */
enum { LOCK = 24, STEP = 49, LAST = 120, SEEDS = 16 };
typedef enum { CURRENT, MEAN4, CONFIRM3, BAND, METHODS } Classifier;
static const char *names[] = {"current", "mean4", "confirm3", "band_reference"};

typedef struct {
    unsigned switches, wrong, wrong_end, max_delay;
} Stats;

static void trial(unsigned before, unsigned after, unsigned jitter, uint32_t seed,
                  Stats totals[METHODS])
{
    Fixture f;
    setup(&f, SIM_FIXED, false);
    bool high[METHODS] = {0};
    unsigned consecutive = 0, delay[METHODS] = {0};
    double time = 0;
    uint32_t captured[LAST + 1];
    for (unsigned n = 0; n <= LAST; ++n) {
        unsigned rpm = n < STEP ? before : after;
        time += 5000000.0 / rpm;
        captured[n] = capture_tick(time, jitter, &seed);
        push(&f, n, captured[n] - (f.now - f.origin));
        run(&f);
        if (!n) continue;
        uint32_t period = captured[n] - captured[n - 1];
        bool raw = period <= AT_500;
        assert(f.sim.fuel.sync.control.cranking == !raw);
        assert(!f.sim.fuel.sync.control.policy_required);
        if (n >= LOCK) {
            assert(f.service.core.state == SYNC_LOCKED);
            assert(f.sim.fuel.sync.control.mode == (raw ? INJ_ANGLED : INJ_SIMULTANEOUS));
        }

        bool old[METHODS];
        memcpy(old, high, sizeof old);
        high[CURRENT] = raw;
        high[MEAN4] = n < 4 ? raw : captured[n] - captured[n - 4] <= 4 * AT_500;
        if (n == 1 || raw == old[CONFIRM3]) {
            high[CONFIRM3] = raw;
            consecutive = 0;
        } else if (++consecutive == 3) {
            high[CONFIRM3] = raw;
            consecutive = 0;
        }
        /* 要求仕様外の対照。初回は500、以後は上昇505・下降495 rpm。 */
        high[BAND] = n == 1 ? raw : period * (old[BAND] ? 495U : 505U) <= 5000000U;
        if (n <= LOCK) continue;
        for (unsigned m = 0; m < METHODS; ++m) {
            bool wrong = high[m] != (rpm >= 500);
            totals[m].switches += old[m] != high[m];
            totals[m].wrong += wrong;
            if (n == LAST) totals[m].wrong_end += wrong;
            /* 段差以後に正解と初めて一致するまでの連続不一致歯数。 */
            if (before != after && n >= STEP && wrong && n - STEP == delay[m]) ++delay[m];
            if (delay[m] > totals[m].max_delay) totals[m].max_delay = delay[m];
        }
    }
}

static void compare(unsigned before, unsigned after, unsigned jitter, bool csv)
{
    Stats totals[METHODS] = {0};
    unsigned runs = jitter ? SEEDS : 1;
    for (unsigned i = 0; i < runs; ++i)
        trial(before, after, jitter, 1 + i * 1009, totals);
    if (!jitter) {
        assert(!totals[CURRENT].wrong);
        if (before == 480 && after == 500) {
            assert(totals[MEAN4].max_delay == 3 && totals[CONFIRM3].max_delay == 2);
            assert(totals[BAND].wrong == LAST - STEP + 1 && totals[BAND].wrong_end == 1);
        }
    }
    if (before == 500 && after == 500 && jitter == 20) {
        assert(totals[CURRENT].switches == 1044 && totals[CURRENT].wrong == 744);
        assert(totals[MEAN4].switches == 765 && totals[MEAN4].wrong == 761);
        assert(totals[CONFIRM3].switches == 36 && totals[CONFIRM3].wrong == 681);
        assert(!totals[BAND].switches && totals[BAND].wrong == 672);
    }
    if (before == after && (before == 499 || before == 501)) {
        assert(!totals[MEAN4].wrong && !totals[CONFIRM3].wrong);
    }
    if (!csv) return;
    for (unsigned m = 0; m < METHODS; ++m) {
        Stats t = totals[m];
        printf("%u,%u,%u,%s,%u,%u,%u,%u,%u,%u\n", before, after, jitter, names[m],
               runs, runs * (LAST - LOCK), t.switches, t.wrong, t.wrong_end, t.max_delay);
    }
}

int main(int argc, char **argv)
{
    bool csv = argc == 2 && !strcmp(argv[1], "--csv");
    if (csv) puts("rpm,after_rpm,jitter_us,method,trials,edges,switches,wrong_edges,"
                  "wrong_at_end_runs,max_initial_wrong_edges_after_step");
    const unsigned pairs[][2] = {
        {499,499}, {500,500}, {501,501}, {480,500}, {520,500},
        {499,501}, {501,499}, {480,520}, {520,480}
    };
    for (size_t i = 0; i < sizeof pairs / sizeof *pairs; ++i) {
        compare(pairs[i][0], pairs[i][1], 0, csv);
        compare(pairs[i][0], pairs[i][1], 5, csv);
        compare(pairs[i][0], pairs[i][1], 20, csv);
    }
    if (!csv) puts("engine_threshold: all checks passed");
    return 0;
}
