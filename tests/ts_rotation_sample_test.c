#include "ts_burn_fixture.h"

/* 1 MHzの模擬時計。有効期間と観測連番はホスト評価専用。 */
enum { VALID = 1000, STOP = 3000 };
typedef enum {
    NORMAL, OLD_RUN, DUPLICATE, REORDERED, GAP, FROZEN_TICK, FUTURE,
    STUCK_STOP, STUCK_DURING_RUN, FALSE_AFTER_LOSS, SCENARIOS
} Scenario;
static const char *names[] = {
    "normal", "before_quiet", "duplicate", "reordered", "gap", "frozen_tick",
    "future", "stuck_stop", "stuck_during_run", "false_after_loss"
};

static SyncRotation send_sample(Fixture *f, SyncRotation state, uint32_t tick, uint32_t seq)
{
    if (f->sync.samples.enabled)
        return engine_sync_service_report_sample(&f->sync, (SyncRotationSample){state, tick, seq});
    engine_sync_service_report_rotation(&f->sync, state);
    return engine_sync_service_get_status(&f->sync).rotation;
}

static void edge(Fixture *f)
{
    f->tick += 1000;
    engine_sync_service_push_isr(&f->sync, f->tick, false, false);
    engine_sync_service_run(&f->sync);
}

/* 観測はNEと同じ時計。運転の最後に独立監視も回転を示したかを変える。 */
static void drive(Fixture *f, Scenario scenario)
{
    edge(f);
    edge(f);
    SyncRotation state = scenario == STUCK_STOP ? SYNC_ROTATION_STOPPED : SYNC_ROTATION_MOVING;
    send_sample(f, state, f->tick, UINT32_MAX - 1);
    f->tick += 500;
    if (scenario == STUCK_DURING_RUN) state = SYNC_ROTATION_STOPPED;
    send_sample(f, state, f->tick, UINT32_MAX);
    edge(f);
    f->tick += STOP;
    engine_sync_service_run(&f->sync);
    SyncStatus status = engine_sync_service_get_status(&f->sync);
    assert(status.input_quiet);
    if (f->sync.samples.enabled)
        assert(status.rotation_motion_seen == (scenario != STUCK_STOP && scenario != STUCK_DURING_RUN));
}

/* 実際の模擬保存から起動時復元する。旧監視の停止許可を持ち越さない。 */
static void restore(Bench *b, uint32_t start_tick, bool sampled)
{
    setup(b);
    save(b, 0);
    Fixture *f = &b->f;
    init(f);
    f->tick = start_tick;
    SyncConfig config = {100,2000,STOP};
    SyncPlatform platform = {enter,leave,now,f};
    if (sampled)
        assert(engine_sync_service_init_sampled(&f->sync, config, platform, (SyncChecks){0}, VALID));
    else
        assert(engine_sync_service_init_monitored(&f->sync, config, platform, (SyncChecks){0}, VALID));
    assert(ts_storage_restore(&b->media, &f->store) == 1);
    assert(!begin(f, ready));
}

static void stopped(Bench *b)
{
    restore(b, 0, true);
    Fixture *f = &b->f;
    drive(f, NORMAL);
    ++f->tick;
    assert(send_sample(f, SYNC_ROTATION_STOPPED, f->tick, 0) == SYNC_ROTATION_STOPPED);
}

/* 同じ入力・受信時刻で観測情報の有無だけを変える。 */
static bool attempt(Scenario scenario, unsigned delay, bool wrap, bool sampled)
{
    Bench b;
    restore(&b, wrap ? UINT32_MAX - 6600 : 0, sampled);
    Fixture *f = &b.f;
    drive(f, scenario);
    uint32_t observed = f->tick + 1;
    uint32_t seq = 0; /* UINT32_MAXの次 */
    if (scenario == OLD_RUN) observed -= 2;
    if (scenario == REORDERED) seq = UINT32_MAX - 1;
    if (scenario == GAP) seq = 1;
    if (scenario == DUPLICATE || scenario == FROZEN_TICK) {
        ++f->tick;
        assert(send_sample(f, SYNC_ROTATION_STOPPED, observed, seq) == SYNC_ROTATION_STOPPED);
        if (scenario == FROZEN_TICK) ++seq;
    }
    f->tick += 1 + delay;
    if (scenario == FUTURE) observed = f->tick + 1;
    SyncRotation state = send_sample(f, SYNC_ROTATION_STOPPED, observed, seq);
    bool accepted = begin(f, ready);
    bool expected = !sampled ||
                    ((scenario == NORMAL || scenario == FALSE_AFTER_LOSS) && delay < VALID);
    assert(accepted == expected && accepted == (state == SYNC_ROTATION_STOPPED));
    if (accepted) {
        /* NE断と同時に停止側へ固着。観測情報だけは正常に進む限界例。 */
        if (scenario == FALSE_AFTER_LOSS) {
            for (unsigned i = 0; i < 5; ++i) {
                f->tick += i ? VALID / 2 : 1;
                observed = f->tick;
                assert(send_sample(f, SYNC_ROTATION_STOPPED, observed, ++seq) ==
                       SYNC_ROTATION_STOPPED);
                if (sampled && delay == VALID - 1 && !i) {
                    /* 更新が失効と同時なら、旧編集は引き継げない。 */
                    assert(!ts_edit_poll(&f->edit, ready));
                    identify(f);
                    assert(begin(f, ready));
                }
                assert(ts_edit_poll(&f->edit, ready));
            }
        }
        f->tick = (sampled ? observed : f->tick) + VALID - 1;
        assert(ts_edit_poll(&f->edit, ready));
        ++f->tick;
        assert(!ts_edit_poll(&f->edit, ready));
        unchanged(f);
    }
    return accepted;
}

static void compare(Scenario scenario, unsigned delay, bool wrap, bool csv)
{
    bool legacy = attempt(scenario, delay, wrap, false);
    bool sampled = attempt(scenario, delay, wrap, true);
    if (csv) printf("%s,%u,%u,%u,%u,%u\n", names[scenario], delay, wrap, legacy, sampled,
                    sampled ? VALID - delay : 0);
}

/* 失効させた直後に正常停止を再報告しても、元の編集は再開できない。 */
static void interrupt_sample(Fixture *f, Scenario scenario)
{
    f->tick += 100;
    uint32_t tick = f->tick, seq = 1, next = 2;
    switch (scenario) {
    case DUPLICATE: seq = 0; next = 1; break;
    case REORDERED: seq = UINT32_MAX; next = 1; break;
    case GAP: seq = 2; next = 3; break;
    case FROZEN_TICK: tick -= 100; break;
    case FUTURE: ++tick; break;
    case OLD_RUN: tick -= VALID; break;
    default: assert(false);
    }
    SyncRotation state = send_sample(f, SYNC_ROTATION_STOPPED, tick, seq);
    assert(state == (scenario == OLD_RUN ? SYNC_ROTATION_EXPIRED : SYNC_ROTATION_FAULT));
    ++f->tick;
    assert(send_sample(f, SYNC_ROTATION_STOPPED, f->tick, next) == SYNC_ROTATION_STOPPED);
}

static void interruptions(void)
{
    for (Scenario scenario = OLD_RUN; scenario <= FUTURE; ++scenario) {
        Bench b;
        stopped(&b);
        prepare(&b, 1);
        uint8_t page[PAGE];
        read_all(&b.f, page);
        interrupt_sample(&b.f, scenario);
        assert(!ts_edit_apply(&b.f.edit, ready, page, PAGE));
        unchanged(&b.f);
        for (TsBurnPhase phase = TS_BURN_ERASE; phase <= TS_BURN_FINISH; ++phase) {
            stopped(&b);
            prepare(&b, 1);
            assert(start(&b));
            advance_to(&b, phase);
            interrupt_sample(&b.f, scenario);
            assert(ts_burn_step(&b.burn, ready, true) == TS_BURN_FAILED);
            assert(!b.media.record[1].marker);
            unchanged(&b.f);
            boot(&b, 1, active(&b.f));
        }
    }
}

static void order_and_loss(void)
{
    Bench b;
    restore(&b, 0, true);
    Fixture *f = &b.f;
    drive(f, NORMAL);
    /* 無入力を確認したtickそのものは、観測順序を証明できない。 */
    assert(send_sample(f, SYNC_ROTATION_STOPPED, f->tick, 0) == SYNC_ROTATION_FAULT);
    ++f->tick;
    assert(send_sample(f, SYNC_ROTATION_STOPPED, f->tick, 1) == SYNC_ROTATION_STOPPED);
    assert(begin(f, ready));
    modify(f);
    engine_sync_service_loss_isr(&f->sync);
    ++f->tick;
    assert(send_sample(f, SYNC_ROTATION_STOPPED, f->tick, 2) == SYNC_ROTATION_UNKNOWN);
    engine_sync_service_run(&f->sync);
    assert(!engine_sync_service_get_status(&f->sync).rotation_motion_seen);
    assert(!ts_edit_poll(&f->edit, ready));
    unchanged(f);

    load_with_monitor(f, VALID);
    assert(begin(f, ready));
    SyncRotationSample wrong_api = {SYNC_ROTATION_MOVING, f->tick, 0};
    assert(engine_sync_service_report_sample(&f->sync, wrong_api) == SYNC_ROTATION_FAULT);
    assert(!ts_edit_poll(&f->edit, ready));
    unchanged(f);
}

static void boundaries(void)
{
    Bench b;
    stopped(&b);
    Fixture *f = &b.f;
    assert(begin(f, ready));
    modify(f);
    engine_sync_service_report_rotation(&f->sync, SYNC_ROTATION_STOPPED);
    assert(!ts_edit_poll(&f->edit, ready));
    unchanged(f);
    /* 異常時刻以前の観測で復帰しない。 */
    uint32_t old = f->tick;
    f->tick += 5;
    assert(send_sample(f, SYNC_ROTATION_STOPPED, old, 1) == SYNC_ROTATION_FAULT);
    ++f->tick;
    assert(send_sample(f, SYNC_ROTATION_STOPPED, f->tick, 2) == SYNC_ROTATION_STOPPED);
    prepare(&b, 1);
    assert(start(&b));
    advance_to(&b, TS_BURN_FINISH);
    /* 期限内の更新は作業を継続可能。 */
    f->tick += VALID - 1;
    assert(send_sample(f, SYNC_ROTATION_STOPPED, f->tick - 4, 3) == SYNC_ROTATION_STOPPED);
    assert(ts_burn_step(&b.burn, ready, true) == TS_BURN_SAVED);
    boot(&b, 2, active(f));

    edge(f);
    edge(f);
    f->tick += STOP;
    engine_sync_service_run(&f->sync);
    ++f->tick;
    assert(send_sample(f, SYNC_ROTATION_STOPPED, f->tick, 4) == SYNC_ROTATION_UNKNOWN);
    assert(!ecu_maps_begin(&f->store, ready.permit));
}

int main(int argc, char **argv)
{
    bool csv = argc == 2 && !strcmp(argv[1], "--csv");
    if (csv) puts("scenario,delay_ticks,wrap_profile,legacy_edit,sampled_edit,remaining_ticks");
    const unsigned delays[] = {0, 1, 250, 500, 999, 1000, 1001, 2000};
    for (Scenario scenario = NORMAL; scenario < SCENARIOS; ++scenario)
        for (size_t i = 0; i < sizeof delays / sizeof *delays; ++i)
            for (unsigned wrap = 0; wrap < 2; ++wrap)
                compare(scenario, delays[i], wrap != 0, csv);
    interruptions();
    order_and_loss();
    boundaries();
    if (!csv) puts("ts_rotation_sample: all checks passed");
    return 0;
}
