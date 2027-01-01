#include "ts_boot_fixture.h"

/* 保存要求側の独立した控えを作る。値は既存のホスト用定義だけを使う。 */
static void encode_page(const float *data, bool little, uint8_t *page)
{
    for (unsigned i = 0; i < WORDS; ++i) {
        uint32_t bits;
        memcpy(&bits, data+i, sizeof bits);
        for (unsigned j = 0; j < 4; ++j)
            page[4*i + (little ? j : 3-j)] = (uint8_t)(bits >> (8*j));
    }
}

static void read_range(Fixture *f, uint32_t id, uint8_t *page, unsigned first, unsigned end)
{
    bool little = f->reader.profile->little_endian;
    for (unsigned i = first; i < end; i += 13) {
        unsigned n = end-i < 13 ? end-i : 13;
        uint8_t cmd[] = {'M','1',0,0,0,0};
        cmd[little ? 2 : 3] = (uint8_t)i;
        cmd[little ? 4 : 5] = (uint8_t)n;
        size_t got = f->edit.store ?
            ts_edit_read(&f->edit, context(id), cmd, sizeof cmd, page+i, n) :
            ts_readout_reply_boot(&f->reader, &f->store, id, cmd, sizeof cmd, page+i, n);
        assert(got == n);
    }
}

static void reconnect(Fixture *f, uint32_t id, uint8_t *page)
{
    ts_readout_reset(&f->reader);
    assert(query_id(f, id));
    read_range(f, id, page, 0, PAGE);
}

static TsSaveCheck check(Bench *b, uint32_t id, const uint8_t *expected)
{
    Fixture *f = &b->f;
    uint8_t received[PAGE];
    reconnect(f, id, received);
    TsSaveCheck result = ts_storage_check_saved(&b->media, &f->store, &f->reader,
                                                context(id), received, expected, PAGE);
    assert(!f->reader.identified && !f->reader.captured);
    assert(ts_storage_check_saved(&b->media, &f->store, &f->reader, context(id),
                                  received, expected, PAGE) == TS_SAVE_UNKNOWN);
    return result;
}

static uint32_t restart(Bench *b, Records *records, uint32_t *ref, TsReadProfile *wire,
                        uint32_t generation)
{
    Writer writer = {0};
    Fixture *f = &b->f;
    assert(issue(f, records, &writer) == SYNC_BOOT_READY);
    uint32_t id = f->sync.boot_id;
    assert(restore(b, ref, generation).status == TS_RESTORE_OK);
    assert(ts_readout_init(&f->reader, wire, f->page, PAGE));
    assert(!query_id(f, id-1));
    assert(!ecu_maps_begin(&f->store, ready.permit));
    drive(f, id, id, 1);
    assert(permit(f, id, 0));
    return id;
}

/* 再送時も新しい識別、停止確認、作業値の読戻しを省略しない。 */
static void request(Bench *b, uint32_t id, const float *data, const uint8_t *expected)
{
    Fixture *f = &b->f;
    TsEditContext ctx = context(id);
    assert(query_id(f, id) && begin(f, ctx));
    for (unsigned i = 0; i < ECU_MAP_COUNT; ++i) {
        EcuMapShape shape = profile.shapes[i];
        const float *x = data + f->store.offset[i];
        assert(ts_edit_write(&f->edit, ctx, i, ECU_MAP_X, 0, x, shape.nx));
        assert(ts_edit_write(&f->edit, ctx, i, ECU_MAP_Y, 0, x+shape.nx, shape.ny));
        assert(ts_edit_write(&f->edit, ctx, i, ECU_MAP_CELLS, 0,
                             x+shape.nx+shape.ny, shape.nx*shape.ny));
    }
    uint8_t page[PAGE];
    read_range(f, id, page, 0, PAGE);
    assert(!memcmp(page, expected, PAGE));
    assert(ts_burn_begin(&b->burn, &b->media, &f->edit, ctx, true, expected, PAGE));
}

/* 古い世代2を破損させ、世代1から別の世代2を作る。違いは1要素だけ。 */
static void trial(bool csv, unsigned word, unsigned cut, unsigned target, bool reboot, bool little)
{
    Bench b;
    seed(&b);
    TsReadProfile wire = profile;
    wire.little_endian = little;
    if (!target) {
        TsRecord first = b.media.record[0];
        b.media.record[0] = b.media.record[1];
        b.media.record[1] = first;
        b.media.values[0] = b.slots[1];
        b.media.values[1] = b.slots[0];
    }
    uint8_t old[PAGE], expected[PAGE];
    float desired[WORDS];
    encode_page(b.slots[1], little, old);
    memcpy(desired, b.slots[1], PAGE);
    desired[word] += 0.125f;
    encode_page(desired, little, expected);
    assert(memcmp(old, expected, PAGE));
    b.media.record[target].crc32 ^= 1;

    uint32_t ref;
    Records records = first_boot();
    uint32_t id = restart(&b, &records, &ref, &wire, 1);
    request(&b, id, desired, expected);
    assert(!b.burn.reuse && b.burn.target == target && b.burn.intended.generation == 2);
    steps(&b, id, cut);

    /* 完了応答を参照できない側が、再接続後の内容から判定する。 */
    bool complete = cut == STEPS;
    if (reboot) id = restart(&b, &records, &ref, &wire, complete ? 2 : 1);
    else ts_burn_cancel(&b.burn);
    TsSaveCheck result = check(&b, id, expected);
    assert(result == (complete ? TS_SAVE_MATCH : TS_SAVE_DIFFERENT));
    bool retry = result == TS_SAVE_DIFFERENT;
    if (retry) {
        /* 試験側で未完了と確認できた要求だけを明示的にやり直す。 */
        request(&b, id, desired, expected);
        assert(!b.burn.reuse && b.burn.target == target);
        steps(&b, id, STEPS);
        assert(check(&b, id, expected) == TS_SAVE_MATCH);
    }

    /* 過去の同じ世代番号の内容では成功としない。同一内容の再送は確定だけ。 */
    assert(b.media.record[target].generation == 2);
    TsRecord before[2];
    float values[2][WORDS];
    memcpy(before, b.media.record, sizeof before);
    memcpy(values, b.slots, sizeof values);
    TsSaveCheck stale = check(&b, id, old);
    assert(stale == TS_SAVE_DIFFERENT);
    request(&b, id, desired, expected);
    bool reused = b.burn.reuse && b.burn.phase == TS_BURN_FINISH && !b.burn.copied;
    assert(reused && b.burn.target == target);
    assert(ts_burn_step(&b.burn, context(id), true) == TS_BURN_SAVED);
    assert(!memcmp(before, b.media.record, sizeof before));
    assert(!memcmp(values, b.slots, sizeof values));
    assert(check(&b, id, expected) == TS_SAVE_MATCH);
    boot(&b, 2, desired);
    if (csv) printf("%u,%u,%u,%u,%u,%u,%u,%u,%u,%u\n", word, cut, target, (unsigned)reboot,
                    (unsigned)little, result == TS_SAVE_MATCH, stale == TS_SAVE_MATCH,
                    (unsigned)retry, (unsigned)reused, b.media.record[target].generation);
}

static void invalid_pages(void)
{
    Bench b;
    seed(&b);
    Fixture *f = &b.f;
    uint8_t expected[PAGE], received[PAGE];
    encode_page(b.slots[1], false, expected);
    Records records = first_boot();
    uint32_t ref;
    TsReadProfile wire = profile;
    uint32_t id = restart(&b, &records, &ref, &wire, 2);
    for (unsigned i = 0; i < PAGE; ++i) {
        /* 受信バッファに正解が残っていても1バイト欠ければ判定不能。 */
        memcpy(received, expected, PAGE);
        assert(query_id(f, id));
        read_range(f, id, received, 0, i);
        read_range(f, id, received, i+1, PAGE);
        assert(ts_storage_check_saved(&b.media, &f->store, &f->reader, context(id),
                                      received, expected, PAGE) == TS_SAVE_UNKNOWN);
        reconnect(f, id, received);
        received[i] ^= 1;
        assert(ts_storage_check_saved(&b.media, &f->store, &f->reader, context(id),
                                      received, expected, PAGE) == TS_SAVE_UNKNOWN);
        expected[i] ^= 1;
        assert(check(&b, id, expected) == TS_SAVE_DIFFERENT);
        expected[i] ^= 1;
    }
    assert(check(&b, id, expected) == TS_SAVE_MATCH);
}

static void boundaries(void)
{
    for (unsigned fault = 0; fault < 14; ++fault) {
        Bench b;
        seed(&b);
        Records records = first_boot();
        uint32_t ref;
        TsReadProfile wire = profile;
        uint32_t id = restart(&b, &records, &ref, &wire, 2);
        Fixture *f = &b.f;
        TsEditContext ctx = context(id);
        uint8_t page[PAGE], received[PAGE+1];
        encode_page(b.slots[1], false, page);
        reconnect(f, id, received);
        const uint8_t *expected = page;
        size_t size = PAGE;
        switch (fault) {
        case 0: ctx.link_ok = false; break;
        case 1: ctx.compatible = false; break;
        case 2: --ctx.boot_id; break;
        case 3: assert(ecu_maps_restart_interlock(&f->store) == 2); break;
        case 4: expected = received; break;
        case 5: expected = received+1; break;
        case 6: expected = f->reader.page; break;
        case 7: --size; break;
        case 8: ts_readout_reset(&f->reader); break;
        case 9: b.media.record[1].crc32 ^= 1; break;
        case 10:
            b.media.record[0] = b.media.record[1];
            memcpy(b.slots[0], b.slots[1], PAGE);
            break;
        case 11: b.media.record[0].marker = b.media.record[1].marker = 0; break;
        case 12: f->reader.page[0] ^= 1; break;
        case 13: expected = NULL; break;
        }
        assert(ts_storage_check_saved(&b.media, &f->store, &f->reader, ctx,
                                      received, expected, size) == TS_SAVE_UNKNOWN);
        assert(!f->reader.identified);
    }
}

/* 同一内容の再送でも、完了直前まで監視・通信・保存記録を確認する。 */
static void interrupted_retry(void)
{
    for (unsigned fault = 0; fault < 9; ++fault) {
        Bench b;
        seed(&b);
        Records records = first_boot();
        uint32_t ref;
        TsReadProfile wire = profile;
        uint32_t id = restart(&b, &records, &ref, &wire, 2);
        TsEditContext ctx = context(id);
        uint8_t expected[PAGE];
        float desired[WORDS];
        memcpy(desired, b.slots[1], PAGE);
        encode_page(desired, false, expected);
        request(&b, id, desired, expected);
        assert(b.burn.reuse && b.burn.phase == TS_BURN_FINISH);
        bool inhibited = true;
        switch (fault) {
        case 0: ctx.link_ok = false; break;
        case 1: ctx.compatible = false; break;
        case 2: --ctx.boot_id; break;
        case 3: inhibited = false; break;
        case 4: engine_sync_service_push_isr(&b.f.sync, b.f.tick, false, false); break;
        case 5: b.media.record[1].crc32 ^= 1; break;
        case 6: assert(ecu_maps_restart_interlock(&b.f.store) == 2); break;
        case 7: case 8: {
            /* 照合中に反対側の記録が同世代または新世代に置き換わる異常を模擬。 */
            Bench other;
            seed(&other);
            if (fault == 8) save(&other, 2);
            unsigned source = fault == 7 ? 1 : 0;
            b.media.record[0] = other.media.record[source];
            memcpy(b.slots[0], other.slots[source], PAGE);
            break;
        }
        }
        TsRecord before[2];
        float values[2][WORDS];
        memcpy(before, b.media.record, sizeof before);
        memcpy(values, b.slots, sizeof values);
        assert(ts_burn_step(&b.burn, ctx, inhibited) == TS_BURN_FAILED);
        assert(b.burn.phase == TS_BURN_IDLE && !b.f.store.editing);
        assert(!memcmp(before, b.media.record, sizeof before));
        assert(!memcmp(values, b.slots, sizeof values));
        assert(!memcmp(active(&b.f), desired, PAGE));
    }
}

/* 新規保存でも確定直前に反対側が同世代になれば完了印を付けない。 */
static void interrupted_new_save(void)
{
    Bench b, other;
    seed(&b);
    seed(&other);
    save(&other, 2);
    prepare(&b, 3);
    assert(start(&b));
    advance_to(&b, TS_BURN_FINISH);
    assert(b.burn.target == 0 && b.burn.intended.generation == 3);
    b.media.record[1] = other.media.record[0];
    memcpy(b.slots[1], other.slots[0], PAGE);
    assert(ts_burn_step(&b.burn, ready, true) == TS_BURN_FAILED);
    assert(!b.media.record[0].marker && !b.f.store.editing);
    boot(&b, 3, other.slots[0]);
}

static void unsaved(void)
{
    Bench b;
    seed(&b);
    Fixture *f = &b.f;
    Records records = first_boot();
    uint32_t ref;
    TsReadProfile wire = profile;
    uint32_t id = restart(&b, &records, &ref, &wire, 2);
    uint8_t expected[PAGE], received[PAGE];
    assert(query_id(f, id) && begin(f, context(id)) && patch(f, id, 89));
    read_page(f, id, expected);
    memcpy(received, expected, PAGE);
    assert(ts_storage_check_saved(&b.media, &f->store, &f->reader, context(id),
                                  received, expected, PAGE) == TS_SAVE_UNKNOWN);
    assert(ts_edit_apply(&f->edit, context(id), expected, PAGE));
    assert(check(&b, id, expected) == TS_SAVE_UNKNOWN);
    boot(&b, 2, b.slots[1]);

    assert(power(f, NULL) == SYNC_BOOT_READ_ONLY);
    diagnostic(&b, 2);
    encode_page(b.slots[1], false, expected);
    assert(check(&b, 0, expected) == TS_SAVE_UNKNOWN);
}

int main(int argc, char **argv)
{
    bool csv = argc == 2 && !strcmp(argv[1], "--csv");
    if (csv) puts("word,steps,target,reboot,little_endian,first_match,stale_match,retry,reused,saved_generation");
    for (unsigned word = 0; word < WORDS; ++word)
        for (unsigned n = 0; n <= STEPS; ++n)
            for (unsigned slot = 0; slot < 2; ++slot)
                for (unsigned mode = 0; mode < 4; ++mode)
                    trial(csv, word, n, slot, mode & 1U, mode & 2U);
    invalid_pages();
    boundaries();
    unsaved();
    interrupted_retry();
    interrupted_new_save();
    if (!csv) puts("ts_save_retry: all checks passed");
    return 0;
}
