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

static inline const char *method_name(EngineSimTiming method)
{
    const char *names[] = {"fixed", "latest", "median3"};
    return names[method];
}

static inline void setup(Fixture *f, EngineSimTiming method, bool short_pulses)
{
    static const float dwell[] = {1.5f};
    init(f, 0, 168);
    f->sim.timing = method;
    if (short_pulses) {
        f->input.air_mass_at_100_ve = 10; /* 角度指定時は2 ms */
        f->sim.ignition.config.dwell_ms.values = dwell;
    }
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
