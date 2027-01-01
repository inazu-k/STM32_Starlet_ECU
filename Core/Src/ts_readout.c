#include "ts_readout.h"
#include <float.h>
#include <string.h>

_Static_assert(sizeof(float) == 4 && FLT_RADIX == 2 && FLT_MANT_DIG == 24 &&
               FLT_MAX_EXP == 128 && FLT_MIN_EXP == -125, "F32 required");

bool ts_readout_init(TsReadout *s, const TsReadProfile *p, uint8_t *page, size_t capacity)
{
    if (!s) return false;
    *s = (TsReadout){0};
    if (!p || !page || !p->query || !p->query_size || !p->read_prefix ||
        !p->prefix_size || p->prefix_size > SIZE_MAX - 4 ||
        !p->signature || !*p->signature || !p->blocking_factor) return false;
    /* 受信側で識別と読出しの先頭を一意に判定できる定義だけを扱う。 */
    size_t common = p->prefix_size < p->query_size ? p->prefix_size : p->query_size;
    if (!memcmp(p->query, p->read_prefix, common)) return false;

    size_t elements = 0;
    for (unsigned i = 0; i < ECU_MAP_COUNT; ++i) {
        size_t x = p->shapes[i].nx, y = p->shapes[i].ny;
        size_t left = UINT16_MAX / sizeof(float) - elements;
        if (!x || !y || x > left || y > left - x || x > (left - x - y) / y)
            return false;
        elements += x + y + x * y;
    }
    if (elements > capacity / sizeof(float)) return false;
    s->profile = p;
    s->page = page;
    s->page_size = elements * sizeof(float);
    return true;
}

void ts_readout_reset(TsReadout *s)
{
    if (!s) return;
    s->identified = false;
    s->boot_id = 0;
    s->interlock_generation = 0;
    s->map_revision = 0;
    ts_readout_invalidate(s);
}

void ts_readout_invalidate(TsReadout *s)
{
    if (!s) return;
    s->serial = 0;
    s->captured = false;
    s->read_until = 0;
}

static uint16_t get_u16(const uint8_t *src, bool little)
{
    return (uint16_t)(((uint16_t)src[little ? 1 : 0] << 8) | src[little ? 0 : 1]);
}

/* 内部構造体やポインタを送らず、各要素を指定されたバイト順で格納する。 */
static uint8_t *put_f32(uint8_t *dst, const float *src, size_t count, bool little)
{
    for (size_t i = 0; i < count; ++i) {
        uint32_t bits;
        memcpy(&bits, &src[i], sizeof bits);
        for (unsigned j = 0; j < 4; ++j)
            *dst++ = (uint8_t)(bits >> (8 * (little ? j : 3 - j)));
    }
    return dst;
}

static bool capture(TsReadout *s, const EcuTable2 *maps)
{
    if (!maps) return false;
    uint8_t *dst = s->page;
    for (unsigned i = 0; i < ECU_MAP_COUNT; ++i) {
        EcuTable2 t = maps[i];
        EcuMapShape shape = s->profile->shapes[i];
        if (!ecu_map_validate((EcuMapKind)i, t, shape.nx, shape.ny, shape.nx * shape.ny))
            return false;
        bool little = s->profile->little_endian;
        dst = put_f32(dst, t.x, t.nx, little);
        dst = put_f32(dst, t.y, t.ny, little);
        dst = put_f32(dst, t.values, t.nx * t.ny, little);
    }
    return true;
}

bool ts_readout_verify(TsReadout *s, const EcuTable2 *maps,
                       const uint8_t *expected, size_t size)
{
    if (!s) return false;
    bool complete = s->identified && s->captured && s->read_until == s->page_size;
    ts_readout_invalidate(s);
    /* 読戻し後に有効範囲内の別の値へ変化した場合も拒否する。 */
    return complete && expected && expected != s->page && size == s->page_size &&
           !memcmp(expected, s->page, size) && capture(s, maps) &&
           !memcmp(expected, s->page, size);
}

static size_t reply_tables(TsReadout *s, const EcuMapStore *store, const EcuTable2 *maps,
                           const uint8_t *request, size_t length,
                           uint8_t *reply, size_t capacity)
{
    if (!s || !s->profile || !request || !reply) return 0;
    const TsReadProfile *p = s->profile;
    if (length == p->query_size && !memcmp(request, p->query, length)) {
        ts_readout_reset(s);
        size_t n = strlen(p->signature);
        if (n > capacity) return 0;
        memcpy(reply, p->signature, n);
        s->boot_id = store && store->sync ? store->sync->boot_id : 0;
        s->interlock_generation = ecu_maps_interlock_generation(store);
        s->map_revision = store ? store->revision : 0;
        s->identified = true;
        return n;
    }
    if (!s->identified || length != p->prefix_size + 4 ||
        memcmp(request, p->read_prefix, p->prefix_size)) return 0;

    const uint8_t *params = request + p->prefix_size;
    size_t offset = get_u16(params, p->little_endian);
    size_t count = get_u16(params + 2, p->little_endian);
    if (!count || count > p->blocking_factor || count > capacity ||
        offset >= s->page_size || count > s->page_size - offset) return 0;
    if (!s->captured) {
        if (!capture(s, maps)) return 0;
        s->captured = true;
        s->read_until = 0;
    }
    memcpy(reply, s->page + offset, count);
    /* 重複要求は二重に数えず、飛び越した範囲は再読出しを要する。 */
    if (offset <= s->read_until && offset + count > s->read_until)
        s->read_until = offset + count;
    return count;
}

size_t ts_readout_reply(TsReadout *s, const EcuMapStore *store,
                        const uint8_t *request, size_t length,
                        uint8_t *reply, size_t capacity)
{
    return ts_readout_reply_boot(s, store, 0, request, length, reply, capacity);
}

size_t ts_readout_reply_boot(TsReadout *s, const EcuMapStore *store, uint32_t boot_id,
                             const uint8_t *request, size_t length,
                             uint8_t *reply, size_t capacity)
{
    uint32_t current = store && store->sync ? store->sync->boot_id : 0;
    if (s && s->identified && s->boot_id != current) ts_readout_reset(s);
    if (boot_id != current) return 0;
    const EcuTable2 *maps = store && !store->editing ? ecu_maps_readable(store) : NULL;
    return reply_tables(s, store, maps, request, length, reply, capacity);
}

size_t ts_readout_reply_tables(TsReadout *s, const EcuTable2 *maps,
                               const uint8_t *request, size_t length,
                               uint8_t *reply, size_t capacity)
{
    return reply_tables(s, NULL, maps, request, length, reply, capacity);
}
