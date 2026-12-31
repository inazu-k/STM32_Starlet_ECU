#include "engine_sync.h"
#include "period_median.h"
#include <stddef.h>

static void invalidate(EngineSync *sync, SyncFault fault)
{
    sync->state = SYNC_SEARCH;
    sync->fault = fault;
    sync->tooth = 0;
    sync->teeth_since_marker = 0;
    sync->confirmations = 0;
    sync->period_ticks = 0;
    sync->previous[0] = sync->previous[1] = 0;
}

bool engine_sync_init(EngineSync *sync, SyncConfig config)
{
    return engine_sync_init_checked(sync, config, (SyncChecks){0});
}

bool engine_sync_init_checked(EngineSync *sync, SyncConfig config, SyncChecks checks)
{
    if (sync == NULL) return false;
    *sync = (EngineSync){0};
    sync->config = config;
    sync->checks = checks;
    bool ratio_ok = (!checks.min_permille && !checks.max_permille) ||
        (checks.min_permille && checks.min_permille < 1000 && checks.max_permille > 1000);
    sync->configured = ratio_ok && (!checks.require_reference || checks.reference_tooth < 24) &&
        config.min_period_ticks > 0 &&
        config.min_period_ticks <= config.max_period_ticks &&
        config.max_period_ticks < config.stop_timeout_ticks &&
        config.stop_timeout_ticks < UINT32_C(0x80000000);
    invalidate(sync, sync->configured ? SYNC_OK : SYNC_BAD_CONFIG);
    return sync->configured;
}

void engine_sync_tooth(EngineSync *sync, uint32_t tick, SyncMarker marker)
{
    (void)engine_sync_tooth_with_reference(sync, tick, marker, SYNC_REF_UNKNOWN);
}

static SyncFault check_period(const EngineSync *sync, uint32_t period)
{
    if (period < sync->config.min_period_ticks || period > sync->config.max_period_ticks)
        return SYNC_BAD_PERIOD;
    if (!sync->checks.min_permille || !sync->previous[0]) return SYNC_OK;
    /* 今回の入力は中央値に含めない。境界は有効、除算による丸めなし。 */
    uint64_t median = period_median(sync->previous[0], sync->previous[1], sync->period_ticks);
    uint64_t scaled = UINT64_C(1000) * period;
    if (scaled < median * sync->checks.min_permille) return SYNC_PERIOD_SHORT;
    if (scaled > median * sync->checks.max_permille) return SYNC_PERIOD_LONG;
    return SYNC_OK;
}

bool engine_sync_tooth_with_reference(EngineSync *sync, uint32_t tick,
                                      SyncMarker marker, SyncReference reference)
{
    if (sync == NULL || !sync->configured) return false;
    sync->last_edge_tick = tick;
    if (sync->have_ne) {
        uint32_t period = tick - sync->last_tick;
        SyncFault fault = check_period(sync, period);
        if (fault != SYNC_OK) {
            if (sync->rejected_edges != UINT32_MAX) ++sync->rejected_edges;
            invalidate(sync, fault);
            return false; /* 棄却したNEを時刻・位相の基準にしない。 */
        }
        if (sync->checks.min_permille) {
            sync->previous[0] = sync->previous[1];
            sync->previous[1] = sync->period_ticks;
        }
        sync->period_ticks = period;
    }
    /* G・独立基準だけの不一致はNE周期の棄却に含めない。 */
    sync->rejected_edges = 0;
    sync->capture_uncertain = false;
    sync->last_tick = tick;
    sync->have_ne = true;
    if (marker != SYNC_G_NONE && marker != SYNC_G1 && marker != SYNC_G2) {
        invalidate(sync, SYNC_BAD_MARKER);
        return false;
    }
    if (sync->checks.require_reference && reference != SYNC_REF_LOW && reference != SYNC_REF_HIGH) {
        invalidate(sync, SYNC_REFERENCE_UNAVAILABLE);
        return false;
    }

    bool anchor = sync->state == SYNC_SEARCH;
    if (anchor && marker == SYNC_G_NONE) return true;
    uint8_t tooth = anchor ? (marker == SYNC_G1 ? 0 : 12) : (sync->tooth + 1) % 24;
    /* 最初のGから同期成立までの全24歯と、成立後の各歯で照合する。 */
    if (sync->checks.require_reference &&
        (reference == SYNC_REF_HIGH) != (tooth == sync->checks.reference_tooth)) {
        invalidate(sync, SYNC_REFERENCE_MISMATCH);
        return false;
    }
    sync->tooth = tooth;
    if (anchor) {
        sync->state = SYNC_CANDIDATE;
        return true;
    }
    ++sync->teeth_since_marker;
    if (sync->teeth_since_marker == 12) {
        SyncMarker expected = sync->tooth == 0 ? SYNC_G1 : SYNC_G2;
        if (marker != expected) {
            invalidate(sync, marker == SYNC_G_NONE ?
                       SYNC_MISSING_MARKER : SYNC_BAD_MARKER);
            return false;
        }
        sync->teeth_since_marker = 0;
        if (sync->confirmations < 2) ++sync->confirmations;
        if (sync->confirmations == 2) {
            sync->state = SYNC_LOCKED;
            sync->fault = SYNC_OK;
        }
    } else if (marker != SYNC_G_NONE) {
        invalidate(sync, SYNC_BAD_MARKER);
        return false;
    }
    return true;
}

void engine_sync_poll(EngineSync *sync, uint32_t now)
{
    if (sync != NULL && sync->configured && sync->have_ne &&
        (uint32_t)(now - sync->last_tick) >= sync->config.stop_timeout_ticks) {
        /* 遅れて処理しても期限とその時点の観測結果を保存する。 */
        sync->last_stop = (SyncStopInfo){
            .evidence = sync->capture_uncertain ? SYNC_STOP_CAPTURE_LOSS :
                        sync->rejected_edges ? SYNC_STOP_REJECTED : SYNC_STOP_NO_EDGE,
            .deadline_tick = sync->last_tick + sync->config.stop_timeout_ticks,
            .last_edge_tick = sync->last_edge_tick,
            .rejected_edges = sync->rejected_edges
        };
        invalidate(sync, SYNC_TIMEOUT);
        sync->have_ne = false;
    }
}

void engine_sync_capture_loss(EngineSync *sync)
{
    if (sync == NULL || !sync->configured) return;
    sync->capture_uncertain = true;
    invalidate(sync, SYNC_CAPTURE_LOSS);
}
