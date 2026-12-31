#ifndef ENGINE_SIMULATION_H
#define ENGINE_SIMULATION_H

#include "ignition_plan.h"
#include "injection_fuel.h"

/* 記録専用。indexは噴射では組0/1、点火ではTDC位置0～3。 */
typedef enum { SIM_INJ_START, SIM_INJ_END, SIM_DWELL_START, SIM_SPARK } EngineSimEdge;
/* 未開始予約の比較試験専用。ゼロ初期化では従来の固定予約を維持する。 */
typedef enum { SIM_FIXED, SIM_LATEST, SIM_MEDIAN3 } EngineSimTiming;

typedef struct {
    InjectionFuel fuel;
    IgnitionPlan ignition;
    /* validは共通入力の有効性。rpmは同期側で算出し、空気質量は噴射だけで使う。 */
    EcuFuelInput (*sample)(void *context, uint32_t tick);
    void (*trace)(void *context, uint32_t tick, EngineSimEdge edge, unsigned index);
    void *context;
    EngineSimTiming timing; /* 試験開始前に指定 */
    /* 以下は内部状態と累積件数。blocked_updatesは更新できなかった候補の数。 */
    uint32_t periods[2];
    double pending_deg[2];
    bool have_spark;
    uint32_t last_spark;
    uint32_t fuel_updates, spark_updates, blocked_updates;
    EcuFuelInput cached;
    bool sampled;
} EngineSimulation;

/* ゼロ初期化後、両計画の校正設定と共通のsample、任意のtraceを指定する。
 * 各計画のコールバックとcontextは内部用。模擬時計を固定し、入力追加・再入は禁止。
 * サービス・マップ・周波数・位相の設定不一致ならキューを消費せずfalse。
 * trueは再生完了。各計画の診断値を別に確認する。実出力には接続しない。 */
bool engine_simulation_run(EngineSimulation *sim, EngineSyncService *service);

#endif
