#ifndef INJECTION_FUEL_H
#define INJECTION_FUEL_H

#include "ecu_maps.h"
#include "injection_sync.h"

/* 模擬時計専用。sampleは予約判定するNE時刻の物理量を返す。rpmは同期側で上書き。
 * edgeは仮想タイマの記録用（省略可）。実出力やサービス再入に使用しない。 */
typedef struct {
    const EcuMapStore *maps;
    EcuTable1 dead_ms;
    float stoich_afr, injector_mass_per_ms, crank_factor;
    EcuPhase phase;
    float end_a_deg;
    bool end_calibrated;
    EcuFuelInput (*sample)(void *context, uint32_t tick);
    void (*edge)(void *context, uint32_t tick, unsigned group, bool active);
    void *context;
} InjectionFuelConfig;

typedef struct {
    InjectionSync sync;
    InjectionFuelConfig config;
    double remaining_deg[2]; /* 前の歯から各終了角までの進行角 */
    /* グループ別累積件数。入力・校正・時刻範囲などの不成立はrejected。
     * cycle_shortは要求幅だけで同じ組の1周期を超えた回数。見送り件数と重複する。 */
    struct { uint32_t reserved, late, overlap, rejected, cycle_short; } count[2];
} InjectionFuel;

/* sync.timer_hzとconfigを指定し、残りはゼロ初期化。設定変更は停止中のみ。
 * 模擬NE投入後、時計を固定して直列実行する。歯間も空キューで呼出し可。
 * 入力と時計は時刻順、処理間隔は2^31 tick未満。 */
void injection_fuel_run(InjectionFuel *fuel, EngineSyncService *service);

/* 他の計画と同期通知を共有する場合はrunの代わりにこちらを使う。
 * 同期通知を時刻順に渡し、未処理の通知を残さず歯間の時計を進める。 */
void injection_fuel_event(void *context, SyncEventKind kind, uint32_t tick,
                          const EngineSync *core);
void injection_fuel_advance(InjectionFuel *fuel, uint32_t until);

#endif
