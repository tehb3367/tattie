#include "sim.h"

#include <math.h>
#include <stddef.h>

#define SIM_MAIN_STREAM UINT64_C(0x7461747469657369)

TtSimConfig tt_sim_config_default(void) {
    TtSimConfig config = {
        .seed = 0u,
        .ticks_per_second = TT_SIM_DEFAULT_TICKS_PER_SECOND,
        .max_steps_per_advance = TT_SIM_DEFAULT_MAX_STEPS_PER_ADVANCE,
    };
    return config;
}

bool tt_sim_init(TtSim *sim, TtWorld *world, const TtSimConfig *config) {
    if (sim == NULL || world == NULL) {
        return false;
    }
    TtSimConfig settings = config != NULL ? *config : tt_sim_config_default();
    if (settings.ticks_per_second == 0u || settings.ticks_per_second > TT_SIM_MAX_TICKS_PER_SECOND) {
        return false;
    }
    if (settings.max_steps_per_advance == 0u) {
        settings.max_steps_per_advance = TT_SIM_DEFAULT_MAX_STEPS_PER_ADVANCE;
    }
    sim->world = world;
    sim->seed = settings.seed;
    sim->ticks_per_second = settings.ticks_per_second;
    sim->max_steps_per_advance = settings.max_steps_per_advance;
    sim->fixed_dt = 1.0 / (double)settings.ticks_per_second;
    sim->dt = (float)sim->fixed_dt;
    sim->frame = 0u;
    sim->rng = tt_rng_make(settings.seed, SIM_MAIN_STREAM);
    sim->accumulator = 0.0;
    sim->alpha = 0.0f;
    sim->clamp_count = 0u;
    tt_world_set_context(world, sim);
    return true;
}

void tt_sim_deinit(TtSim *sim) {
    if (sim == NULL) {
        return;
    }
    if (sim->world != NULL && tt_world_context(sim->world) == sim) {
        tt_world_set_context(sim->world, NULL);
    }
    sim->world = NULL;
}

void tt_sim_step(TtSim *sim) {
    if (sim == NULL || sim->world == NULL) {
        return;
    }
    tt_world_set_context(sim->world, sim);
    tt_world_run_systems(sim->world, sim->dt);
    sim->frame += 1u;
}

uint32_t tt_sim_step_n(TtSim *sim, uint32_t count) {
    if (sim == NULL || sim->world == NULL) {
        return 0u;
    }
    for (uint32_t i = 0; i < count; ++i) {
        tt_sim_step(sim);
    }
    return count;
}

uint32_t tt_sim_advance(TtSim *sim, double real_seconds) {
    if (sim == NULL || sim->world == NULL) {
        return 0u;
    }
    double limit = (double)sim->max_steps_per_advance * sim->fixed_dt;
    double elapsed = real_seconds > 0.0 ? real_seconds : 0.0;
    bool clamped = false;
    if (elapsed > limit) {
        elapsed = limit;
        clamped = true;
    }
    sim->accumulator += elapsed;
    uint32_t steps = 0u;
    while (sim->accumulator >= sim->fixed_dt && steps < sim->max_steps_per_advance) {
        tt_sim_step(sim);
        sim->accumulator -= sim->fixed_dt;
        steps += 1u;
    }
    if (sim->accumulator >= sim->fixed_dt) {
        sim->accumulator = fmod(sim->accumulator, sim->fixed_dt);
        clamped = true;
    }
    if (sim->accumulator < 0.0) {
        sim->accumulator = 0.0;
    }
    if (clamped) {
        sim->clamp_count += 1u;
    }
    float alpha = (float)(sim->accumulator / sim->fixed_dt);
    sim->alpha = alpha < 1.0f ? alpha : TT_SIM_MAX_ALPHA;
    return steps;
}

TtSim *tt_sim_from_world(const TtWorld *world) {
    return (TtSim *)tt_world_context(world);
}

uint64_t tt_sim_frame(const TtSim *sim) {
    return sim != NULL ? sim->frame : 0u;
}

double tt_sim_time(const TtSim *sim) {
    return sim != NULL ? (double)sim->frame * sim->fixed_dt : 0.0;
}

float tt_sim_dt(const TtSim *sim) {
    return sim != NULL ? sim->dt : 0.0f;
}

float tt_sim_alpha(const TtSim *sim) {
    return sim != NULL ? sim->alpha : 0.0f;
}

uint64_t tt_sim_seed(const TtSim *sim) {
    return sim != NULL ? sim->seed : 0u;
}

TtRng *tt_sim_rng(TtSim *sim) {
    return sim != NULL ? &sim->rng : NULL;
}

TtRng tt_sim_stream(const TtSim *sim, uint64_t key) {
    return tt_rng_derive(sim != NULL ? sim->seed : 0u, key);
}

TtRng tt_sim_frame_stream(const TtSim *sim, uint64_t key) {
    uint64_t seed = sim != NULL ? sim->seed : 0u;
    uint64_t frame = sim != NULL ? sim->frame : 0u;
    return tt_rng_derive(tt_rng_derive_seed(seed, key), frame);
}
