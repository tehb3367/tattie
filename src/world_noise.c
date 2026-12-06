#include "world_noise.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "detmath.h"
#include "rng.h"

static float clamp01(float v) {
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

static float fade5(float t) {
    return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f);
}

static float smoothstepf(float edge0, float edge1, float x) {
    if (edge1 <= edge0) {
        return x < edge0 ? 0.0f : 1.0f;
    }
    float t = clamp01((x - edge0) / (edge1 - edge0));
    return t * t * (3.0f - 2.0f * t);
}

static float grad_dot(uint64_t seed, int32_t ix, int32_t iz, float dx, float dz) {
    static const float gx[16] = {
        1.0000000f,  0.9238795f,  0.7071068f,  0.3826834f,
        0.0000000f, -0.3826834f, -0.7071068f, -0.9238795f,
       -1.0000000f, -0.9238795f, -0.7071068f, -0.3826834f,
        0.0000000f,  0.3826834f,  0.7071068f,  0.9238795f
    };
    static const float gz[16] = {
        0.0000000f,  0.3826834f,  0.7071068f,  0.9238795f,
        1.0000000f,  0.9238795f,  0.7071068f,  0.3826834f,
        0.0000000f, -0.3826834f, -0.7071068f, -0.9238795f,
       -1.0000000f, -0.9238795f, -0.7071068f, -0.3826834f
    };
    uint64_t h = seed ^ ((uint64_t)(uint32_t)ix * 0x9E3779B185EBCA87ull) ^
                 ((uint64_t)(uint32_t)iz * 0xC2B2AE3D27D4EB4Full);
    uint32_t idx = (uint32_t)(tt_rng_mix64(h) & 15u);
    return gx[idx] * dx + gz[idx] * dz;
}

void tt_terrain_config_default(TtTerrainConfig *cfg) {
    memset(cfg, 0, sizeof *cfg);
    cfg->size = 80.0f;
    cfg->resolution = 64u;
    cfg->height_scale = 12.0f;
    cfg->sea_level = 0.0f;
    cfg->sea_floor = -3.5f;
    cfg->octaves = 5u;
    cfg->frequency = 0.032f;
    cfg->lacunarity = 2.05f;
    cfg->persistence = 0.48f;
    cfg->island_radius = 0.78f;
    cfg->island_falloff = 2.2f;
    cfg->beach_height = 1.1f;
    cfg->cliff_slope = 0.55f;
    cfg->sand_color[0] = 0.94f;
    cfg->sand_color[1] = 0.86f;
    cfg->sand_color[2] = 0.68f;
    cfg->grass_color[0] = 0.48f;
    cfg->grass_color[1] = 0.78f;
    cfg->grass_color[2] = 0.42f;
    cfg->rock_color[0] = 0.56f;
    cfg->rock_color[1] = 0.54f;
    cfg->rock_color[2] = 0.52f;
    cfg->peak_color[0] = 0.82f;
    cfg->peak_color[1] = 0.84f;
    cfg->peak_color[2] = 0.80f;
}

float tt_noise2d(uint64_t seed, float x, float z) {
    float fx_floor = floorf(x);
    float fz_floor = floorf(z);
    int32_t x0 = (int32_t)fx_floor;
    int32_t z0 = (int32_t)fz_floor;
    int32_t x1 = x0 + 1;
    int32_t z1 = z0 + 1;
    float tx = x - fx_floor;
    float tz = z - fz_floor;
    float u = fade5(tx);
    float v = fade5(tz);
    float n00 = grad_dot(seed, x0, z0, tx, tz);
    float n10 = grad_dot(seed, x1, z0, tx - 1.0f, tz);
    float n01 = grad_dot(seed, x0, z1, tx, tz - 1.0f);
    float n11 = grad_dot(seed, x1, z1, tx - 1.0f, tz - 1.0f);
    float nx0 = n00 + (n10 - n00) * u;
    float nx1 = n01 + (n11 - n01) * u;
    return nx0 + (nx1 - nx0) * v;
}

float tt_fbm2d(uint64_t seed, float x, float z, uint32_t octaves, float frequency,
               float lacunarity, float persistence) {
    if (octaves == 0u) {
        return 0.5f;
    }
    float total = 0.0f;
    float amp = 1.0f;
    float max_amp = 0.0f;
    float freq = frequency;
    for (uint32_t i = 0; i < octaves; ++i) {
        uint64_t oseed = tt_rng_derive_seed(seed, (uint64_t)i + 1u);
        float ox = (float)((tt_rng_mix64(oseed ^ 0x1111ull) & 0xFFFFu)) * 0.015625f;
        float oz = (float)((tt_rng_mix64(oseed ^ 0x2222ull) & 0xFFFFu)) * 0.015625f;
        float n = tt_noise2d(oseed, x * freq + ox, z * freq + oz);
        total += n * amp;
        max_amp += amp;
        amp *= persistence;
        freq *= lacunarity;
    }
    if (max_amp <= 0.0f) {
        return 0.5f;
    }
    float normalized = (total / max_amp) * 0.7071068f + 0.5f;
    return clamp01(normalized);
}

float tt_island_height_eval(uint64_t seed, const TtTerrainConfig *cfg, float x, float z) {
    float half = cfg->size * 0.5f;
    float radius = half * cfg->island_radius;
    if (radius <= 1e-4f) {
        return cfg->sea_floor;
    }
    uint64_t warp_seed = tt_rng_derive_seed(seed, 0x57415250ull);
    float warp_freq = 1.65f / radius;
    float coast_warp = tt_fbm2d(warp_seed, x, z, 3u, warp_freq, 2.0f, 0.5f);
    float dist = sqrtf(x * x + z * z) / radius;
    float warped_dist = dist + (coast_warp - 0.5f) * 0.34f;
    float radial = clamp01(1.0f - smoothstepf(0.08f, 1.0f, warped_dist));
    float mask = tt_powf(radial, cfg->island_falloff * 0.55f);

    float edge_dist = sqrtf(x * x + z * z) / half;
    float edge_guard = 1.0f - smoothstepf(0.86f, 0.99f, edge_dist);
    mask *= edge_guard;

    uint64_t hill_seed = tt_rng_derive_seed(seed, 0x48494C4Cull);
    float fbm = tt_fbm2d(hill_seed, x, z, cfg->octaves, cfg->frequency, cfg->lacunarity,
                         cfg->persistence);
    float ridge = 1.0f - fabsf(2.0f * fbm - 1.0f);
    float terrain_shape = 0.72f * fbm + 0.28f * (ridge * ridge);

    float shore_curve = smoothstepf(0.06f, 0.30f, mask);
    float hill_curve = tt_powf(mask, 1.25f);
    float elevation = cfg->sea_level +
                      cfg->height_scale *
                          (0.14f * shore_curve + 0.86f * terrain_shape * hill_curve);
    float underwater = smoothstepf(0.0f, 0.16f, mask);
    return cfg->sea_floor + (elevation - cfg->sea_floor) * underwater;
}

static float apply_tweaks(float base_h, float x, float z, const TtHeightTweak *tweaks,
                          size_t tweak_count) {
    float h = base_h;
    for (size_t i = 0; i < tweak_count; ++i) {
        const TtHeightTweak *tw = &tweaks[i];
        if (tw->radius <= 0.0f || tw->delta == 0.0f) {
            continue;
        }
        float dx = x - tw->x;
        float dz = z - tw->z;
        float dist_sq = dx * dx + dz * dz;
        float r_sq = tw->radius * tw->radius;
        if (dist_sq >= r_sq) {
            continue;
        }
        float t = 1.0f - sqrtf(dist_sq) / tw->radius;
        float weight = 0.0f;
        if (tw->falloff == TT_TWEAK_FLAT) {
            weight = 1.0f;
        } else if (tw->falloff == TT_TWEAK_LINEAR) {
            weight = t;
        } else {
            weight = t * t * (3.0f - 2.0f * t);
        }
        h += tw->delta * weight;
    }
    return h;
}

void tt_heightfield_init(TtHeightfield *hf) {
    memset(hf, 0, sizeof *hf);
}

void tt_heightfield_free(TtHeightfield *hf) {
    free(hf->heights);
    memset(hf, 0, sizeof *hf);
}

bool tt_heightfield_build(TtHeightfield *hf, uint64_t seed, const TtTerrainConfig *cfg,
                          const TtHeightTweak *tweaks, size_t tweak_count) {
    tt_heightfield_free(hf);
    uint32_t res = cfg->resolution;
    if (res < 2u || cfg->size <= 0.0f) {
        return false;
    }
    uint32_t side = res + 1u;
    size_t count = (size_t)side * (size_t)side;
    float *heights = malloc(count * sizeof *heights);
    if (heights == NULL) {
        return false;
    }
    float half = cfg->size * 0.5f;
    float cell = cfg->size / (float)res;
    float min_h = 1e30f;
    float max_h = -1e30f;
    for (uint32_t iz = 0; iz < side; ++iz) {
        float z = -half + (float)iz * cell;
        for (uint32_t ix = 0; ix < side; ++ix) {
            float x = -half + (float)ix * cell;
            float h = tt_island_height_eval(seed, cfg, x, z);
            if (tweak_count > 0u) {
                h = apply_tweaks(h, x, z, tweaks, tweak_count);
            }
            heights[(size_t)iz * side + ix] = h;
            if (h < min_h) {
                min_h = h;
            }
            if (h > max_h) {
                max_h = h;
            }
        }
    }
    hf->resolution = res;
    hf->size = cfg->size;
    hf->half_size = half;
    hf->cell_size = cell;
    hf->heights = heights;
    hf->min_height = min_h;
    hf->max_height = max_h;
    return true;
}

static float sample_raw_clamped(const TtHeightfield *hf, float x, float z) {
    uint32_t res = hf->resolution;
    uint32_t side = res + 1u;
    float gx = (x + hf->half_size) / hf->cell_size;
    float gz = (z + hf->half_size) / hf->cell_size;
    if (gx < 0.0f) {
        gx = 0.0f;
    } else if (gx > (float)res) {
        gx = (float)res;
    }
    if (gz < 0.0f) {
        gz = 0.0f;
    } else if (gz > (float)res) {
        gz = (float)res;
    }
    uint32_t ix0 = (uint32_t)floorf(gx);
    uint32_t iz0 = (uint32_t)floorf(gz);
    uint32_t ix1 = ix0 < res ? ix0 + 1u : res;
    uint32_t iz1 = iz0 < res ? iz0 + 1u : res;
    float fx = gx - (float)ix0;
    float fz = gz - (float)iz0;
    float h00 = hf->heights[(size_t)iz0 * side + ix0];
    float h10 = hf->heights[(size_t)iz0 * side + ix1];
    float h01 = hf->heights[(size_t)iz1 * side + ix0];
    float h11 = hf->heights[(size_t)iz1 * side + ix1];
    float hx0 = h00 + (h10 - h00) * fx;
    float hx1 = h01 + (h11 - h01) * fx;
    return hx0 + (hx1 - hx0) * fz;
}

void tt_heightfield_normal(const TtHeightfield *hf, float x, float z, float out_normal[3]) {
    if (hf == NULL || hf->heights == NULL || hf->cell_size <= 0.0f) {
        out_normal[0] = 0.0f;
        out_normal[1] = 1.0f;
        out_normal[2] = 0.0f;
        return;
    }
    float eps = hf->cell_size * 0.5f;
    float hl = sample_raw_clamped(hf, x - eps, z);
    float hr = sample_raw_clamped(hf, x + eps, z);
    float hd = sample_raw_clamped(hf, x, z - eps);
    float hu = sample_raw_clamped(hf, x, z + eps);
    float dhdx = (hr - hl) / (2.0f * eps);
    float dhdz = (hu - hd) / (2.0f * eps);
    float nx = -dhdx;
    float ny = 1.0f;
    float nz = -dhdz;
    float len = sqrtf(nx * nx + ny * ny + nz * nz);
    if (len <= 1e-6f) {
        out_normal[0] = 0.0f;
        out_normal[1] = 1.0f;
        out_normal[2] = 0.0f;
        return;
    }
    out_normal[0] = nx / len;
    out_normal[1] = ny / len;
    out_normal[2] = nz / len;
}

bool tt_heightfield_sample(const TtHeightfield *hf, float x, float z, float *out_height,
                           float *out_slope) {
    if (hf == NULL || hf->heights == NULL) {
        return false;
    }
    bool inside = x >= -hf->half_size && x <= hf->half_size && z >= -hf->half_size &&
                  z <= hf->half_size;
    float h = sample_raw_clamped(hf, x, z);
    if (out_height != NULL) {
        *out_height = h;
    }
    if (out_slope != NULL) {
        float n[3];
        tt_heightfield_normal(hf, x, z, n);
        *out_slope = clamp01(1.0f - n[1]);
    }
    return inside;
}
