#ifndef TS_POWER_FIXTURE_H
#define TS_POWER_FIXTURE_H

#include "ts_burn_fixture.h"

/* 論理消去、ヘッダ、全要素、CRC、照合、完了印。各ステップの境界で電源断。 */
enum { STEPS = WORDS + 5 };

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

#endif
