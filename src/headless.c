#include "headless.h"

#include <stddef.h>

#include "components.h"

TtHeadlessStatus tt_headless_start(TtHeadless *run, const char *scene_path, uint64_t seed,
                                   uint32_t ticks_per_second, TtDiagnostics *diags) {
    run->world = tt_world_create();
    tt_scene_init(&run->scene);
    run->sim.world = NULL;
    if (run->world == NULL || !tt_builtin_components_register(run->world, NULL)) {
        return TT_HEADLESS_SETUP_ERROR;
    }
    if (!tt_scene_load_file(run->world, scene_path, &run->scene, diags)) {
        return TT_HEADLESS_SCENE_ERROR;
    }
    TtSimConfig config = tt_sim_config_default();
    config.seed = seed;
    config.ticks_per_second = ticks_per_second;
    if (!tt_sim_init(&run->sim, run->world, &config) ||
        !tt_builtin_systems_register(run->world)) {
        return TT_HEADLESS_SETUP_ERROR;
    }
    return TT_HEADLESS_OK;
}

void tt_headless_step(TtHeadless *run, uint64_t frames) {
    for (uint64_t frame = 0u; frame < frames; ++frame) {
        tt_sim_step(&run->sim);
    }
}

void tt_headless_free(TtHeadless *run) {
    if (run->sim.world != NULL) {
        tt_sim_deinit(&run->sim);
    }
    tt_scene_free(&run->scene);
    tt_world_destroy(run->world);
    run->world = NULL;
}
