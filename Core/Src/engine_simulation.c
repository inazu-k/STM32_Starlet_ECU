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

static void observe(void *context, SyncEventKind kind, uint32_t tick, const EngineSync *core)
{
    EngineSimulation *s = context;
    /* 欠落の復旧時刻はイベントの実時刻ではない。各計画の欠落処理を優先する。 */
    if (kind != SYNC_EVENT_LOSS) advance(s, tick - 1);
    s->sampled = false;
    injection_fuel_event(&s->fuel, kind, tick, core);
    ignition_sync_event(&s->ignition, kind, tick, core);
}

bool engine_simulation_run(EngineSimulation *s, EngineSyncService *service)
{
    if (!s || !service || !service->initialized || !s->sample) return false;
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
