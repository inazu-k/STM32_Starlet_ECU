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
static bool read_ids(uint32_t *const words[4], uint32_t ids[4])
{
    for (unsigned i = 0; i < 4; ++i) {
        uint32_t code = i < 2 ? *words[i] : ~*words[i];
        ids[i] = code >> 1;
        if (encode(ids[i]) != code || (i && ids[i] > ids[i - 1])) return false;
    }
    return ids[0] - ids[3] <= 1;
}

/* 各語の代入は不可分と仮定し、書込み後に全語の値と順序を再照合する。 */
static bool complete(const SyncBootMedia *media, uint32_t *const words[4],
                     uint32_t ids[4], uint32_t target)
{
    uint32_t code = encode(target);
    for (unsigned i = 0; i < 4; ++i) {
        if (ids[i] == target) continue;
        if (!media->write(media->context, words[i], i < 2 ? code : ~code)) return false;
        ids[i] = target;
        uint32_t actual[4];
        if (!read_ids(words, actual)) return false;
        for (unsigned j = 0; j < 4; ++j)
            if (actual[j] != ids[j]) return false;
    }
    return true;
}

/* 全語が揃った後だけ独立カウンタを進め、更新中に生じた不一致も調べる。 */
static bool confirm(const SyncBootCheckpoint *checkpoint, uint32_t *const words[4],
                    uint32_t target)
{
    uint32_t actual, ids[4];
    return checkpoint->advance(checkpoint->context, target - 1) &&
           checkpoint->read(checkpoint->context, &actual) && actual == target &&
           read_ids(words, ids) && ids[0] == target && ids[3] == target;
}

static SyncBootResult initialize(EngineSyncService *s, SyncConfig config,
                                 SyncPlatform platform, SyncChecks checks, uint32_t valid_ticks,
                                 const SyncBootMedia *media, const SyncBootCheckpoint *checkpoint)
{
    if (!engine_sync_service_init_sampled(s, config, platform, checks, valid_ticks))
        return SYNC_BOOT_INVALID;
    s->boot_read_only = true;
    if (!media || !media->primary || !media->witness || !media->write ||
        media->primary == media->witness) return SYNC_BOOT_READ_ONLY;

    uint32_t *words[] = {&media->primary->reserved, &media->witness->reserved,
                         &media->primary->issued_inverse, &media->witness->issued_inverse};
    uint32_t ids[4];
    if (!read_ids(words, ids) || ids[0] == INT32_MAX) return SYNC_BOOT_READ_ONLY;
    /* 前回予約した番号は公開済みか判断せず消費する。次の番号の確定前には
     * 読出し専用を解除しない。 */
    uint32_t last = ids[0];
    uint32_t mark = last;
    /* 全語が確定値、または先頭の1～4語だけが次の値なら再開可能。 */
    if (checkpoint && (!checkpoint->read || !checkpoint->advance ||
        !checkpoint->read(checkpoint->context, &mark) || mark > ids[3] || last - mark > 1))
        return SYNC_BOOT_READ_ONLY;
    if (!complete(media, words, ids, last) ||
        (checkpoint && mark < last && !confirm(checkpoint, words, last)) ||
        !complete(media, words, ids, last + 1) ||
        (checkpoint && !confirm(checkpoint, words, last + 1)))
        return SYNC_BOOT_READ_ONLY;
    s->boot_id = last + 1;
    s->boot_read_only = false;
    return SYNC_BOOT_READY;
}

SyncBootResult sync_boot_init(EngineSyncService *s, SyncConfig config,
                              SyncPlatform platform, SyncChecks checks, uint32_t valid_ticks,
                              const SyncBootMedia *media)
{
    return initialize(s, config, platform, checks, valid_ticks, media, NULL);
}

SyncBootResult sync_boot_init_checked(EngineSyncService *s, SyncConfig config,
                                      SyncPlatform platform, SyncChecks checks, uint32_t valid_ticks,
                                      const SyncBootMedia *media, const SyncBootCheckpoint *checkpoint)
{
    const SyncBootCheckpoint missing = {0};
    return initialize(s, config, platform, checks, valid_ticks, media,
                      checkpoint ? checkpoint : &missing);
}
