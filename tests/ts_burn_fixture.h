#ifndef TS_BURN_FIXTURE_H
#define TS_BURN_FIXTURE_H

#include "ts_burn.h"
#include "ts_edit_fixture.h"

enum { WORDS = PAGE / sizeof(float) };

typedef struct {
    Fixture f;
    TsStorage media;
    float slots[2][WORDS];
    TsBurn burn;
} Bench;

static void setup_with_monitor(Bench *b, uint32_t valid_ticks)
{
    *b = (Bench){0};
    load_with_monitor(&b->f, valid_ticks);
    b->media = (TsStorage){.version = 1, .values = {b->slots[0], b->slots[1]},
                           .capacity = {WORDS, WORDS}};
}

static inline void setup(Bench *b) { setup_with_monitor(b, 0); }

static const float *active(const Fixture *f)
{
    return f->store.ram + f->store.active * WORDS;
}

/* 電源断前のRAMや処理状態は引き継がず、記録だけを使って起動する。 */
static void boot(const Bench *b, uint32_t generation, const float *expected)
{
    Fixture reboot;
    init(&reboot);
    assert(ts_storage_restore(&b->media, &reboot.store) == generation);
    if (generation) {
        assert(ecu_maps_active(&reboot.store));
        assert(!memcmp(active(&reboot), expected, PAGE));
        assert(!begin(&reboot, ready)); /* 復元は停止確認を代替しない */
        assert(!ts_storage_restore(&b->media, &reboot.store));
    } else {
        assert(!ecu_maps_active(&reboot.store));
    }
}

static void prepare(Bench *b, unsigned revision)
{
    Fixture *f = &b->f;
    identify(f);
    assert(begin(f, ready));
    if (revision) {
        modify(f);
        float rpm = 200 + 10 * revision;
        float angle = -(float)(revision + 2);
        assert(ts_edit_write(&f->edit, ready, ECU_MAP_LAMBDA, ECU_MAP_X, 0, &rpm, 1));
        assert(ts_edit_write(&f->edit, ready, ECU_MAP_IGNITION, ECU_MAP_CELLS, 0, &angle, 1));
    }
}

static bool start(Bench *b)
{
    Fixture *f = &b->f;
    uint8_t expected[PAGE];
    read_all(f, expected);
    return ts_burn_begin(&b->burn, &b->media, &f->edit, ready, true, expected, PAGE);
}

static void advance_to(Bench *b, TsBurnPhase phase)
{
    for (unsigned i = 0; b->burn.phase != phase; ++i) {
        assert(i < WORDS + 5);
        assert(ts_burn_step(&b->burn, ready, true) == TS_BURN_PENDING);
    }
}

static void save(Bench *b, unsigned revision)
{
    prepare(b, revision);
    assert(start(b));
    advance_to(b, TS_BURN_FINISH);
    assert(ts_burn_step(&b->burn, ready, true) == TS_BURN_SAVED);
}

#endif
