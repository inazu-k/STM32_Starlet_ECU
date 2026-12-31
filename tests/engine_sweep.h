#ifndef ENGINE_SWEEP_H
#define ENGINE_SWEEP_H

#include "engine_sim_fixture.h"

/* 試験点・時間は比較専用。各回転数の歯時刻を累積で丸め、端数を持ち越す。 */
static const unsigned speeds[] = {300, 500, 800, 1500, 3000, 5000, 6500, 7500, 8000};
#define SPEED_COUNT (sizeof speeds / sizeof *speeds)

static inline uint32_t tooth_time(unsigned n, unsigned rpm)
{
    return (uint32_t)(((n + 1) * UINT64_C(5000000) + rpm / 2) / rpm);
}

/* 累積歯時刻に同じ疑似乱数列の取得ジッタを加える。 */
static inline uint32_t capture_tick(double time, unsigned jitter, uint32_t *seed)
{
    *seed = *seed * UINT32_C(1664525) + UINT32_C(1013904223);
    int noise = (int)((*seed >> 8) % (2 * jitter + 1)) - (int)jitter;
    return (uint32_t)(time + 0.5 + noise);
}

static inline const char *method_name(EngineSimTiming method)
{
    const char *names[] = {"fixed", "latest", "median3"};
    return names[method];
}

/* 模擬入力のみ。基準はGやデコーダと独立に、入力生成前の物理歯番号から作る。 */
typedef enum { BASELINE, RATIO, RATIO_REFERENCE } Validation;
enum { INDEX_TOOTH = 5 };

static inline void push_sample(Fixture *f, unsigned n, bool extra, bool g1, bool g2)
{
    if (f->service.core.checks.require_reference) {
        SyncReference ref = !extra && n % 24 == INDEX_TOOTH ? SYNC_REF_HIGH : SYNC_REF_LOW;
        engine_sync_service_push_reference_isr(&f->service, f->now, g1, g2, ref);
    } else {
        engine_sync_service_push_isr(&f->service, f->now, g1, g2);
    }
}

static inline void setup_checked(Fixture *f, EngineSimTiming method, bool short_pulses,
                                 Validation validation)
{
    static const float dwell[] = {1.5f};
    SyncChecks checks = {0};
    if (validation != BASELINE)
        checks = (SyncChecks){600, 1700, validation == RATIO_REFERENCE, INDEX_TOOTH};
    init_checked(f, 0, 168, checks);
    f->sim.timing = method;
    if (short_pulses) {
        f->input.air_mass_at_100_ve = 10; /* 角度指定時は2 ms */
        f->sim.ignition.config.dwell_ms.values = dwell;
    }
}

static inline void setup(Fixture *f, EngineSimTiming method, bool short_pulses)
{
    setup_checked(f, method, short_pulses, BASELINE);
}

static inline const char *issue_name(IgnitionIssue issue)
{
    switch (issue) {
    case IGN_OK: return "ok";
    case IGN_START_PAST: return "start_past";
    case IGN_DWELL_LIMIT: return "dwell_limit";
    case IGN_OFF_TIME: return "off_time";
    case IGN_SYNC_LOST: return "lost";
    default: assert(false); return "unexpected";
    }
}

#endif
