#include "ts_boot_fixture.h"

typedef struct {
    uint32_t id;
    Writer writer;
    unsigned reads, fail_read;
    bool refuse, skip, damage;
    Records *records;
} Counter;

static bool read_counter(void *context, uint32_t *id)
{
    Counter *c = context;
    if (++c->reads == c->fail_read) return false;
    *id = c->id;
    return true;
}

/* 4語の後の独立更新も1回の書込みとして数える。 */
static bool advance_counter(void *context, uint32_t expected)
{
    Counter *c = context;
    if (c->refuse || c->id != expected) return false;
    if (!c->skip) ++c->id;
    if (c->damage) c->records->witness.issued_inverse ^= 1U;
    return ++c->writer.writes != c->writer.cut;
}

static SyncBootResult checked(Fixture *f, Records *r, Counter *c, const SyncBootCheckpoint *cp)
{
    *f = (Fixture){0};
    c->records = r;
    c->writer.writes = 0;
    c->reads = 0;
    SyncBootMedia media = {&r->primary, &r->witness, write_word, &c->writer};
    SyncPlatform p = {enter, leave, now, f};
    return sync_boot_init_checked(&f->sync, (SyncConfig){100,2000,3000}, p, (SyncChecks){0},
                                  1000, &media, cp);
}

static SyncBootResult start_checked(Fixture *f, Records *r, Counter *c)
{
    SyncBootCheckpoint cp = {read_counter, advance_counter, c};
    return checked(f, r, c, &cp);
}

enum Outcome { BLOCKED, FRESH, REUSED };
typedef struct { unsigned original[3], checked[3]; } Counts;

static enum Outcome classify(const Fixture *f, SyncBootResult result, uint32_t published)
{
    if (result == SYNC_BOOT_READ_ONLY) {
        assert(f->sync.boot_read_only && !f->sync.boot_id);
        return BLOCKED;
    }
    assert(result == SYNC_BOOT_READY && !f->sync.boot_read_only && f->sync.boot_id);
    return f->sync.boot_id > published ? FRESH : REUSED;
}

/* 判定基準は故障前に実際に公開した番号。独立記録も戻す限界例ではmarkと異なる。 */
static void compare(Counts *counts, Records snapshot, uint32_t published, uint32_t mark)
{
    Fixture f;
    Writer w = {0};
    Records copy = snapshot;
    SyncBootResult a = issue(&f, &copy, &w);
    ++counts->original[classify(&f, a, published)];
    Counter c = {.id = mark};
    SyncBootResult b = start_checked(&f, &snapshot, &c);
    enum Outcome outcome = classify(&f, b, published);
    ++counts->checked[outcome];
    if (outcome == BLOCKED) assert(!c.writer.writes);
    else {
        assert(f.sync.boot_id == c.id && (c.id == mark + 1 || c.id == mark + 2));
        assert(mark < published || outcome == FRESH);
    }
}

static void report(bool csv, const char *name, unsigned phase, Counts counts, unsigned total)
{
    const unsigned *a = counts.original, *b = counts.checked;
    assert(a[0]+a[1]+a[2] == total && b[0]+b[1]+b[2] == total);
    if (csv) printf("%s,%u,%u,%u,%u,%u,%u,%u,%u\n", name, phase, total,
                    a[0], a[1], a[2], b[0], b[1], b[2]);
}

static Records flip(Records r, unsigned a, unsigned b, uint32_t mask)
{
    uint32_t *words[] = {&r.primary.reserved, &r.witness.reserved,
                         &r.primary.issued_inverse, &r.witness.issued_inverse};
    *words[a] ^= mask;
    *words[b] ^= mask;
    return r;
}

static void bit_errors(bool csv)
{
    for (unsigned phase = 0; phase <= 5; ++phase) {
        Records r = first_boot();
        Fixture f;
        Counter c = {.id = 1, .writer.cut = phase};
        if (phase && phase < 5) assert(start_checked(&f, &r, &c) == SYNC_BOOT_READ_ONLY);
        if (phase == 5) {
            c.writer.cut = 0;
            assert(start_checked(&f, &r, &c) == SYNC_BOOT_READY && f.sync.boot_id == 2);
        }
        assert(c.id == (phase == 5 ? 2U : 1U));
        Counts two = {0}, four = {0}, eight = {0};
        /* 任意の2ビットをすべて列挙。 */
        for (unsigned i = 0; i < 128; ++i) {
            for (unsigned j = 0; j < i; ++j) {
                Records bad = r;
                uint32_t *words[] = {&bad.primary.reserved, &bad.witness.reserved,
                                     &bad.primary.issued_inverse, &bad.witness.issued_inverse};
                *words[i/32] ^= UINT32_C(1) << (i%32);
                *words[j/32] ^= UINT32_C(1) << (j%32);
                compare(&two, bad, c.id, c.id);
            }
        }
        /* 同じ2ビットが2語または全4語で同時に変化する場合。 */
        for (unsigned i = 0; i < 32; ++i) {
            for (unsigned j = 0; j < i; ++j) {
                uint32_t mask = (UINT32_C(1) << i) | (UINT32_C(1) << j);
                for (unsigned a = 0; a < 4; ++a)
                    for (unsigned b = 0; b < a; ++b)
                        compare(&four, flip(r, a, b, mask), c.id, c.id);
                compare(&eight, flip(flip(r, 0, 1, mask), 2, 3, mask), c.id, c.id);
            }
        }
        /* 正当な更新途中と同じ値になる破損は、新しい番号を発行する。 */
        const unsigned allowed_two[] = {1,2,2,2,1,1};
        const unsigned allowed_four[] = {1,1,2,1,1,1};
        const unsigned allowed_eight[] = {1,0,0,0,1,1};
        const unsigned reused_eight[] = {1,0,0,0,1,2};
        assert(!two.original[REUSED] && !four.original[REUSED]);
        assert(eight.original[REUSED] == reused_eight[phase]);
        assert(two.checked[FRESH] == allowed_two[phase]);
        assert(four.checked[FRESH] == allowed_four[phase]);
        assert(eight.checked[FRESH] == allowed_eight[phase]);
        report(csv, "two_bits", phase, two, 8128);
        report(csv, "four_bits_same_pair", phase, four, 2976);
        report(csv, "eight_bits_same_pair", phase, eight, 496);
    }
}

static void rollbacks(bool csv)
{
    Records history[33] = {factory};
    Fixture f;
    Counter c = {0};
    Counts one = {0}, both = {0}, all = {0};
    for (unsigned id = 1; id <= 32; ++id) {
        history[id] = history[id-1];
        assert(start_checked(&f, &history[id], &c) == SYNC_BOOT_READY && f.sync.boot_id == id);
        for (unsigned old = 0; old < id; ++old) {
            compare(&one, (Records){history[old].primary, history[id].witness}, id, id);
            compare(&one, (Records){history[id].primary, history[old].witness}, id, id);
            compare(&both, history[old], id, id);
            compare(&all, history[old], id, old);
        }
    }
    assert(one.original[BLOCKED] == 1056 && one.checked[BLOCKED] == 1056);
    assert(both.original[REUSED] == 528 && both.checked[BLOCKED] == 528);
    assert(all.original[REUSED] == 528 && all.checked[REUSED] == 528);
    report(csv, "one_record", 5, one, 1056);
    report(csv, "both_records", 5, both, 528);
    report(csv, "both_and_counter", 5, all, 528);
}

/* 未完了番号を消費する途中と次の発行途中を含め、2回連続で切る。 */
static void repeated_cuts(void)
{
    for (unsigned a = 1; a <= 5; ++a) {
        for (unsigned b = 1; b <= 10-a; ++b) {
            Bench bench;
            seed(&bench);
            Records r = first_boot();
            Counter c = {.id = 1};
            unsigned limits[] = {a,b};
            for (unsigned i = 0; i < 2; ++i) {
                c.writer.cut = limits[i];
                assert(start_checked(&bench.f, &r, &c) == SYNC_BOOT_READ_ONLY);
                assert(c.writer.writes == limits[i]);
                diagnostic(&bench, 2);
            }
            c.writer.cut = 0;
            assert(start_checked(&bench.f, &r, &c) == SYNC_BOOT_READY);
            assert(c.id == 2 + (a+b+4)/5);
            recover(&bench, c.id);
        }
    }
}

static void failures(void)
{
    Bench b;
    seed(&b);
    Records r = first_boot();
    Counter c = {.id = 1};
    SyncBootCheckpoint missing[] = {{NULL,advance_counter,&c},{read_counter,NULL,&c}};
    for (unsigned i = 0; i < 3; ++i) {
        assert(checked(&b.f, &r, &c, i == 2 ? NULL : &missing[i]) == SYNC_BOOT_READ_ONLY);
        assert(!c.writer.writes);
        diagnostic(&b, 2);
    }
    Counter faults[] = {{.id=2}, {.id=UINT32_MAX}, {.id=1,.fail_read=1},
                        {.id=1,.refuse=true}, {.id=1,.skip=true}, {.id=1,.fail_read=2},
                        {.id=1,.damage=true}};
    for (unsigned i = 0; i < sizeof faults / sizeof *faults; ++i) {
        Records copy = r;
        Counter fault = faults[i];
        assert(start_checked(&b.f, &copy, &fault) == SYNC_BOOT_READ_ONLY);
        diagnostic(&b, 2);
        if (i < 3) assert(!fault.writer.writes);
        else {
            Counter retry = {.id=fault.id};
            if (fault.damage) {
                assert(start_checked(&b.f, &copy, &retry) == SYNC_BOOT_READ_ONLY && !retry.writer.writes);
                continue;
            }
            assert(start_checked(&b.f, &copy, &retry) == SYNC_BOOT_READY && retry.id == 3);
            recover(&b, 3);
            seed(&b);
        }
    }
    assert(start_checked(&b.f, &r, &c) == SYNC_BOOT_READY && c.id == 2);
    Counter stale = {0};
    assert(start_checked(&b.f, &r, &stale) == SYNC_BOOT_READ_ONLY && !stale.writer.writes);
    diagnostic(&b, 2);
    SyncBootRecord penultimate = {UINT32_MAX - 3U, 3};
    Records last = {penultimate, penultimate};
    Counter limit = {.id = INT32_MAX-1};
    assert(start_checked(&b.f, &last, &limit) == SYNC_BOOT_READY && limit.id == INT32_MAX);
    assert(start_checked(&b.f, &last, &limit) == SYNC_BOOT_READ_ONLY && !limit.writer.writes);
    diagnostic(&b, 2);
}

int main(int argc, char **argv)
{
    bool csv = argc == 2 && !strcmp(argv[1], "--csv");
    if (csv) puts("scenario,phase,trials,original_blocked,original_fresh,original_reused,"
                  "checked_blocked,checked_fresh,checked_reused");
    bit_errors(csv);
    rollbacks(csv);
    repeated_cuts();
    failures();
    if (!csv) puts("ts_boot_checkpoint: all checks passed");
    return 0;
}
