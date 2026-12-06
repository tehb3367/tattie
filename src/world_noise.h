#ifndef TATTIE_WORLD_NOISE_H
#define TATTIE_WORLD_NOISE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum TtHeightTweakFalloff {
    TT_TWEAK_SMOOTH,
    TT_TWEAK_LINEAR,
    TT_TWEAK_FLAT
} TtHeightTweakFalloff;

typedef struct TtHeightTweak {
    float x;
    float z;
    float radius;
    float delta;
    TtHeightTweakFalloff falloff;
} TtHeightTweak;

typedef struct TtTerrainConfig {
    float size;
    uint32_t resolution;
    float height_scale;
    float sea_level;
    float sea_floor;
    uint32_t octaves;
    float frequency;
    float lacunarity;
    float persistence;
    float island_radius;
    float island_falloff;
    float beach_height;
    float cliff_slope;
    float sand_color[3];
    float grass_color[3];
    float rock_color[3];
    float peak_color[3];
} TtTerrainConfig;

typedef struct TtHeightfield {
    uint32_t resolution;
    float size;
    float half_size;
    float cell_size;
    float *heights;
    float min_height;
    float max_height;
} TtHeightfield;

void tt_terrain_config_default(TtTerrainConfig *cfg);

float tt_noise2d(uint64_t seed, float x, float z);
float tt_fbm2d(uint64_t seed, float x, float z, uint32_t octaves, float frequency,
               float lacunarity, float persistence);
float tt_island_height_eval(uint64_t seed, const TtTerrainConfig *cfg, float x, float z);

void tt_heightfield_init(TtHeightfield *hf);
void tt_heightfield_free(TtHeightfield *hf);
bool tt_heightfield_build(TtHeightfield *hf, uint64_t seed, const TtTerrainConfig *cfg,
                          const TtHeightTweak *tweaks, size_t tweak_count);
bool tt_heightfield_sample(const TtHeightfield *hf, float x, float z, float *out_height,
                           float *out_slope);
void tt_heightfield_normal(const TtHeightfield *hf, float x, float z, float out_normal[3]);

#endif
