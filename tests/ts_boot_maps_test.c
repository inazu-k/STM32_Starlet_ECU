#include "ts_boot_diagnostics_fixture.h"

typedef enum { HEALTHY, OLD_CRC, NEW_DATA, NEW_INCOMPLETE, BOTH_BAD, EQUAL } MapCase;

typedef struct {
    const char *name;
    TsRestoreStatus status;
    unsigned generation;
} Expected;

static const Expected cases[] = {
    [HEALTHY]        = {"healthy",        TS_RESTORE_OK,        2},
    [OLD_CRC]        = {"old_crc",        TS_RESTORE_OK,        2},
    [NEW_DATA]       = {"new_data",       TS_RESTORE_OK,        1},
    [NEW_INCOMPLETE] = {"new_incomplete", TS_RESTORE_OK,        1},
    [BOTH_BAD]       = {"both_bad",       TS_RESTORE_NO_VALID,  0},
    [EQUAL]          = {"equal",          TS_RESTORE_AMBIGUOUS, 0}
};

/* 領域の順序だけを反転し、試験用配列は旧・新の順のままにする。 */
static void seed_maps(Bench *b, unsigned old)
{
    seed(b);
    if (old) {
        TsRecord r = b->media.record[0];
        b->media.record[0] = b->media.record[1];
        b->media.record[1] = r;
        b->media.values[0] = b->slots[1];
        b->media.values[1] = b->slots[0];
    }
}

static unsigned damage(TsStorage *st, unsigned old, MapCase kind)
{
    unsigned newest = 1-old;
    if (kind == OLD_CRC || kind == BOTH_BAD) st->record[old].crc32 ^= 1;
    if (kind == NEW_DATA || kind == BOTH_BAD) st->values[newest][7] += 1;
    if (kind == NEW_INCOMPLETE) st->record[newest].marker = 0;
    if (kind == EQUAL) {
        st->record[old] = st->record[newest];
        memcpy(st->values[old], st->values[newest], PAGE);
    }
    if (kind == BOTH_BAD) return 0;
    if (kind == OLD_CRC) return 1U << newest;
    if (kind == NEW_DATA || kind == NEW_INCOMPLETE) return 1U << old;
    return 3;
}

static void check_report(TsRestoreReport r, Expected expected, unsigned mask)
{
    assert(r.status == expected.status && r.generation == expected.generation);
    assert(r.valid_slots == mask);
}

static void restart(Bench *b, Device *d, uint32_t id)
{
    SyncBootReport r = attempt(&b->f, d);
    assert(r.result == SYNC_BOOT_READY && r.stage == SYNC_BOOT_DONE);
    assert(r.fault == SYNC_BOOT_FAULT_NONE && b->f.sync.boot_id == id && d->mark == id);
}

/* 起動番号だけ復旧しても、一意な世代がなければ識別以外は通らない。 */
static void no_maps(Bench *b, uint32_t id, Expected expected, unsigned mask)
{
    Fixture *f = &b->f;
    uint32_t ref;
    check_report(restore(b, &ref, 0), expected, mask);
    assert(!ecu_maps_active(&f->store) && !ecu_maps_readable(&f->store));
    drive(f, id, id, 1);
    assert(permit(f, id, 0) && query_id(f, id));
    uint8_t request[] = {'M','1',0,0,0,16}, page[PAGE] = {0};
    assert(!ts_readout_reply_boot(&f->reader, &f->store, id, request, sizeof request, page, PAGE));
    assert(!begin(f, context(id)) && !patch(f, id, 89));
    assert(!ts_burn_begin(&b->burn, &b->media, &f->edit, context(id), true, page, PAGE));
    assert(!f->store.editing && !f->store.configured);
}

static void prepare_again(Bench *b, uint32_t id, unsigned generation, unsigned source,
                          unsigned mask, uint32_t *ref, float expected[WORDS])
{
    Fixture *f = &b->f;
    TsRestoreReport r = restore(b, ref, generation);
    assert(r.status == TS_RESTORE_OK && r.valid_slots == mask);
    assert(ecu_maps_active(&f->store) && !memcmp(active(f), b->slots[generation-1], PAGE));
    assert(!query_id(f, 0) && !query_id(f, id-1));
    assert(!ecu_maps_begin(&f->store, ready.permit));
    drive(f, id, id, 1);
    assert(!ecu_maps_begin(&f->store, ready.permit));
    assert(permit(f, id, 0));
    assert(!begin(f, context(id)));
    assert(query_id(f, id) && !begin(f, context(id-1)));

    memcpy(expected, active(f), PAGE);
    expected[7] = 88;
    expected[8] = 220;
    expected[23] = -5;
    start_revision(b, id, 88);
    assert(b->burn.target == 1-source && b->burn.intended.generation == generation+1);
}

/* 復元元は保存完了後も残し、変更した3表の全バイトを次の起動で照合する。 */
static void save_again(Bench *b, Device *d, uint32_t id, unsigned generation,
                       unsigned source, unsigned mask)
{
    Fixture *f = &b->f;
    uint32_t ref;
    float original[WORDS], expected[WORDS];
    memcpy(original, b->media.values[source], PAGE);
    prepare_again(b, id, generation, source, mask, &ref, expected);
    steps(b, id, STEPS);
    assert(!memcmp(active(f), expected, PAGE));
    assert(!memcmp(b->media.values[source], original, PAGE));
    assert(b->media.record[source].generation == generation);
    restart(b, d, id+1);
    TsRestoreReport r = restore(b, &ref, generation+1);
    assert(r.status == TS_RESTORE_OK && r.valid_slots == 3);
    assert(!memcmp(active(f), expected, PAGE) && !begin(f, context(id)));
}

static void trial(bool csv, Records snapshot, unsigned phase, Injection injection, unsigned at,
                  SyncBootStage stage, SyncBootFault fault, uint32_t next)
{
    for (unsigned old = 0; old < 2; ++old) {
        for (MapCase kind = HEALTHY; kind <= EQUAL; ++kind) {
            Bench b;
            seed_maps(&b, old);
            TsRecord trusted[2], damaged[2];
            float clean[2][WORDS], values[2][WORDS];
            memcpy(trusted, b.media.record, sizeof trusted);
            memcpy(clean, b.slots, sizeof clean);
            unsigned mask = damage(&b.media, old, kind);
            memcpy(damaged, b.media.record, sizeof damaged);
            memcpy(values, b.slots, sizeof values);

            Device d = inject(snapshot, injection, at);
            SyncBootReport r = attempt(&b.f, &d);
            assert(r.result == SYNC_BOOT_READ_ONLY && r.stage == stage && r.fault == fault);
            Expected expected = cases[kind];
            unsigned generation = expected.generation;
            check_report(diagnostic(&b, generation), expected, mask);
            d.injection = NORMAL;
            if (needs_record_repair(injection)) {
                assert(attempt(&b.f, &d).result == SYNC_BOOT_READ_ONLY);
                check_report(diagnostic(&b, generation), expected, mask);
                d.records = d.trusted;
            }
            restart(&b, &d, next);
            if (!generation) no_maps(&b, next, expected, mask);
            assert(!memcmp(b.media.record, damaged, sizeof damaged));
            assert(!memcmp(b.slots, values, sizeof values));

            /* 選べる記録がない場合だけ、外部に退避した試験用記録を戻す。 */
            uint32_t edit_id = next;
            if (!generation) {
                memcpy(b.media.record, trusted, sizeof trusted);
                memcpy(b.slots, clean, sizeof clean);
                restart(&b, &d, ++edit_id);
                generation = 2;
            }
            unsigned source = generation == 1 ? old : 1-old;
            save_again(&b, &d, edit_id, generation, source, expected.generation ? mask : 3);
            if (csv) printf("%s,%u,%u,%s,%s,%s,%u,%u,%u,%u,%u,%u\n", scenarios[injection],
                            phase, at, stages[stage], faults[fault], expected.name, old, mask,
                            expected.generation, next, edit_id, generation+1);
        }
    }
}

/* 旧世代への復帰後、唯一の有効な記録を残して再保存できるかを確認する。 */
static void cuts_after_fallback(void)
{
    for (unsigned old = 0; old < 2; ++old) {
        for (MapCase kind = NEW_DATA; kind <= NEW_INCOMPLETE; ++kind) {
            for (unsigned cut = 0; cut <= STEPS; ++cut) {
                Bench b;
                seed_maps(&b, old);
                unsigned mask = damage(&b.media, old, kind);
                Device d = inject(first_boot(), READ_FAIL, 1);
                assert(attempt(&b.f, &d).result == SYNC_BOOT_READ_ONLY);
                check_report(diagnostic(&b, 1), cases[kind], mask);
                d.injection = NORMAL;
                restart(&b, &d, 2);

                uint32_t ref;
                float original[WORDS], expected[WORDS];
                memcpy(original, b.slots[0], PAGE);
                prepare_again(&b, 2, 1, old, mask, &ref, expected);
                steps(&b, 2, cut);
                assert(!memcmp(original, b.slots[0], PAGE));
                restart(&b, &d, 3);
                if (cut == STEPS) {
                    check_report(restore(&b, &ref, 2), cases[HEALTHY], 3);
                    assert(!memcmp(active(&b.f), expected, PAGE));
                } else {
                    save_again(&b, &d, 3, 1, old, mask);
                }
            }
        }
    }
}

static void boundaries(void)
{
    Bench b;
    seed(&b);
    Fixture f;
    init(&f);
    TsRestoreReport r = ts_storage_restore_report(NULL, &f.store);
    assert(r.status == TS_RESTORE_INVALID && !r.generation && !r.valid_slots);
    f.interrupt_at = 1;
    r = ts_storage_restore_report(&b.media, &f.store);
    assert(r.status == TS_RESTORE_NOT_QUIET && !r.generation && r.valid_slots == 3);
    assert(!ecu_maps_readable(&f.store));

    /* マップを先に復旧しても、起動番号の異常が残る間は読出し専用。 */
    Device d = inject(first_boot(), FLIP, 1);
    assert(!damage(&b.media, 0, BOTH_BAD));
    assert(attempt(&b.f, &d).result == SYNC_BOOT_READ_ONLY);
    check_report(diagnostic(&b, 0), cases[BOTH_BAD], 0);
    b.media.record[0].crc32 ^= 1;
    assert(attempt(&b.f, &d).result == SYNC_BOOT_READ_ONLY);
    check_report(diagnostic(&b, 1), cases[NEW_DATA], 1);
    d.records = d.trusted;
    restart(&b, &d, 2);
    save_again(&b, &d, 2, 1, 0, 1);
}

int main(int argc, char **argv)
{
    bool csv = argc == 2 && !strcmp(argv[1], "--csv");
    if (csv) puts("scenario,phase,position,stage,fault,map_case,old_slot,valid_slots,"
                  "diagnostic_generation,recovered_id,edit_id,saved_generation");
    matrix(csv, trial);
    cuts_after_fallback();
    boundaries();
    if (!csv) puts("ts_boot_maps: all checks passed");
    return 0;
}
