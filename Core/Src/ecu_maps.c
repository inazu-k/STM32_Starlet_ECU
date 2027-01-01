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

bool ecu_maps_init_guarded(EcuMapStore *s, EngineSyncService *sync,
                           const EcuMapShape shapes[ECU_MAP_COUNT], float *ram, size_t count)
{
    if (!ecu_maps_init(s, sync, shapes, ram, count)) return false;
    s->interlock.enabled = true;
    return true;
}

bool ecu_maps_init_timed(EcuMapStore *s, EngineSyncService *sync,
                         const EcuMapShape shapes[ECU_MAP_COUNT], float *ram, size_t count,
                         uint32_t valid_ticks)
{
    if (!ecu_maps_init_guarded(s, sync, shapes, ram, count)) return false;
    if (!valid_ticks || valid_ticks > INT32_MAX) {
        *s = (EcuMapStore){0};
        return false;
    }
    SyncPlatform p = sync->platform;
    uint32_t key = p.enter(p.context);
    s->interlock.valid_ticks = valid_ticks;
    s->interlock.window.after_tick = p.now(p.context);
    p.leave(p.context, key);
    return true;
}

static bool permitted(EcuMapPermit permit)
{
    return permit.monitoring_ok && permit.outputs_off && permit.reservations_clear;
}

static void set_interlock_locked(EcuMapStore *s, EcuMapPermit permit, bool start_inhibited)
{
    s->interlock.permit_ok = permitted(permit);
    s->interlock.start_inhibited = start_inhibited;
    /* 操作の間に復帰しても、進行中の編集・保存の失効を取り消さない。 */
    if (!s->interlock.permit_ok || (s->interlock.saving && !start_inhibited))
        s->interlock.lost = true;
}

/* 新しい報告で上書きする前にも期限を確認する。長時間の待機中は
 * 下限を進め、時計が一周しても前の許可を復活させない。 */
static void expire_interlock_locked(EcuMapStore *s, uint32_t now)
{
    uint32_t valid = s->interlock.valid_ticks;
    if (valid && now - s->interlock.window.after_tick >= valid) {
        set_interlock_locked(s, (EcuMapPermit){0}, false);
        s->interlock.window.after_tick = now - valid;
    }
}

void ecu_maps_poll_interlock(EcuMapStore *s)
{
    if (!s || !s->interlock.valid_ticks) return;
    SyncPlatform p = s->sync->platform;
    uint32_t key = p.enter(p.context);
    expire_interlock_locked(s, p.now(p.context));
    p.leave(p.context, key);
}

bool ecu_maps_report_interlock_sample(EcuMapStore *s, EcuInterlockSample sample)
{
    if (!s || !s->interlock.enabled) return false;
    SyncPlatform p = s->sync->platform;
    uint32_t key = p.enter(p.context);
    uint32_t now = p.now(p.context);
    expire_interlock_locked(s, now);
    SyncSampleWindow *window = &s->interlock.window;
    bool ok = s->interlock.valid_ticks &&
              sync_sample_check(window, now, s->interlock.valid_ticks, sample.observed_tick,
                                sample.sequence) == SYNC_SAMPLE_OK;
    if (ok) {
        window->after_tick = sample.observed_tick;
        set_interlock_locked(s, sample.permit, sample.start_inhibited);
    } else {
        window->after_tick = now;
        set_interlock_locked(s, (EcuMapPermit){0}, false);
    }
    p.leave(p.context, key);
    return ok;
}

void ecu_maps_report_interlock(EcuMapStore *s, EcuMapPermit permit, bool start_inhibited)
{
    if (!s || !s->interlock.enabled) return;
    SyncPlatform p = s->sync->platform;
    uint32_t key = p.enter(p.context);
    if (s->interlock.valid_ticks) {
        /* 時刻なしの報告を混用した場合は許可を失効させる。 */
        s->interlock.window.after_tick = p.now(p.context);
        set_interlock_locked(s, (EcuMapPermit){0}, false);
    } else {
        set_interlock_locked(s, permit, start_inhibited);
    }
    p.leave(p.context, key);
}

static bool interlock_ok_locked(const EcuMapStore *s)
{
    return !s->interlock.enabled ||
           (s->interlock.permit_ok && !s->interlock.lost &&
            (!s->interlock.saving || s->interlock.start_inhibited));
}

bool ecu_maps_arm_save(EcuMapStore *s)
{
    if (!s || !s->editing) return false;
    if (!s->interlock.enabled) return true;
    SyncPlatform p = s->sync->platform;
    uint32_t key = p.enter(p.context);
    if (s->interlock.valid_ticks) expire_interlock_locked(s, p.now(p.context));
    bool ok = !s->interlock.saving && s->interlock.start_inhibited && interlock_ok_locked(s);
    if (ok) s->interlock.saving = true;
    p.leave(p.context, key);
    return ok;
}

void ecu_maps_abort(EcuMapStore *s)
{
    if (!s) return;
    if (s->interlock.enabled) {
        SyncPlatform p = s->sync->platform;
        uint32_t key = p.enter(p.context);
        s->interlock.saving = false;
        p.leave(p.context, key);
    }
    s->editing = false;
    s->written = 0;
}

/* 同じ停止期間内であることを確認する。停止回数飽和後は再始動を識別できない。 */
static bool allowed(EcuMapStore *s, EcuMapPermit permit)
{
    if (!s->sync || !permitted(permit)) return false;
    if (s->interlock.enabled) {
        SyncPlatform p = s->sync->platform;
        uint32_t key = p.enter(p.context);
        if (s->interlock.valid_ticks) expire_interlock_locked(s, p.now(p.context));
        /* 新しい編集だけが過去の失効を解除できる。初回報告前は許可しない。 */
        if (!s->editing && s->interlock.permit_ok) s->interlock.lost = false;
        bool ok = interlock_ok_locked(s);
        p.leave(p.context, key);
        if (!ok) return false;
    }
    SyncStatus status = engine_sync_service_get_status(s->sync);
    if (!status.core.configured || status.core.have_ne || status.core.fault != SYNC_TIMEOUT ||
        !status.input_quiet || !status.stops || status.stops == UINT32_MAX)
        return false;
    if (status.rotation != SYNC_ROTATION_DISABLED &&
        (status.rotation != SYNC_ROTATION_STOPPED || status.rotation_epoch == UINT32_MAX))
        return false;
    if (!s->editing) {
        s->rotation_epoch = status.rotation_epoch;
        s->stop_id = status.stops;
        s->capture_generation = status.generation;
    }
    return status.stops == s->stop_id && status.generation == s->capture_generation &&
           status.rotation_epoch == s->rotation_epoch;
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

const EcuTable2 *ecu_maps_working(EcuMapStore *s, EcuMapPermit permit)
{
    if (!s || !s->configured || !s->editing) return NULL;
    if (!allowed(s, permit)) {
        ecu_maps_abort(s);
        return NULL;
    }
    return s->banks[1U - s->active];
}

bool ecu_maps_patch(EcuMapStore *s, EcuMapPermit permit, EcuMapKind kind,
                    EcuMapPart part, size_t first, const float *data, size_t count)
{
    const EcuTable2 *work = ecu_maps_working(s, permit);
    if (!work || (unsigned)kind >= ECU_MAP_COUNT || !data || !count) goto reject;

    EcuTable2 table = work[kind];
    size_t start, length;
    switch (part) {
    case ECU_MAP_X:     start = 0; length = table.nx; break;
    case ECU_MAP_Y:     start = table.nx; length = table.ny; break;
    case ECU_MAP_CELLS: start = table.nx + table.ny; length = table.nx * table.ny; break;
    default: goto reject;
    }
    if (first >= length || count > length - first) goto reject;

    /* 各領域の寸法積とRAM容量はinitで検証済み。書換えは非使用面に限定。 */
    float *base = s->ram + s->offset[kind];
    float *dst = base + (1U - s->active) * s->bank_size;
    memmove(dst + start + first, data, count * sizeof *data);
    if (!ecu_map_validate(kind, table, table.nx, table.ny, table.nx * table.ny))
        goto reject;

    /* 同値の再送や手動で元に戻した場合は差分を残さない。 */
    size_t bytes = (s->offset[kind + 1] - s->offset[kind]) * sizeof *dst;
    if (memcmp(dst, base + s->active * s->bank_size, bytes))
        s->written |= 1U << kind;
    else
        s->written &= ~(1U << kind);
    return ecu_maps_working(s, permit) != NULL;

reject:
    ecu_maps_abort(s);
    return false;
}

bool ecu_maps_commit(EcuMapStore *s, EcuMapPermit permit)
{
    return ecu_maps_commit_marked(s, permit, NULL, 0);
}

bool ecu_maps_commit_marked(EcuMapStore *s, EcuMapPermit permit,
                            uint32_t *marker, uint32_t value)
{
    if (!s || !s->editing) return false;
    /* 保存時は既存RAMと同じ内容の初回保存・再送も許す。 */
    bool ok = (s->written || marker) && (s->configured || s->written == ALL_MAPS) &&
              allowed(s, permit);
    unsigned next = 1U - s->active;
    for (unsigned i = 0; ok && i < ECU_MAP_COUNT; ++i) {
        EcuTable2 t = s->banks[next][i];
        ok = ecu_map_validate((EcuMapKind)i, t, t.nx, t.ny, t.nx * t.ny);
    }
    if (ok) {
        /* 表の走査中に変化し得る外部条件・NE入力・取得欠落・独立監視とその期限を
         * RAM面と保存完了印の公開直前に同じ排他区間で再確認する。 */
        SyncPlatform p = s->sync->platform;
        uint32_t key = p.enter(p.context);
        uint32_t now = (s->interlock.valid_ticks || s->sync->rotation_valid_ticks)
                     ? p.now(p.context) : 0;
        expire_interlock_locked(s, now);
        ok = interlock_ok_locked(s) &&
             (!s->interlock.enabled || s->interlock.saving == (marker != NULL)) &&
             s->sync->count == 0 && !s->sync->loss_pending &&
             engine_sync_service_rotation_allows_at_locked(s->sync, s->rotation_epoch, now);
        if (ok) {
            if (marker && *marker != value) *marker = value;
            if (s->written) s->active = next;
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
