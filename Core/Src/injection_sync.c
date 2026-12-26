#include "injection_sync.h"
#include "ecu_model.h"

void injection_sync_event(void *context, SyncEventKind kind, uint32_t tick,
                          const EngineSync *core)
{
    InjectionSync *s = context;
    if (!s) return;
    if (kind == SYNC_EVENT_STOP) {
        injection_stop(&s->control, &s->plan);
        s->rpm = 0;
        s->last_action = INJ_NO_EVENT;
        return;
    }
    /* 最初の正常歯は時刻基準のみ。欠落によるラッチも解除しない。 */
    if (kind == SYNC_EVENT_FIRST) return;

    float rpm = 0;
    bool valid = kind == SYNC_EVENT_NE && ecu_rpm(core, s->timer_hz, &rpm);
    s->rpm = valid ? rpm : 0;
    s->last_action = injection_control_ne(&s->control, s->rpm, valid,
                                          valid && core->state == SYNC_LOCKED);
    if (s->last_action == INJ_MODE_CHANGED) {
        injection_cancel_pending(&s->plan);
    } else if (s->last_action == INJ_BOTH_DUE) {
        if (s->both_requests != UINT32_MAX) ++s->both_requests;
        s->last_both_tick = tick;
    }
}
