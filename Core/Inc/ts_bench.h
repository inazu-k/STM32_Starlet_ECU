#ifndef TS_BENCH_H
#define TS_BENCH_H

#include "ts_readout.h"

/* tests/ts_host.ini 専用。時間はベンチ試験用の仮条件（ms）。 */
enum { TS_BENCH_GAP_MS = 100, TS_BENCH_IDLE_MS = 5000, TS_BENCH_BLOCK = 32 };

typedef struct {
    TsReadout session;
    uint32_t last_ms;
    size_t used;
    uint8_t request[6];
    uint8_t page[108];
} TsBench;

/* main専用。初期化後は構造体のアドレスを変えない。 */
bool ts_bench_init(TsBench *b);
void ts_bench_reset(TsBench *b);
void ts_bench_poll(TsBench *b, uint32_t now_ms);
/* 受信時刻順に1バイトずつ渡す。応答なしは0。 */
size_t ts_bench_receive(TsBench *b, uint8_t byte, uint32_t tick_ms,
                        uint8_t reply[TS_BENCH_BLOCK]);

#endif
