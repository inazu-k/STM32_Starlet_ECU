#include "engine_sweep.h"

/* 25番まで正常に回転し、次の1～3歯だけ取得できない。時計とGは回り続ける。
 * benchはボードの時間設定だけを再現する。全試行で物理出力なし。 */
enum { LAST_GOOD = 25, END = 72 };
typedef struct {
    const char *name;
    SyncConfig config;
    bool ratio;
} Profile;
static const Profile profiles[] = {
    {"base", {500,20000,30000}, false},
    {"ratio", {500,20000,30000}, true},
    {"ratio_long", {500,20000,45000}, true},
    {"bench", {500,100000,250000}, false},
    {"bench_ratio", {500,100000,250000}, true}
};
static const EcuMapPermit all_checks = {true,true,true};

static void prepare(Fixture *f, const Profile *p, unsigned rpm, bool monitor)
{
    SyncChecks checks = {0};
    if (p->ratio) checks = (SyncChecks){.min_permille = 600, .max_permille = 1700};
    init_timed(f, 0, 168, p->config, checks, monitor ? 1000 : 0);
    for (unsigned n = 0; n <= LAST_GOOD; ++n)
        push(f, n, tooth_time(n, rpm) - (f->now - f->origin));
    run(f);
    assert(f->service.core.state == SYNC_LOCKED && f->service.core.tooth == 1);
    assert(f->sim.ignition.issue == IGN_OK && !f->sim.fuel.sync.control.policy_required);
    assert(!ecu_maps_begin(&f->maps, all_checks));
}

/* 停止状態をmainから観測できた場合のRAM編集のみ。外部許可は仮定値。
 * 入力監視の健全性が不明な場合は開始不可。再始動NEが入ったら確定不可。 */
static void start_edit(Fixture *f)
{
    assert(!ecu_maps_begin(&f->maps, (EcuMapPermit){false,true,true}));
    assert(ecu_maps_begin(&f->maps, all_checks));
    float value = 99;
    assert(ecu_maps_patch(&f->maps, all_checks, ECU_MAP_VE, ECU_MAP_CELLS, 0, &value, 1));
}

static void reject_edit(Fixture *f)
{
    assert(f->maps.editing && !ecu_maps_commit(&f->maps, all_checks));
    assert(!f->maps.editing && ecu_maps_active(&f->maps)[ECU_MAP_VE].values[0] == 100);
}

static void check_stop(const Fixture *f)
{
    const InjectionSync *fuel = &f->sim.fuel.sync;
    const EngineSync *s = &f->service.core;
    assert(!s->have_ne && s->state == SYNC_SEARCH && s->fault == SYNC_TIMEOUT);
    assert(!s->period_ticks && !s->previous[0] && !s->previous[1]);
    assert(fuel->control.mode == INJ_STOPPED && !fuel->rpm && !fuel->control.periods);
    assert(!fuel->control.seen_phase && !fuel->control.policy_required);
    assert(fuel->plan.generation == 1 && f->sim.ignition.stopped);
    for (unsigned g = 0; g < 2; ++g)
        assert(!fuel->plan.group[g].active && !fuel->plan.group[g].pending);
}

/* 欠歯と別に、入力が止まったままのケースと停止期限前後の再入力を確認する。 */
static void boundary(void)
{
    for (int delta = -1; delta <= 1; ++delta) {
        Fixture f;
        prepare(&f, &profiles[1], 500, false);
        uint32_t last = f.now;
        f.now += STOP - 1;
        run(&f);
        assert(f.service.core.state == SYNC_LOCKED && !ecu_maps_begin(&f.maps, all_checks));
        push(&f, 0, delta + 1);
        run(&f);
        if (delta < 0) {
            assert(f.service.core.last_tick == last && f.service.core.fault == SYNC_BAD_PERIOD);
            assert(f.sim.fuel.sync.control.policy_required && !f.sim.ignition.stopped);
            ++f.now;
            run(&f);
            check_stop(&f);
            f.now += STOP;
            run(&f);
            check_stop(&f);
            start_edit(&f);
            push(&f, 0, 1000);
            run(&f);
            reject_edit(&f);
        }
        assert(f.service.core.state == SYNC_CANDIDATE && !f.service.core.period_ticks);
        assert(f.sim.fuel.sync.control.mode == INJ_STOPPED && !f.sim.fuel.sync.rpm);
        assert(f.sim.fuel.sync.plan.generation == 1 && f.sim.ignition.stopped);
        assert(!ecu_maps_begin(&f.maps, all_checks));
        uint32_t before = f.sim.fuel.sync.both_requests;
        teeth(&f, 1, 12);
        assert(f.sim.fuel.sync.control.periods == 11 && f.sim.fuel.sync.both_requests == before);
        teeth(&f, 13, 13);
        assert(f.sim.fuel.sync.both_requests == before + 1);
        teeth(&f, 14, 24);
        assert(f.service.core.state == SYNC_LOCKED && f.sim.fuel.sync.control.mode == INJ_ANGLED);
        assert(f.sim.ignition.stopped);
    }
}

typedef enum { TEST_ONLY, RESTART_CSV, DIAGNOSTICS_CSV, ROTATION_CSV } Report;

static void trial(const Profile *p, unsigned rpm, unsigned missing, Report report)
{
    Fixture f, batch, guarded;
    prepare(&f, p, rpm, false);
    prepare(&batch, p, rpm, false);
    prepare(&guarded, p, rpm, true);
    InjectionSync *fuel = &f.sim.fuel.sync;
    uint32_t last = f.now, stops = f.service.stops, timeout = p->config.stop_timeout_ticks;
    unsigned first = LAST_GOOD + missing + 1;
    /* 等速では欠歯直後が必ず比率上限超過。棄却後は履歴が空なので、
     * 次の歯までの累積間隔が絶対上限以内なら停止前に時刻が更新される。 */
    uint32_t span = tooth_time(first + p->ratio, rpm) - tooth_time(LAST_GOOD, rpm);
    bool expect_stop = span > p->config.max_period_ticks;
    unsigned wrong = 0, rejected = 0, restart = 0, relock = 0;
    uint32_t window = 0, requests = 0;
    bool opened = false, moving = false, fault = false, false_stop = false;
    for (unsigned n = first; n <= END; ++n) {
        uint32_t tick = f.origin + tooth_time(n, rpm);
        uint32_t elapsed = tick - last;
        bool poll_gap = f.service.core.last_tick == last && elapsed > timeout;
        if (poll_gap) {
            f.now = last + timeout - 1;
            run(&f);
            assert(f.service.core.have_ne && !ecu_maps_begin(&f.maps, all_checks));
            f.now = last + timeout;
            run(&f);
            check_stop(&f);
            window = elapsed - timeout;
            /* 物理回転は継続中。NEとは別の入力から同じ時刻に異なる報告を
             * 与え、同一条件での編集開始を比較する。偽の停止報告も対照にする。 */
            guarded.now = f.now;
            run(&guarded);
            check_stop(&guarded);
            assert(!ecu_maps_begin(&guarded.maps, all_checks));
            engine_sync_service_report_rotation(&guarded.service, SYNC_ROTATION_MOVING);
            moving = ecu_maps_begin(&guarded.maps, all_checks);
            assert(!moving);
            engine_sync_service_report_rotation(&guarded.service, SYNC_ROTATION_FAULT);
            fault = ecu_maps_begin(&guarded.maps, all_checks);
            assert(!fault);
            engine_sync_service_report_rotation(&guarded.service, SYNC_ROTATION_STOPPED);
            false_stop = ecu_maps_begin(&guarded.maps, all_checks);
            ecu_maps_abort(&guarded.maps);
            SyncStatus status = engine_sync_service_get_status(&f.service);
            assert(status.input_quiet == (rejected == 0));
            if (rejected) {
                assert(!ecu_maps_begin(&f.maps, all_checks));
                /* 次の歯の直前にも無入力時間が足りない。 */
                f.now = tick - 1;
                run(&f);
                assert(!ecu_maps_begin(&f.maps, all_checks));
            } else {
                start_edit(&f);
                opened = true;
            }
        }
        push(&batch, n, tick - batch.now);
        push(&guarded, n, tick - guarded.now);
        run(&guarded);
        assert(!ecu_maps_begin(&guarded.maps, all_checks));
        push(&f, n, tick - f.now);
        if (poll_gap && opened) reject_edit(&f);
        run(&f);
        const EngineSync *s = &f.service.core;
        assert(!ecu_maps_begin(&f.maps, all_checks));
        if (s->last_tick == last) {
            ++rejected;
            assert(s->fault == SYNC_BAD_PERIOD || s->fault == SYNC_PERIOD_LONG);
            assert(!s->period_ticks && fuel->control.policy_required && elapsed < timeout);
        }
        if (!restart && f.service.stops != stops) {
            restart = n;
            requests = fuel->both_requests;
            assert(elapsed == timeout + window && s->have_ne && !s->period_ticks);
            assert(fuel->control.mode == INJ_STOPPED && !fuel->control.policy_required);
            assert(f.sim.ignition.stopped);
        }
        if (restart && n > restart && n <= restart + 13) {
            assert(fuel->control.mode == INJ_SIMULTANEOUS);
            assert(fuel->control.periods == (n - restart - 1) % 12);
            assert(fuel->both_requests == requests + (n == restart + 13));
            if (n == restart + 13) {
                assert(fuel->last_both_tick == tick && f.count >= 2);
                for (unsigned g = 0; g < 2; ++g) check(&f, f.count - 2 + g, tick, SIM_INJ_START, g);
            }
        }
        if (s->state == SYNC_LOCKED && s->tooth != n % 24) ++wrong;
        if (!relock && f.service.sync_losses && s->state == SYNC_LOCKED) relock = n;
    }
    if (rpm == 500 && missing == 1 && p->ratio && p->config.max_period_ticks == 20000) {
        if (timeout == 30000) assert(rejected == 1 && restart == 28 && !window);
        if (timeout == 45000) assert(rejected == 3 && restart == 30 && window == 5000);
    }
    assert(f.service.stops - stops == expect_stop && !!restart == expect_stop);
    assert(f.service.sync_losses == 1 && relock && f.service.core.tooth == END % 24);
    assert(fuel->control.policy_required == !expect_stop && fuel->plan.generation == expect_stop);
    assert(f.sim.ignition.stopped == expect_stop);
    if (!expect_stop) assert(f.sim.ignition.issue == IGN_SYNC_LOST);
    if (expect_stop) assert(fuel->control.mode == (rpm < 500 ? INJ_SIMULTANEOUS : INJ_ANGLED));
    assert(!!wrong == (!p->ratio && !expect_stop));

    /* 一括処理では途中の空キューを観測しない。停止・再取得と全イベントは一致する。 */
    run(&batch);
    assert(batch.service.stops == f.service.stops && batch.service.sync_losses == 1);
    assert(batch.service.core.state == SYNC_LOCKED && batch.service.core.tooth == END % 24);
    assert(batch.sim.fuel.sync.both_requests == fuel->both_requests);
    assert(batch.sim.fuel.sync.control.policy_required == fuel->control.policy_required);
    assert(batch.sim.ignition.stopped == f.sim.ignition.stopped && batch.count == f.count);
    for (unsigned i = 0; i < f.count; ++i)
        check(&batch, i, f.log[i].tick, f.log[i].edge, f.log[i].index);
    assert(!ecu_maps_begin(&batch.maps, all_checks));
    SyncStopInfo info = f.service.core.last_stop;
    SyncStopInfo queued = batch.service.core.last_stop;
    assert(info.evidence == queued.evidence && info.deadline_tick == queued.deadline_tick &&
           info.last_edge_tick == queued.last_edge_tick && info.rejected_edges == queued.rejected_edges);
    assert(opened == (window && !rejected) && false_stop == opened);
    assert(guarded.service.stops == f.service.stops && guarded.count == f.count);
    for (unsigned i = 0; i < f.count; ++i)
        check(&guarded, i, f.log[i].tick, f.log[i].edge, f.log[i].index);
    if (restart) {
        assert(info.evidence == (rejected ? SYNC_STOP_REJECTED : SYNC_STOP_NO_EDGE));
        assert(info.deadline_tick == last + timeout && info.rejected_edges == rejected);
        assert(info.last_edge_tick == (rejected ? f.origin + tooth_time(restart - 1, rpm) : last));
    }
    if (report == ROTATION_CSV)
        printf("%s,%u,%u,%" PRIu32 ",%u,%u,%u,%u\n",
               p->name, rpm, missing, window, opened, moving, fault, false_stop);
    if (report == DIAGNOSTICS_CSV) {
        /* マップ準備中に発生した停止は除く。時刻は欠歯直前の有効NE基準。 */
        printf("%s,%u,%u,%s,%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%u\n",
               p->name, rpm, missing, !restart ? "no_stop" : rejected ? "rejected" : "no_edge",
               restart ? info.deadline_tick - last : 0, restart ? info.last_edge_tick - last : 0,
               restart ? info.rejected_edges : 0, window, opened);
    }
    if (report == RESTART_CSV)
        printf("%s,%u,%u,%" PRIu32 ",%" PRIu32 ",%u,%u,%u,%" PRIu32 ",%u,%u,%u,%u\n",
               p->name, rpm, missing, p->config.max_period_ticks, timeout, rejected, wrong,
               restart != 0, window, restart, restart ? restart + 13 : 0, relock,
               fuel->control.policy_required);
}

int main(int argc, char **argv)
{
    Report report = TEST_ONLY;
    if (argc == 2 && !strcmp(argv[1], "--csv")) report = RESTART_CSV;
    if (argc == 2 && !strcmp(argv[1], "--diagnostics")) report = DIAGNOSTICS_CSV;
    if (argc == 2 && !strcmp(argv[1], "--rotation")) report = ROTATION_CSV;
    boundary();
    if (report == ROTATION_CSV)
        puts("profile,rpm,missing,idle_gap_us,edit_baseline,edit_moving,edit_fault,edit_false_stop");
    if (report == DIAGNOSTICS_CSV) puts("profile,rpm,missing,stop_evidence,deadline_us,last_edge_us,"
                          "rejected_at_stop,idle_gap_us,edit_started_with_external_permits");
    if (report == RESTART_CSV) puts("profile,rpm,missing,max_period_us,stop_us,rejected_ne,wrong_locked_edges,"
                  "stop_during_rotation,idle_gap_us,restart_tooth,first_both_tooth,"
                  "relock_tooth,policy_required_at_end");
    for (size_t i = 0; i < sizeof profiles / sizeof *profiles; ++i)
        for (unsigned missing = 1; missing <= 3; ++missing)
            for (unsigned rpm = 250; rpm <= 1000; ++rpm)
                trial(&profiles[i], rpm, missing, report);
    if (report == TEST_ONLY) puts("engine_restart: all checks passed");
    return 0;
}
