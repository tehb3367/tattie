#ifndef TATTIE_SIM_H
#define TATTIE_SIM_H

#include <stdbool.h>
#include <stdint.h>

#include "ecs.h"
#include "rng.h"

#define TT_SIM_DEFAULT_TICKS_PER_SECOND 60u
#define TT_SIM_DEFAULT_MAX_STEPS_PER_ADVANCE 8u
#define TT_SIM_MAX_TICKS_PER_SECOND 10000u
#define TT_SIM_MAX_ALPHA 0x1.fffffep-1f

typedef struct TtSimConfig {
    uint64_t seed;
    uint32_t ticks_per_second;
    uint32_t max_steps_per_advance;
} TtSimConfig;

typedef struct TtSim {
    TtWorld *world;
    uint64_t seed;
    uint32_t ticks_per_second;
    uint32_t max_steps_per_advance;
    float dt;
    double fixed_dt;
    uint64_t frame;
    TtRng rng;
    double accumulator;
    float alpha;
    uint64_t clamp_count;
} TtSim;

TtSimConfig tt_sim_config_default(void);
bool tt_sim_init(TtSim *sim, TtWorld *world, const TtSimConfig *config);
void tt_sim_deinit(TtSim *sim);

void tt_sim_step(TtSim *sim);
uint32_t tt_sim_step_n(TtSim *sim, uint32_t count);
uint32_t tt_sim_advance(TtSim *sim, double real_seconds);

TtSim *tt_sim_from_world(const TtWorld *world);
uint64_t tt_sim_frame(const TtSim *sim);
double tt_sim_time(const TtSim *sim);
float tt_sim_dt(const TtSim *sim);
float tt_sim_alpha(const TtSim *sim);
uint64_t tt_sim_seed(const TtSim *sim);
TtRng *tt_sim_rng(TtSim *sim);
TtRng tt_sim_stream(const TtSim *sim, uint64_t key);
TtRng tt_sim_frame_stream(const TtSim *sim, uint64_t key);

#endif
