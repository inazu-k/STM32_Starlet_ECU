#include "ecu_maps.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#define LENGTH(a) (sizeof(a) / sizeof((a)[0]))

/* 寸法・軸・値はすべて試験用。VEと目標λは軸点数も異なる。 */
static const EcuMapShape shapes[ECU_MAP_COUNT] = {{2,2}, {3,2}, {2,1}};
static const float ve[] = {100, 400, 20, 80, 10, 20, 30, 40};
static const float lambda[] = {200, 300, 500, 30, 90, 1, 2, 3, 4, 5, 6};
static const float spark[] = {100, 600, 50, -2, 7};
static const EcuMapPermit ready = {true, true, true};

typedef struct {
    EngineSyncService sync;
    EcuMapStore store;
    float ram[2 * (LENGTH(ve) + LENGTH(lambda) + LENGTH(spark))];
    uint32_t tick;
    bool masked;
    unsigned interrupt_at;
    bool lose;
} Fixture;

static uint32_t enter(void *context)
{
    Fixture *f = context;
    assert(!f->masked);
    /* commitの最終排他直前に割り込みを挿入する。 */
    if (f->interrupt_at && --f->interrupt_at == 0) {
        if (f->lose) engine_sync_service_loss_isr(&f->sync);
        else engine_sync_service_push_isr(&f->sync, f->tick, false, false);
    }
    f->masked = true;
    return 0;
}

static void leave(void *context, uint32_t key)
{
    Fixture *f = context;
    assert(f->masked && key == 0);
    f->masked = false;
}

static uint32_t now(void *context)
{
    return ((Fixture *)context)->tick;
}

static void init(Fixture *f)
{
    *f = (Fixture){0};
    assert(engine_sync_service_init(&f->sync, (SyncConfig){100, 2000, 3000},
                                    (SyncPlatform){enter, leave, now, f}));
    assert(ecu_maps_init(&f->store, &f->sync, shapes, f->ram, LENGTH(f->ram)));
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
    EcuMapStore *s = &f->store;
    assert(ecu_maps_begin(s, ready));
    assert(ecu_maps_stage(s, ready, ECU_MAP_VE, ve, LENGTH(ve)));
    assert(ecu_maps_stage(s, ready, ECU_MAP_LAMBDA, lambda, LENGTH(lambda)));
    assert(ecu_maps_stage(s, ready, ECU_MAP_IGNITION, spark, LENGTH(spark)));
    assert(ecu_maps_commit(s, ready));
}

static void dimensions(void)
{
    Fixture f;
    init(&f);
    EcuMapStore *s = &f.store;
    assert(!ecu_maps_init(s, &f.sync, shapes, f.ram, LENGTH(f.ram) - 1));
    assert(!ecu_maps_begin(s, ready));
    EcuMapShape bad[ECU_MAP_COUNT] = {{2,2}, {SIZE_MAX,2}, {2,1}};
    assert(!ecu_maps_init(s, &f.sync, bad, f.ram, LENGTH(f.ram)));
    bad[1] = (EcuMapShape){3, 0};
    assert(!ecu_maps_init(s, &f.sync, bad, f.ram, LENGTH(f.ram)));
    init(&f);
    stop(&f);
    assert(ecu_maps_begin(s, ready));
    assert(ecu_maps_stage(s, ready, ECU_MAP_VE, ve, LENGTH(ve)));
    assert(!ecu_maps_preview(s, ready, ECU_MAP_LAMBDA));
    assert(!ecu_maps_commit(s, ready)); /* 初回は全表必須 */
    assert(!ecu_maps_active(s));
    assert(ecu_maps_begin(s, ready));
    assert(!ecu_maps_stage(s, ready, ECU_MAP_VE, ve, LENGTH(ve) - 1));
    assert(!ecu_maps_stage(s, ready, ECU_MAP_VE, ve, LENGTH(ve)));
    assert(ecu_maps_begin(s, ready));
    assert(!ecu_maps_stage(s, ready, (EcuMapKind)-1, ve, LENGTH(ve)));
    assert(ecu_maps_begin(s, ready));
    assert(!ecu_maps_stage(s, ready, ECU_MAP_VE, ve, SIZE_MAX));
    assert(!ecu_maps_active(s));
}

static void isolation(void)
{
    Fixture f;
    load(&f);
    EcuMapStore *s = &f.store;
    const EcuTable2 *old = ecu_maps_active(s);
    assert(old && old[ECU_MAP_VE].values[3] == 40);
    float edit[LENGTH(ve)];
    memcpy(edit, ve, sizeof edit);
    edit[0] = 150;
    edit[7] = 75;
    assert(ecu_maps_begin(s, ready));
    assert(ecu_maps_stage(s, ready, ECU_MAP_VE, edit, LENGTH(edit)));
    edit[7] = NAN;
    const EcuTable2 *preview = ecu_maps_preview(s, ready, ECU_MAP_VE);
    assert(preview && preview->x[0] == 150 && preview->values[3] == 75);
    assert(old[ECU_MAP_VE].x[0] == 100 && old[ECU_MAP_VE].values[3] == 40);
    assert(ecu_maps_active(s) == old && ecu_maps_commit(s, ready));
    const EcuTable2 *active = ecu_maps_active(s);
    assert(active != old && !ecu_maps_preview(s, ready, ECU_MAP_VE));
    assert(active[ECU_MAP_LAMBDA].x[0] == 200 && active[ECU_MAP_LAMBDA].nx == 3);
    assert(active[ECU_MAP_LAMBDA].y[1] == 90 && active[ECU_MAP_LAMBDA].values[5] == 6);
    assert(active[ECU_MAP_IGNITION].values[0] == -2);
    float value;
    assert(ecu_lookup2(active[ECU_MAP_VE], 400, 80, &value) && value == 75);
    assert(ecu_maps_begin(s, ready));
    assert(ecu_maps_stage(s, ready, ECU_MAP_VE, ve, LENGTH(ve)));
    ecu_maps_abort(s);
    assert(!ecu_maps_commit(s, ready) && ecu_maps_active(s) == active);
    /* 取消した面を再利用しても破棄済みの値を復活させない。 */
    assert(ecu_maps_begin(s, ready));
    assert(!ecu_maps_commit(s, ready)); /* 変更なし */
    assert(ecu_maps_begin(s, ready));
    assert(ecu_maps_preview(s, ready, ECU_MAP_VE)->values[3] == 75);
    float ignition[LENGTH(spark)];
    memcpy(ignition, spark, sizeof ignition);
    ignition[3] = -5;
    assert(ecu_maps_stage(s, ready, ECU_MAP_IGNITION, ignition, LENGTH(ignition)));
    assert(ecu_maps_commit(s, ready));
    active = ecu_maps_active(s);
    assert(active[ECU_MAP_VE].values[3] == 75 && active[ECU_MAP_IGNITION].values[0] == -5);
}

static void reject_partial(void)
{
    Fixture f;
    load(&f);
    EcuMapStore *s = &f.store;
    const EcuTable2 *old = ecu_maps_active(s);
    for (unsigned i = 0; i < ECU_MAP_COUNT; ++i) {
        float a[LENGTH(ve)], b[LENGTH(lambda)], c[LENGTH(spark)];
        memcpy(a, ve, sizeof a);
        memcpy(b, lambda, sizeof b);
        memcpy(c, spark, sizeof c);
        a[4] = 55;
        b[5] = 9;
        c[3] = 11;
        if (i == ECU_MAP_VE) a[1] = a[0];
        if (i == ECU_MAP_LAMBDA) b[10] = 0;
        if (i == ECU_MAP_IGNITION) c[4] = NAN;
        assert(ecu_maps_begin(s, ready));
        assert(ecu_maps_stage(s, ready, ECU_MAP_VE, a, LENGTH(a)));
        assert(ecu_maps_stage(s, ready, ECU_MAP_LAMBDA, b, LENGTH(b)));
        assert(ecu_maps_stage(s, ready, ECU_MAP_IGNITION, c, LENGTH(c)));
        assert(!ecu_maps_commit(s, ready));
        assert(ecu_maps_active(s) == old && !s->editing);
        assert(old[0].values[0] == 10 && old[1].values[0] == 1 && old[2].values[0] == -2);
    }
}

static void interlocks(void)
{
    Fixture f;
    init(&f);
    EcuMapStore *s = &f.store;
    assert(!ecu_maps_begin(s, ready)); /* 起動直後 */
    engine_sync_service_push_isr(&f.sync, 0, false, false);
    engine_sync_service_run(&f.sync);
    assert(!ecu_maps_begin(s, ready)); /* 初回歯、まだ回転数なし */
    f.tick = 1000;
    engine_sync_service_push_isr(&f.sync, f.tick, true, true);
    engine_sync_service_run(&f.sync);
    assert(!ecu_maps_begin(s, ready)); /* 周期無効・同期なし */
    load(&f);
    const EcuTable2 *old = ecu_maps_active(s);
    assert(!ecu_maps_begin(s, (EcuMapPermit){false,true,true}));
    assert(!ecu_maps_begin(s, (EcuMapPermit){true,false,true}));
    assert(!ecu_maps_begin(s, (EcuMapPermit){true,true,false}));
    assert(ecu_maps_begin(s, ready));
    assert(!ecu_maps_stage(s, (EcuMapPermit){0}, ECU_MAP_VE, ve, LENGTH(ve)));
    assert(ecu_maps_begin(s, ready));
    assert(ecu_maps_stage(s, ready, ECU_MAP_VE, ve, LENGTH(ve)));
    assert(!ecu_maps_commit(s, (EcuMapPermit){true,false,true}));
    assert(ecu_maps_begin(s, ready));
    assert(ecu_maps_stage(s, ready, ECU_MAP_VE, ve, LENGTH(ve)));
    stop(&f); /* 操作間に再始動して再停止 */
    assert(!ecu_maps_commit(s, ready) && ecu_maps_active(s) == old);
    assert(ecu_maps_begin(s, ready));
    engine_sync_service_push_isr(&f.sync, f.tick, false, false);
    assert(!ecu_maps_preview(s, ready, ECU_MAP_VE) && !s->editing);
    assert(!ecu_maps_begin(s, ready));

    for (unsigned loss = 0; loss < 2; ++loss) {
        load(&f);
        old = ecu_maps_active(s);
        assert(ecu_maps_begin(s, ready));
        assert(ecu_maps_stage(s, ready, ECU_MAP_VE, ve, LENGTH(ve)));
        f.lose = loss != 0;
        f.interrupt_at = 2;
        assert(!ecu_maps_commit(s, ready));
        assert(!f.masked && !f.interrupt_at && !s->editing && ecu_maps_active(s) == old);
    }
}

int main(void)
{
    dimensions();
    isolation();
    reject_partial();
    interlocks();
    puts("ecu_maps: all checks passed");
    return 0;
}
