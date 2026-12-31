#include "engine_sync_service.h"
#include <assert.h>
#include <stdio.h>

static const SyncConfig config = {100, 2000, 3000};
static const SyncChecks ratio = {.min_permille = 600, .max_permille = 1700};

static void limits(void)
{
    EngineSync s;
    const SyncChecks bad[] = {
        {.min_permille = 600}, {.max_permille = 1700},
        {.min_permille = 1000, .max_permille = 1700},
        {.min_permille = 600, .max_permille = 1000},
        {.require_reference = true, .reference_tooth = 24}
    };
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; ++i) {
        assert(!engine_sync_init_checked(&s, config, bad[i]));
        assert(s.fault == SYNC_BAD_CONFIG && !s.configured);
    }

    /* 周回をまたぐ3周期は900,1000,1500。判定基準は直前値ではなく1000。 */
    const unsigned periods[] = {99, 599, 600, 1700, 1701, 2001};
    const SyncFault reasons[] = {SYNC_BAD_PERIOD, SYNC_PERIOD_SHORT, SYNC_OK,
                                 SYNC_OK, SYNC_PERIOD_LONG, SYNC_BAD_PERIOD};
    for (unsigned i = 0; i < sizeof periods / sizeof *periods; ++i) {
        assert(engine_sync_init_checked(&s, config, ratio));
        uint32_t t = UINT32_MAX - 2000;
        engine_sync_tooth(&s, t, SYNC_G1);
        engine_sync_tooth(&s, t + 900, SYNC_G_NONE);
        engine_sync_tooth(&s, t + 1900, SYNC_G_NONE);
        t += 3400;
        engine_sync_tooth(&s, t, SYNC_G_NONE);
        engine_sync_tooth(&s, t + periods[i], SYNC_G_NONE);
        assert(s.fault == reasons[i]);
        if (s.fault == SYNC_OK) {
            assert(s.tooth == 4 && s.period_ticks == periods[i]);
        } else {
            assert(s.state == SYNC_SEARCH && s.last_tick == t && !s.period_ticks);
            assert(!s.previous[0] && !s.previous[1]);
            engine_sync_poll(&s, t + 2999);
            assert(s.have_ne);
            engine_sync_poll(&s, t + 3000);
            assert(!s.have_ne && s.fault == SYNC_TIMEOUT);
        }
    }

    /* 比率の積が32 bitを超える例。大きな周期でも1 tick差を区別する。 */
    assert(engine_sync_init_checked(&s, (SyncConfig){1, 2000000000, 2100000000}, ratio));
    for (unsigned i = 0; i <= 3; ++i) engine_sync_tooth(&s, i * 1000000000U, SYNC_G_NONE);
    engine_sync_tooth(&s, s.last_tick + 1700000000U, SYNC_G_NONE);
    assert(s.period_ticks == 1700000000U);
    engine_sync_tooth(&s, s.last_tick + 1700000001U, SYNC_G_NONE);
    assert(s.fault == SYNC_PERIOD_LONG);
}

static SyncMarker marker(unsigned n)
{
    return n % 24 == 0 ? SYNC_G1 : n % 24 == 12 ? SYNC_G2 : SYNC_G_NONE;
}

static void phase(void)
{
    EngineSync s;
    SyncChecks checks = {.require_reference = true};
    for (unsigned start = 0; start <= 12; start += 12) {
        for (unsigned index = 0; index < 24; ++index) {
            checks.reference_tooth = index;
            assert(engine_sync_init_checked(&s, config, checks));
            for (unsigned i = 0; i <= 24; ++i) {
                unsigned n = start + i;
                SyncReference ref = n % 24 == index ? SYNC_REF_HIGH : SYNC_REF_LOW;
                EngineSync wrong = s;
                assert(!engine_sync_tooth_with_reference(&wrong, i * 1000, marker(n),
                        ref == SYNC_REF_LOW ? SYNC_REF_HIGH : SYNC_REF_LOW));
                assert(wrong.state == SYNC_SEARCH && wrong.fault == SYNC_REFERENCE_MISMATCH);
                assert(engine_sync_tooth_with_reference(&s, i * 1000, marker(n), ref));
                assert(s.state == (i < 24 ? SYNC_CANDIDATE : SYNC_LOCKED));
            }
            engine_sync_tooth(&s, 25000, SYNC_G_NONE);
            assert(s.fault == SYNC_REFERENCE_UNAVAILABLE && s.state == SYNC_SEARCH);
            assert(!s.period_ticks && s.last_tick == 25000);
        }
    }
}

static uint32_t enter(void *context) { (void)context; return 0; }
static void leave(void *context, uint32_t key) { (void)context; assert(!key); }
static uint32_t now(void *context) { return *(uint32_t *)context; }

static void invalid_first(void *context, SyncEventKind kind, uint32_t tick, const EngineSync *s)
{
    assert(kind == SYNC_EVENT_NE && s->fault == SYNC_REFERENCE_UNAVAILABLE);
    assert(tick == s->last_tick && !s->period_ticks);
    ++*(unsigned *)context;
}

static void queued(void)
{
    uint32_t tick = 0;
    EngineSyncService service;
    SyncChecks checks = ratio;
    checks.require_reference = true;
    checks.reference_tooth = 5;
    assert(engine_sync_service_init_checked(&service, config,
                                           (SyncPlatform){enter, leave, now, &tick}, checks));
    unsigned calls = 0;
    engine_sync_service_push_isr(&service, tick, true, false);
    engine_sync_service_run_observed(&service, invalid_first, &calls);
    assert(calls == 1);
    for (unsigned i = 0; i <= 24; ++i) {
        tick += 1000;
        engine_sync_service_push_reference_isr(&service, tick, marker(i) == SYNC_G1,
            marker(i) == SYNC_G2, i == 5 ? SYNC_REF_HIGH : SYNC_REF_LOW);
    }
    engine_sync_service_run(&service);
    assert(service.core.state == SYNC_LOCKED && service.core.fault == SYNC_OK);
    /* 許容範囲内で1歯が早まり次で戻る波形は両検査を通過する。 */
    tick += 650;
    engine_sync_service_push_reference_isr(&service, tick, false, false, SYNC_REF_LOW);
    tick += 1350;
    engine_sync_service_push_reference_isr(&service, tick, false, false, SYNC_REF_LOW);
    engine_sync_service_run(&service);
    assert(service.core.state == SYNC_LOCKED && service.core.tooth == 2 && !service.sync_losses);
    tick += 1000;
    engine_sync_service_push_reference_isr(&service, tick, false, false, SYNC_REF_HIGH);
    engine_sync_service_run(&service);
    assert(service.core.fault == SYNC_REFERENCE_MISMATCH && service.sync_losses == 1);
    assert(!service.core.previous[0] && !service.core.previous[1]);
    for (unsigned i = 0; i < 3; ++i) {
        tick += 1000;
        engine_sync_service_push_reference_isr(&service, tick, false, false, SYNC_REF_LOW);
    }
    engine_sync_service_run(&service);
    assert(service.core.previous[0]);
    engine_sync_service_loss_isr(&service);
    engine_sync_service_run(&service);
    assert(service.core.fault == SYNC_CAPTURE_LOSS && !service.core.previous[0]);
}

int main(void)
{
    limits();
    phase();
    queued();
    puts("engine_sync_checks: all checks passed");
    return 0;
}
