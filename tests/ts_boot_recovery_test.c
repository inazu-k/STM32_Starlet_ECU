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

static void restore(Bench *b, uint32_t *ref, uint32_t generation)
{
    Fixture *f = &b->f;
    *ref = 0;
    b->burn = (TsBurn){0};
    assert(ecu_maps_init_supervised(&f->store, &f->sync, profile.shapes, f->ram,
                                    2 * WORDS, 100, (EcuInterlockClock){reference, ref, 10}));
    assert(ts_readout_init(&f->reader, &profile, f->page, PAGE));
    assert(ts_storage_restore(&b->media, &f->store) == generation);
    assert(ecu_maps_restart_interlock(&f->store) == 1);
}

/* 診断用の全ページを実際に分割読出しし、保存した軸とセルの全バイトを照合。 */
static void diagnostic(Bench *b, uint32_t generation)
{
    Fixture *f = &b->f;
    uint32_t ref;
    assert(f->sync.initialized && f->sync.boot_read_only && !f->sync.boot_id);
    restore(b, &ref, generation);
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
}

/* 正常に再起動できたら再識別、別の変更、保存と次の復元まで確認。 */
static void recover(Bench *b, uint32_t id)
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

/* 予約前から全語確定後まで5状態で、各領域の各ビットを1つずつ反転する。 */
static void bit_errors(bool csv)
{
    for (unsigned phase = 0; phase <= 4; ++phase) {
        Records original = first_boot();
        Fixture tmp;
        Writer cut = {.cut = phase};
        if (phase) assert(issue(&tmp, &original, &cut) == SYNC_BOOT_READ_ONLY);
        for (unsigned word = 0; word < 4; ++word) {
            for (unsigned bit = 0; bit < 32; ++bit) {
                Bench b;
                seed(&b);
                Records damaged = original;
                uint32_t *words[] = {&damaged.primary.reserved, &damaged.witness.reserved,
                                     &damaged.primary.issued_inverse, &damaged.witness.issued_inverse};
                *words[word] ^= UINT32_C(1) << bit;
                Writer w = {0};
                assert(issue(&b.f, &damaged, &w) == SYNC_BOOT_READ_ONLY && !w.writes);
                diagnostic(&b, 2);
                /* 試験では破損直前の正しい全記録を外部から再提供する。 */
                Records restored = original;
                assert(issue(&b.f, &restored, &w) == SYNC_BOOT_READY);
                recover(&b, phase ? 3 : 2);
                if (csv) printf("bit_flip,%u,%u,%u,1,%u\n", phase, word, bit, b.f.sync.boot_id);
            }
        }
    }
}

/* 前回の未完了分を埋める途中も含め、3回連続で電源を切る全経路。 */
static void repeated_cuts(bool csv)
{
    for (unsigned a = 1; a <= 4; ++a) {
        for (unsigned b = 1; b <= 4 + (4-a)%4; ++b) {
            for (unsigned c = 1; c <= 4 + (4-(a+b)%4)%4; ++c) {
                Bench bench;
                seed(&bench);
                Records r = first_boot();
                unsigned limits[] = {a,b,c};
                for (unsigned i = 0; i < 3; ++i) {
                    Writer cut = {.cut = limits[i]};
                    assert(issue(&bench.f, &r, &cut) == SYNC_BOOT_READ_ONLY);
                    assert(cut.writes == limits[i] && !bench.f.sync.boot_id);
                }
                Writer w = {0};
                assert(issue(&bench.f, &r, &w) == SYNC_BOOT_READY);
                uint32_t next = 2 + (a + b + c + 3) / 4;
                recover(&bench, next);
                if (csv) printf("power_cuts,%u,%u,%u,0,%u\n", a, b, c, next);
            }
        }
    }
}

static void boundaries(void)
{
    Bench b;
    seed(&b);
    Records r = first_boot(), old = r;
    Writer w = {0};
    assert(issue(&b.f, &r, &w) == SYNC_BOOT_READY && b.f.sync.boot_id == 2);
    Records invalid[] = {{old.primary, r.witness}, {r.primary, old.witness},
                         {{0,0},r.witness}, {r.primary,{0,0}},
                         {{UINT32_MAX,0},{UINT32_MAX,0}}};
    for (unsigned i = 0; i < sizeof invalid / sizeof *invalid; ++i) {
        assert(issue(&b.f, &invalid[i], &w) == SYNC_BOOT_READ_ONLY && !w.writes);
        diagnostic(&b, 2);
    }
    for (unsigned i = 1; i <= 4; ++i) {
        Records bad = r;
        Writer corrupt = {.corrupt = i};
        assert(issue(&b.f, &bad, &corrupt) == SYNC_BOOT_READ_ONLY && corrupt.writes == i);
        diagnostic(&b, 2);
    }
    SyncBootMedia missing[] = {{&r.primary,NULL,write_word,&w}, {NULL,&r.witness,write_word,&w},
                               {&r.primary,&r.primary,write_word,&w}, {&r.primary,&r.witness,NULL,&w}};
    for (unsigned i = 0; i < sizeof missing / sizeof *missing; ++i) {
        assert(power(&b.f, &missing[i]) == SYNC_BOOT_READ_ONLY);
        diagnostic(&b, 2);
    }
    /* 照合領域が復旧した次回起動で監視を再確立してから編集する。 */
    assert(issue(&b.f, &r, &w) == SYNC_BOOT_READY && b.f.sync.boot_id == 3);
    recover(&b, 3);
    seed(&b);

    /* 上限の1つ手前からの発行、上限での中断、同期設定のエラーを区別する。 */
    SyncBootRecord penultimate = {UINT32_MAX - 3U, 3};
    Records last = {penultimate, penultimate};
    assert(issue(&b.f, &last, &w) == SYNC_BOOT_READY && b.f.sync.boot_id == INT32_MAX);
    assert(issue(&b.f, &last, &w) == SYNC_BOOT_READ_ONLY && !w.writes);
    diagnostic(&b, 2);
    SyncBootMedia media = {&r.primary, &r.witness, write_word, &w};
    assert(sync_boot_init(&b.f.sync, (SyncConfig){100,2000,3000}, (SyncPlatform){0},
                          (SyncChecks){0}, 1000, &media) == SYNC_BOOT_INVALID);
    assert(!b.f.sync.initialized && !w.writes);

    /* 最新マップ破損なら旧世代だけ、両方破損なら識別だけを許可する。 */
    b.media.record[1].crc32 ^= 1;
    assert(power(&b.f, NULL) == SYNC_BOOT_READ_ONLY);
    diagnostic(&b, 1);
    b.media.record[0].crc32 ^= 1;
    assert(power(&b.f, NULL) == SYNC_BOOT_READ_ONLY);
    diagnostic(&b, 0);

    /* 両記録が一緒に過去の整合状態へ戻ると同じ番号を再発行し得る。 */
    assert(issue(&b.f, &old, &w) == SYNC_BOOT_READY && b.f.sync.boot_id == 2);
}

int main(int argc, char **argv)
{
    bool csv = argc == 2 && !strcmp(argv[1], "--csv");
    if (csv) puts("scenario,phase_or_cut1,word_or_cut2,bit_or_cut3,diagnostic_only,recovered_id");
    bit_errors(csv);
    repeated_cuts(csv);
    boundaries();
    if (!csv) puts("ts_boot_recovery: all checks passed");
    return 0;
}
