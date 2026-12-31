#include "ts_readout.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

/* ホスト対向試験だけの定義。実機には組み込まない。 */
static const uint8_t query[] = {'I','D'};
static const uint8_t prefix[] = {'M','1'};
static const TsReadProfile profile = {
    .query = query, .query_size = sizeof query,
    .read_prefix = prefix, .prefix_size = sizeof prefix,
    .signature = "Starlet HOST RO 1",
    .shapes = {{2,2}, {3,2}, {2,2}}, .blocking_factor = 32
};
static const float ve[] = {100, 400, 20, 80, 10, 20, 30, 40};
static const float lambda[] = {200, 300, 500, 30, 90, 1, 1.125f, 1.25f, 1.5f, 1.75f, 2};
static const float spark[] = {150, 600, 25, 75, -2, 7, 8, 9};
static const EcuMapPermit ready = {true, true, true};

static EngineSyncService sync_service;
static EcuMapStore store;
static uint32_t tick;
static float ram[54];
static TsReadout session;
static uint8_t page[108], reply[32];

static uint32_t enter(void *context) { (void)context; return 0; }
static void leave(void *context, uint32_t key) { (void)context; (void)key; }
static uint32_t now(void *context) { (void)context; return tick; }

static void init(void)
{
    tick = 0;
    assert(engine_sync_service_init(&sync_service, (SyncConfig){100, 2000, 3000},
                                    (SyncPlatform){enter, leave, now, NULL}));
    assert(ecu_maps_init(&store, &sync_service, profile.shapes, ram, 54));
    assert(ts_readout_init(&session, &profile, page, sizeof page));
}

static void load_maps(void)
{
    engine_sync_service_push_isr(&sync_service, 0, true, false);
    tick = 1000;
    engine_sync_service_push_isr(&sync_service, tick, false, false);
    engine_sync_service_run(&sync_service);
    tick += 3000;
    engine_sync_service_run(&sync_service);
    assert(ecu_maps_begin(&store, ready));
    assert(ecu_maps_stage(&store, ready, ECU_MAP_VE, ve, 8));
    assert(ecu_maps_stage(&store, ready, ECU_MAP_LAMBDA, lambda, 11));
    assert(ecu_maps_stage(&store, ready, ECU_MAP_IGNITION, spark, 8));
    assert(ecu_maps_commit(&store, ready));
}

static size_t send_request(const uint8_t *bytes, size_t count)
{
    return ts_readout_reply(&session, &store, bytes, count, reply, sizeof reply);
}

static void identify(void)
{
    size_t n = send_request(query, sizeof query);
    assert(n == strlen(profile.signature) && !memcmp(reply, profile.signature, n));
}

static void invalid_requests(void)
{
    init();
    TsReadProfile bad = profile;
    bad.shapes[1].ny = SIZE_MAX;
    assert(!ts_readout_init(&session, &bad, page, sizeof page));
    assert(!send_request(query, sizeof query));
    bad = profile;
    bad.read_prefix = query;
    assert(!ts_readout_init(&session, &bad, page, sizeof page));
    assert(!ts_readout_init(&session, &profile, page, sizeof page - 1));
    init();
    const uint8_t first[] = {'M','1',0,0,0,4};
    identify();
    assert(!send_request(first, sizeof first)); /* 起動直後 */
    assert(!ecu_maps_begin(&store, ready));
    load_maps();
    ts_readout_reset(&session);
    assert(!send_request(first, sizeof first));
    assert(!send_request(query, 1));
    identify();
    const uint8_t invalid[][6] = {
        {'M','0',0,0,0,4}, {'W','1',0,0,0,4}, {'M','1',0,0,0,0},
        {'M','1',0,0,0,33}, {'M','1',0,107,0,2}, {'M','1',255,255,0,1}
    };
    memset(reply, 0xa5, sizeof reply);
    for (size_t i = 0; i < sizeof invalid / sizeof invalid[0]; ++i)
        assert(!send_request(invalid[i], sizeof invalid[i]));
    assert(!send_request(first, sizeof first - 1));
    assert(!ts_readout_reply(&session, &store, first, sizeof first, reply, 3));
    uint8_t larger[33];
    assert(!ts_readout_reply(&session, &store, invalid[3], 6, larger, sizeof larger));
    assert(!session.captured && reply[0] == 0xa5);
    assert(!ts_readout_reply(&session, &store, query, sizeof query, reply, 1));
    assert(!send_request(first, sizeof first));
    /* 合計バイト数が同じでも表ごとの寸法が異なれば拒否。 */
    bad = profile;
    bad.shapes[1] = (EcuMapShape){2,3};
    assert(ts_readout_init(&session, &bad, page, sizeof page));
    identify();
    assert(!send_request(first, sizeof first));
}

/* 2バイトのオフセットと長さの上位バイトも扱えることを確認する。 */
static void wide_read(void)
{
    init();
    load_maps();
    TsReadProfile wide = profile;
    wide.shapes[ECU_MAP_IGNITION] = (EcuMapShape){8, 8};
    wide.blocking_factor = 256;
    float storage[198], ignition[80] = {0};
    uint8_t snapshot[396], block[256];
    for (unsigned i = 0; i < 8; ++i) {
        ignition[i] = (float)i;
        ignition[8 + i] = (float)i;
    }
    ignition[79] = -2;
    assert(ecu_maps_init(&store, &sync_service, wide.shapes, storage, 198));
    assert(ecu_maps_begin(&store, ready));
    assert(ecu_maps_stage(&store, ready, ECU_MAP_VE, ve, 8));
    assert(ecu_maps_stage(&store, ready, ECU_MAP_LAMBDA, lambda, 11));
    assert(ecu_maps_stage(&store, ready, ECU_MAP_IGNITION, ignition, 80));
    assert(ecu_maps_commit(&store, ready));
    assert(ts_readout_init(&session, &wide, snapshot, sizeof snapshot));
    identify();
    const uint8_t start[] = {'M','1',0,0,1,0};
    const uint8_t end[] = {'M','1',1,0,0,140};
    assert(ts_readout_reply(&session, &store, start, sizeof start, block, sizeof block) == 256);
    assert(ts_readout_reply(&session, &store, end, sizeof end, block, sizeof block) == 140);
    const uint8_t minus_two[] = {0xc0,0,0,0};
    assert(!memcmp(block + 136, minus_two, 4));
}

static void consistency(void)
{
    init();
    load_maps();
    identify();
    const uint8_t first[] = {'M','1',0,0,0,4};
    const uint8_t last_ve[] = {'M','1',0,28,0,4};
    const uint8_t original[] = {0x42,0x20,0,0}; /* 40 */
    const uint8_t changed[] = {0x42,0x80,0,0}; /* 64 */
    float edit[8];
    memcpy(edit, ve, sizeof edit);
    edit[7] = 64;
    assert(ecu_maps_begin(&store, ready));
    assert(ecu_maps_stage(&store, ready, ECU_MAP_VE, edit, 8));
    assert(!send_request(first, sizeof first));
    assert(store.editing);
    ecu_maps_abort(&store);
    assert(send_request(first, sizeof first) == 4);
    /* 2回の切替で元のRAM面を再利用しても、転送中の値を変えない。 */
    for (int i = 0; i < 2; ++i) {
        assert(ecu_maps_begin(&store, ready));
        assert(ecu_maps_stage(&store, ready, ECU_MAP_VE, edit, 8));
        assert(ecu_maps_commit(&store, ready));
        assert(send_request(last_ve, sizeof last_ve) == 4);
        assert(!memcmp(reply, original, 4));
    }
    identify();
    assert(send_request(last_ve, sizeof last_ve) == 4);
    assert(!memcmp(reply, changed, 4));
    TsReadProfile little = profile;
    little.little_endian = true;
    assert(ts_readout_init(&session, &little, page, sizeof page));
    identify();
    const uint8_t request[] = {'M','1',92,0,4,0};
    const uint8_t minus_two[] = {0,0,0,0xc0};
    assert(send_request(request, sizeof request) == 4);
    assert(!memcmp(reply, minus_two, 4));
    ts_readout_reset(&session);
    assert(!send_request(request, sizeof request));
}

/* ホスト定義との照合用。標準入出力はバイナリ、未知の要求では終了する。 */
static int replay(void)
{
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    init();
    load_maps();
    int ch;
    while ((ch = getchar()) != EOF) {
        uint8_t request[6] = {(uint8_t)ch};
        size_t length = ch == query[0] ? sizeof query : sizeof request;
        if (fread(request + 1, 1, length - 1, stdin) != length - 1) return 1;
        size_t n = send_request(request, length);
        if (!n || fwrite(reply, 1, n, stdout) != n || fflush(stdout)) return 1;
    }
    return ferror(stdin) ? 1 : 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--stdio")) return replay();
    invalid_requests();
    wide_read();
    consistency();
    puts("ts_readout: all checks passed");
    return 0;
}
