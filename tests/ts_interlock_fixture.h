#ifndef TS_INTERLOCK_FIXTURE_H
#define TS_INTERLOCK_FIXTURE_H

#include "ts_burn_fixture.h"

typedef enum {
    BEGIN, POLL, WRITE, READ, APPLY, BURN, ERASE, HEADER, DATA, CRC, VERIFY, FINISH
} Stage;
static const char *stages[] = {
    "begin", "poll", "write", "read", "apply", "burn", "erase", "header",
    "data", "crc", "verify", "finish"
};

/* 回転中にNEが途絶え、独立監視が新しい時刻・連番で停止を誤報し続ける。 */
static void setup_monitors(Bench *b, bool guarded, uint32_t valid_ticks, uint32_t origin,
                           const EcuInterlockClock *clock)
{
    setup(b);
    save(b, 0);
    Fixture *f = &b->f;
    init(f);
    f->tick = origin;
    SyncPlatform platform = {enter,leave,now,f};
    assert(engine_sync_service_init_sampled(&f->sync, (SyncConfig){100,2000,3000},
                                             platform, (SyncChecks){0}, 1000));
    if (clock)
        assert(ecu_maps_init_supervised(&f->store, &f->sync, profile.shapes, f->ram, 2 * WORDS,
                                        valid_ticks, *clock));
    else if (valid_ticks)
        assert(ecu_maps_init_timed(&f->store, &f->sync, profile.shapes, f->ram, 2 * WORDS,
                                    valid_ticks));
    else if (guarded)
        assert(ecu_maps_init_guarded(&f->store, &f->sync, profile.shapes, f->ram, 2 * WORDS));
    assert(ts_storage_restore(&b->media, &f->store) == 1);
    for (unsigned i = 0; i < 2; ++i) {
        f->tick += 1000;
        engine_sync_service_push_isr(&f->sync, f->tick, false, false);
        engine_sync_service_run(&f->sync);
    }
    SyncRotationSample moving = {SYNC_ROTATION_MOVING, f->tick, 1};
    assert(engine_sync_service_report_sample(&f->sync, moving) == SYNC_ROTATION_MOVING);
    for (unsigned i = 0; i < 6; ++i) {
        f->tick += 500;
        engine_sync_service_run(&f->sync);
    }
    for (unsigned seq = 2; seq <= 4; ++seq) {
        f->tick += 100;
        SyncRotationSample stopped = {SYNC_ROTATION_STOPPED, f->tick, seq};
        assert(engine_sync_service_report_sample(&f->sync, stopped) == SYNC_ROTATION_STOPPED);
    }
    if (guarded) assert(!begin(f, ready)); /* 初回の外部報告前 */
}

static inline void setup_false_stop(Bench *b, bool guarded, uint32_t valid_ticks, uint32_t origin)
{
    setup_monitors(b, guarded, valid_ticks, origin, NULL);
}

static void prepare_stage(Bench *b, Stage stage, uint8_t *page)
{
    Fixture *f = &b->f;
    if (stage != BEGIN) prepare(b, 1);
    if (stage >= APPLY) read_all(f, page);
    if (stage >= ERASE) {
        assert(ts_burn_begin(&b->burn, &b->media, &f->edit, ready, true, page, PAGE));
        advance_to(b, (TsBurnPhase)(TS_BURN_ERASE + stage - ERASE));
        if (stage == DATA) { /* 途中まで書いた記録を残す */
            for (unsigned i = 0; i < WORDS / 2; ++i)
                assert(ts_burn_step(&b->burn, ready, true) == TS_BURN_PENDING);
        }
    }
}

static bool operate(Bench *b, Stage stage, uint8_t *page, TsEditContext ctx, bool inhibited)
{
    Fixture *f = &b->f;
    bool accepted;
    const float cell = 77;
    const uint8_t request[] = {'M','1',0,0,0,4};
    switch (stage) {
    case BEGIN: accepted = begin(f, ctx); break;
    case POLL: accepted = ts_edit_poll(&f->edit, ctx); break;
    case WRITE:
        accepted = ts_edit_write(&f->edit, ctx, ECU_MAP_VE, ECU_MAP_CELLS, 3, &cell, 1);
        break;
    case READ:
        accepted = ts_edit_read(&f->edit, ctx, request, sizeof request, page, 4) == 4;
        break;
    case APPLY: accepted = ts_edit_apply(&f->edit, ctx, page, PAGE); break;
    case BURN:
        accepted = ts_burn_begin(&b->burn, &b->media, &f->edit, ctx, inhibited, page, PAGE);
        break;
    default:
        accepted = ts_burn_step(&b->burn, ctx, inhibited) != TS_BURN_FAILED;
        break;
    }
    return accepted;
}

#endif
