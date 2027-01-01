#ifndef SYNC_BOOT_H
#define SYNC_BOOT_H

#include "engine_sync_service.h"

/* ホスト専用の独立した保持領域。両方とも初回だけ初期値を設定する。
 * 1語は31 bitの起動番号と偶数パリティ。従来のSyncBootCounterとは別形式。 */
typedef struct {
    uint32_t reserved, issued_inverse;
} SyncBootRecord;
#define SYNC_BOOT_RECORD_INITIALIZER {0, UINT32_MAX}

/* 2領域は互いに独立した通常RAM。writeは1語の記録と電源断を模擬する。
 * 失敗時はfalse。保持領域を自動で初期化せず、物理Flashは渡さない。 */
typedef struct {
    SyncBootRecord *primary, *witness;
    bool (*write)(void *context, uint32_t *word, uint32_t value);
    void *context;
} SyncBootMedia;

typedef enum {
    SYNC_BOOT_INVALID, SYNC_BOOT_READ_ONLY, SYNC_BOOT_READY
} SyncBootResult;

/* 初期化中は入力禁止。READ_ONLYでは番号を発行せず、検証済みの保存表の
 * 診断読出しだけを許す。復旧は次回の初期化からやり直す。 */
SyncBootResult sync_boot_init(EngineSyncService *service, SyncConfig config,
                              SyncPlatform platform, SyncChecks checks, uint32_t valid_ticks,
                              const SyncBootMedia *media);

/* 主・照合記録と独立したホスト用の単調カウンタ。初期値は0。
 * advanceは現在値がexpectedの場合だけ不可分に1進める。失敗時は
 * 更新済みの可能性がある。readの成功時は永続化済みの現在値を返す。 */
typedef struct {
    bool (*read)(void *context, uint32_t *id);
    bool (*advance)(void *context, uint32_t expected);
    void *context;
} SyncBootCheckpoint;

/* この方式では独立カウンタが必須。欠落時も二重記録だけで起動しない。 */
SyncBootResult sync_boot_init_checked(EngineSyncService *service, SyncConfig config,
                                      SyncPlatform platform, SyncChecks checks, uint32_t valid_ticks,
                                      const SyncBootMedia *media, const SyncBootCheckpoint *checkpoint);

/* その起動で最初に検出した異常。物理的な故障箇所や更新の成否は推定しない。 */
typedef enum {
    SYNC_BOOT_FAULT_NONE,
    SYNC_BOOT_FAULT_CONFIG,
    SYNC_BOOT_FAULT_MEDIA,
    SYNC_BOOT_FAULT_RECORD_PARITY,
    SYNC_BOOT_FAULT_RECORD_ORDER,
    SYNC_BOOT_FAULT_EXHAUSTED,
    SYNC_BOOT_FAULT_COUNTER_MISSING,
    SYNC_BOOT_FAULT_COUNTER_READ,
    SYNC_BOOT_FAULT_COUNTER_MISMATCH,
    SYNC_BOOT_FAULT_RECORD_WRITE,
    SYNC_BOOT_FAULT_RECORD_VERIFY,
    SYNC_BOOT_FAULT_COUNTER_ADVANCE,
    SYNC_BOOT_FAULT_COUNTER_VERIFY
} SyncBootFault;

typedef enum {
    SYNC_BOOT_CHECK,  /* 初期化と保持値の検査 */
    SYNC_BOOT_RESUME, /* 前回の未完了分を確定 */
    SYNC_BOOT_ISSUE,  /* 新しい番号を確定 */
    SYNC_BOOT_DONE
} SyncBootStage;

typedef struct {
    SyncBootResult result;
    SyncBootStage stage;
    SyncBootFault fault;
} SyncBootReport;

/* 各初期化APIの詳細版。同じ起動ではどちらか一方だけを呼ぶ。
 * 原因の参照には戻り値を保持する。再呼出しは次の起動として扱う。 */
SyncBootReport sync_boot_init_report(EngineSyncService *service, SyncConfig config,
                                     SyncPlatform platform, SyncChecks checks, uint32_t valid_ticks,
                                     const SyncBootMedia *media);
SyncBootReport sync_boot_init_checked_report(EngineSyncService *service, SyncConfig config,
                                             SyncPlatform platform, SyncChecks checks,
                                             uint32_t valid_ticks, const SyncBootMedia *media,
                                             const SyncBootCheckpoint *checkpoint);

#endif
