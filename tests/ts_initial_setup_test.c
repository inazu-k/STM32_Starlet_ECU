#include "ts_power_fixture.h"

/* 起動番号と独立監視を使う。運転・停止の履歴を人工的に作らない。 */
typedef struct {
    Bench bench;
    uint32_t ref, sequence, rotation_sequence;
} Session;

static void power_on(Session *s, bool load_maps)
{
    *s = (Session){0};
    Bench *b = &s->bench;
    if (load_maps) {
        setup(b);
        save(b, 0);
        unchanged(&b->f);
    }
    Fixture *f = &b->f;
    *f = (Fixture){0};
    SyncBootCounter counter = SYNC_BOOT_COUNTER_INITIALIZER;
    SyncPlatform p = {enter, leave, now, f};
    assert(engine_sync_service_init_boot(&f->sync, (SyncConfig){100,2000,3000}, p,
                                         (SyncChecks){0}, 1000, &counter) == 1);
    assert(ecu_maps_init_supervised(&f->store, &f->sync, profile.shapes, f->ram, 2*WORDS,
                                    100, (EcuInterlockClock){reference, &s->ref, 10}));
    assert(ts_readout_init(&f->reader, &profile, f->page, PAGE));
    if (load_maps) assert(ts_storage_restore(&b->media, &f->store) == 1);
    assert(ecu_maps_restart_interlock(&f->store) == 1);
    f->tick = 5000;
    engine_sync_service_run(&f->sync);
    assert(!ecu_maps_begin(&f->store, ready.permit));
}

static SyncRotation observe(Session *s, SyncRotation state)
{
    Fixture *f = &s->bench.f;
    SyncRotationSample sample = {state, ++f->tick, ++s->rotation_sequence};
    return engine_sync_service_report_boot_sample(&f->sync, 1, sample);
}

enum { MODE=1, INHIBIT=2, STOP=4, HEALTH=8, OFF=16, CLEAR=32, ALL=63 };

static void report(Session *s, unsigned flags)
{
    Fixture *f = &s->bench.f;
    EcuMapPermit permit_now = {flags & HEALTH, flags & OFF, flags & CLEAR};
    EcuInterlockSample sample = {permit_now, flags & INHIBIT, ++f->tick, ++s->sequence};
    assert(ecu_maps_report_service(&f->store, 1, 1, sample, flags & MODE));
}

static void initial(Session *s, bool load_maps)
{
    power_on(s, load_maps);
    report(s, ALL);
    assert(observe(s, SYNC_ROTATION_STOPPED) == SYNC_ROTATION_INITIAL_STOPPED);
}

/* 未設定のRAMに対する3表の初回一括確定。独立停止だけで通常操作は許さない。 */
static void admission(void)
{
    for (unsigned flags = 0; flags <= ALL; ++flags) {
        Session s;
        power_on(&s, false);
        Fixture *f = &s.bench.f;
        report(&s, flags);
        if (flags & STOP)
            assert(observe(&s, SYNC_ROTATION_STOPPED) == SYNC_ROTATION_INITIAL_STOPPED);
        SyncPlatform p = f->sync.platform;
        uint32_t key = p.enter(p.context);
        assert(!engine_sync_service_rotation_allows_locked(&f->sync, 0));
        p.leave(p.context, key);
        assert(ecu_maps_begin(&f->store, ready.permit) == (flags == ALL));
        if (flags != ALL) {
            assert(!ecu_maps_active(&f->store));
            continue;
        }
        assert(ecu_maps_stage(&f->store, ready.permit, ECU_MAP_VE, ve, 8));
        assert(ecu_maps_stage(&f->store, ready.permit, ECU_MAP_LAMBDA, lambda, 11));
        assert(ecu_maps_stage(&f->store, ready.permit, ECU_MAP_IGNITION, spark, 8));
        assert(ecu_maps_commit(&f->store, ready.permit));
        assert(ecu_maps_active(&f->store)[ECU_MAP_VE].values[3] == 40);
    }
}

enum Fault { NONE, EXIT_MODE, RELEASE, EARLY_NE, LOSS, MOVE, UNKNOWN, EXPIRE, STALE,
             RESTART, CLOCK, OLD_BOOT, OLD_GENERATION, FAULTS };

static void interrupt_edit(Session *s, enum Fault fault)
{
    Fixture *f = &s->bench.f;
    switch (fault) {
    case NONE:
        report(s, ALL);
        assert(observe(s, SYNC_ROTATION_STOPPED) == SYNC_ROTATION_INITIAL_STOPPED);
        break;
    case EXIT_MODE:
    case RELEASE:
        report(s, ALL ^ (fault == RELEASE ? INHIBIT : MODE));
        report(s, ALL); /* 操作前に復帰しても旧作業を確定しない。 */
        break;
    case EARLY_NE: engine_sync_service_push_isr(&f->sync, f->tick, false, false); break;
    case LOSS: engine_sync_service_loss_isr(&f->sync); break;
    case MOVE:
        assert(observe(s, SYNC_ROTATION_MOVING) == SYNC_ROTATION_MOVING);
        assert(observe(s, SYNC_ROTATION_STOPPED) == SYNC_ROTATION_UNKNOWN);
        break;
    case UNKNOWN:
        assert(observe(s, SYNC_ROTATION_UNKNOWN) == SYNC_ROTATION_UNKNOWN);
        assert(observe(s, SYNC_ROTATION_STOPPED) == SYNC_ROTATION_INITIAL_STOPPED);
        break;
    case EXPIRE: f->tick += 100; break;
    case STALE:
        /* 許可報告だけを更新し、独立停止の期限ちょうどで再確認する。 */
        for (unsigned i = 0; i < 20; ++i) {
            f->tick += 49;
            report(s, ALL);
        }
        break;
    case RESTART: assert(ecu_maps_restart_interlock(&f->store) == 2); break;
    case CLOCK: s->ref += 10; break;
    case OLD_BOOT:
    case OLD_GENERATION: {
        EcuInterlockSample sample = {ready.permit, true, ++f->tick, ++s->sequence};
        assert(!ecu_maps_report_service(&f->store, fault == OLD_BOOT ? 2 : 1,
                                        fault == OLD_GENERATION ? 2 : 1, sample, true));
        break;
    }
    default: assert(false);
    }
}

/* RAM確定直前と模擬保存の各ステップ直前に失効させ、再起動後の世代も照合。 */
static void invalidation(void)
{
    for (unsigned step = 0; step <= STEPS; ++step) {
        for (enum Fault fault = NONE; fault < FAULTS; ++fault) {
            Session s;
            initial(&s, true);
            Bench *b = &s.bench;
            Fixture *f = &b->f;
            float old[WORDS];
            memcpy(old, active(f), PAGE);
            if (!step) {
                assert(query_id(f, 1) && begin(f, context(1)) && patch(f, 1, 88));
                uint8_t page[PAGE];
                read_page(f, 1, page);
                interrupt_edit(&s, fault);
                assert(ts_edit_apply(&f->edit, context(1), page, PAGE) == (fault == NONE));
            } else {
                start_revision(b, 1, 88);
                steps(b, 1, step-1);
                interrupt_edit(&s, fault);
                if (fault == NONE) {
                    for (unsigned i = step; i < STEPS; ++i)
                        assert(ts_burn_step(&b->burn, context(1), true) == TS_BURN_PENDING);
                    assert(ts_burn_step(&b->burn, context(1), true) == TS_BURN_SAVED);
                } else assert(ts_burn_step(&b->burn, context(1), true) == TS_BURN_FAILED);
            }
            assert(!f->store.editing);
            if (fault == NONE) assert(active(f)[7] == 88);
            else assert(!memcmp(active(f), old, PAGE));
            if (step && fault == NONE) boot(b, 2, active(f));
            else boot(b, 1, old);
        }
    }
}

static void boundaries(void)
{
    Session s;
    Fixture *f = &s.bench.f;
    for (unsigned loss = 0; loss < 2; ++loss) {
        initial(&s, true);
        assert(ecu_maps_begin(&f->store, ready.permit));
        float value = 88;
        assert(ecu_maps_patch(&f->store, ready.permit, ECU_MAP_VE, ECU_MAP_CELLS, 3, &value, 1));
        f->interrupt_at = 2; /* 許可照合後、公開直前の排他に入る直前 */
        f->loss = loss;
        assert(!ecu_maps_commit(&f->store, ready.permit));
        assert(!f->interrupt_at && active(f)[7] == 40);
        engine_sync_service_run(&f->sync);
        assert(observe(&s, SYNC_ROTATION_STOPPED) == SYNC_ROTATION_UNKNOWN);
        assert(!ecu_maps_begin(&f->store, ready.permit));
    }
    initial(&s, true);
    interrupt_edit(&s, MOVE);
    report(&s, ALL);
    assert(!ecu_maps_begin(&f->store, ready.permit));

    initial(&s, true);
    assert(ecu_maps_begin(&f->store, ready.permit));
    assert(permit(f, 1, 2)); /* 通常報告に切り替えると整備モードは解除される */
    assert(!ecu_maps_working(&f->store, ready.permit));
    drive(f, 1, 1, 2);
    assert(permit(f, 1, 3));
    assert(ecu_maps_begin(&f->store, ready.permit));
    ecu_maps_abort(&f->store);
}

int main(void)
{
    admission();
    invalidation();
    boundaries();
    puts("ts_initial_setup: all checks passed");
    return 0;
}
