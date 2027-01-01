#ifndef TS_BOOT_FIXTURE_H
#define TS_BOOT_FIXTURE_H

#include "ts_power_fixture.h"
#include "sync_boot.h"

typedef struct { SyncBootRecord primary, witness; } Records;
static const Records factory = {SYNC_BOOT_RECORD_INITIALIZER, SYNC_BOOT_RECORD_INITIALIZER};
typedef struct {
    unsigned writes, cut, corrupt;
} Writer;

static bool write_word(void *context, uint32_t *word, uint32_t value)
{
    Writer *w = context;
    ++w->writes;
    *word = w->writes == w->corrupt ? value ^ 1U : value;
    return w->writes != w->cut;
}

static SyncBootResult power(Fixture *f, SyncBootMedia *media)
{
    *f = (Fixture){0};
    SyncPlatform p = {enter, leave, now, f};
    return sync_boot_init(&f->sync, (SyncConfig){100,2000,3000}, p, (SyncChecks){0},
                          1000, media);
}

static SyncBootResult issue(Fixture *f, Records *r, Writer *w)
{
    SyncBootMedia media = {&r->primary, &r->witness, write_word, w};
    w->writes = 0;
    return power(f, &media);
}

static void seed(Bench *b)
{
    setup(b);
    save(b, 0);
    unchanged(&b->f);
    save(b, 1);
}

static TsRestoreReport restore(Bench *b, uint32_t *ref, uint32_t generation)
{
    Fixture *f = &b->f;
    *ref = 0;
    b->burn = (TsBurn){0};
    assert(ecu_maps_init_supervised(&f->store, &f->sync, profile.shapes, f->ram,
                                    2 * WORDS, 100, (EcuInterlockClock){reference, ref, 10}));
    assert(ts_readout_init(&f->reader, &profile, f->page, PAGE));
    TsRestoreReport report = ts_storage_restore_report(&b->media, &f->store);
    assert(report.generation == generation);
    assert(ecu_maps_restart_interlock(&f->store) == 1);
    return report;
}

/* 診断用の全ページを実際に分割読出しし、保存した軸とセルの全バイトを照合。 */
static TsRestoreReport diagnostic(Bench *b, uint32_t generation)
{
    Fixture *f = &b->f;
    uint32_t ref;
    assert(f->sync.initialized && f->sync.boot_read_only && !f->sync.boot_id);
    TsRestoreReport report = restore(b, &ref, generation);
    assert(!ecu_maps_active(&f->store));
    assert(!query_id(f, 1) && query_id(f, 0));
    uint8_t page[PAGE] = {0};
    for (unsigned i = 0; i < PAGE; i += 16) {
        unsigned n = PAGE - i < 16 ? PAGE - i : 16;
        uint8_t request[] = {'M','1',0,(uint8_t)i,0,(uint8_t)n};
        size_t got = ts_readout_reply(&f->reader, &f->store, request, sizeof request, page+i, n);
        assert(got == (generation ? n : 0));
    }
    if (generation) {
        const float *expected = b->slots[generation - 1];
        for (unsigned i = 0; i < WORDS; ++i) {
            uint32_t bits;
            memcpy(&bits, expected+i, sizeof bits);
            for (unsigned j = 0; j < 4; ++j)
                assert(page[4*i+j] == (uint8_t)(bits >> (24 - j*8)));
        }
    }
    /* 監視と全許可が揃っても、編集・保存と制御側への引渡しは行わない。 */
    drive(f, 0, 0, 1);
    assert(permit(f, 0, 0));
    assert(!ecu_maps_begin(&f->store, ready.permit));
    assert(!begin(f, ready) && !patch(f, 0, 89));
    assert(!ts_burn_begin(&b->burn, &b->media, &f->edit, ready, true, page, PAGE));
    assert(!ecu_maps_active(&f->store));
    boot(b, generation, generation ? b->slots[generation - 1] : NULL);
    return report;
}

/* 正常に再起動できたら再識別、別の変更、保存と次の復元まで確認。 */
static inline void recover(Bench *b, uint32_t id)
{
    Fixture *f = &b->f;
    uint32_t ref;
    assert(f->sync.boot_id == id && id && !f->sync.boot_read_only);
    restore(b, &ref, 2);
    assert(!query_id(f, id - 1));
    assert(!ecu_maps_begin(&f->store, ready.permit));
    drive(f, id, id, 1);
    assert(permit(f, id, 0));
    assert(!begin(f, context(id)));
    start_revision(b, id, 88);
    steps(b, id, STEPS);
    assert(active(f)[7] == 88);
    boot(b, 3, active(f));
}

static Records first_boot(void)
{
    Fixture f;
    Writer w = {0};
    Records r = factory;
    assert(issue(&f, &r, &w) == SYNC_BOOT_READY && f.sync.boot_id == 1 && w.writes == 4);
    return r;
}

#endif
