#ifndef ENGINE_SIMULATION_H
#define ENGINE_SIMULATION_H

#include "ignition_plan.h"
#include "injection_fuel.h"

/* 記録専用。indexは噴射では組0/1、点火ではTDC位置0～3。 */
typedef enum { SIM_INJ_START, SIM_INJ_END, SIM_DWELL_START, SIM_SPARK } EngineSimEdge;
typedef struct {
    InjectionFuel fuel;
    IgnitionPlan ignition;
    /* validは共通入力の有効性。rpmは同期側で算出し、空気質量は噴射だけで使う。 */
    EcuFuelInput (*sample)(void *context, uint32_t tick);
    void (*trace)(void *context, uint32_t tick, EngineSimEdge edge, unsigned index);
    void *context;
    EcuFuelInput cached;
    bool sampled;
} EngineSimulation;

/* ゼロ初期化後、両計画の校正設定と共通のsample、任意のtraceを指定する。
 * 各計画のコールバックとcontextは内部用。模擬時計を固定し、入力追加・再入は禁止。
 * サービス・マップ・周波数・位相の設定不一致ならキューを消費せずfalse。
 * trueは再生完了。各計画の診断値を別に確認する。実出力には接続しない。 */
bool engine_simulation_run(EngineSimulation *sim, EngineSyncService *service);

#endif
