#ifndef ENGINE_SYNC_SERVICE_H
#define ENGINE_SYNC_SERVICE_H

#include "engine_sync.h"
#include "sync_sample.h"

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

/* ホスト専用。電源断をまたぐ2語の論理モデル。初回だけ初期値を設定する。
 * 設定マップの保存世代と独立に保持し、物理Flashを直接渡さない。 */
typedef struct {
    uint32_t reserved, issued_inverse;
} SyncBootCounter;
#define SYNC_BOOT_COUNTER_INITIALIZER {0, UINT32_MAX}

/* 設定変更用の独立監視。NEの同期・停止判定には使用しない。 */
typedef enum {
    SYNC_ROTATION_UNKNOWN, SYNC_ROTATION_STOPPED, SYNC_ROTATION_MOVING,
    SYNC_ROTATION_FAULT, SYNC_ROTATION_EXPIRED, SYNC_ROTATION_DISABLED,
    SYNC_ROTATION_INITIAL_STOPPED /* 起動後NE未取得。整備モード専用の停止観測 */
} SyncRotation;

/* 観測元の時刻と連番。再送時に採番し直さない。通信上の形式は規定しない。 */
typedef struct {
    SyncRotation state;
    uint32_t observed_tick;
    uint32_t sequence;
} SyncRotationSample;

typedef struct {
    EngineSync core;
    SyncRotation rotation;
    uint32_t rotation_epoch; /* 停止報告の失効回数。飽和時は編集禁止。 */
    bool rotation_motion_seen; /* 時刻付き監視で今回の運転中に回転を確認済み */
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
    uint32_t boot_id; /* 0は従来構成または診断読出し専用 */
    uint32_t rotation_valid_ticks, rotation_tick, rotation_epoch;
    SyncRotation rotation;
    struct {
        SyncSampleWindow window;
        bool enabled, motion_seen, stopped_early, initial_blocked;
    } samples;
    bool input_quiet; /* 空キューでの時刻確認後にのみ成立 */
    bool initialized;
    bool boot_read_only; /* 起動番号を確定できない場合の診断読出し専用 */
} EngineSyncService;

/* Init with producer IRQ disabled. Hooks must exclude producer and restore mask. */
bool engine_sync_service_init(EngineSyncService *service, SyncConfig config,
                              SyncPlatform platform);
bool engine_sync_service_init_checked(EngineSyncService *service, SyncConfig config,
                                      SyncPlatform platform, SyncChecks checks);
/* 独立監視を必須にするホスト評価用。報告の有効期間はNE時計の1～INT32_MAX tick。 */
bool engine_sync_service_init_monitored(EngineSyncService *service, SyncConfig config,
                                        SyncPlatform platform, SyncChecks checks,
                                        uint32_t valid_ticks);
/* 観測時刻・連番と直前の運転中の回転確認を必須にするホスト評価用。
 * 有効期間はNE時計の1～INT32_MAX tick。従来の報告APIとの混用は不可。 */
bool engine_sync_service_init_sampled(EngineSyncService *service, SyncConfig config,
                                      SyncPlatform platform, SyncChecks checks,
                                      uint32_t valid_ticks);
/* 起動ごとに新しい番号を確定して時刻付き監視を開始する。初期化中は入力禁止。
 * 成功時は起動番号、失敗時は0。番号は受信時に付け直さない。 */
uint32_t engine_sync_service_init_boot(EngineSyncService *service, SyncConfig config,
                                       SyncPlatform platform, SyncChecks checks,
                                       uint32_t valid_ticks, SyncBootCounter *counter);
SyncRotation engine_sync_service_report_boot_sample(EngineSyncService *service,
                                                    uint32_t boot_id, SyncRotationSample sample);
/* mainで同期処理と直列に呼ぶ。観測時刻はNEと同じ時計、連番は観測ごとに+1。
 * 戻り値は処理後の監視状態。停止報告だけでは編集許可にならない。 */
SyncRotation engine_sync_service_report_sample(EngineSyncService *service,
                                               SyncRotationSample sample);
/* 最新の独立観測を取得した時だけ呼ぶ。保存済みの値を再送して期限を延長しない。
 * 報告とNE入力を同じplatformの排他で保護する。状態不明・異常も必ず通知する。 */
void engine_sync_service_report_rotation(EngineSyncService *service, SyncRotation state);
/* 設定確定直前の再確認用。呼出し側がplatformの排他を保持すること。 */
bool engine_sync_service_rotation_allows_locked(EngineSyncService *service, uint32_t epoch);
/* 複数の監視期限を同時に確認する場合は、同じ排他内で読んだ現在時刻を渡す。 */
bool engine_sync_service_rotation_allows_at_locked(EngineSyncService *service, uint32_t epoch,
                                                   uint32_t now);
/* 起動番号付きの時刻監視で、NE・取得欠落・回転の履歴がない場合に限る。
 * 呼出し側が同じ排他内で整備モードと始動防止も別途確認する。 */
bool engine_sync_service_initial_stop_locked(EngineSyncService *service, uint32_t epoch,
                                              uint32_t now);
/* 時刻の信頼性を失った場合に同じ排他内で回転報告を失効させる。 */
void engine_sync_service_expire_rotation_locked(EngineSyncService *service, uint32_t now);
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
