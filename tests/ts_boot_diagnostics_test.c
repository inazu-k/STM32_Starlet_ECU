#include "ts_boot_diagnostics_fixture.h"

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

static void trial(bool csv, Records snapshot, unsigned phase, Injection injection, unsigned at,
                  SyncBootStage stage, SyncBootFault fault, uint32_t next)
{
    Device d = inject(snapshot, injection, at);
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
    bool repair = needs_record_repair(injection);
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
    matrix(csv, trial);
    boundaries();
    if (!csv) puts("ts_boot_diagnostics: all checks passed");
    return 0;
}
