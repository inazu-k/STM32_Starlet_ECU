#ifndef IGNITION_PLAN_H
#define IGNITION_PLAN_H

#include "ecu_maps.h"

/* 1コイルの仮想時計専用。進角は符号付きBTDC（絶対値720度未満）、ドウェル表はx=V、y=rpm、値=ms。
 * 各制約は外部指定。時刻と制約のtickはNEと同じ周波数で扱う。 */
typedef struct {
    const EcuMapStore *maps;
    EcuTable2 dwell_ms;
    EcuPhase phase;
    uint32_t timer_hz, max_dwell_ticks, min_off_ticks;
    float min_btdc, max_btdc;
    bool limits_valid;
} IgnitionConfig;

typedef struct { float map_kpa, battery_v; bool valid; } IgnitionInput;
typedef struct { float btdc, dwell_ms; uint32_t dwell_ticks; } IgnitionTiming;

typedef enum {
    IGN_OK, IGN_INVALID_INPUT, IGN_ANGLE_LIMIT, IGN_DWELL_LIMIT,
    IGN_TIME_RANGE, IGN_START_PAST, IGN_OFF_TIME, IGN_SYNC_LOST
} IgnitionIssue;

/* 失敗時は結果を消去。点火表は確定済みの面だけを参照する。 */
IgnitionIssue ignition_calculate(const IgnitionConfig *config, IgnitionInput input,
                                 float rpm, IgnitionTiming *result);

typedef enum { IGN_WAIT_SYNC, IGN_PENDING, IGN_CHARGING, IGN_FIRED } IgnitionStage;
typedef struct {
    IgnitionTiming timing;
    uint32_t start_tick, spark_tick;
    unsigned slot; /* #1圧縮TDCから180度ごとの位置0～3。気筒番号は割り当てない。 */
} IgnitionEvent;

typedef struct {
    IgnitionConfig config;
    IgnitionInput (*sample)(void *context, uint32_t tick);
    /* 仮想イベントの記録用。stageはIGN_CHARGINGまたはIGN_FIRED。 */
    void (*trace)(void *context, IgnitionStage stage, const IgnitionEvent *event);
    void *context;
    IgnitionStage stage;
    IgnitionEvent event;
    double next_tdc_deg; /* 現在歯から次に予約する圧縮TDCまでの符号付き進行角 */
    IgnitionIssue issue;
    bool stopped;
} IgnitionPlan;

/* 設定・コールバック以外はゼロ初期化。時計を固定し同期サービスから直列通知する。
 * 停止または異常時は試験を凍結し、通電中の記録を保持する。再許可は未定。
 * 通知・記録から再入しない。実出力・ISRには接続しない。 */
void ignition_sync_event(void *context, SyncEventKind kind, uint32_t tick,
                         const EngineSync *core);
/* 歯間の仮想時刻まで進める。その時刻までの同期・停止通知を先に全て処理する。
 * 32bit時刻は正順、処理間隔と各予約範囲は2^31 tick未満。 */
void ignition_advance(IgnitionPlan *plan, uint32_t now);

#endif
