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

#endif
