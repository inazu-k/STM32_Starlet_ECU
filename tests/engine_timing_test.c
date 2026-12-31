#include "engine_sim_fixture.h"
#include <math.h>

typedef enum { STEADY, DRIVE, STEP_UP, STEP_DOWN, RAMP_UP, RAMP_DOWN, RIPPLE, REVERSAL, CASES } Profile;
static const char *names[] = {"steady","drive","step_up","step_down","ramp_up","ramp_down","ripple","reversal"};

static uint32_t period(Profile profile, unsigned n)
{
    unsigned step = n < 24 ? 0 : n > 64 ? 40 : n - 24;
    switch (profile) {
    case DRIVE: return drive_period(n);
    case STEP_UP: return n < 31 ? AT_500 : HIGH;
    case STEP_DOWN: return n < 31 ? HIGH : AT_500;
    case RAMP_UP: return AT_500 - step * 50;
    case RAMP_DOWN: return HIGH + step * 50;
    case RIPPLE: return n % 2 ? 9200 : 8800;
    case REVERSAL: return n == 28 ? 8000 : n == 29 ? 10000 : 9000;
    default: return AT_500;
    }
}

/* 同期確定歯を0度とする累積角度。実際の歯間を線形補間し、
 * 予測時点では未知だった次の歯を評価時だけ参照する。 */
static double observed_angle(unsigned n, uint32_t elapsed, uint32_t prev, uint32_t now)
{
    assert(n > 24 && prev <= elapsed && elapsed <= now);
    return (n - 25) * 30.0 + 30.0 * (elapsed - prev) / (now - prev);
}

typedef struct { uint32_t elapsed; double angle; } Point;
typedef struct { Point fuel[4], spark[8]; unsigned fired; } Results;

/* 終了時刻に最も近い角度へ割り当てると、1周期抜けても誤差を隠してしまう。
 * 初回予約時にその組の次の目標を特定し、再予約後も同じ位置と照合する。 */
static void measure(Profile profile, EngineSimTiming method, Results *out, Fixture *f)
{
    init(f, 0, 168);
    f->sim.timing = method;
    unsigned last = profile == DRIVE ? 71 : 72;
    unsigned target[2] = {0}, active_target[2] = {0};
    uint32_t starts[3] = {0};
    for (unsigned n = 0; n <= last; ++n) {
        unsigned first = f->count;
        uint32_t prev = f->now - f->origin;
        bool angled = f->sim.fuel.sync.control.mode == INJ_ANGLED;
        uint32_t reserved[] = {f->sim.fuel.count[0].reserved, f->sim.fuel.count[1].reserved};
        push(f, n, period(profile, n));
        run(f);
        assert(f->sim.ignition.issue == IGN_OK && !f->sim.fuel.sync.control.policy_required);
        for (unsigned i = first; i < f->count; ++i) {
            Record r = f->log[i];
            unsigned g = r.index;
            uint32_t elapsed = r.tick - f->origin;
            if (r.edge == SIM_INJ_START) {
                starts[g] = elapsed;
                /* 旧パルスの終了前に次周期が予約されても、開始済みの目標を保持する。 */
                active_target[g] = target[g];
            }
            if (r.edge == SIM_DWELL_START) starts[2] = elapsed;
            if (r.edge == SIM_INJ_END && angled) {
                unsigned k = active_target[g];
                assert(k < 4 && k % 2 == g && !out->fuel[k].elapsed);
                assert(elapsed - starts[g] == 5000);
                out->fuel[k] = (Point){elapsed, observed_angle(n, elapsed, prev, f->now - f->origin)};
            }
            if (r.edge == SIM_SPARK) {
                unsigned k = out->fired++;
                assert(k < 8 && g == (k + 1) % 4 && elapsed - starts[2] == 3000);
                out->spark[k] = (Point){elapsed, observed_angle(n, elapsed, prev, f->now - f->origin)};
            }
        }
        if (f->sim.fuel.sync.control.mode != INJ_ANGLED) continue;
        for (unsigned g = 0; g < 2; ++g) {
            if (reserved[g] == f->sim.fuel.count[g].reserved) continue;
            target[g] = g;
            while (168 + 360 * target[g] <= (n - 24) * 30) target[g] += 2;
        }
    }
    assert(out->fired == (profile == DRIVE ? 7U : 8U));
    /* 同一波形の一括投入でも時刻と順序が一致すること。 */
    Fixture batch;
    init(&batch, 0, 168);
    batch.sim.timing = method;
    for (unsigned n = 0; n <= last; ++n) {
        push(&batch, n, period(profile, n));
        if (n == 63 || n == last) run(&batch);
    }
    assert(batch.count == f->count && batch.samples == f->samples);
    for (unsigned i = 0; i < f->count; ++i)
        check(&batch, i, f->log[i].tick, f->log[i].edge, f->log[i].index);
}

static void report(Profile profile, EngineSimTiming method, bool csv)
{
    Fixture f;
    Results result = {0};
    const char *methods[] = {"fixed", "latest", "median3"};
    bool dynamic = method != SIM_FIXED;
    measure(profile, method, &result, &f);
    unsigned rejected = f.sim.fuel.count[0].rejected + f.sim.fuel.count[1].rejected;
    if (profile == DRIVE) {
        assert(rejected == (dynamic ? 0U : 1U));
        assert(result.fuel[1].elapsed == (dynamic ? 462800U : 0U));
        assert(result.spark[1].elapsed == (dynamic ? 414000U : 425000U));
    }
    if (profile == REVERSAL) {
        /* 短い変動が相殺されると、直近周期への更新で両開始が早まる。 */
        const double fuel[] = {168.0, 159.333333333, 164.666666667};
        const double spark[] = {165.0, 156.666666667, 165.0};
        assert(fabs(result.fuel[0].angle - fuel[method]) < 1e-6);
        assert(fabs(result.spark[0].angle - spark[method]) < 1e-6);
    }
    if (dynamic) assert(!rejected);
    if (profile == STEADY || !dynamic)
        assert(!f.sim.fuel_updates && !f.sim.spark_updates && !f.sim.blocked_updates);
    for (unsigned channel = 0; channel < 2; ++channel) {
        unsigned count = channel ? result.fired : 4;
        for (unsigned k = 0; k < count; ++k) {
            /* 低回転復帰中の888度は全数同時方式の区間。角度指定の対象外。 */
            if (profile == DRIVE && !channel && k == 2) continue;
            Point point = channel ? result.spark[k] : result.fuel[k];
            unsigned target = channel ? 165 + 180 * k : 168 + 360 * k;
            const char *event = channel ? "spark" : k % 2 ? "inj_B_end" : "inj_A_end";
            bool missing = !dynamic && !channel &&
                           ((profile == DRIVE && k == 1) || (profile == STEP_UP && k == 3));
            assert((point.elapsed == 0) == missing);
            if (dynamic && (profile == DRIVE || profile == STEP_UP || profile == STEP_DOWN))
                assert(point.angle == target);
            /* 模擬波形に対する回帰検査。実機の許容誤差は未定。 */
            if (dynamic && (profile == RAMP_UP || profile == RAMP_DOWN)) {
                double limit = method == SIM_LATEST ? (channel ? 0.1 : 0.4) : (channel ? 0.2 : 0.7);
                assert(fabs(point.angle - target) < limit);
            }
            if (dynamic && profile == RIPPLE)
                assert(fabs(point.angle - target) < (channel ? 0.7 : 1.4));
            if (profile == STEADY) assert(point.angle == target);
            if (!csv) continue;
            printf("%s,%s,%s,%u,", names[profile], methods[method], event, target);
            if (point.elapsed)
                printf("%" PRIu32 ",%.6f,%.6f,ok\n", point.elapsed, point.angle, point.angle - target);
            else puts(",,,missing");
        }
    }
}

static void constraints(void)
{
    Fixture f;
    EngineSimulation *s = &f.sim;
    /* 加速で開始が過去になる。旧予約の時刻を保持し、次のTDCへ移さない。 */
    init(&f, 0, 168);
    s->timing = SIM_LATEST;
    teeth(&f, 0, 28);
    push(&f, 29, 5000);
    run(&f);
    assert(s->blocked_updates == 2);
    assert(s->fuel.sync.plan.group[0].end == f.origin + 306000);
    assert(s->ignition.event.spark_tick == f.origin + 305000);
    push(&f, 30, 5000);
    run(&f);
    assert(s->fuel.sync.plan.group[0].pending && s->fuel.sync.plan.group[0].end == f.origin + 306000);
    assert(s->ignition.event.start_tick == f.origin + 302000);
    assert(s->blocked_updates == 4);

    /* 既に開始した二つのパルスは、次の歯でも終了予定を変更しない。 */
    init(&f, 0, 168);
    s->timing = SIM_LATEST;
    teeth(&f, 0, 29);
    push(&f, 30, 3000);
    run(&f);
    assert(s->fuel.sync.plan.group[0].active && s->ignition.stage == IGN_CHARGING);
    assert(s->fuel.sync.plan.group[0].active_end == f.origin + 306000);
    assert(s->ignition.event.spark_tick == f.origin + 305000);
    f.now += 3000;
    run(&f);
    check(&f, 6, f.origin + 305000, SIM_SPARK, 1);
    check(&f, 7, f.origin + 306000, SIM_INJ_END, 0);

    /* 通電幅と最小非通電時間の合計が180度分に収まらない候補を拒否。 */
    init(&f, 0, 168);
    s->timing = SIM_LATEST;
    s->ignition.config.min_off_ticks = 50000;
    teeth(&f, 0, 30);
    push(&f, 31, HIGH);
    run(&f);
    assert(s->blocked_updates == 1 && !s->spark_updates && s->fuel_updates == 2);
    assert(s->ignition.event.spark_tick == f.origin + 365000);
    /* 中央値に十分な余裕があっても、実測周期の制約を優先する。 */
    init(&f, 0, 168);
    s->timing = SIM_MEDIAN3;
    s->ignition.config.min_off_ticks = 50000;
    teeth(&f, 0, 30);
    push(&f, 31, HIGH);
    run(&f);
    assert(s->blocked_updates == 1 && !s->spark_updates);
    assert(s->periods[0] == AT_500 && s->periods[1] == HIGH);
    /* 入力欠落と停止期限が重なっても更新済みの期限を再生しない。 */
    engine_sync_service_loss_isr(&f.service);
    f.now += STOP;
    run(&f);
    assert(!s->periods[0] && !s->periods[1]);
    assert(f.count == 8 && s->ignition.stopped && s->ignition.issue == IGN_SYNC_LOST);
    assert(!s->fuel.sync.plan.group[0].pending && !s->fuel.sync.plan.group[1].pending);
}

int main(int argc, char **argv)
{
    bool csv = argc == 2 && !strcmp(argv[1], "--csv");
    if (csv) puts("profile,method,event,target_deg,elapsed_us,observed_deg,error_deg,status");
    for (Profile p = STEADY; p < CASES; ++p) {
        report(p, SIM_FIXED, csv);
        report(p, SIM_LATEST, csv);
        report(p, SIM_MEDIAN3, csv);
    }
    constraints();
    if (!csv) puts("engine_timing: all checks passed");
    return 0;
}
