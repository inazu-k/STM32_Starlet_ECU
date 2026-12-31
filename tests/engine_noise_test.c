#include "engine_sweep.h"

typedef enum {
    SPIKE, INSERT, DROP, COMPENSATED, NO_G2, BOTH_G, DOUBLE_G2, SWAP, SHIFT, FAULTS
} Fault;
static const char *cases[] = {
    "short_ne", "extra_ne", "missing_ne", "extra_then_missing", "missing_g2",
    "both_g", "duplicate_g2", "swapped_g", "shifted_g"
};

typedef struct {
    bool locked, wrong, detected;
    uint32_t detected_at;
    SyncFault reason;
    unsigned wrong_teeth, starts, sparks;
} Observation;

static const char *reason_name(SyncFault fault)
{
    switch (fault) {
    case SYNC_OK: return "none";
    case SYNC_BAD_PERIOD: return "period";
    case SYNC_BAD_MARKER: return "marker";
    case SYNC_MISSING_MARKER: return "missing_marker";
    case SYNC_PERIOD_SHORT: return "short_ratio";
    case SYNC_PERIOD_LONG: return "long_ratio";
    case SYNC_REFERENCE_MISMATCH: return "phase_reference";
    case SYNC_TIMEOUT: return "timeout";
    default: assert(false); return "unexpected";
    }
}

/* 故障を注入する前の歯番号が位置の正解。余分なエッジは正規歯として扱わない。
 * デコーダの同期成立と、実際に位置が正しいことを別々に記録する。 */
static void step(Fixture *f, Observation *o, uint32_t elapsed, unsigned tooth,
                 unsigned marker, bool extra, bool both)
{
    unsigned first = f->count;
    uint32_t last = f->service.core.last_tick;
    f->now = f->origin + elapsed;
    push_sample(f, tooth, extra, both || marker == 0, both || marker == 12);
    run(f);
    const EngineSync *core = &f->service.core;
    bool locked = core->state == SYNC_LOCKED;
    bool wrong = locked && (extra || core->tooth != tooth % 24);
    if (wrong) ++o->wrong_teeth;
    /* 位相不一致による同期成立前の棄却も、理由を確認して記録する。 */
    if (!o->detected && !locked && (o->locked || core->fault == SYNC_REFERENCE_MISMATCH)) {
        o->detected = true;
        /* 長い空白では次の歯より先に停止期限が来る。 */
        bool stopped = (uint32_t)(f->now - last) >= STOP;
        o->detected_at = stopped ? last + STOP - f->origin : elapsed;
        o->reason = stopped ? SYNC_TIMEOUT : core->fault;
        assert(stopped || f->sim.fuel.sync.control.policy_required);
        assert(f->sim.ignition.stopped || f->sim.ignition.issue != IGN_OK);
    }
    for (unsigned i = first; i < f->count; ++i) {
        Record r = f->log[i];
        /* 歯間の仮想イベントはその前の歯の状態に属する。 */
        bool wrong_at_event = r.tick == f->now ? wrong : o->wrong;
        if (!wrong_at_event) continue;
        if (r.edge == SIM_INJ_START) ++o->starts;
        if (r.edge == SIM_SPARK) ++o->sparks;
    }
    o->locked = locked;
    o->wrong = wrong;
}

static void inject(unsigned rpm, EngineSimTiming method, Fault fault, Validation mode,
                   bool csv, bool compare)
{
    Fixture f;
    /* 高回転での時間不足と混同しないよう短い試験パルスで同期を評価する。 */
    setup_checked(&f, method, true, mode);
    uint32_t initial_stops = f.service.stops;
    Observation o = {0};
    uint32_t onset = 0;
    for (unsigned n = 0; n <= 72; ++n) {
        uint32_t t = tooth_time(n, rpm);
        if (n == 26 && (fault == SPIKE || fault == INSERT || fault == COMPENSATED)) {
            uint32_t prev = tooth_time(n - 1, rpm);
            onset = prev + (fault == SPIKE ? 100 : (t - prev) / 2);
            step(&f, &o, onset, n, 1, true, false);
        }
        if (fault == DROP && n == 26) {
            onset = t;
            continue;
        }
        if (fault == COMPENSATED && n == 28) continue;
        unsigned marker = n % 24;
        if (n == 36 && (fault == NO_G2 || fault == BOTH_G)) {
            onset = t;
            if (fault == NO_G2) marker = 1;
        }
        if (n == 37 && fault == DOUBLE_G2) {
            onset = t;
            marker = 12;
        }
        if (fault == SWAP) marker = (n + 12) % 24;
        if (fault == SHIFT) marker = (n + 23) % 24;
        step(&f, &o, t, n, marker, false, fault == BOTH_G && n == 36);
        if (n == 24 && fault < SWAP) assert(o.locked && !o.wrong);
    }

    if (mode != BASELINE) {
        if (fault < SWAP || mode == RATIO_REFERENCE)
            assert(o.detected && !o.wrong_teeth && !o.starts && !o.sparks);
        if (fault == INSERT || fault == COMPENSATED) {
            assert(o.detected_at == onset);
            assert(o.reason == (rpm > 5000 ? SYNC_BAD_PERIOD : SYNC_PERIOD_SHORT));
        }
        if (fault == DROP && rpm >= 500)
            assert(o.reason == SYNC_PERIOD_LONG && o.detected_at == tooth_time(27, rpm));
    }
    if ((fault == SWAP || fault == SHIFT) && mode == RATIO_REFERENCE) {
        assert(!o.locked && o.reason == SYNC_REFERENCE_MISMATCH);
        assert(o.detected_at == tooth_time(INDEX_TOOTH, rpm));
    } else if (fault == SWAP || fault == SHIFT) {
        assert(!o.detected && o.locked && o.wrong && o.wrong_teeth && o.sparks);
        assert(f.service.core.tooth == (fault == SWAP ? 12 : 23));
    } else if (mode == BASELINE && fault == COMPENSATED && rpm >= 500 && rpm <= 5000) {
        /* 許容周期内で歯数が次のGまでに戻ると、一時的な位置ずれは検出されない。 */
        assert(!o.detected && o.wrong_teeth == 3 && o.locked && !o.wrong);
        if (rpm == 1500 && method == SIM_MEDIAN3) assert(o.starts == 1 && o.sparks == 1);
    } else {
        assert(o.detected && o.detected_at >= onset);
        if (fault == SPIKE || ((fault == INSERT || fault == COMPENSATED) && rpm > 5000))
            assert(o.reason == SYNC_BAD_PERIOD && !o.wrong_teeth);
        if (fault == NO_G2) assert(o.reason == SYNC_MISSING_MARKER);
        if (fault == BOTH_G || fault == DOUBLE_G2) assert(o.reason == SYNC_BAD_MARKER);
        if (fault == DROP && rpm == 300) assert(o.reason == SYNC_TIMEOUT);
        if (mode == BASELINE && fault == INSERT && rpm <= 5000)
            assert(o.reason == SYNC_MISSING_MARKER && o.detected_at == tooth_time(35, rpm));
        if (mode == BASELINE && fault == DROP && rpm >= 500)
            assert(o.reason == SYNC_BAD_MARKER && o.detected_at == tooth_time(36, rpm));
    }
    /* 500 rpmで1歯欠落すると、倍周期の棄却後に次の歯で停止期限に達する。 */
    uint32_t stops = f.service.stops - initial_stops;
    if (fault == DROP && rpm == 500) assert(stops == (mode == BASELINE ? 0U : 1U));
    if (!csv && !compare) return;
    printf("%u,%s,%s,%s,", rpm, method_name(method), cases[fault], reason_name(o.reason));
    if (o.detected) printf("%" PRIu32, o.detected_at - onset);
    printf(",%u,%u,%u,%u", o.wrong_teeth, o.starts, o.sparks, o.wrong ? 1U : 0U);
    if (compare) printf(",%" PRIu32, stops);
    putchar('\n');
}

int main(int argc, char **argv)
{
    bool compare = argc == 2 && !strcmp(argv[1], "--compare");
    bool csv = argc == 2 && !strcmp(argv[1], "--csv");
    const char *names[] = {"baseline", "ratio", "ratio_reference"};
    if (compare) printf("checks,");
    if (csv || compare)
        printf("rpm,method,input,loss_reason,latency_us,wrong_locked_edges,inj_starts_while_wrong,"
               "sparks_while_wrong,wrong_at_end%s\n", compare ? ",stops" : "");
    for (Validation mode = BASELINE; mode <= RATIO_REFERENCE; ++mode) {
        for (size_t i = 0; i < SPEED_COUNT; ++i)
            for (EngineSimTiming m = SIM_FIXED; m <= SIM_MEDIAN3; ++m)
                for (Fault fault = SPIKE; fault < FAULTS; ++fault) {
                    if (compare) printf("%s,", names[mode]);
                    inject(speeds[i], m, fault, mode, csv && mode == BASELINE, compare);
                }
    }
    if (!csv && !compare) puts("engine_noise: all checks passed");
    return 0;
}
