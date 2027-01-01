#ifndef SYNC_SAMPLE_H
#define SYNC_SAMPLE_H

#include <stdbool.h>
#include <stdint.h>

/* NE時計を使う監視報告の順序。報告元ごとに別の状態を保持する。 */
typedef struct {
    uint32_t sequence, after_tick;
    bool have_sequence;
} SyncSampleWindow;

typedef enum { SYNC_SAMPLE_OK, SYNC_SAMPLE_EXPIRED, SYNC_SAMPLE_FAULT } SyncSampleResult;

/* 逆行・重複では連番を戻さない。欠番は拒否し、次の連番で復帰可能にする。
 * 観測時刻の下限は呼出し側が状態の検証後に更新する。 */
static inline SyncSampleResult sync_sample_check(SyncSampleWindow *w, uint32_t now,
                                                 uint32_t valid_ticks, uint32_t observed_tick,
                                                 uint32_t sequence)
{
    uint32_t step = sequence - w->sequence;
    if (w->have_sequence && (!step || step > INT32_MAX)) return SYNC_SAMPLE_FAULT;
    bool gap = w->have_sequence && step != 1;
    w->sequence = sequence;
    w->have_sequence = true;
    if (gap) return SYNC_SAMPLE_FAULT;

    uint32_t age = now - observed_tick;
    if (age > INT32_MAX) return SYNC_SAMPLE_FAULT;
    if (age >= valid_ticks) return SYNC_SAMPLE_EXPIRED;
    if (age >= now - w->after_tick) return SYNC_SAMPLE_FAULT;
    return SYNC_SAMPLE_OK;
}

#endif
