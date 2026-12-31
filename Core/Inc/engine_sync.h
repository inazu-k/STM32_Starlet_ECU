#ifndef ENGINE_SYNC_H
#define ENGINE_SYNC_H

#include <stdbool.h>
#include <stdint.h>

typedef enum { SYNC_G_NONE, SYNC_G1, SYNC_G2, SYNC_G_INVALID } SyncMarker;
typedef enum { SYNC_SEARCH, SYNC_CANDIDATE, SYNC_LOCKED } SyncState;
typedef enum {
    SYNC_OK, SYNC_BAD_CONFIG, SYNC_BAD_PERIOD, SYNC_BAD_MARKER,
    SYNC_MISSING_MARKER, SYNC_TIMEOUT, SYNC_CAPTURE_LOSS,
    SYNC_PERIOD_SHORT, SYNC_PERIOD_LONG, SYNC_REFERENCE_UNAVAILABLE,
    SYNC_REFERENCE_MISMATCH
} SyncFault;

typedef struct {
    uint32_t min_period_ticks;
    uint32_t max_period_ticks;
    uint32_t stop_timeout_ticks;
} SyncConfig;

/* 追加検査は初期化時のみ指定。全項目0で従来動作。 */
typedef struct {
    uint16_t min_permille, max_permille; /* 直前3周期の中央値比。両方0で無効。 */
    bool require_reference;
    uint8_t reference_tooth; /* 720度に1回だけ独立基準がHighとなる歯 (0～23) */
} SyncChecks;

typedef enum { SYNC_REF_UNKNOWN, SYNC_REF_LOW, SYNC_REF_HIGH } SyncReference;

/* 最終有効NEから停止期限直前までの観測結果。物理停止の証明ではない。 */
typedef enum {
    SYNC_STOP_NONE, SYNC_STOP_NO_EDGE, SYNC_STOP_REJECTED, SYNC_STOP_CAPTURE_LOSS
} SyncStopEvidence;

typedef struct {
    SyncStopEvidence evidence;
    uint32_t deadline_tick;
    uint32_t last_edge_tick; /* 周期棄却を含む最終処理歯。取得欠落時は参考値。 */
    uint32_t rejected_edges;
} SyncStopInfo;

typedef struct {
    SyncConfig config;
    SyncChecks checks;
    uint32_t previous[2]; /* period_ticksより前の2周期。0は履歴不足。 */
    SyncState state;
    SyncFault fault;
    uint32_t last_tick;      /* 停止判定用の最終有効NE */
    uint32_t last_edge_tick; /* 診断用。周期棄却でも更新 */
    uint32_t rejected_edges; /* 最終有効NE後の連続周期棄却数。上限で飽和 */
    SyncStopInfo last_stop;  /* 再始動後も次の停止まで保持 */
    uint32_t period_ticks;
    uint8_t tooth; /* Valid absolute phase only when state == SYNC_LOCKED. */
    uint8_t teeth_since_marker;
    uint8_t confirmations;
    bool capture_uncertain; /* 取得欠落後、有効なNE時刻を再取得するまで */
    bool have_ne;
    bool configured;
} EngineSync;

/* All calls must be serialized. No output control is performed by this module. */
bool engine_sync_init(EngineSync *sync, SyncConfig config);
bool engine_sync_init_checked(EngineSync *sync, SyncConfig config, SyncChecks checks);
/*
 * One call per acquired NE falling edge, in chronological order. marker is
 * the paired GPIO snapshot: NONE=both low, G1=only G1 high, G2=only G2 high,
 * INVALID=both high or an unreliable snapshot. The acquisition layer must
 * guarantee the documented G setup/hold time and pair samples with NE events.
 * tick is the acquisition-layer timestamp, not main processing time. A GPIO
 * IRQ timestamp includes interrupt latency. Config units must match.
 * Unsigned 32-bit tick wrap is supported; gaps >= 2^31 ticks are not supported.
 */
void engine_sync_tooth(EngineSync *sync, uint32_t tick, SyncMarker marker);
/* NE取得時点の独立した位相基準を渡す。従来APIはUNKNOWN。
 * 今回の歯が周期・マーカ・基準の検査に合格したときのみtrue。 */
bool engine_sync_tooth_with_reference(EngineSync *sync, uint32_t tick,
                                      SyncMarker marker, SyncReference reference);
/* Call regularly, after queued teeth drain, on the same tick timeline.
 * After a long gap, poll BEFORE feeding a new tooth to clear stale timing.
 */
void engine_sync_poll(EngineSync *sync, uint32_t now);
/* Signal capture overrun, lost queue entries or other untrusted input. */
void engine_sync_capture_loss(EngineSync *sync);

#endif
