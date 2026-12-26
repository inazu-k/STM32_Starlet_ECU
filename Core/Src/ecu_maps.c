#include "ecu_maps.h"
#include <string.h>

#define ALL_MAPS ((1U << ECU_MAP_COUNT) - 1U)

bool ecu_maps_init(EcuMapStore *s, EngineSyncService *sync,
                   const EcuMapShape shapes[ECU_MAP_COUNT], float *ram, size_t count)
{
    if (!s) return false;
    *s = (EcuMapStore){0};
    if (!sync || !sync->initialized || !shapes || !ram || count > SIZE_MAX / sizeof *ram)
        return false;

    /* 2面分の容量を確保できることを、加算・乗算・ポインタ生成より先に確認。 */
    for (unsigned i = 0; i < ECU_MAP_COUNT; ++i) {
        size_t x = shapes[i].nx, y = shapes[i].ny;
        size_t left = count / 2 - s->offset[i];
        if (!x || !y || x > left || y > left - x || x > (left - x - y) / y)
            return false;
        s->offset[i + 1] = s->offset[i] + x + y + x * y;
    }
    s->bank_size = s->offset[ECU_MAP_COUNT];
    for (unsigned b = 0; b < 2; ++b) {
        for (unsigned i = 0; i < ECU_MAP_COUNT; ++i) {
            float *x = ram + b * s->bank_size + s->offset[i];
            float *y = x + shapes[i].nx;
            s->banks[b][i] = (EcuTable2){x, y, y + shapes[i].ny, shapes[i].nx, shapes[i].ny};
        }
    }
    s->sync = sync;
    s->ram = ram;
    return true;
}

void ecu_maps_abort(EcuMapStore *s)
{
    if (!s) return;
    s->editing = false;
    s->written = 0;
}

/* 同じ停止期間内であることを確認する。停止回数飽和後は再始動を識別できない。 */
static bool allowed(EcuMapStore *s, EcuMapPermit permit)
{
    if (!s->sync || !permit.monitoring_ok || !permit.outputs_off ||
        !permit.reservations_clear) return false;
    SyncStatus status = engine_sync_service_get_status(s->sync);
    if (!status.core.configured || status.core.have_ne || status.core.fault != SYNC_TIMEOUT ||
        status.queued || status.loss_pending || !status.stops || status.stops == UINT32_MAX)
        return false;
    if (!s->editing) {
        s->stop_id = status.stops;
        s->capture_generation = status.generation;
    }
    return status.stops == s->stop_id && status.generation == s->capture_generation;
}

bool ecu_maps_begin(EcuMapStore *s, EcuMapPermit permit)
{
    if (!s) return false;
    if (!allowed(s, permit)) {
        ecu_maps_abort(s);
        return false;
    }
    if (s->editing) return false;
    if (s->configured) {
        memcpy(s->ram + (1U - s->active) * s->bank_size,
               s->ram + s->active * s->bank_size, s->bank_size * sizeof *s->ram);
    }
    s->written = 0;
    s->editing = true;
    return true;
}

bool ecu_maps_stage(EcuMapStore *s, EcuMapPermit permit, EcuMapKind kind,
                    const float *data, size_t count)
{
    if (!s || !s->editing) return false;
    if (!allowed(s, permit) || !data || (unsigned)kind >= ECU_MAP_COUNT ||
        count != s->offset[kind + 1] - s->offset[kind]) {
        ecu_maps_abort(s);
        return false;
    }
    size_t index = (1U - s->active) * s->bank_size + s->offset[kind];
    memmove(s->ram + index, data, count * sizeof *data);
    s->written |= 1U << kind;
    return true;
}

bool ecu_maps_commit(EcuMapStore *s, EcuMapPermit permit)
{
    if (!s || !s->editing) return false;
    bool ok = s->written && (s->configured || s->written == ALL_MAPS) && allowed(s, permit);
    unsigned next = 1U - s->active;
    for (unsigned i = 0; ok && i < ECU_MAP_COUNT; ++i) {
        EcuTable2 t = s->banks[next][i];
        ok = ecu_map_validate((EcuMapKind)i, t, t.nx, t.ny, t.nx * t.ny);
    }
    if (ok) {
        /* 同期コア・出力条件の更新はmain専用。走査中にISRが変え得る
         * キューと欠落だけを切替直前に再確認し、排他時間を一定に保つ。 */
        SyncPlatform p = s->sync->platform;
        uint32_t key = p.enter(p.context);
        ok = s->sync->count == 0 && !s->sync->loss_pending;
        if (ok) {
            s->active = next;
            s->configured = true;
        }
        p.leave(p.context, key);
    }
    ecu_maps_abort(s);
    return ok;
}

const EcuTable2 *ecu_maps_active(const EcuMapStore *s)
{
    return s && s->configured ? s->banks[s->active] : NULL;
}

const EcuTable2 *ecu_maps_preview(EcuMapStore *s, EcuMapPermit permit, EcuMapKind kind)
{
    if (!s || !s->editing) return NULL;
    if (!allowed(s, permit)) {
        ecu_maps_abort(s);
        return NULL;
    }
    if ((unsigned)kind >= ECU_MAP_COUNT ||
        (!s->configured && !(s->written & (1U << kind)))) return NULL;
    return &s->banks[1U - s->active][kind];
}
