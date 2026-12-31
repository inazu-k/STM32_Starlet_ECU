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
static const TsEditContext ready = {{true,true,true}, 0, true, true};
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
    bool loss;
} Fixture;

static uint32_t enter(void *context)
{
    Fixture *f = context;
    if (f->interrupt_at && --f->interrupt_at == 0) {
        if (f->loss) engine_sync_service_loss_isr(&f->sync);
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

static void init(Fixture *f)
{
    *f = (Fixture){0};
    assert(engine_sync_service_init(&f->sync, (SyncConfig){100, 2000, 3000},
                                    (SyncPlatform){enter, leave, now, f}));
    assert(ecu_maps_init(&f->store, &f->sync, profile.shapes, f->ram, 54));
    assert(ts_readout_init(&f->reader, &profile, f->page, PAGE));
    identify(f);
}

static void stop(Fixture *f)
{
    engine_sync_service_push_isr(&f->sync, f->tick, true, false);
    f->tick += 1000;
    engine_sync_service_push_isr(&f->sync, f->tick, false, false);
    engine_sync_service_run(&f->sync);
    f->tick += 3000;
    engine_sync_service_run(&f->sync);
}

static void load(Fixture *f)
{
    init(f);
    stop(f);
    assert(ecu_maps_begin(&f->store, ready.permit));
    assert(ecu_maps_stage(&f->store, ready.permit, ECU_MAP_VE, ve, 8));
    assert(ecu_maps_stage(&f->store, ready.permit, ECU_MAP_LAMBDA, lambda, 11));
    assert(ecu_maps_stage(&f->store, ready.permit, ECU_MAP_IGNITION, spark, 8));
    assert(ecu_maps_commit(&f->store, ready.permit));
}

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

static void partial_and_cancel(void)
{
    Fixture f;
    load(&f);
    const EcuTable2 *old = ecu_maps_active(&f.store);
    assert(begin(&f, ready));
    assert(!begin(&f, ready));
    uint8_t initial[PAGE], expected[PAGE], result[PAGE];
    read_all(&f, initial);
    memcpy(expected, initial, PAGE);
    modify(&f);
    modify(&f); /* 同値再送 */
    assert(ts_edit_changes(&f.edit) == 1U);
    assert(ts_edit_write(&f.edit, ready, ECU_MAP_VE, ECU_MAP_CELLS, 3, ve + 7, 1));
    assert(!ts_edit_changes(&f.edit));
    modify(&f);
    ts_edit_cancel(&f.edit);
    ts_edit_cancel(&f.edit);
    unchanged(&f);
    assert(!begin(&f, ready));
    identify(&f);
    assert(begin(&f, ready));
    read_all(&f, result);
    assert(!memcmp(result, initial, PAGE));

    const float rpm[] = {250, 350}, pressure = 50, angle = -4;
    modify(&f);
    assert(ts_edit_write(&f.edit, ready, ECU_MAP_LAMBDA, ECU_MAP_X, 0, rpm, 2));
    assert(ts_edit_write(&f.edit, ready, ECU_MAP_LAMBDA, ECU_MAP_Y, 0, &pressure, 1));
    assert(ts_edit_write(&f.edit, ready, ECU_MAP_IGNITION, ECU_MAP_CELLS, 0, &angle, 1));
    assert(ts_edit_changes(&f.edit) == 7U);
    assert(ecu_maps_active(&f.store) == old && old[0].values[3] == 40);
    /* 試験定義の独立軸と負の点火進角を含む期待値。 */
    memcpy(expected + 28, (uint8_t[]){0x42,0x80,0,0, 0x43,0x7a,0,0, 0x43,0xaf,0,0}, 12);
    memcpy(expected + 44, (uint8_t[]){0x42,0x48,0,0}, 4);
    memcpy(expected + 92, (uint8_t[]){0xc0,0x80,0,0}, 4);
    read_all(&f, result);
    assert(!memcmp(result, expected, PAGE));
    assert(ts_edit_apply(&f.edit, ready, expected, PAGE));
    assert(!ts_edit_apply(&f.edit, ready, expected, PAGE));
    const EcuTable2 *active = ecu_maps_active(&f.store);
    assert(active != old && active[0].values[3] == 64 && active[0].x[0] == 100);
    assert(active[1].x[1] == 350 && active[1].y[0] == 50 && active[2].values[0] == -4);
    assert(!f.reader.identified && !ts_edit_changes(&f.edit));
}

static void invalid_edits(void)
{
    struct Bad { EcuMapKind map; EcuMapPart part; size_t first, count; float value; };
    const struct Bad invalid[] = {
        {ECU_MAP_COUNT, ECU_MAP_X, 0, 1, 1}, {ECU_MAP_VE, (EcuMapPart)-1, 0, 1, 0},
        {ECU_MAP_VE, ECU_MAP_X, SIZE_MAX, 1, 100}, {ECU_MAP_VE, ECU_MAP_Y, 1, SIZE_MAX, 100},
        {ECU_MAP_VE, ECU_MAP_X, 0, 0, 1}, {ECU_MAP_VE, ECU_MAP_X, 0, 1, 400},
        {ECU_MAP_VE, ECU_MAP_Y, 1, 1, 19}, {ECU_MAP_VE, ECU_MAP_CELLS, 0, 1, -1},
        {ECU_MAP_LAMBDA, ECU_MAP_CELLS, 5, 1, 0}, {ECU_MAP_IGNITION, ECU_MAP_CELLS, 0, 1, NAN}
    };
    Fixture f;
    load(&f);
    for (size_t i = 0; i < sizeof invalid / sizeof *invalid; ++i) {
        struct Bad b = invalid[i];
        identify(&f);
        assert(begin(&f, ready));
        modify(&f);
        assert(!ts_edit_write(&f.edit, ready, b.map, b.part, b.first, &b.value, b.count));
        unchanged(&f);
    }
}

static void admission(void)
{
    Fixture f;
    load(&f);
    TsEditContext bad = ready;
    bad.compatible = false;
    assert(!begin(&f, bad));
    bad = ready;
    bad.permit.outputs_off = false;
    assert(!begin(&f, bad));
    assert(!ts_edit_begin(&f.edit, &f.store, &f.reader, ready, 0));
    ts_readout_reset(&f.reader);
    assert(!begin(&f, ready));
    TsReadProfile wrong = profile;
    wrong.shapes[1] = (EcuMapShape){2,3}; /* 総容量は同じ */
    assert(ts_readout_init(&f.reader, &wrong, f.page, PAGE));
    identify(&f);
    assert(!begin(&f, ready) && !f.store.editing);
    load(&f);
    engine_sync_service_push_isr(&f.sync, f.tick, true, false);
    assert(!begin(&f, ready));
    engine_sync_service_run(&f.sync);
    assert(!begin(&f, ready));
    load(&f);
    assert(begin(&f, ready));
    modify(&f);
    const uint8_t bad_page[] = {'M','2',0,0,0,1};
    uint8_t reply;
    assert(!ts_edit_read(&f.edit, ready, bad_page, sizeof bad_page, &reply, 1));
    unchanged(&f);
}

static void interrupted(void)
{
    Fixture f;
    init(&f);
    assert(!begin(&f, ready)); /* 起動直後 */
    stop(&f);
    assert(!begin(&f, ready)); /* 初回一括設定は別途必要 */
    for (unsigned i = 0; i < 9; ++i) {
        load(&f);
        TsEditContext ctx = ready;
        assert(begin(&f, ready));
        modify(&f);
        switch (i) {
        case 0: ctx.link_ok = false; break;
        case 1: ctx.compatible = false; break;
        case 2: ctx.permit.monitoring_ok = false; break;
        case 3: ctx.permit.outputs_off = false; break;
        case 4: ctx.permit.reservations_clear = false; break;
        case 5: engine_sync_service_push_isr(&f.sync, f.tick, false, false); break;
        case 6: engine_sync_service_loss_isr(&f.sync); break;
        case 7: stop(&f); break; /* 再始動して再停止 */
        case 8: ts_readout_reset(&f.reader); break;
        }
        assert(!ts_edit_poll(&f.edit, ctx));
        unchanged(&f);
        assert(!begin(&f, ctx));
    }
    load(&f);
    TsEditContext ctx = ready;
    ctx.now_ms = UINT32_MAX - 50;
    assert(begin(&f, ctx));
    ctx.now_ms += IDLE_MS - 1;
    assert(ts_edit_poll(&f.edit, ctx));
    ++ctx.now_ms;
    assert(!ts_edit_poll(&f.edit, ctx));
    unchanged(&f);
    identify(&f);
    assert(begin(&f, ready));
    modify(&f);
    uint8_t reply[32];
    assert(ts_edit_read(&f.edit, ready, query, sizeof query, reply, sizeof reply));
    assert(!f.store.editing && f.reader.identified && !f.reader.captured);
    assert(ecu_maps_active(&f.store)[0].values[3] == 40);
}

static void rejected_apply(void)
{
    for (unsigned i = 0; i < 7; ++i) {
        Fixture f;
        load(&f);
        assert(begin(&f, ready));
        modify(&f);
        uint8_t expected[PAGE] = {0};
        if (i == 0) {
            /* 先頭を重複し、中央を読み飛ばしても全体の読戻しとは扱わない。 */
            for (int j = 0; j < 4; ++j) read_chunk(&f, 0, 32, expected);
            read_chunk(&f, 100, 8, expected);
            memcpy(expected, f.page, PAGE);
        } else {
            read_all(&f, expected);
        }
        if (i == 1) expected[PAGE - 1] ^= 1;
        if (i == 2) modify(&f); /* 変更後は再読出しが必要 */
        if (i == 6) {
            /* 読戻し後のRAM変化を模擬。値自体は基本検証に通る。 */
            f.ram[(1U - f.store.active) * f.store.bank_size + 7] = 65;
        }
        if (i == 4 || i == 5) {
            f.loss = i == 5;
            f.interrupt_at = 3; /* 監視とcommit再検査後の面切替直前 */
        }
        assert(!ts_edit_apply(&f.edit, ready, expected, i == 3 ? PAGE - 1 : PAGE));
        assert(!f.interrupt_at);
        unchanged(&f);
    }
}

int main(void)
{
    partial_and_cancel();
    invalid_edits();
    admission();
    interrupted();
    rejected_apply();
    puts("ts_edit: all checks passed");
    return 0;
}
