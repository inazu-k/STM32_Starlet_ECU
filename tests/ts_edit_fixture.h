#ifndef TS_EDIT_FIXTURE_H
#define TS_EDIT_FIXTURE_H

#include "ts_edit.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* ホスト専用。試験用の既存識別・読出し定義を使い、書込み命令は定義しない。 */
static const uint8_t query[] = {'I', 'D'}, prefix[] = {'M', '1'};
static const TsReadProfile profile = {
    .query = query, .query_size = sizeof query,
    .read_prefix = prefix, .prefix_size = sizeof prefix,
    .signature = "Starlet HOST RO 1",
    .shapes = {{2,2}, {3,2}, {2,2}}, .blocking_factor = 32
};
static const float ve[] = {100, 400, 20, 80, 10, 20, 30, 40};
static const float lambda[] = {200, 300, 500, 30, 90, 1, 1.125f, 1.25f, 1.5f, 1.75f, 2};
static const float spark[] = {150, 600, 25, 75, -2, 7, 8, 9};
static const TsEditContext ready = {{true,true,true}, 0, true, true, 0};
enum { PAGE = sizeof ve + sizeof lambda + sizeof spark, IDLE_MS = 100 };

typedef struct {
    EngineSyncService sync;
    EcuMapStore store;
    TsEdit edit;
    TsReadout reader;
    float ram[2 * PAGE / sizeof(float)];
    uint8_t page[PAGE];
    uint32_t tick;
    unsigned interrupt_at;
    void (*interrupt)(void *context);
    bool loss;
} Fixture;

static uint32_t enter(void *context)
{
    Fixture *f = context;
    if (f->interrupt_at && --f->interrupt_at == 0) {
        if (f->interrupt) f->interrupt(context);
        else if (f->loss) engine_sync_service_loss_isr(&f->sync);
        else engine_sync_service_push_isr(&f->sync, f->tick, false, false);
    }
    return 0;
}
static void leave(void *context, uint32_t key) { (void)context; (void)key; }
static uint32_t now(void *context) { return ((Fixture *)context)->tick; }

static void identify(Fixture *f)
{
    uint8_t reply[32];
    assert(ts_readout_reply(&f->reader, &f->store, query, sizeof query,
                            reply, sizeof reply) == strlen(profile.signature));
}

static void init_with_monitor(Fixture *f, uint32_t valid_ticks)
{
    *f = (Fixture){0};
    SyncConfig config = {100, 2000, 3000};
    SyncPlatform platform = {enter, leave, now, f};
    if (valid_ticks)
        assert(engine_sync_service_init_monitored(&f->sync, config, platform, (SyncChecks){0},
                                                  valid_ticks));
    else
        assert(engine_sync_service_init(&f->sync, config, platform));
    assert(ecu_maps_init(&f->store, &f->sync, profile.shapes, f->ram, 54));
    assert(ts_readout_init(&f->reader, &profile, f->page, PAGE));
    identify(f);
}

static inline void init(Fixture *f) { init_with_monitor(f, 0); }

static void stop(Fixture *f)
{
    engine_sync_service_push_isr(&f->sync, f->tick, true, false);
    f->tick += 1000;
    engine_sync_service_push_isr(&f->sync, f->tick, false, false);
    engine_sync_service_run(&f->sync);
    f->tick += 3000;
    engine_sync_service_run(&f->sync);
}

static void load_with_monitor(Fixture *f, uint32_t valid_ticks)
{
    init_with_monitor(f, valid_ticks);
    stop(f);
    if (valid_ticks) engine_sync_service_report_rotation(&f->sync, SYNC_ROTATION_STOPPED);
    assert(ecu_maps_begin(&f->store, ready.permit));
    assert(ecu_maps_stage(&f->store, ready.permit, ECU_MAP_VE, ve, 8));
    assert(ecu_maps_stage(&f->store, ready.permit, ECU_MAP_LAMBDA, lambda, 11));
    assert(ecu_maps_stage(&f->store, ready.permit, ECU_MAP_IGNITION, spark, 8));
    assert(ecu_maps_commit(&f->store, ready.permit));
}

static inline void load(Fixture *f) { load_with_monitor(f, 0); }

static bool begin(Fixture *f, TsEditContext ctx)
{
    return ts_edit_begin(&f->edit, &f->store, &f->reader, ctx, IDLE_MS);
}

static void modify(Fixture *f)
{
    const float value = 64;
    assert(ts_edit_write(&f->edit, ready, ECU_MAP_VE, ECU_MAP_CELLS, 3, &value, 1));
}

static void read_chunk(Fixture *f, unsigned offset, unsigned n, uint8_t *out)
{
    const uint8_t request[] = {'M','1',0,(uint8_t)offset,0,(uint8_t)n};
    assert(ts_edit_read(&f->edit, ready, request, sizeof request, out + offset, n) == n);
}

static void read_all(Fixture *f, uint8_t *out)
{
    for (unsigned i = 0; i < PAGE; i += 7)
        read_chunk(f, i, PAGE - i < 7 ? PAGE - i : 7, out);
}

static void unchanged(Fixture *f)
{
    assert(!f->store.editing && !ts_edit_changes(&f->edit));
    assert(!f->reader.captured && !f->reader.identified);
    const EcuTable2 *active = ecu_maps_active(&f->store);
    assert(active[0].values[3] == 40 && active[1].x[0] == 200 && active[2].values[0] == -2);
}

#endif
