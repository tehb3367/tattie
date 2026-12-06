#ifndef TATTIE_HEADLESS_H
#define TATTIE_HEADLESS_H

#include <stdbool.h>
#include <stdint.h>

#include "diag.h"
#include "ecs.h"
#include "scene.h"
#include "sim.h"

#define TT_HEADLESS_DEFAULT_SEED 1u

typedef enum TtHeadlessStatus {
    TT_HEADLESS_OK,
    TT_HEADLESS_SCENE_ERROR,
    TT_HEADLESS_SETUP_ERROR
} TtHeadlessStatus;

typedef struct TtHeadless {
    TtWorld *world;
    TtScene scene;
    TtSim sim;
} TtHeadless;

TtHeadlessStatus tt_headless_start(TtHeadless *run, const char *scene_path, uint64_t seed,
                                   uint32_t ticks_per_second, TtDiagnostics *diags);
void tt_headless_step(TtHeadless *run, uint64_t frames);
void tt_headless_free(TtHeadless *run);

#endif
