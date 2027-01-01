#include "ts_edit.h"
#include <string.h>

void ts_edit_cancel(TsEdit *e)
{
    if (!e) return;
    ecu_maps_abort(e->store);
    ts_readout_reset(e->reader);
    *e = (TsEdit){0};
}

bool ts_edit_begin(TsEdit *e, EcuMapStore *store, TsReadout *reader,
                   TsEditContext ctx, uint32_t idle_ms)
{
    if (!e) return false;
    if (e->store) {
        /* 二重開始でも期限切れや許可失効を見落とさない。 */
        (void)ts_edit_poll(e, ctx);
        return false;
    }
    if (!reader || !reader->identified || !reader->profile ||
        !ctx.link_ok || !ctx.compatible || !idle_ms || idle_ms > INT32_MAX)
        return false;
    const EcuTable2 *maps = ecu_maps_active(store);
    if (!maps || store->editing || !store->sync || ctx.boot_id != store->sync->boot_id ||
        reader->boot_id != ctx.boot_id) return false;
    for (unsigned i = 0; i < ECU_MAP_COUNT; ++i) {
        EcuMapShape shape = reader->profile->shapes[i];
        if (maps[i].nx != shape.nx || maps[i].ny != shape.ny) return false;
    }
    if (!ecu_maps_begin(store, ctx.permit)) return false;
    /* 編集開始までに監視元が再起動していれば、旧識別を使用しない。 */
    if (reader->interlock_generation != ecu_maps_interlock_generation(store)) {
        ecu_maps_abort(store);
        ts_readout_reset(reader);
        return false;
    }
    *e = (TsEdit){store, reader, ctx.now_ms, idle_ms};
    ts_readout_invalidate(reader);
    return ts_edit_poll(e, ctx);
}

static const EcuTable2 *working(TsEdit *e, TsEditContext ctx)
{
    if (!e || !e->store) return NULL;
    const EcuTable2 *maps = NULL;
    if (ctx.link_ok && ctx.compatible && e->reader->identified && e->store->sync &&
        ctx.boot_id == e->store->sync->boot_id && e->reader->boot_id == ctx.boot_id &&
        ctx.now_ms - e->last_ms < e->idle_ms)
        maps = ecu_maps_working(e->store, ctx.permit);
    if (!maps) ts_edit_cancel(e);
    return maps;
}

bool ts_edit_poll(TsEdit *e, TsEditContext ctx)
{
    return working(e, ctx) != NULL;
}

unsigned ts_edit_changes(const TsEdit *e)
{
    return e && e->store ? e->store->written : 0;
}

bool ts_edit_write(TsEdit *e, TsEditContext ctx, EcuMapKind kind,
                   EcuMapPart part, size_t first, const float *data, size_t count)
{
    if (!ts_edit_poll(e, ctx)) return false;
    if (!ecu_maps_patch(e->store, ctx.permit, kind, part, first, data, count)) {
        ts_edit_cancel(e);
        return false;
    }
    ts_readout_invalidate(e->reader);
    e->last_ms = ctx.now_ms;
    return true;
}

size_t ts_edit_read(TsEdit *e, TsEditContext ctx, const uint8_t *request,
                    size_t length, uint8_t *reply, size_t capacity)
{
    const EcuTable2 *work = working(e, ctx);
    if (!work) return 0;
    TsReadout *reader = e->reader;
    const TsReadProfile *p = reader->profile;
    if (request && length == p->query_size && !memcmp(request, p->query, length)) {
        EcuMapStore *store = e->store;
        ts_edit_cancel(e);
        return ts_readout_reply_boot(reader, store, ctx.boot_id, request, length, reply, capacity);
    }
    size_t n = ts_readout_reply_tables(reader, work, request, length, reply, capacity);
    if (!n || !ts_edit_poll(e, ctx)) {
        ts_edit_cancel(e);
        return 0;
    }
    e->last_ms = ctx.now_ms;
    return n;
}

bool ts_edit_apply(TsEdit *e, TsEditContext ctx, const uint8_t *expected, size_t size)
{
    const EcuTable2 *work = working(e, ctx);
    if (!work) return false;
    bool ok = ts_readout_verify(e->reader, work, expected, size) &&
              ecu_maps_commit(e->store, ctx.permit);
    ts_edit_cancel(e);
    return ok;
}
