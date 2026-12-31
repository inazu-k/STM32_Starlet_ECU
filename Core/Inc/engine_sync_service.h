#ifndef ENGINE_SYNC_SERVICE_H
#define ENGINE_SYNC_SERVICE_H

#include "engine_sync.h"

#define SYNC_QUEUE_CAPACITY 64U

typedef struct {
    uint32_t (*enter)(void *context);
    void (*leave)(void *context, uint32_t key);
    uint32_t (*now)(void *context);
    void *context;
} SyncPlatform;

typedef struct {
    uint32_t tick;
    uint32_t generation;
    uint8_t marker;    /* SyncMarker */
    uint8_t reference; /* SyncReference */
} SyncInputEvent;

/* mainで1件ずつ通知。FIRSTは正常な初回歯のみ。NEには周期・G・基準異常も含む。
 * tickは歯の取得時刻、停止期限、または欠落の復旧処理時刻。
 * coreは通知中のみ参照可。コールバックからサービスを再実行しない。 */
typedef enum {
    SYNC_EVENT_FIRST, SYNC_EVENT_NE, SYNC_EVENT_STOP, SYNC_EVENT_LOSS
} SyncEventKind;
typedef void (*SyncObserver)(void *context, SyncEventKind kind, uint32_t tick,
                             const EngineSync *core);

typedef struct {
    EngineSync core;
    uint32_t dropped_events;
    uint32_t recoveries;
    uint32_t stops;
    uint32_t sync_losses;
    uint32_t generation;
    uint32_t queued;
    uint32_t high_water;
    bool loss_pending;
    /* 停止後、棄却を含む最終処理歯から停止時間以上経過し、未処理入力なし。
     * 外部の監視健全性やエンジンの物理停止は保証しない。 */
    bool input_quiet;
} SyncStatus;

typedef struct {
    EngineSync core; /* Main context only. Use get_status rather than direct access. */
    SyncPlatform platform;
    SyncInputEvent queue[SYNC_QUEUE_CAPACITY];
    volatile uint32_t head, tail, count;
    volatile uint32_t dropped_events, high_water;
    volatile bool loss_pending;
    uint32_t generation, recoveries, stops, sync_losses;
    bool input_quiet; /* 空キューでの時刻確認後にのみ成立 */
    bool initialized;
} EngineSyncService;

/* Init with producer IRQ disabled. Hooks must exclude producer and restore mask. */
bool engine_sync_service_init(EngineSyncService *service, SyncConfig config,
                              SyncPlatform platform);
bool engine_sync_service_init_checked(EngineSyncService *service, SyncConfig config,
                                      SyncPlatform platform, SyncChecks checks);
/* Single producer ISR only; never call from a second/nested producer. */
void engine_sync_service_push_isr(EngineSyncService *service, uint32_t tick,
                                  bool g1, bool g2);
/* NEと同時に取得した基準をGと同じキュー要素に保存する。 */
void engine_sync_service_push_reference_isr(EngineSyncService *service, uint32_t tick,
                                            bool g1, bool g2, SyncReference reference);
void engine_sync_service_loss_isr(EngineSyncService *service);
/* Main only, bounded to at most one queue capacity of events per invocation. */
void engine_sync_service_run(EngineSyncService *service);
/* runと同じ件数制限で処理し、排他区間を抜けてから処理順に通知する。 */
void engine_sync_service_run_observed(EngineSyncService *service,
                                      SyncObserver observer, void *context);
/* Main only; locks to return a coherent result including pending input loss. */
SyncStatus engine_sync_service_get_status(EngineSyncService *service);

#endif
