#ifndef SYNC_REPLAY_H
#define SYNC_REPLAY_H

#include "engine_sync_service.h"

/* 模擬時計を固定して同期通知を最後まで処理し、歯間の再生上限を返す。
 * 初期化済みサービス専用。処理中に入力を追加しない。 */
static inline uint32_t sync_replay(EngineSyncService *service, SyncObserver observer, void *context)
{
    bool lost = service->loss_pending;
    engine_sync_service_run_observed(service, observer, context);
    /* 欠落復旧は停止判定前に戻るため、同じ模擬時刻でもう一度空キューを処理。 */
    if (lost) engine_sync_service_run_observed(service, observer, context);
    SyncPlatform clock = service->platform;
    uint32_t key = clock.enter(clock.context);
    uint32_t now = clock.now(clock.context);
    clock.leave(clock.context, key);
    return now;
}

#endif
