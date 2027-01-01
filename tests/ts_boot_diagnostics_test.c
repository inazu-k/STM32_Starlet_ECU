#include "ts_boot_fixture.h"

/* 破損前の正しい記録は試験側だけが保持する。起動処理には渡さない。 */
typedef enum {
    NORMAL, FLIP, OUT_OF_ORDER, ROLLBACK, WRITE_REFUSE, WRITE_CUT, WRITE_DAMAGE,
    READ_FAIL, REFUSE, COMMIT_FAIL, NO_PROGRESS, LATE_DAMAGE
} Injection;

typedef struct {
    Records records, trusted;
    uint32_t mark;
    Injection injection;
    unsigned at, writes, reads, advances;
} Device;

static bool record_write(void *context, uint32_t *word, uint32_t value)
{
    Device *d = context;
    ++d->writes;
    if (d->writes == d->at && d->injection == WRITE_REFUSE) return false;
    *word = value;
    if (d->writes == d->at) {
        if (d->injection == WRITE_CUT) return false;
        if (d->injection == WRITE_DAMAGE) {
            d->trusted = d->records;
            *word ^= 1U;
        }
    }
    return true;
}

static bool counter_read(void *context, uint32_t *value)
{
    Device *d = context;
    if (++d->reads == d->at && d->injection == READ_FAIL) return false;
    *value = d->mark;
    return true;
}

static bool counter_advance(void *context, uint32_t expected)
{
    Device *d = context;
    assert(expected == d->mark);
    Injection injection = ++d->advances == d->at ? d->injection : NORMAL;
    if (injection == REFUSE) return false;
    if (injection == NO_PROGRESS) return true;
    ++d->mark;
    if (injection == LATE_DAMAGE) {
        d->trusted = d->records;
        d->records.primary.reserved ^= 1U;
    }
    return injection != COMMIT_FAIL;
}

static SyncBootReport attempt(Fixture *f, Device *d)
{
    *f = (Fixture){0};
    d->writes = d->reads = d->advances = 0;
    SyncPlatform p = {enter, leave, now, f};
    SyncBootMedia media = {&d->records.primary, &d->records.witness, record_write, d};
    SyncBootCheckpoint checkpoint = {counter_read, counter_advance, d};
    return sync_boot_init_checked_report(&f->sync, (SyncConfig){100,2000,3000}, p,
                                         (SyncChecks){0}, 1000, &media, &checkpoint);
}

static void expect_blocked(Bench *b, Device *d, SyncBootStage stage, SyncBootFault fault)
{
    SyncBootReport report = attempt(&b->f, d);
    assert(report.result == SYNC_BOOT_READ_ONLY && report.stage == stage && report.fault == fault);
    if (stage == SYNC_BOOT_CHECK) assert(!d->writes && !d->advances);
    diagnostic(b, 2);
}

static void expect_recovered(Bench *b, Device *d, uint32_t id)
{
    SyncBootReport report = attempt(&b->f, d);
    assert(report.result == SYNC_BOOT_READY && report.stage == SYNC_BOOT_DONE);
    assert(report.fault == SYNC_BOOT_FAULT_NONE && d->mark == id);
    recover(b, id);
}

static const char *const scenarios[] = {
    "normal", "bit_flip", "out_of_order", "rollback", "write_refuse", "write_cut", "write_damage",
    "read_fail", "refuse", "commit_fail", "no_progress", "late_damage"
};
static const char *const stages[] = {"check", "resume", "issue", "done"};
static const char *const faults[] = {
    "none", "config", "media", "record_parity", "record_order", "exhausted",
    "counter_missing", "counter_read", "counter_mismatch", "record_write",
    "record_verify", "counter_advance", "counter_verify"
};

static void trial(bool csv, Records snapshot, unsigned phase, Injection injection, unsigned at,
                  SyncBootStage stage, SyncBootFault fault, uint32_t next)
{
    Device d = {.records=snapshot, .trusted=snapshot, .mark=1, .injection=injection, .at=at};
    if (injection == FLIP) {
        uint32_t *words[] = {&d.records.primary.reserved, &d.records.witness.reserved,
                             &d.records.primary.issued_inverse, &d.records.witness.issued_inverse};
        *words[at/32] ^= UINT32_C(1) << (at%32);
    }
    if (injection == OUT_OF_ORDER) d.records.primary = factory.primary;
    if (injection == ROLLBACK) d.records = factory;
    Bench b;
    seed(&b);
    expect_blocked(&b, &d, stage, fault);
    uint32_t stopped = d.mark;
    if (injection == REFUSE || injection == NO_PROGRESS) assert(stopped == at);
    if (injection == COMMIT_FAIL || injection == LATE_DAMAGE) assert(stopped == at + 1);
    if (injection == READ_FAIL) assert(stopped == at);
    if (injection == WRITE_REFUSE || injection == WRITE_CUT || injection == WRITE_DAMAGE)
        assert(d.writes == at);

    /* 注入を止めても記録に異常が残れば再起動だけでは復旧しない。 */
    d.injection = NORMAL;
    bool repair = injection == FLIP || injection == OUT_OF_ORDER || injection == ROLLBACK ||
                  injection == WRITE_DAMAGE || injection == LATE_DAMAGE;
    if (repair) {
        SyncBootFault retained = fault == SYNC_BOOT_FAULT_RECORD_VERIFY ?
                                 SYNC_BOOT_FAULT_RECORD_PARITY : fault;
        expect_blocked(&b, &d, SYNC_BOOT_CHECK, retained);
        assert(d.mark == stopped);
        d.records = d.trusted;
    }
    expect_recovered(&b, &d, next);
    if (csv) printf("%s,%u,%u,%s,%s,%u,%u,%u\n", scenarios[injection], phase, at,
                    stages[stage], faults[fault], stopped, (unsigned)repair, next);
}

static void matrix(bool csv)
{
    for (unsigned phase = 0; phase <= 4; ++phase) {
        Fixture f;
        Records r = first_boot();
        Writer cut = {.cut=phase};
        if (phase) assert(issue(&f, &r, &cut) == SYNC_BOOT_READ_ONLY);
        uint32_t next = phase ? 3 : 2;
        for (unsigned bit = 0; bit < 128; ++bit)
            trial(csv, r, phase, FLIP, bit, SYNC_BOOT_CHECK, SYNC_BOOT_FAULT_RECORD_PARITY, next);
        if (!phase) {
            trial(csv, r, phase, OUT_OF_ORDER, 0, SYNC_BOOT_CHECK, SYNC_BOOT_FAULT_RECORD_ORDER, next);
            trial(csv, r, phase, ROLLBACK, 0, SYNC_BOOT_CHECK, SYNC_BOOT_FAULT_COUNTER_MISMATCH, next);
        }
        trial(csv, r, phase, READ_FAIL, 1, SYNC_BOOT_CHECK, SYNC_BOOT_FAULT_COUNTER_READ, next);

        /* 補完中の失敗なら次回は3、新規発行中なら予約した番号の次を発行。 */
        unsigned remaining = phase ? 4-phase : 0;
        for (unsigned i = 1; i <= remaining+4; ++i) {
            SyncBootStage stage = i <= remaining ? SYNC_BOOT_RESUME : SYNC_BOOT_ISSUE;
            uint32_t id = i <= remaining ? 3 : next+1;
            /* 最初の予約語を書けなかった場合だけ、新規番号は未消費。 */
            trial(csv, r, phase, WRITE_REFUSE, i, stage, SYNC_BOOT_FAULT_RECORD_WRITE,
                  i == remaining+1 ? next : id);
            trial(csv, r, phase, WRITE_CUT, i, stage, SYNC_BOOT_FAULT_RECORD_WRITE, id);
            trial(csv, r, phase, WRITE_DAMAGE, i, stage, SYNC_BOOT_FAULT_RECORD_VERIFY, id);
        }
        for (unsigned i = 1; i <= (phase ? 2U : 1U); ++i) {
            SyncBootStage stage = phase && i == 1 ? SYNC_BOOT_RESUME : SYNC_BOOT_ISSUE;
            trial(csv, r, phase, READ_FAIL, i+1, stage, SYNC_BOOT_FAULT_COUNTER_READ, i+2);
            trial(csv, r, phase, REFUSE, i, stage, SYNC_BOOT_FAULT_COUNTER_ADVANCE, i+2);
            trial(csv, r, phase, COMMIT_FAIL, i, stage, SYNC_BOOT_FAULT_COUNTER_ADVANCE, i+2);
            trial(csv, r, phase, NO_PROGRESS, i, stage, SYNC_BOOT_FAULT_COUNTER_VERIFY, i+2);
            trial(csv, r, phase, LATE_DAMAGE, i, stage, SYNC_BOOT_FAULT_RECORD_VERIFY, i+2);
        }
    }
}

static void boundaries(void)
{
    Bench b;
    seed(&b);
    Fixture *f = &b.f;
    Device d = {.records=first_boot(), .mark=1};
    SyncBootMedia media = {&d.records.primary, &d.records.witness, record_write, &d};
    SyncPlatform p = {enter, leave, now, f};
    SyncConfig config = {100,2000,3000};
    SyncChecks checks = {0};
    SyncBootReport report = sync_boot_init_report(&f->sync, config, (SyncPlatform){0},
                                                   checks, 1000, NULL);
    assert(report.result == SYNC_BOOT_INVALID && report.fault == SYNC_BOOT_FAULT_CONFIG);
    assert(report.stage == SYNC_BOOT_CHECK && !f->sync.initialized);
    report = sync_boot_init_report(&f->sync, config, p, checks, 1000, NULL);
    assert(report.result == SYNC_BOOT_READ_ONLY && report.fault == SYNC_BOOT_FAULT_MEDIA);
    diagnostic(&b, 2);
    report = sync_boot_init_checked_report(&f->sync, config, p, checks, 1000, &media, NULL);
    assert(report.result == SYNC_BOOT_READ_ONLY && report.fault == SYNC_BOOT_FAULT_COUNTER_MISSING);
    assert(!d.writes);
    diagnostic(&b, 2);

    d.injection = READ_FAIL;
    d.at = 1;
    for (unsigned i = 0; i < 3; ++i) {
        expect_blocked(&b, &d, SYNC_BOOT_CHECK, SYNC_BOOT_FAULT_COUNTER_READ);
        assert(d.reads == 1 && d.mark == 1);
    }

    /* 同じ更新拒否が続く間は未確認の番号を公開しない。 */
    d.injection = REFUSE;
    d.at = 1;
    expect_blocked(&b, &d, SYNC_BOOT_ISSUE, SYNC_BOOT_FAULT_COUNTER_ADVANCE);
    for (unsigned i = 0; i < 3; ++i) {
        expect_blocked(&b, &d, SYNC_BOOT_RESUME, SYNC_BOOT_FAULT_COUNTER_ADVANCE);
        assert(!d.writes && d.mark == 1);
    }
    d.injection = NORMAL;
    expect_recovered(&b, &d, 3);

    seed(&b);
    SyncBootRecord max = {UINT32_MAX, 0};
    d = (Device){.records={max,max}, .mark=INT32_MAX};
    expect_blocked(&b, &d, SYNC_BOOT_CHECK, SYNC_BOOT_FAULT_EXHAUSTED);
    assert(!d.reads && d.mark == INT32_MAX);
}

int main(int argc, char **argv)
{
    bool csv = argc == 2 && !strcmp(argv[1], "--csv");
    if (csv) puts("scenario,phase,position,stage,fault,counter_after_failure,records_restored,recovered_id");
    matrix(csv);
    boundaries();
    if (!csv) puts("ts_boot_diagnostics: all checks passed");
    return 0;
}
