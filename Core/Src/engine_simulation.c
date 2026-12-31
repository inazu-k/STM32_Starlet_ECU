#include "engine_simulation.h"
#include "sync_replay.h"

/* 同じ歯で両計画が要求した場合も取得は1回。時計周回後に値を持ち越さない。 */
static EcuFuelInput sample(void *context, uint32_t tick)
{
    EngineSimulation *s = context;
    if (!s->sampled) {
        s->cached = s->sample(s->context, tick);
        s->sampled = true;
    }
    return s->cached;
}

static IgnitionInput ignition_input(void *context, uint32_t tick)
{
    EcuFuelInput in = sample(context, tick);
    return (IgnitionInput){in.map_kpa, in.battery_v, in.valid};
}

static void fuel_edge(void *context, uint32_t tick, unsigned group, bool active)
{
    EngineSimulation *s = context;
    if (s->trace) s->trace(s->context, tick, active ? SIM_INJ_START : SIM_INJ_END, group);
}

static void ignition_edge(void *context, IgnitionStage stage, const IgnitionEvent *event)
{
    EngineSimulation *s = context;
    bool start = stage == IGN_CHARGING;
    if (!start) {
        s->last_spark = event->spark_tick;
        s->have_spark = true;
    }
    if (s->trace) s->trace(s->context, start ? event->start_tick : event->spark_tick,
                           start ? SIM_DWELL_START : SIM_SPARK, event->slot);
}

/* 点火側の各期限まで噴射を先に進め、歯間のイベントを時刻順に記録する。
 * 同時刻の記録順は噴射→点火。実割込みの優先順位は規定しない。 */
static void advance(EngineSimulation *s, uint32_t until)
{
    IgnitionPlan *p = &s->ignition;
    while (!p->stopped && p->issue == IGN_OK &&
           (p->stage == IGN_PENDING || p->stage == IGN_CHARGING)) {
        uint32_t tick = p->stage == IGN_PENDING ? p->event.start_tick : p->event.spark_tick;
        if ((uint32_t)(until - tick) >= UINT32_C(0x80000000)) break;
        injection_fuel_advance(&s->fuel, tick);
        ignition_advance(p, tick);
    }
    injection_fuel_advance(&s->fuel, until);
}

static void count_update(uint32_t *n)
{
    if (*n < UINT32_MAX) ++*n;
}

/* 同一の目標角だけを追跡する。既に間に合わない場合は旧予約を維持し、
 * 次周期への繰越し・幅の短縮・実行中の変更をしない。 */
static bool predict(double degrees, uint32_t period, uint32_t width, uint32_t *delay)
{
    double ticks = degrees * period / 30.0;
    if (!(ticks >= width && ticks < UINT32_C(0x80000000))) return false;
    *delay = (uint32_t)ticks;
    return true;
}

static void retime_fuel(EngineSimulation *s, unsigned g, uint32_t tick, uint32_t period)
{
    InjectionPlan candidate = s->fuel.sync.plan;
    InjectionPulse *q = &candidate.group[g];
    uint32_t width = q->end - q->start;
    uint32_t delay;
    s->pending_deg[g] -= 30;
    q->pending = false;
    if (!predict(s->pending_deg[g], period, width, &delay) ||
        injection_reserve(&candidate, g, tick, delay, width) != INJ_RESERVED) {
        count_update(&s->blocked_updates);
        return;
    }
    if (q->end != s->fuel.sync.plan.group[g].end) {
        s->fuel.sync.plan = candidate;
        count_update(&s->fuel_updates);
    }
}

static void retime_ignition(EngineSimulation *s, uint32_t tick, uint32_t period, uint32_t measured)
{
    IgnitionPlan *p = &s->ignition;
    IgnitionEvent *e = &p->event;
    /* next_tdc_degは予約済みの次のTDCを指す。予約時のBTDCと通電幅は固定。 */
    double remaining = p->next_tdc_deg - 180.0 - e->timing.btdc;
    uint32_t width = e->timing.dwell_ticks;
    uint32_t off = p->config.min_off_ticks;
    uint32_t delay;
    /* 中央値で予測する場合も実測周期の時間予算を緩めない。 */
    uint32_t shorter = measured < period ? measured : period;
    if (!predict(remaining, period, width, &delay) ||
        (uint64_t)width + off > 6ULL * shorter ||
        (s->have_spark && (uint64_t)(uint32_t)(tick - s->last_spark) + (delay - width) < off)) {
        count_update(&s->blocked_updates);
        return;
    }
    if (e->spark_tick != tick + delay) {
        e->spark_tick = tick + delay;
        e->start_tick = e->spark_tick - width;
        count_update(&s->spark_updates);
    }
}

/* 同期成立から3周期分が揃うまでは実測した直近の1周期を使う。 */
static uint32_t prediction_period(EngineSimulation *s, SyncEventKind kind, const EngineSync *core)
{
    if (kind != SYNC_EVENT_NE || core->state != SYNC_LOCKED) {
        s->periods[0] = s->periods[1] = 0;
        return 0;
    }
    uint32_t current = core->period_ticks;
    if (s->timing == SIM_LATEST) return current;
    uint32_t a = s->periods[0], b = s->periods[1];
    s->periods[0] = b;
    s->periods[1] = current;
    if (!a || !b) return current;
    uint32_t low = a < b ? a : b;
    uint32_t high = a < b ? b : a;
    return current < low ? low : current > high ? high : current;
}

static void observe(void *context, SyncEventKind kind, uint32_t tick, const EngineSync *core)
{
    EngineSimulation *s = context;
    /* 欠落の復旧時刻はイベントの実時刻ではない。各計画の欠落処理を優先する。 */
    if (kind != SYNC_EVENT_LOSS) advance(s, tick - 1);
    s->sampled = false;
    /* 同時刻の開始・停止・方式変更は従来の処理を優先する。 */
    uint32_t period = s->timing == SIM_FIXED ? 0 : prediction_period(s, kind, core);
    InjectionPulse *group = s->fuel.sync.plan.group;
    bool pending[2];
    for (unsigned g = 0; g < 2; ++g)
        pending[g] = group[g].pending && group[g].start != tick;
    injection_fuel_event(&s->fuel, kind, tick, core);
    if (period && s->fuel.sync.control.mode == INJ_ANGLED) {
        for (unsigned g = 0; g < 2; ++g) {
            if (!group[g].pending) continue;
            if (pending[g]) retime_fuel(s, g, tick, period);
            else s->pending_deg[g] = s->fuel.remaining_deg[g];
        }
        injection_fuel_advance(&s->fuel, tick);
    }

    IgnitionPlan *p = &s->ignition;
    bool waiting = p->stage == IGN_PENDING;
    ignition_sync_event(p, kind, tick, core);
    if (period && waiting && p->stage == IGN_PENDING && !p->stopped && p->issue == IGN_OK) {
        retime_ignition(s, tick, period, core->period_ticks);
        ignition_advance(p, tick);
    }
}

bool engine_simulation_run(EngineSimulation *s, EngineSyncService *service)
{
    if (!s || !service || !service->initialized || !s->sample) return false;
    if (s->timing != SIM_FIXED && s->timing != SIM_LATEST && s->timing != SIM_MEDIAN3) return false;
    InjectionFuelConfig *fuel = &s->fuel.config;
    const IgnitionConfig *ign = &s->ignition.config;
    if (!fuel->maps || fuel->maps != ign->maps || fuel->maps->sync != service ||
        !ign->timer_hz || s->fuel.sync.timer_hz != ign->timer_hz ||
        fuel->phase.calibrated != ign->phase.calibrated ||
        fuel->phase.offset_deg != ign->phase.offset_deg) return false;

    fuel->sample = sample;
    fuel->edge = fuel_edge;
    fuel->context = s;
    s->ignition.sample = ignition_input;
    s->ignition.trace = ignition_edge;
    s->ignition.context = s;
    uint32_t now = sync_replay(service, observe, s);
    advance(s, now);
    return true;
}
