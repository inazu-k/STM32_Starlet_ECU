#include "ts_interlock_fixture.h"

/* 模擬時計は別々に進める。両方の停止はこの方式では検出できない。 */
enum { VALID = 100, STALL = 10 };
typedef enum {
    NORMAL_WRAP, SHORT_PAUSE, RESET, RESET_WRAP, NO_REPORT, IN_FLIGHT, OLD_AFTER_NEW,
    STALLED, POLL_GAP, RESUMED, LATE_RESTART, LATE_STALL
} Scenario;
static const char *names[] = {
    "normal_wrap", "short_pause", "reset", "reset_wrap", "no_report", "in_flight",
    "old_after_new", "stalled", "poll_gap", "resumed", "late_restart", "late_stall"
};

static uint32_t reference(void *context)
{
    return *(uint32_t *)context;
}

static bool report(Fixture *f, uint32_t generation, uint32_t tick, uint32_t sequence)
{
    EcuInterlockSample sample = {ready.permit, true, tick, sequence};
    if (f->store.watch.clock.now)
        return ecu_maps_report_generation(&f->store, generation, sample);
    return ecu_maps_report_interlock_sample(&f->store, sample);
}

/* 世代はECU側から発行する。従来方式では連番と時刻だけを渡す。 */
static void restart(Fixture *f)
{
    if (f->store.watch.clock.now)
        assert(ecu_maps_restart_interlock(&f->store) == 2);
}

static void restart_and_report(void *context)
{
    Fixture *f = context;
    assert(f->store.editing && active(f)[7] == 40);
    restart(f);
    ++f->tick;
    assert(report(f, 2, f->tick, 0));
}

static uint32_t reference_tick;

static void freeze(void *context)
{
    Fixture *f = context;
    assert(f->store.editing && active(f)[7] == 40);
    reference_tick += STALL;
}

static void initialize(Bench *b, bool supervised, bool wrap, uint32_t sequence)
{
    reference_tick = wrap ? UINT32_MAX - 4 : 0;
    EcuInterlockClock clock = {reference, &reference_tick, STALL};
    setup_monitors(b, true, VALID, wrap ? UINT32_MAX - 5302 : 0,
                   supervised ? &clock : NULL);
    Fixture *f = &b->f;
    if (supervised) {
        assert(!report(f, 1, f->tick, sequence));
        assert(ecu_maps_restart_interlock(&f->store) == 1);
    }
    ++f->tick;
    assert(report(f, 1, f->tick, sequence));
    identify(f);
}

static void inject(Fixture *f, Scenario sc, bool supervised)
{
    uint32_t delayed = f->tick + 1;
    switch (sc) {
    case NORMAL_WRAP:
        f->tick += 3;
        assert(report(f, 1, f->tick, 0));
        break;
    case SHORT_PAUSE:
        reference_tick += STALL - 1;
        break;
    case RESET:
    case RESET_WRAP:
    case NO_REPORT:
    case IN_FLIGHT:
    case OLD_AFTER_NEW:
        f->tick += 2;
        restart(f);
        ++f->tick;
        if (sc == NO_REPORT) break;
        if (sc == IN_FLIGHT) {
            assert(report(f, 1, delayed, 0) == !supervised);
            break;
        }
        assert(report(f, 2, f->tick, 0) == (supervised || sc != RESET));
        if (sc == OLD_AFTER_NEW) {
            ++f->tick;
            assert(!report(f, 1, delayed, 1));
        }
        break;
    case STALLED:
        reference_tick += STALL;
        break;
    case POLL_GAP:
        reference_tick += STALL;
        f->tick += 2;
        break;
    case RESUMED:
        reference_tick += STALL;
        ecu_maps_poll_interlock(&f->store);
        ++f->tick;
        assert(report(f, 1, f->tick, 0) == !supervised);
        break;
    case LATE_RESTART:
    case LATE_STALL:
        f->interrupt_at = 5; /* RAM面または完了印の公開直前 */
        f->interrupt = sc == LATE_RESTART ? restart_and_report : freeze;
        break;
    }
}

static void recover(Bench *b, Stage stage, Scenario sc, uint8_t *page)
{
    Fixture *f = &b->f;
    assert(!b->media.record[1].marker && b->burn.phase == TS_BURN_IDLE);
    assert(!memcmp(active(f), b->slots[0], PAGE));
    boot(b, 1, active(f));
    if (stage != BEGIN) unchanged(f);
    bool clock_fault = sc == STALLED || sc == RESUMED || sc == POLL_GAP || sc == LATE_STALL;
    uint32_t next = sc == NO_REPORT || sc == IN_FLIGHT || clock_fault ? 0 : 1;
    if (clock_fault) {
        assert(ecu_maps_interlock_generation(&f->store) == 0);
        assert(engine_sync_service_get_status(&f->sync).rotation == SYNC_ROTATION_EXPIRED);
        restart(f);
    }
    assert(ecu_maps_interlock_generation(&f->store) == 2);
    ++f->tick;
    assert(report(f, 2, f->tick, next));
    assert(!ts_edit_apply(&f->edit, ready, page, PAGE));
    assert(ts_burn_step(&b->burn, ready, true) == TS_BURN_FAILED);
    if (clock_fault) {
        identify(f);
        assert(!begin(f, ready)); /* 古い回転報告は使用できない */
        SyncRotationSample sample = {SYNC_ROTATION_STOPPED, f->tick, 5};
        assert(engine_sync_service_report_sample(&f->sync, sample) == SYNC_ROTATION_STOPPED);
        ts_readout_reset(&f->reader);
    }
    assert(!begin(f, ready)); /* 旧世代で識別済みのままでも開始できない */
    prepare(b, 0);
    assert(!ts_edit_changes(&f->edit));
    assert(!memcmp(f->ram + (1U - f->store.active) * WORDS, active(f), PAGE));
    ts_edit_cancel(&f->edit);
    save(b, 2);
    boot(b, 2, active(f));
}

static bool attempt(Stage stage, Scenario sc, bool wrap, bool supervised)
{
    Bench b;
    initialize(&b, supervised, wrap, sc == RESET ? 42 : UINT32_MAX);
    uint8_t page[PAGE] = {0};
    prepare_stage(&b, stage, page);
    inject(&b.f, sc, supervised);
    bool accepted = operate(&b, stage, page, ready, true);
    assert(!b.f.interrupt_at);
    assert(accepted == (supervised ? sc <= SHORT_PAUSE : sc != RESET && sc != OLD_AFTER_NEW));
    if (accepted) {
        if (stage == APPLY || stage == FINISH) assert(active(&b.f)[7] == 64);
        if (stage == FINISH) boot(&b, 2, active(&b.f));
    } else if (supervised) {
        recover(&b, stage, sc, page);
    }
    return accepted;
}

static void boundaries(void)
{
    Bench b;
    initialize(&b, true, false, 42);
    Fixture *f = &b.f;
    /* 未知の世代・旧形式・初期化と同じ時刻を拒否。現世代の連番は保つ。 */
    ++f->tick;
    assert(!report(f, 2, f->tick, 43));
    assert(!report(f, 0, f->tick, 43));
    EcuInterlockSample sample = {ready.permit, true, f->tick, 43};
    assert(!ecu_maps_report_interlock_sample(&f->store, sample));
    ++f->tick;
    assert(report(f, 1, f->tick, 43));
    restart(f);
    assert(!report(f, 2, f->tick, 0));
    ++f->tick;
    assert(report(f, 2, f->tick, 1));
    assert(!begin(f, ready));
    identify(f);
    assert(begin(f, ready));
    /* 時刻も連番も次の値に見える旧世代の報告は、現世代を進めない。 */
    ++f->tick;
    assert(!report(f, 1, f->tick, 2));
    ++f->tick;
    assert(report(f, 2, f->tick, 2));
    assert(!ts_edit_poll(&f->edit, ready));
    unchanged(f);

    /* 周期確認でNE時計が進んでいれば、独立時計の累計が上限を超えてもよい。 */
    prepare(&b, 1);
    for (unsigned i = 0; i < 4; ++i) {
        reference_tick += STALL - 1;
        ++f->tick;
        ecu_maps_poll_interlock(&f->store);
        assert(ts_edit_poll(&f->edit, ready));
    }
    assert(start(&b));
    advance_to(&b, TS_BURN_FINISH);
    --f->tick;
    assert(ts_burn_step(&b.burn, ready, true) == TS_BURN_FAILED);
    boot(&b, 1, active(f));

    /* 異常中の回転報告は復旧後の確認を代替しない。 */
    f->tick += 2;
    SyncRotationSample stop = {SYNC_ROTATION_STOPPED, f->tick, 5};
    assert(engine_sync_service_report_sample(&f->sync, stop) == SYNC_ROTATION_STOPPED);
    assert(ecu_maps_restart_interlock(&f->store) == 3);
    assert(engine_sync_service_get_status(&f->sync).rotation == SYNC_ROTATION_EXPIRED);
    ++f->tick;
    assert(report(f, 3, f->tick, 0));
    assert(!ecu_maps_begin(&f->store, ready.permit));

    /* 世代飽和からの巻戻しを防止。 */
    f->store.watch.generation = UINT32_MAX - 1;
    assert(!ecu_maps_restart_interlock(&f->store));
    assert(!ecu_maps_restart_interlock(&f->store));
    ++f->tick;
    assert(!report(f, UINT32_MAX, f->tick, 0));
    assert(!report(f, 1, f->tick, 0));
    assert(!ecu_maps_interlock_generation(&f->store));

    /* 編集中に再識別した場合も、現在の世代に対して新しい編集を開始できる。 */
    initialize(&b, true, false, 42);
    prepare(&b, 1);
    uint8_t reply[32];
    assert(ts_edit_read(&f->edit, ready, query, sizeof query, reply, sizeof reply) ==
           strlen(profile.signature));
    assert(begin(f, ready) && !ts_edit_changes(&f->edit));
    ts_edit_cancel(&f->edit);

    EcuMapStore store;
    EcuInterlockClock clock = {reference, &reference_tick, 0};
    assert(!ecu_maps_init_supervised(&store, &f->sync, profile.shapes, f->ram, 2 * WORDS,
                                     VALID, clock));
    clock.stall_ticks = UINT32_MAX;
    assert(!ecu_maps_init_supervised(&store, &f->sync, profile.shapes, f->ram, 2 * WORDS,
                                     VALID, clock));
    clock.stall_ticks = STALL;
    clock.now = NULL;
    assert(!ecu_maps_init_supervised(&store, &f->sync, profile.shapes, f->ram, 2 * WORDS,
                                     VALID, clock));
    assert(!ecu_maps_restart_interlock(&store));

    /* 両時計が同時に固着した場合は、経過時間を観測できない。 */
    initialize(&b, true, false, 42);
    for (unsigned i = 0; i < 100; ++i) ecu_maps_poll_interlock(&f->store);
    save(&b, 1);
    boot(&b, 2, active(f));
}

int main(int argc, char **argv)
{
    bool csv = argc == 2 && !strcmp(argv[1], "--csv");
    if (csv) puts("stage,scenario,wrap_profile,timed_accepted,supervised_accepted");
    for (Stage stage = BEGIN; stage <= FINISH; ++stage) {
        for (Scenario sc = NORMAL_WRAP; sc <= LATE_STALL; ++sc) {
            if (sc >= LATE_RESTART && stage != APPLY && stage != FINISH) continue;
            for (unsigned wrap = 0; wrap <= 1; ++wrap) {
                bool timed = attempt(stage, sc, wrap, false);
                bool supervised = attempt(stage, sc, wrap, true);
                if (csv) printf("%s,%s,%u,%u,%u\n", stages[stage], names[sc], wrap, timed, supervised);
            }
        }
    }
    boundaries();
    if (!csv) puts("ts_interlock_restart: all checks passed");
    return 0;
}
