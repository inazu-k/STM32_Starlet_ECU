#ifndef INJECTION_SYNC_H
#define INJECTION_SYNC_H

#include "engine_sync_service.h"
#include "injection_plan.h"

/* timer_hzにNE時刻の周波数を設定し、他のフィールドはゼロ初期化する。
 * main専用の論理状態。累積要求数は停止後も保持し、実噴射回数とは区別する。 */
typedef struct {
    uint32_t timer_hz;
    InjectionControl control;
    InjectionPlan plan;
    float rpm;
    InjectionAction last_action;
    uint32_t both_requests;
    uint32_t last_both_tick;
} InjectionSync;

/* contextはInjectionSync。同期サービスから歯・停止・欠落を順に受け、
 * 方式と既存の論理予約を更新する。パルスの生成・実出力は行わない。 */
void injection_sync_event(void *context, SyncEventKind kind, uint32_t tick,
                          const EngineSync *core);

#endif
