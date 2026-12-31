#include "ignition_plan.h"
#include <math.h>

#define HALF UINT32_C(0x80000000)

IgnitionIssue ignition_calculate(const IgnitionConfig *c, IgnitionInput in,
                                 float rpm, IgnitionTiming *result)
{
    if (!result) return IGN_INVALID_INPUT;
    *result = (IgnitionTiming){0};
    if (!c || !c->limits_valid || !c->timer_hz ||
        !c->max_dwell_ticks || c->max_dwell_ticks >= HALF ||
        !c->min_off_ticks || c->min_off_ticks >= HALF ||
        !isfinite(c->min_btdc) || !isfinite(c->max_btdc) || c->min_btdc > c->max_btdc ||
        !in.valid || !isfinite(in.map_kpa) || in.map_kpa <= 0 ||
        !isfinite(in.battery_v) || in.battery_v <= 0 || !isfinite(rpm) || rpm <= 0)
        return IGN_INVALID_INPUT;

    const EcuTable2 *maps = ecu_maps_active(c->maps);
    float angle, ms;
    if (!maps || !ecu_lookup2(maps[ECU_MAP_IGNITION], rpm, in.map_kpa, &angle) ||
        !ecu_lookup2(c->dwell_ms, in.battery_v, rpm, &ms)) return IGN_INVALID_INPUT;
    /* ecu_lookup2で寸法積・全セル有限を確認済み。未参照セルも正の時間を要求。 */
    for (size_t i = 0; i < c->dwell_ms.nx * c->dwell_ms.ny; ++i)
        if (c->dwell_ms.values[i] <= 0) return IGN_INVALID_INPUT;
    /* モデル内では1周期以上の変位を別のTDCへ折り返さない。 */
    if (angle <= -720 || angle >= 720 || angle < c->min_btdc || angle > c->max_btdc)
        return IGN_ANGLE_LIMIT;
    double ticks = (double)ms * c->timer_hz / 1000.0;
    if (ticks < 1 || ticks > c->max_dwell_ticks) return IGN_DWELL_LIMIT;
    *result = (IgnitionTiming){angle, ms, (uint32_t)ticks};
    return IGN_OK;
}

void ignition_advance(IgnitionPlan *p, uint32_t now)
{
    if (!p || p->stopped || p->issue != IGN_OK) return;
    if (p->stage == IGN_PENDING && (uint32_t)(now - p->event.start_tick) < HALF) {
        p->stage = IGN_CHARGING;
        if (p->trace) p->trace(p->context, p->stage, &p->event);
    }
    if (p->stage == IGN_CHARGING && (uint32_t)(now - p->event.spark_tick) < HALF) {
        p->stage = IGN_FIRED;
        if (p->trace) p->trace(p->context, p->stage, &p->event);
    }
}

static IgnitionIssue reserve(IgnitionPlan *p, const EngineSync *core, uint32_t tick)
{
    const IgnitionConfig *c = &p->config;
    float rpm, angle;
    if (!p->sample || !ecu_phase_angle(&c->phase, core, &angle) ||
        !ecu_rpm(core, c->timer_hz, &rpm)) return IGN_INVALID_INPUT;

    IgnitionEvent next = {0};
    IgnitionIssue issue = ignition_calculate(c, p->sample(p->context, tick), rpm, &next.timing);
    if (issue != IGN_OK) return issue;
    double tdc = p->next_tdc_deg;
    if (p->stage == IGN_WAIT_SYNC) {
        /* 初回は現在角より後の最初の点火。負のBTDCはTDC通過後となる。 */
        double phase = (double)angle + next.timing.btdc;
        if (phase < 0) phase += 720;
        if (phase >= 720) phase -= 720;
        unsigned slot = (unsigned)(phase / 180.0) + 1;
        next.slot = slot % 4;
        tdc = (slot * 180.0 - phase) + next.timing.btdc;
    } else {
        /* 進角が変わっても同じTDCの再選択や次のTDCへの繰越しをしない。 */
        next.slot = (p->event.slot + 1) % 4;
    }
    double delay = (tdc - next.timing.btdc) * core->period_ticks / 30.0;
    if (delay < next.timing.dwell_ticks) return IGN_START_PAST;
    if (delay >= HALF) return IGN_TIME_RANGE;
    uint32_t start_delay = (uint32_t)delay - next.timing.dwell_ticks;
    /* 定数マップにも180度あたりの時間予算と直前の点火からの間隔を適用する。 */
    if ((uint64_t)next.timing.dwell_ticks + c->min_off_ticks > 6ULL * core->period_ticks ||
        (p->stage == IGN_FIRED &&
         (uint64_t)(uint32_t)(tick - p->event.spark_tick) + start_delay < c->min_off_ticks))
        return IGN_OFF_TIME;

    next.start_tick = tick + start_delay;
    next.spark_tick = tick + (uint32_t)delay;
    p->event = next;
    p->stage = IGN_PENDING;
    p->next_tdc_deg = tdc + 180;
    return IGN_OK;
}

void ignition_sync_event(void *context, SyncEventKind kind, uint32_t tick,
                         const EngineSync *core)
{
    IgnitionPlan *p = context;
    if (!p || p->stopped) return;
    /* 欠落通知は復旧時刻であり、そこまでのイベントを遡って生成できない。 */
    if (kind == SYNC_EVENT_LOSS) {
        if (p->issue == IGN_OK) p->issue = IGN_SYNC_LOST;
        return;
    }
    ignition_advance(p, tick - 1);
    if (kind == SYNC_EVENT_STOP) {
        p->stopped = true;
        if (p->stage == IGN_PENDING) {
            p->event = (IgnitionEvent){0};
            p->stage = IGN_WAIT_SYNC;
        }
        return;
    }
    if (p->issue != IGN_OK || kind == SYNC_EVENT_FIRST) return;
    if (!core || !core->have_ne || !core->period_ticks) {
        p->issue = IGN_SYNC_LOST;
        return;
    }
    if (core->state != SYNC_LOCKED) {
        if (p->stage != IGN_WAIT_SYNC) p->issue = IGN_SYNC_LOST;
        return;
    }

    /* 同一tickでは同期と停止を先に判定。既存の予定時刻は上書きしない。 */
    ignition_advance(p, tick);
    if (p->stage != IGN_WAIT_SYNC) p->next_tdc_deg -= 30;
    if (p->stage == IGN_PENDING || p->stage == IGN_CHARGING) return;
    p->issue = reserve(p, core, tick);
    ignition_advance(p, tick);
}
