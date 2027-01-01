#include "sync_boot.h"
#include <stddef.h>

/* 更新中の正当な1段階差と1ビット破損を区別する。 */
static uint32_t encode(uint32_t id)
{
    uint32_t parity = id;
    for (unsigned shift = 16; shift; shift >>= 1) parity ^= parity >> shift;
    return (id << 1) | (parity & 1U);
}

/* 更新順は主予約、照合予約、主確定、照合確定。先頭から連続して1進んだ
 * 途中状態を許す。どちらか片方を正しいと仮定して上書きしない。 */
static SyncBootFault read_ids(uint32_t *const words[4], uint32_t ids[4])
{
    for (unsigned i = 0; i < 4; ++i) {
        uint32_t code = i < 2 ? *words[i] : ~*words[i];
        ids[i] = code >> 1;
        if (encode(ids[i]) != code) return SYNC_BOOT_FAULT_RECORD_PARITY;
        if (i && ids[i] > ids[i - 1]) return SYNC_BOOT_FAULT_RECORD_ORDER;
    }
    return ids[0] - ids[3] <= 1 ? SYNC_BOOT_FAULT_NONE : SYNC_BOOT_FAULT_RECORD_ORDER;
}

/* 各語の代入は不可分と仮定し、書込み後に全語の値と順序を再照合する。 */
static SyncBootFault complete(const SyncBootMedia *media, uint32_t *const words[4],
                              uint32_t ids[4], uint32_t target)
{
    uint32_t code = encode(target);
    for (unsigned i = 0; i < 4; ++i) {
        if (ids[i] == target) continue;
        if (!media->write(media->context, words[i], i < 2 ? code : ~code))
            return SYNC_BOOT_FAULT_RECORD_WRITE;
        ids[i] = target;
        uint32_t actual[4];
        if (read_ids(words, actual) != SYNC_BOOT_FAULT_NONE) return SYNC_BOOT_FAULT_RECORD_VERIFY;
        for (unsigned j = 0; j < 4; ++j)
            if (actual[j] != ids[j]) return SYNC_BOOT_FAULT_RECORD_VERIFY;
    }
    return SYNC_BOOT_FAULT_NONE;
}

/* 全語が揃った後だけ独立カウンタを進め、更新中に生じた不一致も調べる。 */
static SyncBootFault confirm(const SyncBootCheckpoint *checkpoint, uint32_t *const words[4],
                             uint32_t target)
{
    uint32_t actual, ids[4];
    if (!checkpoint->advance(checkpoint->context, target - 1))
        return SYNC_BOOT_FAULT_COUNTER_ADVANCE;
    if (!checkpoint->read(checkpoint->context, &actual)) return SYNC_BOOT_FAULT_COUNTER_READ;
    if (actual != target) return SYNC_BOOT_FAULT_COUNTER_VERIFY;
    if (read_ids(words, ids) != SYNC_BOOT_FAULT_NONE || ids[0] != target || ids[3] != target)
        return SYNC_BOOT_FAULT_RECORD_VERIFY;
    return SYNC_BOOT_FAULT_NONE;
}

static SyncBootReport blocked(SyncBootStage stage, SyncBootFault fault)
{
    return (SyncBootReport){SYNC_BOOT_READ_ONLY, stage, fault};
}

static SyncBootReport initialize(EngineSyncService *s, SyncConfig config,
                                 SyncPlatform platform, SyncChecks checks, uint32_t valid_ticks,
                                 const SyncBootMedia *media, const SyncBootCheckpoint *checkpoint)
{
    if (!engine_sync_service_init_sampled(s, config, platform, checks, valid_ticks))
        return (SyncBootReport){SYNC_BOOT_INVALID, SYNC_BOOT_CHECK, SYNC_BOOT_FAULT_CONFIG};
    s->boot_read_only = true;
    if (!media || !media->primary || !media->witness || !media->write ||
        media->primary == media->witness) return blocked(SYNC_BOOT_CHECK, SYNC_BOOT_FAULT_MEDIA);

    uint32_t *words[] = {&media->primary->reserved, &media->witness->reserved,
                         &media->primary->issued_inverse, &media->witness->issued_inverse};
    uint32_t ids[4];
    SyncBootFault fault = read_ids(words, ids);
    if (fault != SYNC_BOOT_FAULT_NONE) return blocked(SYNC_BOOT_CHECK, fault);
    uint32_t last = ids[0];
    if (last == INT32_MAX) return blocked(SYNC_BOOT_CHECK, SYNC_BOOT_FAULT_EXHAUSTED);

    /* 全語が確定値、または先頭の1～4語だけが次の値なら再開可能。 */
    uint32_t mark = last;
    if (checkpoint) {
        if (!checkpoint->read || !checkpoint->advance)
            return blocked(SYNC_BOOT_CHECK, SYNC_BOOT_FAULT_COUNTER_MISSING);
        if (!checkpoint->read(checkpoint->context, &mark))
            return blocked(SYNC_BOOT_CHECK, SYNC_BOOT_FAULT_COUNTER_READ);
        if (mark > ids[3] || last - mark > 1)
            return blocked(SYNC_BOOT_CHECK, SYNC_BOOT_FAULT_COUNTER_MISMATCH);
    }

    /* 前回の予約を消費してから新規発行する。失敗時は記録を巻き戻さない。 */
    fault = complete(media, words, ids, last);
    if (fault == SYNC_BOOT_FAULT_NONE && checkpoint && mark < last)
        fault = confirm(checkpoint, words, last);
    if (fault != SYNC_BOOT_FAULT_NONE) return blocked(SYNC_BOOT_RESUME, fault);

    fault = complete(media, words, ids, last + 1);
    if (fault == SYNC_BOOT_FAULT_NONE && checkpoint)
        fault = confirm(checkpoint, words, last + 1);
    if (fault != SYNC_BOOT_FAULT_NONE) return blocked(SYNC_BOOT_ISSUE, fault);

    s->boot_id = last + 1;
    s->boot_read_only = false;
    return (SyncBootReport){SYNC_BOOT_READY, SYNC_BOOT_DONE, SYNC_BOOT_FAULT_NONE};
}

SyncBootReport sync_boot_init_report(EngineSyncService *s, SyncConfig config,
                                     SyncPlatform platform, SyncChecks checks, uint32_t valid_ticks,
                                     const SyncBootMedia *media)
{
    return initialize(s, config, platform, checks, valid_ticks, media, NULL);
}

SyncBootReport sync_boot_init_checked_report(EngineSyncService *s, SyncConfig config,
                                             SyncPlatform platform, SyncChecks checks,
                                             uint32_t valid_ticks, const SyncBootMedia *media,
                                             const SyncBootCheckpoint *checkpoint)
{
    const SyncBootCheckpoint missing = {0};
    return initialize(s, config, platform, checks, valid_ticks, media,
                      checkpoint ? checkpoint : &missing);
}

SyncBootResult sync_boot_init(EngineSyncService *s, SyncConfig config,
                              SyncPlatform platform, SyncChecks checks, uint32_t valid_ticks,
                              const SyncBootMedia *media)
{
    return sync_boot_init_report(s, config, platform, checks, valid_ticks, media).result;
}

SyncBootResult sync_boot_init_checked(EngineSyncService *s, SyncConfig config,
                                      SyncPlatform platform, SyncChecks checks, uint32_t valid_ticks,
                                      const SyncBootMedia *media, const SyncBootCheckpoint *checkpoint)
{
    return sync_boot_init_checked_report(s, config, platform, checks, valid_ticks,
                                         media, checkpoint).result;
}
