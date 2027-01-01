#include "ts_interlock_fixture.h"

/* 外部許可だけを先に失効させる。回転監視は1,000 tickまで有効。 */
enum { VALID = 100 };
typedef enum {
    LAST_TICK, REFRESH, DELAYED_LAST, EXPIRED, OVERDUE, DELAYED_EXPIRY, STALE,
    DUPLICATE, REVERSED, GAP, FROZEN, FUTURE, UNTAGGED, AT_EXPIRY, LATE, LATE_REFRESH
} Scenario;
static const char *names[] = {
    "last_tick", "refresh", "delayed_last", "expired", "overdue", "delayed_expiry",
    "stale", "duplicate", "reversed", "gap", "frozen", "future", "untagged",
    "at_expiry", "late", "late_refresh"
};

static bool sample(Fixture *f, uint32_t tick, uint32_t sequence)
{
    if (!f->store.interlock.valid_ticks) {
        ecu_maps_report_interlock(&f->store, ready.permit, true);
        return true;
    }
    EcuInterlockSample value = {ready.permit, true, tick, sequence};
    return ecu_maps_report_interlock_sample(&f->store, value);
}

static void expire(void *context)
{
    Fixture *f = context;
    assert(f->store.editing && active(f)[7] == 40);
    ++f->tick;
}

static void expire_and_refresh(void *context)
{
    Fixture *f = context;
    expire(f);
    assert(sample(f, f->tick, 0));
}

/* 最初の連番はUINT32_MAX。戻り値は復旧報告用の連番。 */
static uint32_t inject(Fixture *f, Scenario scenario)
{
    uint32_t base = f->tick;
    switch (scenario) {
    case LAST_TICK:
    case LATE:
    case LATE_REFRESH:
        f->tick += VALID - 1;
        if (scenario != LAST_TICK) {
            f->interrupt_at = 5; /* RAM面・完了印の最終排他直前 */
            f->interrupt = scenario == LATE ? expire : expire_and_refresh;
        }
        return scenario == LATE_REFRESH ? 1 : 0;
    case REFRESH:
        f->tick += VALID - 1;
        assert(sample(f, f->tick, 0));
        f->tick += VALID - 1;
        return 1;
    case DELAYED_LAST:
    case DELAYED_EXPIRY:
        f->tick += VALID / 2;
        assert(sample(f, base + 1, 0));
        f->tick = base + VALID + (scenario == DELAYED_EXPIRY);
        return 1;
    case EXPIRED:
    case OVERDUE:
        f->tick += VALID + (scenario == OVERDUE);
        return 0;
    case AT_EXPIRY:
        f->tick += VALID;
        assert(sample(f, f->tick, 0));
        return 1;
    case UNTAGGED:
        ++f->tick;
        ecu_maps_report_interlock(&f->store, ready.permit, true);
        return 0;
    default:
        break;
    }

    f->tick += 10;
    uint32_t seq = 0, tick = f->tick, next = 1;
    switch (scenario) {
    case STALE: f->tick = base + VALID + 1; tick = base + 1; break;
    case DUPLICATE: seq = UINT32_MAX; tick = base; next = 0; break;
    case REVERSED: seq = UINT32_MAX - 1; next = 0; break;
    case GAP: seq = 1; next = 2; break;
    case FROZEN: tick = base; break;
    case FUTURE: ++tick; break;
    default: assert(false);
    }
    assert(sample(f, tick, seq) == !f->store.interlock.valid_ticks);
    return next;
}

static bool attempt(Stage stage, Scenario scenario, bool wrap, bool timed)
{
    Bench b;
    setup_false_stop(&b, true, timed ? VALID : 0, wrap ? UINT32_MAX - 5349 : 0);
    Fixture *f = &b.f;
    assert(sample(f, f->tick, UINT32_MAX));
    uint8_t page[PAGE] = {0};
    prepare_stage(&b, stage, page);
    uint32_t next = inject(f, scenario);
    bool accepted = operate(&b, stage, page, ready, true);
    assert(!f->interrupt_at);
    assert(engine_sync_service_get_status(&f->sync).rotation == SYNC_ROTATION_STOPPED);
    assert(accepted == (!timed || scenario <= DELAYED_LAST));
    if (accepted) {
        if (stage == APPLY || stage == FINISH) assert(active(f)[7] == 64);
        if (stage == FINISH) boot(&b, 2, active(f));
        return true;
    }

    assert(!b.media.record[1].marker && b.burn.phase == TS_BURN_IDLE);
    assert(!memcmp(active(f), b.slots[0], PAGE));
    boot(&b, 1, active(f));
    ++f->tick;
    assert(sample(f, f->tick, next));
    if (stage != BEGIN) {
        unchanged(f);
        assert(!ts_edit_apply(&f->edit, ready, page, PAGE));
        assert(ts_burn_step(&b.burn, ready, true) == TS_BURN_FAILED);
        assert(!begin(f, ready));
    }
    /* 新規編集は前世代の複製から開始でき、別の変更を保存できる。 */
    prepare(&b, 0);
    assert(!ts_edit_changes(&f->edit));
    assert(!memcmp(f->ram + (1U - f->store.active) * WORDS, active(f), PAGE));
    ts_edit_cancel(&f->edit);
    save(&b, 2);
    boot(&b, 2, active(f));
    return false;
}

static void boundaries(void)
{
    Bench b;
    setup_false_stop(&b, true, VALID, 0);
    Fixture *f = &b.f;
    assert(sample(f, f->tick, 1));
    prepare(&b, 1);
    ++f->tick;
    EcuInterlockSample value = {ready.permit, false, f->tick, 2};
    assert(ecu_maps_report_interlock_sample(&f->store, value));
    assert(ts_edit_poll(&f->edit, ready));
    assert(!start(&b)); /* 時刻が新しくても始動防止は未確認 */
    ++f->tick;
    assert(sample(f, f->tick, 3));
    prepare(&b, 1);
    assert(start(&b));
    value.observed_tick = ++f->tick;
    value.sequence = 4;
    assert(ecu_maps_report_interlock_sample(&f->store, value));
    ++f->tick;
    assert(sample(f, f->tick, 5));
    assert(ts_burn_step(&b.burn, ready, true) == TS_BURN_FAILED);
    unchanged(f);
    boot(&b, 1, active(f));

    /* 拒否時点以前の観測で復旧しない。 */
    f->tick += 10;
    assert(!sample(f, f->tick, 5));
    assert(!sample(f, f->tick - 1, 6));
    identify(f);
    assert(!begin(f, ready));
    ++f->tick;
    assert(sample(f, f->tick, 7));
    assert(begin(f, ready));
    f->tick += VALID;
    ecu_maps_poll_interlock(&f->store);
    ++f->tick;
    assert(sample(f, f->tick, 8));
    assert(!ts_edit_poll(&f->edit, ready));
    unchanged(f);

    /* 初期化前の観測・不正な有効期間・入力形式の混用。 */
    setup_false_stop(&b, true, 0, 0);
    ecu_maps_report_interlock(&f->store, ready.permit, true);
    assert(begin(f, ready));
    assert(!ecu_maps_report_interlock_sample(&f->store, value));
    assert(!ts_edit_poll(&f->edit, ready));
    EcuMapStore store;
    assert(!ecu_maps_init_timed(&store, &f->sync, profile.shapes, f->ram, 2 * WORDS, 0));
    assert(!ecu_maps_init_timed(&store, &f->sync, profile.shapes, f->ram, 2 * WORDS, UINT32_MAX));
    assert(ecu_maps_init_timed(&store, &f->sync, profile.shapes, f->ram, 2 * WORDS, 1));
    value.observed_tick = f->tick;
    assert(!ecu_maps_report_interlock_sample(&store, value));
    value.observed_tick = ++f->tick;
    ++value.sequence;
    assert(ecu_maps_report_interlock_sample(&store, value));
    assert(ecu_maps_begin(&store, ready.permit));
    ++f->tick;
    assert(!ecu_maps_stage(&store, ready.permit, ECU_MAP_VE, ve, 8));
}

/* 回転監視を外して時計の一周後も外部許可が復活しないことを単独確認。 */
static void long_idle(void)
{
    Fixture f;
    init(&f);
    assert(ecu_maps_init_timed(&f.store, &f.sync, profile.shapes, f.ram, 2 * WORDS,
                               INT32_MAX));
    stop(&f);
    uint32_t original = f.tick;
    assert(sample(&f, original, 0));
    assert(ecu_maps_begin(&f.store, ready.permit));
    ecu_maps_abort(&f.store);
    for (unsigned i = 0; i < 4; ++i) {
        f.tick += UINT32_C(1) << 30;
        ecu_maps_poll_interlock(&f.store);
    }
    assert(f.tick == original && !ecu_maps_begin(&f.store, ready.permit));
    assert(sample(&f, f.tick, 1));
    assert(ecu_maps_begin(&f.store, ready.permit));
    ecu_maps_abort(&f.store);
}

int main(int argc, char **argv)
{
    bool csv = argc == 2 && !strcmp(argv[1], "--csv");
    if (csv) puts("stage,scenario,wrap_profile,guarded_accepted,timed_accepted");
    for (Stage stage = BEGIN; stage <= FINISH; ++stage) {
        for (Scenario sc = LAST_TICK; sc <= LATE_REFRESH; ++sc) {
            if (sc == AT_EXPIRY && stage == BEGIN) continue;
            if (sc >= LATE && stage != APPLY && stage != FINISH) continue;
            for (unsigned wrap = 0; wrap <= 1; ++wrap) {
                bool guarded = attempt(stage, sc, wrap, false);
                bool timed = attempt(stage, sc, wrap, true);
                if (csv) printf("%s,%s,%u,%u,%u\n", stages[stage], names[sc], wrap, guarded, timed);
            }
        }
    }
    boundaries();
    long_idle();
    if (!csv) puts("ts_interlock_time: all checks passed");
    return 0;
}
