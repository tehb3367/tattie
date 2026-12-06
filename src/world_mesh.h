#ifndef TATTIE_WORLD_MESH_H
#define TATTIE_WORLD_MESH_H

#include <stdbool.h>
#include <stdint.h>

#include "mesh.h"
#include "world_noise.h"

typedef struct TtWaterConfig {
    bool enabled;
    float level;
    float size;
    float color[3];
    float foam_color[3];
    float foam_width;
} TtWaterConfig;

void tt_water_config_default(TtWaterConfig *cfg);

bool tt_world_mesh_build_terrain(const TtHeightfield *hf, uint64_t seed, const TtTerrainConfig *cfg,
                                 const TtWaterConfig *water, TtMeshData *out);
bool tt_world_mesh_build_water(const TtHeightfield *hf, uint64_t seed, const TtTerrainConfig *cfg,
                               const TtWaterConfig *water, TtMeshData *out);
bool tt_world_mesh_build_tree(const float foliage_srgb[3], const float trunk_srgb[3],
                              TtMeshData *out);
bool tt_world_mesh_build_rock(const float rock_srgb[3], TtMeshData *out);
bool tt_world_mesh_build_flower(const float petal_srgb[3], const float stem_srgb[3],
                                TtMeshData *out);

#endif
