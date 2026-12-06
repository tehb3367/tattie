#include "world_mesh.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "detmath.h"
#include "rng.h"

#define WORLD_PI 3.14159265358979323846f
#define TERRAIN_TEX_SIZE 256u
#define WATER_TEX_SIZE 512u
#define WATER_GRID_RES 8u

static float clamp01(float v) {
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

static float lerpf(float a, float b, float t) {
    return a + (b - a) * t;
}

static float smoothstepf(float e0, float e1, float x) {
    if (e1 <= e0) {
        return x < e0 ? 0.0f : 1.0f;
    }
    float t = clamp01((x - e0) / (e1 - e0));
    return t * t * (3.0f - 2.0f * t);
}

static float srgb_to_linear(float c) {
    if (c <= 0.0f) {
        return 0.0f;
    }
    if (c <= 0.04045f) {
        return c / 12.92f;
    }
    if (c >= 1.0f) {
        return 1.0f;
    }
    return powf((c + 0.055f) / 1.055f, 2.4f);
}

static unsigned char float_to_u8(float v) {
    float c = clamp01(v) * 255.0f + 0.5f;
    if (c < 0.0f) {
        return 0u;
    }
    if (c > 255.0f) {
        return 255u;
    }
    return (unsigned char)c;
}

static void compute_mesh_bounds(TtMeshData *mesh) {
    float bmin[3] = {1e30f, 1e30f, 1e30f};
    float bmax[3] = {-1e30f, -1e30f, -1e30f};
    bool any = false;
    for (uint32_t p = 0; p < mesh->primitive_count; ++p) {
        const TtPrimitive *prim = &mesh->primitives[p];
        for (uint32_t i = 0; i < prim->vertex_count; ++i) {
            const float *pos = prim->vertices[i].pos;
            for (int k = 0; k < 3; ++k) {
                if (pos[k] < bmin[k]) {
                    bmin[k] = pos[k];
                }
                if (pos[k] > bmax[k]) {
                    bmax[k] = pos[k];
                }
            }
            any = true;
        }
    }
    if (!any) {
        memset(mesh->bounds_min, 0, sizeof mesh->bounds_min);
        memset(mesh->bounds_max, 0, sizeof mesh->bounds_max);
        memset(mesh->bounds_center, 0, sizeof mesh->bounds_center);
        mesh->bounds_radius = 0.0f;
        return;
    }
    for (int k = 0; k < 3; ++k) {
        mesh->bounds_min[k] = bmin[k];
        mesh->bounds_max[k] = bmax[k];
        mesh->bounds_center[k] = 0.5f * (bmin[k] + bmax[k]);
    }
    float max_r2 = 0.0f;
    for (uint32_t p = 0; p < mesh->primitive_count; ++p) {
        const TtPrimitive *prim = &mesh->primitives[p];
        for (uint32_t i = 0; i < prim->vertex_count; ++i) {
            float dx = prim->vertices[i].pos[0] - mesh->bounds_center[0];
            float dy = prim->vertices[i].pos[1] - mesh->bounds_center[1];
            float dz = prim->vertices[i].pos[2] - mesh->bounds_center[2];
            float r2 = dx * dx + dy * dy + dz * dz;
            if (r2 > max_r2) {
                max_r2 = r2;
            }
        }
    }
    mesh->bounds_radius = sqrtf(max_r2);
}

void tt_water_config_default(TtWaterConfig *cfg) {
    memset(cfg, 0, sizeof *cfg);
    cfg->enabled = true;
    cfg->level = 0.0f;
    cfg->size = 320.0f;
    cfg->color[0] = 0.22f;
    cfg->color[1] = 0.64f;
    cfg->color[2] = 0.86f;
    cfg->foam_color[0] = 0.94f;
    cfg->foam_color[1] = 0.99f;
    cfg->foam_color[2] = 1.00f;
    cfg->foam_width = 0.65f;
}

bool tt_world_mesh_build_terrain(const TtHeightfield *hf, uint64_t seed, const TtTerrainConfig *cfg,
                                 const TtWaterConfig *water, TtMeshData *out) {
    memset(out, 0, sizeof *out);
    if (hf == NULL || hf->heights == NULL || hf->resolution < 2u) {
        return false;
    }
    uint32_t res = hf->resolution;
    uint32_t side = res + 1u;
    uint32_t vcount = side * side;
    uint32_t icount = res * res * 6u;

    TtPrimitive *prim = calloc(1u, sizeof *prim);
    TtTextureData *tex = calloc(1u, sizeof *tex);
    TtMeshVertex *verts = malloc((size_t)vcount * sizeof *verts);
    uint32_t *indices = malloc((size_t)icount * sizeof *indices);
    unsigned char *pixels = malloc((size_t)TERRAIN_TEX_SIZE * TERRAIN_TEX_SIZE * 4u);
    if (prim == NULL || tex == NULL || verts == NULL || indices == NULL || pixels == NULL) {
        free(prim);
        free(tex);
        free(verts);
        free(indices);
        free(pixels);
        return false;
    }

    float inv_res = 1.0f / (float)res;
    for (uint32_t iz = 0; iz < side; ++iz) {
        float v = (float)iz * inv_res;
        float z = -hf->half_size + (float)iz * hf->cell_size;
        for (uint32_t ix = 0; ix < side; ++ix) {
            float u = (float)ix * inv_res;
            float x = -hf->half_size + (float)ix * hf->cell_size;
            uint32_t idx = iz * side + ix;
            float h = hf->heights[idx];
            float n[3];
            tt_heightfield_normal(hf, x, z, n);
            verts[idx].pos[0] = x;
            verts[idx].pos[1] = h;
            verts[idx].pos[2] = z;
            verts[idx].normal[0] = n[0];
            verts[idx].normal[1] = n[1];
            verts[idx].normal[2] = n[2];
            verts[idx].uv[0] = u;
            verts[idx].uv[1] = v;
        }
    }

    uint32_t cursor = 0u;
    for (uint32_t iz = 0; iz < res; ++iz) {
        for (uint32_t ix = 0; ix < res; ++ix) {
            uint32_t a = iz * side + ix;
            uint32_t b = (iz + 1u) * side + ix;
            uint32_t c = (iz + 1u) * side + (ix + 1u);
            uint32_t d = iz * side + (ix + 1u);
            indices[cursor++] = a;
            indices[cursor++] = b;
            indices[cursor++] = c;
            indices[cursor++] = a;
            indices[cursor++] = c;
            indices[cursor++] = d;
        }
    }

    float water_level = water != NULL && water->enabled ? water->level : cfg->sea_level;
    uint64_t mottle_seed = tt_rng_derive_seed(seed, 0x4D4F5454ull);
    float peak_start = cfg->sea_level + cfg->height_scale * 0.68f;
    float peak_end = cfg->sea_level + cfg->height_scale * 0.90f;

    for (uint32_t py = 0; py < TERRAIN_TEX_SIZE; ++py) {
        float v = ((float)py + 0.5f) / (float)TERRAIN_TEX_SIZE;
        float z = (v - 0.5f) * hf->size;
        for (uint32_t px = 0; px < TERRAIN_TEX_SIZE; ++px) {
            float u = ((float)px + 0.5f) / (float)TERRAIN_TEX_SIZE;
            float x = (u - 0.5f) * hf->size;
            float h = 0.0f;
            float slope = 0.0f;
            (void)tt_heightfield_sample(hf, x, z, &h, &slope);
            float mottle = tt_fbm2d(mottle_seed, x, z, 3u, 0.11f, 2.1f, 0.5f);
            float mottle_delta = (mottle - 0.5f) * 0.10f;

            float sand[3] = {
                clamp01(cfg->sand_color[0] + mottle_delta * 0.5f),
                clamp01(cfg->sand_color[1] + mottle_delta * 0.5f),
                clamp01(cfg->sand_color[2] + mottle_delta * 0.4f),
            };
            float grass[3] = {
                clamp01(cfg->grass_color[0] + mottle_delta * 0.9f),
                clamp01(cfg->grass_color[1] + mottle_delta * 0.8f),
                clamp01(cfg->grass_color[2] + mottle_delta * 0.5f),
            };
            float seabed[3] = {
                cfg->sand_color[0] * 0.52f,
                cfg->sand_color[1] * 0.64f,
                clamp01(cfg->sand_color[2] * 0.78f + 0.08f),
            };

            float grass_t = smoothstepf(water_level + cfg->beach_height * 0.72f,
                                        water_level + cfg->beach_height * 1.18f,
                                        h + mottle_delta * 1.4f);
            float col[3];
            for (int k = 0; k < 3; ++k) {
                col[k] = lerpf(sand[k], grass[k], grass_t);
            }

            float wet_t = smoothstepf(water_level - 0.85f, water_level + 0.05f, h);
            for (int k = 0; k < 3; ++k) {
                col[k] = lerpf(seabed[k], col[k], wet_t);
            }

            float peak_t = smoothstepf(peak_start, peak_end, h + mottle_delta * 2.0f);
            for (int k = 0; k < 3; ++k) {
                col[k] = lerpf(col[k], cfg->peak_color[k], peak_t * 0.85f);
            }

            float cliff_t = smoothstepf(cfg->cliff_slope * 0.78f, cfg->cliff_slope * 1.18f, slope);
            for (int k = 0; k < 3; ++k) {
                col[k] = lerpf(col[k], cfg->rock_color[k], cliff_t);
            }

            size_t off = ((size_t)py * TERRAIN_TEX_SIZE + px) * 4u;
            pixels[off + 0u] = float_to_u8(col[0]);
            pixels[off + 1u] = float_to_u8(col[1]);
            pixels[off + 2u] = float_to_u8(col[2]);
            pixels[off + 3u] = 255u;
        }
    }

    prim->vertices = verts;
    prim->vertex_count = vcount;
    prim->indices = indices;
    prim->index_count = icount;
    prim->base_color_factor[0] = 1.0f;
    prim->base_color_factor[1] = 1.0f;
    prim->base_color_factor[2] = 1.0f;
    prim->base_color_factor[3] = 1.0f;
    prim->base_color_texture = 0;
    prim->double_sided = false;

    tex->width = TERRAIN_TEX_SIZE;
    tex->height = TERRAIN_TEX_SIZE;
    tex->pixels = pixels;

    out->primitives = prim;
    out->primitive_count = 1u;
    out->textures = tex;
    out->texture_count = 1u;
    compute_mesh_bounds(out);
    return true;
}

bool tt_world_mesh_build_water(const TtHeightfield *hf, uint64_t seed, const TtTerrainConfig *cfg,
                               const TtWaterConfig *water, TtMeshData *out) {
    memset(out, 0, sizeof *out);
    if (water == NULL || water->size <= 0.0f) {
        return false;
    }
    uint32_t res = WATER_GRID_RES;
    uint32_t side = res + 1u;
    uint32_t vcount = side * side;
    uint32_t icount = res * res * 6u;

    TtPrimitive *prim = calloc(1u, sizeof *prim);
    TtTextureData *tex = calloc(1u, sizeof *tex);
    TtMeshVertex *verts = malloc((size_t)vcount * sizeof *verts);
    uint32_t *indices = malloc((size_t)icount * sizeof *indices);
    unsigned char *pixels = malloc((size_t)WATER_TEX_SIZE * WATER_TEX_SIZE * 4u);
    if (prim == NULL || tex == NULL || verts == NULL || indices == NULL || pixels == NULL) {
        free(prim);
        free(tex);
        free(verts);
        free(indices);
        free(pixels);
        return false;
    }

    float half = water->size * 0.5f;
    float cell = water->size / (float)res;
    float inv_res = 1.0f / (float)res;
    for (uint32_t iz = 0; iz < side; ++iz) {
        float v = (float)iz * inv_res;
        float z = -half + (float)iz * cell;
        for (uint32_t ix = 0; ix < side; ++ix) {
            float u = (float)ix * inv_res;
            float x = -half + (float)ix * cell;
            uint32_t idx = iz * side + ix;
            verts[idx].pos[0] = x;
            verts[idx].pos[1] = water->level;
            verts[idx].pos[2] = z;
            verts[idx].normal[0] = 0.0f;
            verts[idx].normal[1] = 1.0f;
            verts[idx].normal[2] = 0.0f;
            verts[idx].uv[0] = u;
            verts[idx].uv[1] = v;
        }
    }

    uint32_t cursor = 0u;
    for (uint32_t iz = 0; iz < res; ++iz) {
        for (uint32_t ix = 0; ix < res; ++ix) {
            uint32_t a = iz * side + ix;
            uint32_t b = (iz + 1u) * side + ix;
            uint32_t c = (iz + 1u) * side + (ix + 1u);
            uint32_t d = iz * side + (ix + 1u);
            indices[cursor++] = a;
            indices[cursor++] = b;
            indices[cursor++] = c;
            indices[cursor++] = a;
            indices[cursor++] = c;
            indices[cursor++] = d;
        }
    }

    uint64_t wave_seed = tt_rng_derive_seed(seed, 0x57415645ull);
    float shallow_col[3] = {
        clamp01(water->color[0] * 0.62f + water->foam_color[0] * 0.38f),
        clamp01(water->color[1] * 0.68f + water->foam_color[1] * 0.32f),
        clamp01(water->color[2] * 0.72f + water->foam_color[2] * 0.28f),
    };
    float deep_col[3] = {
        clamp01(water->color[0] * 0.66f),
        clamp01(water->color[1] * 0.76f),
        clamp01(water->color[2] * 0.90f),
    };
    float floor_h = cfg != NULL ? cfg->sea_floor : -3.5f;
    float foam_w = water->foam_width > 0.05f ? water->foam_width : 0.05f;

    for (uint32_t py = 0; py < WATER_TEX_SIZE; ++py) {
        float v = ((float)py + 0.5f) / (float)WATER_TEX_SIZE;
        float z = (v - 0.5f) * water->size;
        for (uint32_t px = 0; px < WATER_TEX_SIZE; ++px) {
            float u = ((float)px + 0.5f) / (float)WATER_TEX_SIZE;
            float x = (u - 0.5f) * water->size;
            float h = floor_h;
            if (hf != NULL && hf->heights != NULL) {
                float sampled = floor_h;
                if (tt_heightfield_sample(hf, x, z, &sampled, NULL)) {
                    h = sampled;
                }
            }
            float depth = water->level - h;
            float ripple = tt_fbm2d(wave_seed, x, z, 2u, 0.14f, 2.0f, 0.5f);
            float col[3];
            float depth_band =
                1.0f - smoothstepf(foam_w + 0.15f, foam_w + 1.9f, depth + (ripple - 0.5f) * 0.28f);
            float mid_band = 1.0f - smoothstepf(foam_w + 1.4f, foam_w + 3.4f, depth);
            for (int k = 0; k < 3; ++k) {
                float base_c = lerpf(deep_col[k], water->color[k], mid_band);
                col[k] = lerpf(base_c, shallow_col[k], depth_band);
            }

            float foam_edge = depth + (ripple - 0.5f) * foam_w * 0.35f;
            float foam_t = 1.0f - smoothstepf(foam_w * 0.48f, foam_w * 0.92f, foam_edge);
            if (depth < -0.20f) {
                foam_t = 0.0f;
            }
            float wave_glint = smoothstepf(0.75f, 0.81f, ripple) * (1.0f - depth_band) * 0.22f;
            float mix_foam = foam_t > wave_glint ? foam_t : wave_glint;
            for (int k = 0; k < 3; ++k) {
                col[k] = lerpf(col[k], water->foam_color[k], mix_foam);
            }

            size_t off = ((size_t)py * WATER_TEX_SIZE + px) * 4u;
            pixels[off + 0u] = float_to_u8(col[0]);
            pixels[off + 1u] = float_to_u8(col[1]);
            pixels[off + 2u] = float_to_u8(col[2]);
            pixels[off + 3u] = 255u;
        }
    }

    prim->vertices = verts;
    prim->vertex_count = vcount;
    prim->indices = indices;
    prim->index_count = icount;
    prim->base_color_factor[0] = 1.0f;
    prim->base_color_factor[1] = 1.0f;
    prim->base_color_factor[2] = 1.0f;
    prim->base_color_factor[3] = 1.0f;
    prim->base_color_texture = 0;
    prim->double_sided = false;

    tex->width = WATER_TEX_SIZE;
    tex->height = WATER_TEX_SIZE;
    tex->pixels = pixels;

    out->primitives = prim;
    out->primitive_count = 1u;
    out->textures = tex;
    out->texture_count = 1u;
    compute_mesh_bounds(out);
    return true;
}

typedef struct PrimBuf {
    TtMeshVertex *verts;
    uint32_t vcount;
    uint32_t vcap;
    uint32_t *indices;
    uint32_t icount;
    uint32_t icap;
} PrimBuf;

static void prim_buf_free(PrimBuf *b) {
    free(b->verts);
    free(b->indices);
    memset(b, 0, sizeof *b);
}

static bool prim_buf_reserve(PrimBuf *b, uint32_t extra_v, uint32_t extra_i) {
    if (b->vcount + extra_v > b->vcap) {
        uint32_t next = b->vcap == 0u ? 64u : b->vcap;
        while (next < b->vcount + extra_v) {
            next *= 2u;
        }
        TtMeshVertex *nv = realloc(b->verts, (size_t)next * sizeof *nv);
        if (nv == NULL) {
            return false;
        }
        b->verts = nv;
        b->vcap = next;
    }
    if (b->icount + extra_i > b->icap) {
        uint32_t next = b->icap == 0u ? 128u : b->icap;
        while (next < b->icount + extra_i) {
            next *= 2u;
        }
        uint32_t *ni = realloc(b->indices, (size_t)next * sizeof *ni);
        if (ni == NULL) {
            return false;
        }
        b->indices = ni;
        b->icap = next;
    }
    return true;
}

static bool append_sphere(PrimBuf *b, float cx, float cy, float cz, float rx, float ry, float rz,
                          uint32_t rings, uint32_t segs) {
    uint32_t vbase = b->vcount;
    uint32_t add_v = (rings + 1u) * (segs + 1u);
    uint32_t add_i = rings * segs * 6u;
    if (!prim_buf_reserve(b, add_v, add_i)) {
        return false;
    }
    for (uint32_t r = 0; r <= rings; ++r) {
        float theta = WORLD_PI * (float)r / (float)rings;
        float st = 0.0f;
        float ct = 0.0f;
        tt_sincosf(theta, &st, &ct);
        for (uint32_t s = 0; s <= segs; ++s) {
            float phi = 2.0f * WORLD_PI * (float)s / (float)segs;
            float sp = 0.0f;
            float cp = 0.0f;
            tt_sincosf(phi, &sp, &cp);
            float nx = st * cp;
            float ny = ct;
            float nz = st * sp;
            TtMeshVertex *v = &b->verts[b->vcount++];
            v->pos[0] = cx + nx * rx;
            v->pos[1] = cy + ny * ry;
            v->pos[2] = cz + nz * rz;
            float invx = rx > 1e-5f ? nx / rx : nx;
            float invy = ry > 1e-5f ? ny / ry : ny;
            float invz = rz > 1e-5f ? nz / rz : nz;
            float len = sqrtf(invx * invx + invy * invy + invz * invz);
            if (len > 1e-6f) {
                v->normal[0] = invx / len;
                v->normal[1] = invy / len;
                v->normal[2] = invz / len;
            } else {
                v->normal[0] = 0.0f;
                v->normal[1] = 1.0f;
                v->normal[2] = 0.0f;
            }
            v->uv[0] = (float)s / (float)segs;
            v->uv[1] = (float)r / (float)rings;
        }
    }
    uint32_t row = segs + 1u;
    for (uint32_t r = 0; r < rings; ++r) {
        for (uint32_t s = 0; s < segs; ++s) {
            uint32_t a = vbase + r * row + s;
            uint32_t c = a + 1u;
            uint32_t d = a + row + 1u;
            uint32_t e = a + row;
            b->indices[b->icount++] = a;
            b->indices[b->icount++] = c;
            b->indices[b->icount++] = d;
            b->indices[b->icount++] = a;
            b->indices[b->icount++] = d;
            b->indices[b->icount++] = e;
        }
    }
    return true;
}

static bool append_cylinder(PrimBuf *b, float y0, float y1, float r0, float r1, uint32_t segs) {
    uint32_t vbase = b->vcount;
    uint32_t add_v = (segs + 1u) * 2u + 2u + segs * 2u;
    uint32_t add_i = segs * 6u + segs * 6u;
    if (!prim_buf_reserve(b, add_v, add_i)) {
        return false;
    }
    float dy = y1 - y0;
    float dr = r0 - r1;
    float slope_len = sqrtf(dy * dy + dr * dr);
    float nr = slope_len > 1e-6f ? dy / slope_len : 1.0f;
    float ny = slope_len > 1e-6f ? dr / slope_len : 0.0f;
    for (uint32_t s = 0; s <= segs; ++s) {
        float phi = 2.0f * WORLD_PI * (float)s / (float)segs;
        float sp = 0.0f;
        float cp = 0.0f;
        tt_sincosf(phi, &sp, &cp);
        TtMeshVertex *vb = &b->verts[b->vcount++];
        vb->pos[0] = r0 * cp;
        vb->pos[1] = y0;
        vb->pos[2] = r0 * sp;
        vb->normal[0] = cp * nr;
        vb->normal[1] = ny;
        vb->normal[2] = sp * nr;
        vb->uv[0] = (float)s / (float)segs;
        vb->uv[1] = 0.0f;

        TtMeshVertex *vt = &b->verts[b->vcount++];
        vt->pos[0] = r1 * cp;
        vt->pos[1] = y1;
        vt->pos[2] = r1 * sp;
        vt->normal[0] = cp * nr;
        vt->normal[1] = ny;
        vt->normal[2] = sp * nr;
        vt->uv[0] = (float)s / (float)segs;
        vt->uv[1] = 1.0f;
    }
    for (uint32_t s = 0; s < segs; ++s) {
        uint32_t i0 = vbase + s * 2u;
        uint32_t i1 = i0 + 1u;
        uint32_t i2 = i0 + 2u;
        uint32_t i3 = i0 + 3u;
        b->indices[b->icount++] = i0;
        b->indices[b->icount++] = i1;
        b->indices[b->icount++] = i3;
        b->indices[b->icount++] = i0;
        b->indices[b->icount++] = i3;
        b->indices[b->icount++] = i2;
    }

    uint32_t top_center = b->vcount++;
    b->verts[top_center].pos[0] = 0.0f;
    b->verts[top_center].pos[1] = y1;
    b->verts[top_center].pos[2] = 0.0f;
    b->verts[top_center].normal[0] = 0.0f;
    b->verts[top_center].normal[1] = 1.0f;
    b->verts[top_center].normal[2] = 0.0f;
    b->verts[top_center].uv[0] = 0.5f;
    b->verts[top_center].uv[1] = 0.5f;
    uint32_t top_ring = b->vcount;
    for (uint32_t s = 0; s < segs; ++s) {
        float phi = 2.0f * WORLD_PI * (float)s / (float)segs;
        float sp = 0.0f;
        float cp = 0.0f;
        tt_sincosf(phi, &sp, &cp);
        TtMeshVertex *v = &b->verts[b->vcount++];
        v->pos[0] = r1 * cp;
        v->pos[1] = y1;
        v->pos[2] = r1 * sp;
        v->normal[0] = 0.0f;
        v->normal[1] = 1.0f;
        v->normal[2] = 0.0f;
        v->uv[0] = 0.5f + 0.5f * cp;
        v->uv[1] = 0.5f + 0.5f * sp;
    }
    for (uint32_t s = 0; s < segs; ++s) {
        uint32_t next_s = (s + 1u) % segs;
        b->indices[b->icount++] = top_center;
        b->indices[b->icount++] = top_ring + next_s;
        b->indices[b->icount++] = top_ring + s;
    }
    return true;
}

static void finish_primitive(PrimBuf *b, const float srgb[3], TtPrimitive *dst) {
    dst->vertices = b->verts;
    dst->vertex_count = b->vcount;
    dst->indices = b->indices;
    dst->index_count = b->icount;
    dst->base_color_factor[0] = srgb_to_linear(srgb[0]);
    dst->base_color_factor[1] = srgb_to_linear(srgb[1]);
    dst->base_color_factor[2] = srgb_to_linear(srgb[2]);
    dst->base_color_factor[3] = 1.0f;
    dst->base_color_texture = -1;
    dst->double_sided = false;
    b->verts = NULL;
    b->indices = NULL;
    b->vcount = 0u;
    b->icount = 0u;
}

bool tt_world_mesh_build_tree(const float foliage_srgb[3], const float trunk_srgb[3],
                              TtMeshData *out) {
    memset(out, 0, sizeof *out);
    TtPrimitive *prims = calloc(2u, sizeof *prims);
    if (prims == NULL) {
        return false;
    }
    PrimBuf trunk = {0};
    PrimBuf canopy = {0};
    bool ok = append_cylinder(&trunk, -0.15f, 1.45f, 0.28f, 0.16f, 8u) &&
              append_sphere(&canopy, 0.0f, 2.25f, 0.0f, 1.05f, 0.96f, 1.05f, 10u, 14u) &&
              append_sphere(&canopy, 0.52f, 1.85f, 0.32f, 0.72f, 0.66f, 0.72f, 8u, 12u) &&
              append_sphere(&canopy, -0.50f, 1.88f, 0.28f, 0.70f, 0.65f, 0.70f, 8u, 12u) &&
              append_sphere(&canopy, 0.02f, 1.90f, -0.54f, 0.74f, 0.68f, 0.74f, 8u, 12u);
    if (!ok) {
        prim_buf_free(&trunk);
        prim_buf_free(&canopy);
        free(prims);
        return false;
    }
    finish_primitive(&trunk, trunk_srgb, &prims[0]);
    finish_primitive(&canopy, foliage_srgb, &prims[1]);
    out->primitives = prims;
    out->primitive_count = 2u;
    compute_mesh_bounds(out);
    return true;
}

bool tt_world_mesh_build_rock(const float rock_srgb[3], TtMeshData *out) {
    memset(out, 0, sizeof *out);
    TtPrimitive *prim = calloc(1u, sizeof *prim);
    if (prim == NULL) {
        return false;
    }
    PrimBuf rock = {0};
    uint32_t rings = 6u;
    uint32_t segs = 9u;
    if (!append_sphere(&rock, 0.0f, 0.42f, 0.0f, 0.85f, 0.62f, 0.76f, rings, segs)) {
        prim_buf_free(&rock);
        free(prim);
        return false;
    }
    for (uint32_t i = 0; i < rock.vcount; ++i) {
        float px = rock.verts[i].pos[0];
        float py = rock.verts[i].pos[1];
        float pz = rock.verts[i].pos[2];
        float bump = 0.86f + 0.22f * tt_noise2d(0x524F434Bull, px * 2.1f + py, pz * 2.1f - py);
        px *= bump;
        pz *= bump;
        if (py < 0.02f) {
            py = -0.08f + (py + 0.2f) * 0.22f;
        } else {
            py *= (0.90f + 0.16f * bump);
        }
        rock.verts[i].pos[0] = px;
        rock.verts[i].pos[1] = py;
        rock.verts[i].pos[2] = pz;
        rock.verts[i].normal[0] = 0.0f;
        rock.verts[i].normal[1] = 0.0f;
        rock.verts[i].normal[2] = 0.0f;
    }
    for (uint32_t i = 0; i + 2u < rock.icount; i += 3u) {
        uint32_t ia = rock.indices[i + 0u];
        uint32_t ib = rock.indices[i + 1u];
        uint32_t ic = rock.indices[i + 2u];
        const float *pa = rock.verts[ia].pos;
        const float *pb = rock.verts[ib].pos;
        const float *pc = rock.verts[ic].pos;
        float e1x = pb[0] - pa[0];
        float e1y = pb[1] - pa[1];
        float e1z = pb[2] - pa[2];
        float e2x = pc[0] - pa[0];
        float e2y = pc[1] - pa[1];
        float e2z = pc[2] - pa[2];
        float nx = e1y * e2z - e1z * e2y;
        float ny = e1z * e2x - e1x * e2z;
        float nz = e1x * e2y - e1y * e2x;
        uint32_t tri[3] = {ia, ib, ic};
        for (int k = 0; k < 3; ++k) {
            rock.verts[tri[k]].normal[0] += nx;
            rock.verts[tri[k]].normal[1] += ny;
            rock.verts[tri[k]].normal[2] += nz;
        }
    }
    for (uint32_t i = 0; i < rock.vcount; ++i) {
        float nx = rock.verts[i].normal[0];
        float ny = rock.verts[i].normal[1];
        float nz = rock.verts[i].normal[2];
        float len = sqrtf(nx * nx + ny * ny + nz * nz);
        if (len > 1e-6f) {
            rock.verts[i].normal[0] = nx / len;
            rock.verts[i].normal[1] = ny / len;
            rock.verts[i].normal[2] = nz / len;
        } else {
            rock.verts[i].normal[1] = 1.0f;
        }
    }
    finish_primitive(&rock, rock_srgb, prim);
    out->primitives = prim;
    out->primitive_count = 1u;
    compute_mesh_bounds(out);
    return true;
}

bool tt_world_mesh_build_flower(const float petal_srgb[3], const float stem_srgb[3],
                                TtMeshData *out) {
    memset(out, 0, sizeof *out);
    TtPrimitive *prims = calloc(3u, sizeof *prims);
    if (prims == NULL) {
        return false;
    }
    PrimBuf stem = {0};
    PrimBuf petals = {0};
    PrimBuf center = {0};
    bool ok = append_cylinder(&stem, -0.05f, 0.48f, 0.055f, 0.045f, 6u) &&
              append_sphere(&stem, 0.14f, 0.22f, 0.0f, 0.15f, 0.045f, 0.08f, 5u, 8u) &&
              append_sphere(&stem, -0.14f, 0.26f, 0.04f, 0.15f, 0.045f, 0.08f, 5u, 8u);
    for (uint32_t i = 0; ok && i < 5u; ++i) {
        float ang = (2.0f * WORLD_PI * (float)i) / 5.0f;
        float sa = 0.0f;
        float ca = 0.0f;
        tt_sincosf(ang, &sa, &ca);
        ok = append_sphere(&petals, ca * 0.20f, 0.50f, sa * 0.20f, 0.15f, 0.085f, 0.15f, 6u, 8u);
    }
    if (ok) {
        ok = append_sphere(&center, 0.0f, 0.54f, 0.0f, 0.12f, 0.09f, 0.12f, 6u, 8u);
    }
    if (!ok) {
        prim_buf_free(&stem);
        prim_buf_free(&petals);
        prim_buf_free(&center);
        free(prims);
        return false;
    }
    static const float center_yellow[3] = {0.98f, 0.86f, 0.24f};
    finish_primitive(&stem, stem_srgb, &prims[0]);
    finish_primitive(&petals, petal_srgb, &prims[1]);
    finish_primitive(&center, center_yellow, &prims[2]);
    out->primitives = prims;
    out->primitive_count = 3u;
    compute_mesh_bounds(out);
    return true;
}
