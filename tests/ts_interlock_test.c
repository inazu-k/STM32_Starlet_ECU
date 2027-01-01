#include "ts_burn_fixture.h"

enum { MONITOR = 1, OUTPUT = 2, RESERVED = 4, START = 8 };
typedef enum {
    BEGIN, POLL, WRITE, READ, APPLY, BURN, ERASE, HEADER, DATA, CRC, VERIFY, FINISH
} Stage;
typedef enum { HELD, PULSE, LATE, LATE_PULSE } Timing;
static const char *stages[] = {
    "begin", "poll", "write", "read", "apply", "burn", "erase", "header",
    "data", "crc", "verify", "finish"
};
static const char *timings[] = {"held", "pulse", "late", "late_pulse"};

static TsEditContext conditions(unsigned lost)
{
    TsEditContext ctx = ready;
    ctx.permit = (EcuMapPermit){!(lost & MONITOR), !(lost & OUTPUT), !(lost & RESERVED)};
    return ctx;
}

static void report(Fixture *f, unsigned lost)
{
    ecu_maps_report_interlock(&f->store, conditions(lost).permit, !(lost & START));
}

/* 回転中にNEが途絶え、独立監視が新しい時刻・連番で停止を誤報し続ける。 */
static void false_stop(Bench *b, bool guarded)
{
    setup(b);
    save(b, 0);
    Fixture *f = &b->f;
    init(f);
    SyncPlatform platform = {enter,leave,now,f};
    assert(engine_sync_service_init_sampled(&f->sync, (SyncConfig){100,2000,3000},
                                             platform, (SyncChecks){0}, 1000));
    if (guarded)
        assert(ecu_maps_init_guarded(&f->store, &f->sync, profile.shapes, f->ram, 2 * WORDS));
    assert(ts_storage_restore(&b->media, &f->store) == 1);
    for (unsigned i = 0; i < 2; ++i) {
        f->tick += 1000;
        engine_sync_service_push_isr(&f->sync, f->tick, false, false);
        engine_sync_service_run(&f->sync);
    }
    SyncRotationSample moving = {SYNC_ROTATION_MOVING, f->tick, 1};
    assert(engine_sync_service_report_sample(&f->sync, moving) == SYNC_ROTATION_MOVING);
    for (unsigned i = 0; i < 6; ++i) {
        f->tick += 500;
        engine_sync_service_run(&f->sync);
    }
    for (unsigned seq = 2; seq <= 4; ++seq) {
        f->tick += 100;
        SyncRotationSample stopped = {SYNC_ROTATION_STOPPED, f->tick, seq};
        assert(engine_sync_service_report_sample(&f->sync, stopped) == SYNC_ROTATION_STOPPED);
    }
    if (guarded) assert(!begin(f, ready)); /* 初回の外部報告前 */
    report(f, 0);
}

/* 最後の排他区間に入る直前、操作引数の取得後に割込み相当の通知を入れる。 */
static unsigned late_loss;
static bool recover_immediately;

static void interrupt(void *context)
{
    Fixture *f = context;
    assert(f->store.editing && active(f)[7] == 40);
    report(f, late_loss);
    if (recover_immediately) report(f, 0);
}

static bool attempt(Stage stage, Timing timing, unsigned lost, bool guarded)
{
    Bench b;
    false_stop(&b, guarded);
    Fixture *f = &b.f;
    uint8_t page[PAGE] = {0};
    if (stage != BEGIN) prepare(&b, 1);
    if (stage >= APPLY) read_all(f, page);
    if (stage >= ERASE) {
        assert(ts_burn_begin(&b.burn, &b.media, &f->edit, ready, true, page, PAGE));
        advance_to(&b, (TsBurnPhase)(TS_BURN_ERASE + stage - ERASE));
        if (stage == DATA) { /* 途中まで書いた記録を残す */
            for (unsigned i = 0; i < WORDS / 2; ++i)
                assert(ts_burn_step(&b.burn, ready, true) == TS_BURN_PENDING);
        }
    }

    TsEditContext ctx = ready;
    bool inhibited = true;
    if (timing == HELD) {
        report(f, lost);
        ctx = conditions(lost);
        inhibited = !(lost & START);
    } else if (timing == PULSE) {
        report(f, lost);
        report(f, 0);
    } else {
        assert(stage == APPLY || stage == FINISH);
        late_loss = lost;
        recover_immediately = timing == LATE_PULSE;
        f->interrupt = interrupt;
        /* 監視と確定前の2回の照合で、外部条件有効時は各1回排他が増える。 */
        f->interrupt_at = guarded ? 5 : 3;
    }

    bool accepted;
    const float cell = 77;
    const uint8_t request[] = {'M','1',0,0,0,4};
    switch (stage) {
    case BEGIN: accepted = begin(f, ctx); break;
    case POLL: accepted = ts_edit_poll(&f->edit, ctx); break;
    case WRITE:
        accepted = ts_edit_write(&f->edit, ctx, ECU_MAP_VE, ECU_MAP_CELLS, 3, &cell, 1);
        break;
    case READ:
        accepted = ts_edit_read(&f->edit, ctx, request, sizeof request, page, 4) == 4;
        break;
    case APPLY: accepted = ts_edit_apply(&f->edit, ctx, page, PAGE); break;
    case BURN:
        accepted = ts_burn_begin(&b.burn, &b.media, &f->edit, ctx, inhibited, page, PAGE);
        break;
    default:
        accepted = ts_burn_step(&b.burn, ctx, inhibited) != TS_BURN_FAILED;
        break;
    }
    assert(!f->interrupt_at);
    assert(accepted == (!guarded && timing != HELD));
    if (accepted) {
        if (stage == APPLY || stage == FINISH) assert(active(f)[7] == 64);
        if (stage == FINISH) boot(&b, 2, active(f));
        return true;
    }

    /* 復帰後に旧作業を再実行できず、確定済みの全表と保存世代が一致する。 */
    report(f, 0);
    assert(!b.media.record[1].marker && b.burn.phase == TS_BURN_IDLE);
    assert(!memcmp(active(f), b.slots[0], PAGE));
    boot(&b, 1, active(f));
    if (stage != BEGIN) {
        unchanged(f);
        assert(!ts_edit_poll(&f->edit, ready));
        assert(!ts_edit_apply(&f->edit, ready, page, PAGE));
        assert(ts_burn_step(&b.burn, ready, true) == TS_BURN_FAILED);
        assert(!begin(f, ready));
    }
    identify(f);
    assert(begin(f, ready) && !ts_edit_changes(&f->edit));
    assert(!memcmp(f->ram + (1U - f->store.active) * WORDS, active(f), PAGE));
    ts_edit_cancel(&f->edit);
    return false;
}

static void controls(void)
{
    Bench b;
    false_stop(&b, true);
    Fixture *f = &b.f;
    /* 報告と操作引数のどちらが不許可でも開始できない。 */
    report(f, MONITOR);
    assert(!begin(f, ready));
    report(f, 0);
    assert(!begin(f, conditions(OUTPUT)));
    /* 始動防止は保存時の条件。RAM編集だけなら解除中も可能。 */
    report(f, START);
    prepare(&b, 1);
    uint8_t page[PAGE] = {0};
    read_all(f, page);
    assert(ts_edit_apply(&f->edit, ready, page, PAGE));
    assert(active(f)[7] == 64);
    prepare(&b, 2);
    assert(!start(&b)); /* 引数が許可でも実際の報告は解除中 */
    prepare(&b, 2);
    report(f, 0);
    assert(start(&b)); /* 保存開始までに始動防止を確認できた */
    advance_to(&b, TS_BURN_FINISH);
    assert(ts_burn_step(&b.burn, ready, true) == TS_BURN_SAVED);
    boot(&b, 2, active(f));
    /* 同一内容の再送でも失効を無視せず、既存の完了印を残す。 */
    prepare(&b, 0);
    assert(start(&b) && b.burn.reuse);
    report(f, START);
    report(f, 0);
    assert(ts_burn_step(&b.burn, ready, true) == TS_BURN_FAILED);
    boot(&b, 2, active(f));
    save(&b, 0);
    boot(&b, 2, active(f));
}

int main(int argc, char **argv)
{
    bool csv = argc == 2 && !strcmp(argv[1], "--csv");
    if (csv) puts("stage,timing,loss_mask,legacy_accepted,guarded_accepted");
    for (Stage stage = BEGIN; stage <= FINISH; ++stage) {
        for (Timing timing = HELD; timing <= LATE_PULSE; ++timing) {
            /* 開始前に復帰した条件は新しい作業に持ち越さない。 */
            if (timing == PULSE && stage == BEGIN) continue;
            if (timing >= LATE && stage != APPLY && stage != FINISH) continue;
            /* 保存開始前に復帰した始動防止だけは失効対象外。 */
            bool include_start = stage > BURN || (stage == BURN && timing == HELD);
            for (unsigned mask = 1; mask < (include_start ? 16U : 8U); ++mask) {
                bool legacy = attempt(stage, timing, mask, false);
                bool guarded = attempt(stage, timing, mask, true);
                if (csv) printf("%s,%s,%u,%u,%u\n", stages[stage], timings[timing], mask,
                                legacy, guarded);
            }
        }
    }
    controls();
    if (!csv) puts("ts_interlock: all checks passed");
    return 0;
}
