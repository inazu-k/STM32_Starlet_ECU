#include "injection_fuel.h"
#include "sync_replay.h"

#define HALF UINT32_C(0x80000000)

static void increment(uint32_t *count)
{
    if (*count != UINT32_MAX) ++*count;
}

static void trace(InjectionFuel *f, uint32_t tick, unsigned g, bool active)
{
    if (f->config.edge) f->config.edge(f->config.context, tick, g, active);
}

/* 指定時刻までの期限を古い順に再生する。各組に終了1件と未開始1件まで。
 * 同じtickに旧パルス終了と新パルス開始が重なる場合も両方記録する。 */
void injection_fuel_advance(InjectionFuel *f, uint32_t until)
{
    if (!f) return;
    InjectionPlan *p = &f->sync.plan;
    for (;;) {
        bool found = false;
        uint32_t oldest = 0;
        for (unsigned g = 0; g < 2; ++g) {
            const InjectionPulse *q = &p->group[g];
            if (!q->active && !q->pending) continue;
            uint32_t age = until - (q->active ? q->active_end : q->start);
            if (age < HALF && (!found || age > oldest)) {
                found = true;
                oldest = age;
            }
        }
        if (!found) return;
        uint32_t tick = until - oldest;
        InjectionPlan before = *p;
        injection_plan_advance(p, tick);
        for (unsigned g = 0; g < 2; ++g) {
            const InjectionPulse *q = &before.group[g];
            if (q->active && q->active_end == tick) trace(f, tick, g, false);
            if (q->pending && q->start == tick) trace(f, tick, g, true);
        }
    }
}

static uint32_t pulse_width(InjectionFuel *f, uint32_t tick, bool both)
{
    const InjectionFuelConfig *c = &f->config;
    const EcuTable2 *maps = ecu_maps_active(c->maps);
    if (!maps || !c->sample) return 0;
    EcuFuelConfig fuel = {
        .ve = maps[ECU_MAP_VE], .lambda = maps[ECU_MAP_LAMBDA], .dead_ms = c->dead_ms,
        .stoich_afr = c->stoich_afr, .injector_mass_per_ms = c->injector_mass_per_ms,
        .crank_factor = c->crank_factor
    };
    EcuFuelInput input = c->sample(c->context, tick);
    input.rpm = f->sync.rpm;
    EcuFuelResult result;
    if (!ecu_fuel(&fuel, input, both, &result)) return 0;
    /* 仮想時計では終了角と同じく1 tick未満を切り捨てる。 */
    double ticks = (double)result.pulse_ms * f->sync.timer_hz / 1000.0;
    return ticks >= 1 && ticks < HALF ? (uint32_t)ticks : 0;
}

static void record(InjectionFuel *f, unsigned g, InjectionReserve result)
{
    switch (result) {
    case INJ_RESERVED: increment(&f->count[g].reserved); break;
    case INJ_SKIP_LATE: increment(&f->count[g].late); break;
    case INJ_SKIP_OVERLAP: increment(&f->count[g].overlap); break;
    case INJ_BAD_REQUEST: increment(&f->count[g].rejected); break;
    }
}

static void simultaneous(InjectionFuel *f, uint32_t tick, uint32_t period)
{
    uint32_t width = pulse_width(f, tick, true);
    InjectionPlan next = f->sync.plan;
    /* 片側だけの開始を避け、両組をまとめて確定する。 */
    InjectionReserve result = injection_reserve(&next, 0, tick, width, width);
    if (result == INJ_RESERVED) result = injection_reserve(&next, 1, tick, width, width);
    if (result == INJ_RESERVED) f->sync.plan = next;
    for (unsigned g = 0; g < 2; ++g) {
        if (width > 12ULL * period) increment(&f->count[g].cycle_short);
        record(f, g, result);
    }
}

static void angled(InjectionFuel *f, uint32_t tick, const EngineSync *core)
{
    float angle;
    const InjectionFuelConfig *c = &f->config;
    bool entering = f->sync.last_action == INJ_MODE_CHANGED;
    if (!c->end_calibrated || !ecu_phase_angle(&c->phase, core, &angle)) {
        if (entering) {
            record(f, 0, INJ_BAD_REQUEST);
            record(f, 1, INJ_BAD_REQUEST);
        }
        return;
    }

    bool sampled = false;
    uint32_t width = 0;
    for (unsigned g = 0; g < 2; ++g) {
        /* 切替時と、直前の30度で終了角を通過した歯だけで次回を判定。
         * 見送り後も同じ終了角の再試行はしない。 */
        double distance = injection_end_distance(angle, c->end_a_deg, g);
        bool crossed = distance > f->remaining_deg[g];
        f->remaining_deg[g] = distance;
        if (!entering && !crossed) continue;
        uint32_t delay;
        if (!injection_end_delay(angle, c->end_a_deg, g, core->period_ticks, &delay)) {
            record(f, g, INJ_BAD_REQUEST);
            continue;
        }
        if (!sampled) {
            width = pulse_width(f, tick, false);
            sampled = true;
        }
        /* 初回の開始時刻超過と、720度すべて使っても不足する場合を区別する。 */
        if (width > 24ULL * core->period_ticks) increment(&f->count[g].cycle_short);
        record(f, g, injection_reserve(&f->sync.plan, g, tick, delay, width));
    }
}

void injection_fuel_event(void *context, SyncEventKind kind, uint32_t tick, const EngineSync *core)
{
    InjectionFuel *f = context;
    if (!f) return;
    InjectionPlan *p = &f->sync.plan;
    /* 欠落時刻は不明。復旧時刻までの未開始分を遡って生成しない。 */
    if (kind == SYNC_EVENT_LOSS) {
        injection_cancel_pending(p);
        injection_sync_event(&f->sync, kind, tick, core);
        return;
    }
    injection_fuel_advance(f, tick - 1);
    if (kind == SYNC_EVENT_STOP) {
        f->remaining_deg[0] = f->remaining_deg[1] = 0;
        for (unsigned g = 0; g < 2; ++g)
            if (p->group[g].active) trace(f, tick, g, false);
    }
    injection_sync_event(&f->sync, kind, tick, core);
    if (kind != SYNC_EVENT_NE) return;
    if (f->sync.last_action == INJ_NEEDS_POLICY) injection_cancel_pending(p);
    /* 同時刻の停止・方式変更・異常を未開始予約より先に反映する。 */
    injection_fuel_advance(f, tick);
    if (f->sync.last_action == INJ_BOTH_DUE) simultaneous(f, tick, core->period_ticks);
    else if (!f->sync.control.policy_required && f->sync.control.mode == INJ_ANGLED)
        angled(f, tick, core);
    injection_fuel_advance(f, tick);
}

void injection_fuel_run(InjectionFuel *f, EngineSyncService *service)
{
    if (!f || !service || !service->initialized) return;
    uint32_t now = sync_replay(service, injection_fuel_event, f);
    injection_fuel_advance(f, now);
}
