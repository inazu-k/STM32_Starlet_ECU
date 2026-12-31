#include "ts_burn.h"
#include "ts_edit_fixture.h"

enum { WORDS = PAGE / sizeof(float) };

typedef struct {
    Fixture f;
    TsStorage media;
    float slots[2][WORDS];
    TsBurn burn;
} Bench;

static void setup(Bench *b)
{
    *b = (Bench){0};
    load(&b->f);
    b->media = (TsStorage){.version = 1, .values = {b->slots[0], b->slots[1]},
                           .capacity = {WORDS, WORDS}};
}

static const float *active(const Fixture *f)
{
    return f->store.ram + f->store.active * WORDS;
}

/* 電源断前のRAMや処理状態は引き継がず、記録だけを使って起動する。 */
static void boot(const Bench *b, uint32_t generation, const float *expected)
{
    Fixture reboot;
    init(&reboot);
    assert(ts_storage_restore(&b->media, &reboot.store) == generation);
    if (generation) {
        assert(ecu_maps_active(&reboot.store));
        assert(!memcmp(active(&reboot), expected, PAGE));
        assert(!begin(&reboot, ready)); /* 復元は停止確認を代替しない */
        assert(!ts_storage_restore(&b->media, &reboot.store));
    } else {
        assert(!ecu_maps_active(&reboot.store));
    }
}

static void prepare(Bench *b, unsigned revision)
{
    Fixture *f = &b->f;
    identify(f);
    assert(begin(f, ready));
    if (revision) {
        modify(f);
        float rpm = 200 + 10 * revision;
        float angle = -(float)(revision + 2);
        assert(ts_edit_write(&f->edit, ready, ECU_MAP_LAMBDA, ECU_MAP_X, 0, &rpm, 1));
        assert(ts_edit_write(&f->edit, ready, ECU_MAP_IGNITION, ECU_MAP_CELLS, 0, &angle, 1));
    }
}

static bool start(Bench *b)
{
    Fixture *f = &b->f;
    uint8_t expected[PAGE];
    read_all(f, expected);
    return ts_burn_begin(&b->burn, &b->media, &f->edit, ready, true, expected, PAGE);
}

static void advance_to(Bench *b, TsBurnPhase phase)
{
    for (unsigned i = 0; b->burn.phase != phase; ++i) {
        assert(i < WORDS + 5);
        assert(ts_burn_step(&b->burn, ready, true) == TS_BURN_PENDING);
    }
}

static void save(Bench *b, unsigned revision)
{
    prepare(b, revision);
    assert(start(b));
    advance_to(b, TS_BURN_FINISH);
    assert(ts_burn_step(&b->burn, ready, true) == TS_BURN_SAVED);
}

/* 周期棄却からの無入力時間が満ちるまで、外部許可が揃っても編集を開始できない。 */
static void rejected_before_stop(void)
{
    Bench b;
    setup(&b);
    Fixture *f = &b.f;
    uint32_t first = f->tick + 1000;
    engine_sync_service_push_isr(&f->sync, first, true, false);
    engine_sync_service_push_isr(&f->sync, first + 2500, false, false);
    f->tick = first + 3000;
    engine_sync_service_run(&f->sync);
    assert(f->sync.core.fault == SYNC_TIMEOUT && !begin(f, ready));
    f->tick = first + 5499;
    engine_sync_service_run(&f->sync);
    assert(!begin(f, ready));
    f->tick++;
    engine_sync_service_run(&f->sync);
    TsEditContext unverified = ready;
    unverified.permit.monitoring_ok = false;
    assert(!begin(f, unverified));
    save(&b, 1);
    boot(&b, 1, active(f));
}

/* 停止期限ちょうどの再始動歯は既にキューから取り出されている。 */
typedef struct { Fixture *fixture; unsigned calls; } Restart;

static void observe_restart(void *context, SyncEventKind kind, uint32_t tick, const EngineSync *core)
{
    Restart *r = context;
    Fixture *f = r->fixture;
    if (kind != SYNC_EVENT_STOP) return;
    assert(tick == f->tick && !core->have_ne && !f->sync.count);
    assert(core->last_stop.evidence == SYNC_STOP_NO_EDGE);
    assert(!begin(f, ready));
    ++r->calls;
}

static void same_tick_restart(void)
{
    Fixture f;
    load(&f);
    Restart r = {&f, 0};
    engine_sync_service_push_isr(&f.sync, f.tick + 1000, true, false);
    f.tick += 4000;
    engine_sync_service_push_isr(&f.sync, f.tick, false, false);
    engine_sync_service_run_observed(&f.sync, observe_restart, &r);
    assert(r.calls == 1 && f.sync.core.have_ne && !begin(&f, ready));
}

static void power_cuts(void)
{
    Bench b;
    setup(&b);
    boot(&b, 0, NULL);
    for (unsigned revision = 0; revision < 3; ++revision) {
        float old[WORDS], next[WORDS];
        memcpy(old, active(&b.f), PAGE);
        prepare(&b, revision);
        memcpy(next, b.f.ram + (1U - b.f.store.active) * WORDS, PAGE);
        assert(start(&b));
        assert(!b.f.edit.store && b.burn.target == revision % 2);
        /* 初回、別面への更新、旧面の再利用の全境界で旧世代を復元する。 */
        for (unsigned n = 0; n < WORDS + 5; ++n) {
            assert(!memcmp(active(&b.f), old, PAGE));
            boot(&b, revision, old);
            TsBurnResult result = ts_burn_step(&b.burn, ready, true);
            assert(result == (n == WORDS + 4 ? TS_BURN_SAVED : TS_BURN_PENDING));
        }
        assert(!memcmp(active(&b.f), next, PAGE));
        boot(&b, revision + 1, next);
        assert(!b.f.reader.identified && !b.f.store.editing);
        if (!revision) {
            /* Python zlib.crc32(struct.pack('<9I27f', ...)) の独立した参照値。 */
            assert(b.media.record[0].crc32 == UINT32_C(0xcb55e7b2));
        }
    }
    /* 保存成功後の応答消失と再送。世代もデータも変化しない。 */
    TsRecord before[2];
    memcpy(before, b.media.record, sizeof before);
    prepare(&b, 2);
    assert(start(&b) && b.burn.reuse);
    assert(ts_burn_step(&b.burn, ready, true) == TS_BURN_SAVED);
    assert(!memcmp(before, b.media.record, sizeof before));
    boot(&b, 3, active(&b.f));
}

static void invalid_records(void)
{
    Bench b;
    setup(&b);
    save(&b, 0);
    float old[WORDS];
    memcpy(old, active(&b.f), PAGE);
    save(&b, 1);
    TsRecord *r = &b.media.record[1], good = *r;
    for (int i = 0; i < 7; ++i) {
        *r = good;
        switch (i) {
        case 0: r->marker ^= 1; break;
        case 1: r->version++; break;
        case 2: r->generation++; break;
        case 3: r->words = UINT32_MAX; break;
        case 4: r->nx[0] = UINT32_MAX; break;
        case 5: r->ny[1]++; break;
        case 6: r->crc32 ^= 1; break;
        }
        boot(&b, 1, old);
    }
    *r = good;
    b.slots[1][WORDS-1] = 10;
    boot(&b, 1, old);
    memcpy(b.slots[1], old, PAGE);
    b.slots[1][13] = 0; /* 正しいCRCを持つ不正な目標λ */
    r->crc32 = UINT32_C(0x171489a8);
    boot(&b, 1, old);
    b.media.record[0].marker = 0;
    boot(&b, 0, NULL);
    setup(&b);
    save(&b, 0);
    b.media.version = 2;
    boot(&b, 0, NULL);
    b.media.version = 1;
    b.media.record[1] = b.media.record[0];
    memcpy(b.slots[1], b.slots[0], PAGE);
    boot(&b, 0, NULL); /* 同世代が2件 */
    prepare(&b, 1);
    assert(!start(&b));
    b.media.record[1].marker = 0;
    b.media.record[0].generation = UINT32_MAX;
    b.media.record[0].crc32 = UINT32_C(0x9705070a);
    boot(&b, UINT32_MAX, old);
    prepare(&b, 1);
    assert(!start(&b)); /* 世代を周回させない */
    boot(&b, UINT32_MAX, old);
}

static void interrupted_save(void)
{
    for (unsigned fault = 0; fault < 13; ++fault) {
        Bench b;
        setup(&b);
        save(&b, 0);
        prepare(&b, 1);
        assert(start(&b));
        advance_to(&b, fault < 6 ? TS_BURN_DATA : TS_BURN_FINISH);
        TsEditContext ctx = ready;
        bool inhibit = true;
        Fixture *f = &b.f;
        switch (fault) {
        case 0: inhibit = false; break;
        case 1: ctx.link_ok = false; break;
        case 2: ctx.permit.outputs_off = false; break;
        case 3: ctx.now_ms = IDLE_MS; break;
        case 4: stop(f); break;
        case 5: ts_burn_cancel(&b.burn); break;
        case 6: b.slots[1][7] = 65; break;
        case 7: b.media.record[1].generation++; break;
        case 8: f->ram[(1U - f->store.active) * WORDS + 7] = 65; break;
        case 9: engine_sync_service_push_isr(&f->sync, f->tick, true, false); break;
        case 10: engine_sync_service_loss_isr(&f->sync); break;
        case 11: case 12:
            f->loss = fault == 12;
            f->interrupt_at = 3; /* 確定の最終排他直前 */
            break;
        }
        assert(ts_burn_step(&b.burn, ctx, inhibit) == TS_BURN_FAILED);
        assert(!f->interrupt_at && !b.media.record[1].marker);
        unchanged(f);
        boot(&b, 1, active(f));
    }
}

static void restart_after_cut(void)
{
    Bench b;
    setup(&b);
    save(&b, 0);
    save(&b, 1);
    prepare(&b, 2);
    assert(start(&b));
    advance_to(&b, TS_BURN_CRC);
    assert(!ts_burn_begin(&b.burn, &b.media, &b.f.edit, ready, true, NULL, 0));
    assert(b.burn.phase == TS_BURN_CRC);

    /* 未完了面を残して電源断。復元後に再び停止を確認し、同じ面へ再保存。 */
    b.burn = (TsBurn){0};
    init(&b.f);
    assert(ts_storage_restore(&b.media, &b.f.store) == 2);
    assert(!begin(&b.f, ready));
    stop(&b.f);
    save(&b, 2);
    assert(b.media.record[0].generation == 3);
    boot(&b, 3, active(&b.f));

    /* 内容を変更した後、CRC記録前に書込み異常を挿入。検証段階で拒否。 */
    prepare(&b, 3);
    assert(start(&b));
    advance_to(&b, TS_BURN_CRC);
    b.slots[1][0] = 101;
    assert(ts_burn_step(&b.burn, ready, true) == TS_BURN_PENDING);
    assert(ts_burn_step(&b.burn, ready, true) == TS_BURN_FAILED);
    boot(&b, 3, active(&b.f));
}

static void reject_before_erase(void)
{
    for (unsigned fault = 0; fault < 7; ++fault) {
        Bench b;
        setup(&b);
        prepare(&b, 1);
        uint8_t expected[PAGE] = {0};
        if (fault != 0) read_all(&b.f, expected);
        if (fault == 1) expected[0] ^= 1;
        if (fault == 2) b.media.capacity[1]--;
        if (fault == 3) b.media.values[1] = b.media.values[0] + 1;
        if (fault == 4) b.media.values[0] = b.f.ram;
        if (fault == 5) b.media.version = 0;
        assert(!ts_burn_begin(&b.burn, &b.media, &b.f.edit, ready,
                              fault != 6, expected, PAGE));
        unchanged(&b.f);
        assert(!b.media.record[0].generation && !b.media.record[1].generation);
    }
    Bench b;
    setup(&b);
    save(&b, 0);
    Fixture f;
    init(&f);
    f.interrupt_at = 1;
    assert(!ts_storage_restore(&b.media, &f.store));
    assert(!ecu_maps_active(&f.store));
}

int main(void)
{
    rejected_before_stop();
    same_tick_restart();
    power_cuts();
    invalid_records();
    interrupted_save();
    restart_after_cut();
    reject_before_erase();
    puts("ts_burn: all checks passed");
    return 0;
}
