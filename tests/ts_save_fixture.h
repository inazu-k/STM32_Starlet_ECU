#ifndef TS_SAVE_FIXTURE_H
#define TS_SAVE_FIXTURE_H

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

#endif
