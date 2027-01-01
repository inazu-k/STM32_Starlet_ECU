#include "ts_burn_fixture.h"

/* 論理消去、ヘッダ、全要素、CRC、照合、完了印。各ステップの境界で電源断。 */
enum { STEPS = WORDS + 5 };
typedef enum {
    FRESH, OLD_MOTION, OLD_STOP, OLD_PERMIT, OLD_QUERY, OLD_READER, OLD_BEGIN,
    OLD_WRITE, OLD_APPLY, OLD_BURN, OLD_FINISH, LATE_PERMIT, SCENARIOS
} Scenario;
static const char *names[] = {
    "fresh", "old_motion", "old_stop", "old_permit", "old_query", "old_reader",
    "old_begin", "old_write", "old_apply", "old_burn", "old_finish", "late_permit"
};

static uint32_t reference(void *context) { return *(uint32_t *)context; }

static TsEditContext context(uint32_t boot_id)
{
    TsEditContext ctx = ready;
    ctx.boot_id = boot_id;
    return ctx;
}

static bool query_id(Fixture *f, uint32_t id)
{
    uint8_t reply[32];
    return ts_readout_reply_boot(&f->reader, &f->store, id, query, sizeof query,
                                 reply, sizeof reply) == strlen(profile.signature);
}

/* マップの保存媒体と起動番号だけを保持し、起動ごとに両時計を同じ値に戻す。 */
static uint32_t power_on(Bench *b, SyncBootCounter *counter, uint32_t *ref,
                         uint32_t expected_generation, const float *expected)
{
    Fixture *f = &b->f;
    *f = (Fixture){0};
    b->burn = (TsBurn){0};
    *ref = 0;
    SyncPlatform p = {enter, leave, now, f};
    SyncConfig config = {100, 2000, 3000};
    if (counter)
        assert(engine_sync_service_init_boot(&f->sync, config, p, (SyncChecks){0}, 1000, counter));
    else
        assert(engine_sync_service_init_sampled(&f->sync, config, p, (SyncChecks){0}, 1000));
    uint32_t id = f->sync.boot_id;
    EcuInterlockClock clock = {reference, ref, 10};
    assert(ecu_maps_init_supervised(&f->store, &f->sync, profile.shapes, f->ram, 2 * WORDS,
                                    100, clock));
    assert(ts_readout_init(&f->reader, &profile, f->page, PAGE));
    assert(ts_storage_restore(&b->media, &f->store) == expected_generation);
    assert(!memcmp(active(f), expected, PAGE));
    assert(!ecu_maps_begin(&f->store, ready.permit));
    assert(ecu_maps_restart_interlock(&f->store) == 1);
    assert(!begin(f, context(id)));
    return id;
}

static bool permit(Fixture *f, uint32_t id, uint32_t seq)
{
    EcuInterlockSample sample = {ready.permit, true, f->tick, seq};
    return ecu_maps_report_boot_generation(&f->store, id, 1, sample);
}

/* 同じNE列と同じ観測時刻で、電源断の前後で連番も一致する状況を作る。 */
static void drive(Fixture *f, uint32_t moving, uint32_t stopped, uint32_t seq)
{
    for (unsigned i = 0; i < 2; ++i) {
        f->tick += 1000;
        engine_sync_service_push_isr(&f->sync, f->tick, false, false);
        engine_sync_service_run(&f->sync);
    }
    SyncRotationSample m = {SYNC_ROTATION_MOVING, f->tick, seq};
    SyncRotation state = engine_sync_service_report_boot_sample(&f->sync, moving, m);
    assert(state == (moving == f->sync.boot_id ? SYNC_ROTATION_MOVING : SYNC_ROTATION_FAULT));
    assert(!ecu_maps_begin(&f->store, ready.permit));
    f->tick += 3000;
    engine_sync_service_run(&f->sync);
    ++f->tick;
    SyncRotationSample s = {SYNC_ROTATION_STOPPED, f->tick, seq + 1};
    state = engine_sync_service_report_boot_sample(&f->sync, stopped, s);
    if (stopped != f->sync.boot_id) assert(state == SYNC_ROTATION_FAULT);
    else assert(state == (moving == f->sync.boot_id ? SYNC_ROTATION_STOPPED : SYNC_ROTATION_UNKNOWN));
}

static bool patch(Fixture *f, uint32_t id, float value)
{
    return ts_edit_write(&f->edit, context(id), ECU_MAP_VE, ECU_MAP_CELLS, 3, &value, 1);
}

static void read_page(Fixture *f, uint32_t id, uint8_t *out)
{
    for (unsigned offset = 0; offset < PAGE; offset += 16) {
        unsigned n = PAGE - offset < 16 ? PAGE - offset : 16;
        uint8_t request[] = {'M','1',0,(uint8_t)offset,0,(uint8_t)n};
        assert(ts_edit_read(&f->edit, context(id), request, sizeof request, out + offset, n) == n);
    }
}

static void start_revision(Bench *b, uint32_t id, float value)
{
    Fixture *f = &b->f;
    assert(query_id(f, id) && begin(f, context(id)));
    assert(patch(f, id, value));
    float rpm = 220, angle = -5;
    assert(ts_edit_write(&f->edit, context(id), ECU_MAP_LAMBDA, ECU_MAP_X, 0, &rpm, 1));
    assert(ts_edit_write(&f->edit, context(id), ECU_MAP_IGNITION, ECU_MAP_CELLS, 0, &angle, 1));
    uint8_t page[PAGE];
    read_page(f, id, page);
    assert(ts_burn_begin(&b->burn, &b->media, &f->edit, context(id), true, page, PAGE));
}

static void steps(Bench *b, uint32_t id, unsigned count)
{
    for (unsigned i = 1; i <= count; ++i)
        assert(ts_burn_step(&b->burn, context(id), true) ==
               (i == STEPS ? TS_BURN_SAVED : TS_BURN_PENDING));
}

static bool attempt(Bench *b, Scenario sc, uint32_t id, uint32_t old, TsReadout previous)
{
    Fixture *f = &b->f;
    drive(f, sc == OLD_MOTION ? old : id, sc == OLD_STOP ? old : id, 1);
    assert(!ecu_maps_begin(&f->store, ready.permit));
    assert(permit(f, sc == OLD_PERMIT ? old : id, 0) == (sc != OLD_PERMIT || old == id));
    if (sc == OLD_READER) {
        /* 切断前の識別済み状態を誤って残した場合も照合する。 */
        f->reader = previous;
    } else {
        bool identified = query_id(f, sc == OLD_QUERY ? old : id);
        if (sc == OLD_QUERY) assert(identified == (id == old));
        else assert(identified);
    }
    bool opened = begin(f, context(sc == OLD_BEGIN ? old : id));
    if (sc <= OLD_BEGIN) return opened;
    assert(opened);
    bool written = patch(f, sc == OLD_WRITE ? old : id, 83);
    if (sc == OLD_WRITE) return written;
    assert(written);
    uint8_t page[PAGE];
    read_page(f, id, page);
    if (sc == OLD_APPLY) return ts_edit_apply(&f->edit, context(old), page, PAGE);
    bool started = ts_burn_begin(&b->burn, &b->media, &f->edit,
                                 context(sc == OLD_BURN ? old : id), true, page, PAGE);
    if (sc == OLD_BURN) return started;
    assert(started);
    steps(b, id, STEPS - 1);
    if (sc == LATE_PERMIT) {
        ++f->tick;
        assert(permit(f, old, 1) == (id == old));
        ++f->tick;
        /* 新しい報告で復帰しても、旧報告を受けた作業は再開できない。 */
        assert(permit(f, id, id == old ? 2 : 1));
    }
    return ts_burn_step(&b->burn, context(sc == OLD_FINISH ? old : id), true) == TS_BURN_SAVED;
}

static bool cycle(unsigned cut, unsigned initial, Scenario sc, bool numbered)
{
    Bench b;
    setup(&b);
    save(&b, 0);
    unchanged(&b.f);
    if (initial == 2) save(&b, 1);
    float before[WORDS], after[WORDS];
    memcpy(before, active(&b.f), PAGE);
    SyncBootCounter storage = SYNC_BOOT_COUNTER_INITIALIZER;
    SyncBootCounter *counter = numbered ? &storage : NULL;
    uint32_t ref;
    uint32_t old = power_on(&b, counter, &ref, initial, before);
    Fixture *f = &b.f;
    drive(f, old, old, 1);
    assert(permit(f, old, 0));
    start_revision(&b, old, 79);
    TsReadout previous = f->reader;
    memcpy(after, f->ram + (1U - f->store.active) * WORDS, PAGE);
    steps(&b, old, cut);

    uint32_t generation = initial + (cut == STEPS);
    const float *expected = cut == STEPS ? after : before;
    uint32_t id = power_on(&b, counter, &ref, generation, expected);
    assert(!numbered || (old == 1 && id == 2));
    bool accepted = attempt(&b, sc, id, old, previous);
    assert(accepted == (!numbered || sc == FRESH));
    if (!accepted) {
        assert(!f->store.editing && b.burn.phase == TS_BURN_IDLE);
        assert(!memcmp(active(f), expected, PAGE));
        boot(&b, generation, expected);
        if (sc == OLD_MOTION) drive(f, id, id, 3);
        if (sc == OLD_STOP) {
            ++f->tick;
            SyncRotationSample stopped = {SYNC_ROTATION_STOPPED, f->tick, 2};
            assert(engine_sync_service_report_boot_sample(&f->sync, id, stopped) == SYNC_ROTATION_STOPPED);
        }
        ++f->tick;
        assert(permit(f, id, sc == OLD_PERMIT ? 0 : sc == LATE_PERMIT ? 2 : 1));
        start_revision(&b, id, 88);
        steps(&b, id, STEPS);
        assert(active(f)[7] == 88);
        boot(&b, generation + 1, active(f));
    }
    return accepted;
}

static void untagged_and_rollback(void)
{
    Bench b;
    setup(&b);
    save(&b, 0);
    float expected[WORDS];
    memcpy(expected, active(&b.f), PAGE);
    SyncBootCounter counter = SYNC_BOOT_COUNTER_INITIALIZER;
    uint32_t ref;
    uint32_t id = power_on(&b, &counter, &ref, 1, expected);
    Fixture *f = &b.f;
    drive(f, id, id, 1);
    ++f->tick;
    assert(!ecu_maps_report_generation(&f->store, 1, (EcuInterlockSample){ready.permit, true, f->tick, 0}));
    ++f->tick;
    assert(permit(f, id, 0));
    SyncRotationSample stopped = {SYNC_ROTATION_STOPPED, f->tick, 3};
    assert(engine_sync_service_report_sample(&f->sync, stopped) == SYNC_ROTATION_FAULT);
    assert(!ecu_maps_begin(&f->store, ready.permit));
    stopped.observed_tick = ++f->tick;
    assert(engine_sync_service_report_boot_sample(&f->sync, id, stopped) == SYNC_ROTATION_STOPPED);
    uint8_t reply[32], request[] = {'M','1',0,0,0,4};
    assert(!ts_readout_reply(&f->reader, &f->store, query, sizeof query, reply, sizeof reply));
    assert(query_id(f, id));
    assert(!ts_readout_reply_boot(&f->reader, &f->store, 0, request, sizeof request, reply, 4));
    assert(begin(f, context(id)));
    assert(!ts_edit_read(&f->edit, ready, request, sizeof request, reply, 4));
    unchanged(f);

    /* 保持領域全体が過去の整合した状態に戻ると、旧番号の再利用を検出できない。 */
    counter = (SyncBootCounter)SYNC_BOOT_COUNTER_INITIALIZER;
    assert(power_on(&b, &counter, &ref, 1, expected) == id);
    drive(f, id, id, 1);
    assert(permit(f, id, 0) && query_id(f, id) && begin(f, context(id)));
}

static void counter_boundaries(void)
{
    Fixture f = {0};
    SyncPlatform p = {enter, leave, now, &f};
    SyncConfig config = {100, 2000, 3000};
    SyncBootCounter counter = SYNC_BOOT_COUNTER_INITIALIZER;
    assert(engine_sync_service_init_boot(&f.sync, config, p, (SyncChecks){0}, 100, &counter) == 1);
    ++counter.reserved; /* 番号2を予約して確定前に電源断 */
    assert(engine_sync_service_init_boot(&f.sync, config, p, (SyncChecks){0}, 100, &counter) == 3);
    assert(engine_sync_service_init_boot(&f.sync, config, p, (SyncChecks){0}, 100, &counter) == 4);
    SyncBootCounter invalid[] = {{0,0}, {2,~3U}, {4,~1U}, {UINT32_MAX,0}};
    for (unsigned i = 0; i < sizeof invalid / sizeof *invalid; ++i) {
        assert(!engine_sync_service_init_boot(&f.sync, config, p, (SyncChecks){0}, 100, &invalid[i]));
        assert(!f.sync.initialized && !f.sync.boot_id);
    }
    assert(!engine_sync_service_init_boot(&f.sync, config, p, (SyncChecks){0}, 100, NULL));
    counter = (SyncBootCounter){UINT32_MAX - 1, 1};
    assert(engine_sync_service_init_boot(&f.sync, config, p, (SyncChecks){0}, 100, &counter) == UINT32_MAX);
    assert(!engine_sync_service_init_boot(&f.sync, config, p, (SyncChecks){0}, 100, &counter));
}

int main(int argc, char **argv)
{
    bool csv = argc == 2 && !strcmp(argv[1], "--csv");
    if (csv) puts("initial_generation,steps_before_cut,restored_generation,scenario,previous_accepted,numbered_accepted");
    for (unsigned initial = 1; initial <= 2; ++initial)
        for (unsigned cut = 0; cut <= STEPS; ++cut)
            for (Scenario sc = FRESH; sc < SCENARIOS; ++sc) {
                bool previous = cycle(cut, initial, sc, false);
                bool numbered = cycle(cut, initial, sc, true);
                if (csv) printf("%u,%u,%u,%s,%u,%u\n", initial, cut, initial + (cut == STEPS),
                                names[sc], previous, numbered);
            }
    counter_boundaries();
    untagged_and_rollback();
    if (!csv) puts("ts_power_cycle: all checks passed");
    return 0;
}
