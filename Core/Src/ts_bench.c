#include "ts_bench.h"

/* ホストと同じ模擬値。設定RAM、燃料・点火計算、停止判定には接続しない。 */
static const uint8_t query[] = {'I','D'}, prefix[] = {'M','1'};
_Static_assert(sizeof query <= sizeof(((TsBench *)0)->request) &&
               sizeof prefix + 4 <= sizeof(((TsBench *)0)->request),
               "request buffer too small");
static const TsReadProfile profile = {
    .query = query, .query_size = sizeof query,
    .read_prefix = prefix, .prefix_size = sizeof prefix,
    .signature = "Starlet HOST RO 1",
    .shapes = {{2,2}, {3,2}, {2,2}}, .blocking_factor = TS_BENCH_BLOCK
};
static const EcuTable2 tables[ECU_MAP_COUNT] = {
    [ECU_MAP_VE] = {
        (const float[]){100,400}, (const float[]){20,80},
        (const float[]){10,20,30,40}, 2,2},
    [ECU_MAP_LAMBDA] = {
        (const float[]){200,300,500}, (const float[]){30,90},
        (const float[]){1,1.125f,1.25f,1.5f,1.75f,2}, 3,2},
    [ECU_MAP_IGNITION] = {
        (const float[]){150,600}, (const float[]){25,75},
        (const float[]){-2,7,8,9}, 2,2}
};

bool ts_bench_init(TsBench *b)
{
    if (!b) return false;
    *b = (TsBench){0};
    return ts_readout_init(&b->session, &profile, b->page, sizeof b->page);
}

void ts_bench_reset(TsBench *b)
{
    b->used = 0;
    ts_readout_reset(&b->session);
}

void ts_bench_poll(TsBench *b, uint32_t now_ms)
{
    uint32_t elapsed = now_ms - b->last_ms;
    if ((b->used && elapsed >= TS_BENCH_GAP_MS) ||
        (b->session.identified && elapsed >= TS_BENCH_IDLE_MS))
        ts_bench_reset(b);
}

size_t ts_bench_receive(TsBench *b, uint8_t byte, uint32_t tick_ms,
                        uint8_t reply[TS_BENCH_BLOCK])
{
    ts_bench_poll(b, tick_ms);
    b->last_ms = tick_ms;
    b->request[b->used++] = byte;
    bool id = b->request[0] == query[0];
    const uint8_t *command = id ? query : prefix;
    size_t fixed = id ? sizeof query : sizeof prefix;
    if (b->used <= fixed && byte != command[b->used - 1]) {
        ts_bench_reset(b);
        return 0;
    }
    if (b->used < (id ? sizeof query : sizeof prefix + 4)) return 0;

    size_t n = ts_readout_reply_tables(&b->session, tables, b->request, b->used,
                                       reply, TS_BENCH_BLOCK);
    b->used = 0;
    if (!n) ts_bench_reset(b);
    return n;
}
