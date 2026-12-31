#ifndef ENGINE_SIM_FIXTURE_H
#define ENGINE_SIM_FIXTURE_H

#include "engine_simulation.h"
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* 1 MHzの時計。入力や各校正値、停止期限は模擬試験専用。 */
enum { LOW = 12500, AT_500 = 10000, HIGH = 8000, STOP = 30000 };
typedef struct { uint32_t tick; EngineSimEdge edge; unsigned index; } Record;
typedef struct {
    EngineSyncService service;
    EcuMapStore maps;
    float ram[18];
    EngineSimulation sim;
    EcuFuelInput input;
    uint32_t now, origin, last_sample;
    unsigned samples, count;
    Record log[96];
    bool masked;
    const char *csv;
} Fixture;

static uint32_t enter(void *context)
{
    Fixture *f = context;
    assert(!f->masked);
    f->masked = true;
    return 0;
}

static void leave(void *context, uint32_t key)
{
    Fixture *f = context;
    assert(f->masked && !key);
    f->masked = false;
}

static uint32_t now(void *context)
{
    Fixture *f = context;
    assert(f->masked);
    return f->now;
}

static EcuFuelInput sample(void *context, uint32_t tick)
{
    Fixture *f = context;
    assert(!f->masked && (!f->samples || tick != f->last_sample));
    ++f->samples;
    f->last_sample = tick;
    return f->input;
}

static void trace(void *context, uint32_t tick, EngineSimEdge edge, unsigned index)
{
    Fixture *f = context;
    assert(!f->masked && f->count < sizeof f->log / sizeof *f->log);
    if (f->count) assert((uint32_t)(tick - f->log[f->count - 1].tick) < UINT32_C(0x80000000));
    assert((uint32_t)(f->now - tick) < UINT32_C(0x80000000));
    f->log[f->count++] = (Record){tick, edge, index};
    if (f->csv) {
        const char *names[] = {"inj_start", "inj_end", "dwell_start", "spark"};
        printf("%s,%" PRIu32 ",%s,%u,,,,,,\n", f->csv, tick - f->origin, names[edge], index);
    }
}

static void init_timed(Fixture *f, float offset, float end_a, SyncConfig config, SyncChecks checks,
                       uint32_t rotation_valid_ticks)
{
    static const float volts[] = {12}, rpm[] = {500}, dead[] = {1}, dwell[] = {3};
    const EcuMapShape shapes[] = {{1,1}, {1,1}, {1,1}};
    const float data[][3] = {{500,60,100}, {500,60,1}, {500,60,15}};
    const EcuMapPermit permit = {true,true,true};
    *f = (Fixture){.now = UINT32_MAX - 303000 - config.stop_timeout_ticks};
    SyncPlatform platform = {enter,leave,now,f};
    if (rotation_valid_ticks)
        assert(engine_sync_service_init_monitored(&f->service, config, platform, checks,
                                                  rotation_valid_ticks));
    else
        assert(engine_sync_service_init_checked(&f->service, config, platform, checks));
    assert(ecu_maps_init(&f->maps, &f->service, shapes, f->ram, 18));
    engine_sync_service_push_reference_isr(&f->service, f->now, true, false,
                                           checks.reference_tooth ? SYNC_REF_LOW : SYNC_REF_HIGH);
    f->now += config.stop_timeout_ticks;
    engine_sync_service_run(&f->service);
    if (rotation_valid_ticks)
        engine_sync_service_report_rotation(&f->service, SYNC_ROTATION_STOPPED);
    assert(ecu_maps_begin(&f->maps, permit));
    for (unsigned i = 0; i < ECU_MAP_COUNT; ++i)
        assert(ecu_maps_stage(&f->maps, permit, (EcuMapKind)i, data[i], 3));
    assert(ecu_maps_commit(&f->maps, permit));

    f->origin = f->now;
    f->input = (EcuFuelInput){.map_kpa = 60, .battery_v = 12, .air_mass_at_100_ve = 40, .valid = true};
    EcuPhase phase = {0};
    assert(ecu_phase_set(&phase, offset, true));
    f->sim = (EngineSimulation){
        .fuel.sync.timer_hz = 1000000,
        .fuel.config = {.maps = &f->maps, .phase = phase, .dead_ms = {volts,dead,1},
                        .stoich_afr = 10, .injector_mass_per_ms = 1, .crank_factor = 2,
                        .end_a_deg = end_a, .end_calibrated = true},
        .ignition.config = {.maps = &f->maps, .phase = phase, .timer_hz = 1000000,
                            .dwell_ms = {volts,rpm,dwell,1,1}, .max_dwell_ticks = 4000,
                            .min_off_ticks = 1000, .min_btdc = -20, .max_btdc = 40,
                            .limits_valid = true},
        .sample = sample, .trace = trace, .context = f
    };
}

static inline void init_checked(Fixture *f, float offset, float end_a, SyncChecks checks)
{
    init_timed(f, offset, end_a, (SyncConfig){500,20000,STOP}, checks, 0);
}

static inline void init(Fixture *f, float offset, float end_a)
{
    init_checked(f, offset, end_a, (SyncChecks){0});
}

static void run(Fixture *f)
{
    assert(engine_simulation_run(&f->sim, &f->service));
    assert(!f->masked && f->service.count == 0);
    if (f->csv) {
        const char *modes[] = {"stopped", "both", "angled"};
        const InjectionSync *fuel = &f->sim.fuel.sync;
        const char *state = f->sim.ignition.stopped ? "stopped" :
                            f->sim.ignition.issue != IGN_OK ? "fault" :
                            f->sim.ignition.stage == IGN_WAIT_SYNC ? "waiting" : "tracking";
        const InjectionPulse *b = &fuel->plan.group[1];
        const char *stage[] = {"waiting", "pending", "charging", "fired"};
        printf("%s,%" PRIu32 ",snapshot,,%.0f,%s,%s,%s,%" PRIu32 ",%s\n",
               f->csv, f->now - f->origin, fuel->rpm,
               fuel->control.policy_required ? "fault" : modes[fuel->control.mode], state,
               b->pending ? "pending" : "none", f->sim.fuel.count[1].rejected,
               stage[f->sim.ignition.stage]);
    }
}

static void push(Fixture *f, unsigned n, uint32_t dt)
{
    f->now += dt;
    engine_sync_service_push_isr(&f->service, f->now, n % 24 == 0, n % 24 == 12);
}

static inline void teeth(Fixture *f, unsigned first, unsigned last)
{
    for (unsigned n = first; n <= last; ++n) push(f, n, AT_500);
    run(f);
}

static inline void check(const Fixture *f, unsigned i, uint32_t tick, EngineSimEdge edge, unsigned index)
{
    assert(i < f->count && f->log[i].tick == tick);
    assert(f->log[i].edge == edge && f->log[i].index == index);
}

static inline uint32_t drive_period(unsigned n)
{
    return n < 24 ? LOW : n < 31 ? AT_500 : n < 43 ? HIGH : n < 56 ? LOW : AT_500;
}

#endif
