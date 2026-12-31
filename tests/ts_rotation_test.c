#include "ts_burn_fixture.h"

/* 独立した観測が届く模擬時計。NEと共通のtickで、実車用の期限は未定。 */
enum { VALID = 1000 };

static void report(Fixture *f, SyncRotation state)
{
    engine_sync_service_report_rotation(&f->sync, state);
}

static void prerequisites(void)
{
    Fixture f = {0};
    SyncConfig config = {100, 2000, 3000};
    SyncPlatform p = {enter, leave, now, &f};
    assert(!engine_sync_service_init_monitored(&f.sync, config, p, (SyncChecks){0}, 0));
    assert(!f.sync.initialized);
    assert(!engine_sync_service_init_monitored(&f.sync, config, p, (SyncChecks){0},
                                               UINT32_C(0x80000000)));
    assert(!f.sync.initialized);

    init_with_monitor(&f, VALID);
    report(&f, SYNC_ROTATION_STOPPED);
    assert(!ecu_maps_begin(&f.store, ready.permit));
    stop(&f);
    assert(!ecu_maps_begin(&f.store, ready.permit));
    /* NEが途絶えたままでも、独立監視で回転中なら初回の設定も禁止。 */
    for (unsigned i = 0; i < 20; ++i) {
        f.tick += VALID / 2;
        report(&f, SYNC_ROTATION_MOVING);
        assert(!ecu_maps_begin(&f.store, ready.permit));
    }
    report(&f, SYNC_ROTATION_DISABLED);
    assert(engine_sync_service_get_status(&f.sync).rotation == SYNC_ROTATION_FAULT);
    assert(!ecu_maps_begin(&f.store, ready.permit));

    load_with_monitor(&f, VALID);
    assert(!ecu_maps_begin(&f.store, (EcuMapPermit){false,true,true}));
    assert(!ecu_maps_begin(&f.store, (EcuMapPermit){true,false,true}));
    assert(!ecu_maps_begin(&f.store, (EcuMapPermit){true,true,false}));
    engine_sync_service_push_isr(&f.sync, f.tick, false, false);
    report(&f, SYNC_ROTATION_STOPPED);
    assert(!begin(&f, ready));
    f.tick += 3000;
    engine_sync_service_run(&f.sync);
    assert(!begin(&f, ready));
    report(&f, SYNC_ROTATION_STOPPED);
    assert(begin(&f, ready));
    modify(&f);
    engine_sync_service_loss_isr(&f.sync);
    report(&f, SYNC_ROTATION_STOPPED);
    assert(!ts_edit_poll(&f.edit, ready));
    unchanged(&f);
}

static void freshness(void)
{
    Fixture f;
    init_with_monitor(&f, VALID);
    f.tick = UINT32_MAX - 4500;
    stop(&f);
    report(&f, SYNC_ROTATION_STOPPED);
    f.tick += VALID - 1;
    assert(ecu_maps_begin(&f.store, ready.permit));
    ++f.tick;
    assert(!ecu_maps_stage(&f.store, ready.permit, ECU_MAP_VE, ve, 8));
    assert(engine_sync_service_get_status(&f.sync).rotation == SYNC_ROTATION_EXPIRED);
    /* 定期処理で失効した後は、時刻が一周しても停止報告を再利用しない。 */
    for (unsigned i = 0; i < 4; ++i) {
        f.tick += UINT32_C(0x40000000) - 1;
        engine_sync_service_run(&f.sync);
    }
    assert(!ecu_maps_begin(&f.store, ready.permit));

    load_with_monitor(&f, VALID);
    assert(begin(&f, ready));
    modify(&f);
    for (unsigned i = 0; i < 5; ++i) {
        f.tick += VALID - 1;
        report(&f, SYNC_ROTATION_STOPPED);
        assert(ts_edit_poll(&f.edit, ready));
    }
    uint8_t expected[PAGE];
    read_all(&f, expected);
    assert(ts_edit_apply(&f.edit, ready, expected, PAGE));
    assert(ecu_maps_active(&f.store)[0].values[3] == 64);
    /* 世代番号の周回で失効を見落とさない。 */
    f.sync.rotation_epoch = UINT32_MAX - 1;
    report(&f, SYNC_ROTATION_FAULT);
    report(&f, SYNC_ROTATION_STOPPED);
    assert(!ecu_maps_begin(&f.store, ready.permit));
}

typedef enum { MOVING, UNKNOWN, FAULT, EXPIRE, TRANSIENT, LATE_REFRESH, CASES } Fault;

static void disrupt(Fixture *f, Fault fault)
{
    switch (fault) {
    case MOVING: report(f, SYNC_ROTATION_MOVING); break;
    case UNKNOWN: report(f, SYNC_ROTATION_UNKNOWN); break;
    case FAULT: report(f, SYNC_ROTATION_FAULT); break;
    case EXPIRE: f->tick += VALID; break;
    case TRANSIENT:
        /* 編集APIを一度も呼ばない間に回転を検出し、再び停止した。 */
        report(f, SYNC_ROTATION_MOVING);
        report(f, SYNC_ROTATION_STOPPED);
        break;
    case LATE_REFRESH:
        f->tick += VALID;
        report(f, SYNC_ROTATION_STOPPED);
        break;
    default: assert(false);
    }
}

static void interrupted(void)
{
    for (Fault fault = MOVING; fault < CASES; ++fault) {
        Bench b;
        setup_with_monitor(&b, VALID);
        prepare(&b, 1);
        uint8_t expected[PAGE];
        read_all(&b.f, expected);
        disrupt(&b.f, fault);
        assert(!ts_edit_apply(&b.f.edit, ready, expected, PAGE));
        unchanged(&b.f);
        for (TsBurnPhase phase = TS_BURN_ERASE; phase <= TS_BURN_FINISH; ++phase) {
            setup_with_monitor(&b, VALID);
            save(&b, 0);
            prepare(&b, 1);
            assert(start(&b));
            advance_to(&b, phase);
            disrupt(&b.f, fault);
            assert(ts_burn_step(&b.burn, ready, true) == TS_BURN_FAILED);
            assert(!b.media.record[1].marker);
            unchanged(&b.f);
            boot(&b, 1, active(&b.f));
        }
    }
}

static void restart(void *context) { disrupt(context, TRANSIENT); }
static void expire(void *context) { disrupt(context, EXPIRE); }

static void publication(void)
{
    /* 検証後、RAM切替と保存完了印の最終排他に入る直前に失効させる。 */
    for (unsigned burn = 0; burn <= 1; ++burn) {
        for (unsigned stale = 0; stale <= 1; ++stale) {
            Bench b;
            setup_with_monitor(&b, VALID);
            save(&b, 0);
            prepare(&b, 1);
            Fixture *f = &b.f;
            uint8_t expected[PAGE];
            if (burn) {
                assert(start(&b));
                advance_to(&b, TS_BURN_FINISH);
            } else {
                read_all(f, expected);
            }
            f->interrupt = stale ? expire : restart;
            f->interrupt_at = 3;
            if (burn) assert(ts_burn_step(&b.burn, ready, true) == TS_BURN_FAILED);
            else assert(!ts_edit_apply(&f->edit, ready, expected, PAGE));
            assert(!f->interrupt_at && !b.media.record[1].marker);
            unchanged(f);
            boot(&b, 1, active(f));
            /* 再識別と新しい停止確認を経た別の編集は成功する。 */
            report(f, SYNC_ROTATION_STOPPED);
            save(&b, 1);
            boot(&b, 2, active(f));
        }
    }
}

int main(void)
{
    prerequisites();
    freshness();
    interrupted();
    publication();
    puts("ts_rotation: all checks passed");
    return 0;
}
