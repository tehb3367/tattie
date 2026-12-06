#include "world_gen.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "detmath.h"
#include "fs.h"
#include "rng.h"
#include "schema.h"

#define WORLD_DEG_TO_RAD 0.01745329251994329577f
#define WORLD_MAX_PROPS_PER_RULE 1024u

static char *dup_str(const char *s) {
    if (s == NULL) {
        return NULL;
    }
    size_t len = strlen(s);
    char *copy = malloc(len + 1u);
    if (copy != NULL) {
        memcpy(copy, s, len + 1u);
    }
    return copy;
}

bool tt_is_world_path(const char *path) {
    return path != NULL && tt_path_has_extension(path, TT_WORLD_EXTENSION);
}

bool tt_is_world_overrides_path(const char *path) {
    return path != NULL && tt_path_has_extension(path, TT_WORLD_OVERRIDES_EXTENSION);
}

const char *tt_prop_kind_name(TtPropKind kind) {
    switch (kind) {
    case TT_PROP_TREE:
        return "tree";
    case TT_PROP_ROCK:
        return "rock";
    case TT_PROP_FLOWER:
        return "flower";
    case TT_PROP_MESH:
        return "mesh";
    }
    return "tree";
}

const char *tt_tweak_falloff_name(TtHeightTweakFalloff falloff) {
    switch (falloff) {
    case TT_TWEAK_SMOOTH:
        return "smooth";
    case TT_TWEAK_LINEAR:
        return "linear";
    case TT_TWEAK_FLAT:
        return "flat";
    }
    return "smooth";
}

void tt_world_overrides_init(TtWorldOverrides *ov) {
    memset(ov, 0, sizeof *ov);
}

void tt_world_overrides_free(TtWorldOverrides *ov) {
    free(ov->height_tweaks);
    free(ov->move_props);
    free(ov->remove_props);
    free(ov->add_props);
    memset(ov, 0, sizeof *ov);
}

bool tt_world_overrides_is_empty(const TtWorldOverrides *ov) {
    return ov->height_tweak_count == 0u && ov->move_prop_count == 0u &&
           ov->remove_prop_count == 0u && ov->add_prop_count == 0u;
}

bool tt_world_overrides_append(TtWorldOverrides *dst, const TtWorldOverrides *src) {
    if (src->height_tweak_count > 0u) {
        size_t next = dst->height_tweak_count + src->height_tweak_count;
        TtHeightTweak *grown = realloc(dst->height_tweaks, next * sizeof *grown);
        if (grown == NULL) {
            return false;
        }
        memcpy(grown + dst->height_tweak_count, src->height_tweaks,
               src->height_tweak_count * sizeof *grown);
        dst->height_tweaks = grown;
        dst->height_tweak_count = next;
    }
    if (src->move_prop_count > 0u) {
        size_t next = dst->move_prop_count + src->move_prop_count;
        TtPropMoveOverride *grown = realloc(dst->move_props, next * sizeof *grown);
        if (grown == NULL) {
            return false;
        }
        memcpy(grown + dst->move_prop_count, src->move_props,
               src->move_prop_count * sizeof *grown);
        dst->move_props = grown;
        dst->move_prop_count = next;
    }
    if (src->remove_prop_count > 0u) {
        size_t next = dst->remove_prop_count + src->remove_prop_count;
        TtPropRemoveOverride *grown = realloc(dst->remove_props, next * sizeof *grown);
        if (grown == NULL) {
            return false;
        }
        memcpy(grown + dst->remove_prop_count, src->remove_props,
               src->remove_prop_count * sizeof *grown);
        dst->remove_props = grown;
        dst->remove_prop_count = next;
    }
    if (src->add_prop_count > 0u) {
        size_t next = dst->add_prop_count + src->add_prop_count;
        TtPropAddOverride *grown = realloc(dst->add_props, next * sizeof *grown);
        if (grown == NULL) {
            return false;
        }
        memcpy(grown + dst->add_prop_count, src->add_props,
               src->add_prop_count * sizeof *grown);
        dst->add_props = grown;
        dst->add_prop_count = next;
    }
    return true;
}

bool tt_world_overrides_copy(TtWorldOverrides *dst, const TtWorldOverrides *src) {
    tt_world_overrides_free(dst);
    return tt_world_overrides_append(dst, src);
}

void tt_world_spec_default(TtWorldSpec *spec, uint64_t seed) {
    memset(spec, 0, sizeof *spec);
    snprintf(spec->name, sizeof spec->name, "island");
    spec->seed = seed;
    spec->style_path = dup_str("../styles/cosy.style.jsonc");
    spec->overrides_file = NULL;
    tt_terrain_config_default(&spec->terrain);
    tt_water_config_default(&spec->water);

    spec->scatter_count = 3u;

    TtScatterRule *trees = &spec->scatter[0];
    snprintf(trees->name, sizeof trees->name, "trees");
    trees->kind = TT_PROP_TREE;
    trees->density = 0.018f;
    trees->min_spacing = 3.4f;
    trees->min_height = 1.2f;
    trees->max_height = 9.5f;
    trees->max_slope = 0.36f;
    trees->scale_min = 0.85f;
    trees->scale_max = 1.35f;
    trees->color[0] = 0.28f;
    trees->color[1] = 0.64f;
    trees->color[2] = 0.34f;
    trees->trunk_color[0] = 0.46f;
    trees->trunk_color[1] = 0.30f;
    trees->trunk_color[2] = 0.20f;
    trees->cast_shadow = true;
    trees->outline = true;

    TtScatterRule *rocks = &spec->scatter[1];
    snprintf(rocks->name, sizeof rocks->name, "rocks");
    rocks->kind = TT_PROP_ROCK;
    rocks->density = 0.014f;
    rocks->min_spacing = 2.6f;
    rocks->min_height = 0.25f;
    rocks->max_height = 11.5f;
    rocks->max_slope = 0.72f;
    rocks->scale_min = 0.65f;
    rocks->scale_max = 1.45f;
    rocks->color[0] = 0.56f;
    rocks->color[1] = 0.55f;
    rocks->color[2] = 0.53f;
    rocks->trunk_color[0] = 0.56f;
    rocks->trunk_color[1] = 0.55f;
    rocks->trunk_color[2] = 0.53f;
    rocks->cast_shadow = true;
    rocks->outline = true;

    TtScatterRule *flowers = &spec->scatter[2];
    snprintf(flowers->name, sizeof flowers->name, "flowers");
    flowers->kind = TT_PROP_FLOWER;
    flowers->density = 0.045f;
    flowers->min_spacing = 1.25f;
    flowers->min_height = 1.0f;
    flowers->max_height = 8.0f;
    flowers->max_slope = 0.34f;
    flowers->scale_min = 0.75f;
    flowers->scale_max = 1.25f;
    flowers->color[0] = 0.96f;
    flowers->color[1] = 0.64f;
    flowers->color[2] = 0.72f;
    flowers->trunk_color[0] = 0.32f;
    flowers->trunk_color[1] = 0.64f;
    flowers->trunk_color[2] = 0.30f;
    flowers->cast_shadow = false;
    flowers->outline = false;

    spec->aerial_camera.target[0] = 0.0f;
    spec->aerial_camera.target[1] = 2.0f;
    spec->aerial_camera.target[2] = 0.0f;
    spec->aerial_camera.yaw_deg = 35.0f;
    spec->aerial_camera.pitch_deg = 42.0f;
    spec->aerial_camera.distance = 74.0f;
    spec->aerial_camera.fov_deg = 45.0f;
    spec->aerial_camera.yaw_speed_deg = 0.0f;

    spec->orbit_camera.target[0] = 0.0f;
    spec->orbit_camera.target[1] = 3.0f;
    spec->orbit_camera.target[2] = 0.0f;
    spec->orbit_camera.yaw_deg = -25.0f;
    spec->orbit_camera.pitch_deg = 22.0f;
    spec->orbit_camera.distance = 44.0f;
    spec->orbit_camera.fov_deg = 50.0f;
    spec->orbit_camera.yaw_speed_deg = 0.0f;
}

void tt_world_spec_free(TtWorldSpec *spec) {
    free(spec->style_path);
    free(spec->overrides_file);
    tt_world_overrides_free(&spec->overrides);
    memset(spec, 0, sizeof *spec);
}

static bool build_prop_mesh(TtPropKind kind, const float color[3], const float trunk[3],
                            TtMeshData *out) {
    if (kind == TT_PROP_TREE) {
        return tt_world_mesh_build_tree(color, trunk, out);
    }
    if (kind == TT_PROP_ROCK) {
        return tt_world_mesh_build_rock(color, out);
    }
    if (kind == TT_PROP_FLOWER) {
        return tt_world_mesh_build_flower(color, trunk, out);
    }
    return false;
}

static void yaw_quat(float yaw_deg, float out_xyzw[4]) {
    double s = 0.0;
    double c = 1.0;
    tt_sincos_degrees((double)yaw_deg * 0.5, &s, &c);
    out_xyzw[0] = 0.0f;
    out_xyzw[1] = (float)s;
    out_xyzw[2] = 0.0f;
    out_xyzw[3] = (float)c;
}

typedef struct WorldEntityBuilder {
    TtWorld *world;
    TtScene *scene;
    TtEntity *entities;
    size_t count;
    size_t capacity;
    TtComponentId name_id;
    TtComponentId transform_id;
    TtComponentId camera_id;
    TtComponentId orbit_id;
    TtComponentId mesh_id;
} WorldEntityBuilder;

static bool builder_push_entity(WorldEntityBuilder *b, TtEntity e) {
    if (b->count == b->capacity) {
        size_t next = b->capacity == 0u ? 64u : b->capacity * 2u;
        TtEntity *grown = realloc(b->entities, next * sizeof *grown);
        if (grown == NULL) {
            return false;
        }
        b->entities = grown;
        b->capacity = next;
    }
    b->entities[b->count++] = e;
    return true;
}

static bool spawn_camera_entity(WorldEntityBuilder *b, const char *name,
                                const TtWorldCameraSpec *cam) {
    TtEntity e = tt_entity_create(b->world);
    if (e == TT_ENTITY_NULL) {
        return false;
    }
    TtName nm;
    memset(&nm, 0, sizeof nm);
    (void)tt_name_set(&nm, name);
    TtCamera c;
    c.fov_radians = cam->fov_deg * WORLD_DEG_TO_RAD;
    c.near_plane = 0.25f;
    c.far_plane = 600.0f;
    TtOrbitCamera o;
    memset(&o, 0, sizeof o);
    memcpy(o.target, cam->target, sizeof o.target);
    o.yaw = cam->yaw_deg * WORLD_DEG_TO_RAD;
    o.pitch = cam->pitch_deg * WORLD_DEG_TO_RAD;
    o.distance = cam->distance;
    o.min_distance = 4.0f;
    o.max_distance = 320.0f;
    o.min_pitch = 2.0f * WORLD_DEG_TO_RAD;
    o.max_pitch = 88.0f * WORLD_DEG_TO_RAD;
    o.yaw_speed = cam->yaw_speed_deg * WORLD_DEG_TO_RAD;
    TtTransform tr = tt_transform_identity();
    tt_orbit_camera_compute_transform(&o, o.target, &tr);
    if (tt_component_set(b->world, e, b->name_id, &nm) == NULL ||
        tt_component_set(b->world, e, b->camera_id, &c) == NULL ||
        tt_component_set(b->world, e, b->orbit_id, &o) == NULL ||
        tt_component_set(b->world, e, b->transform_id, &tr) == NULL) {
        (void)tt_entity_destroy(b->world, e);
        return false;
    }
    return builder_push_entity(b, e);
}

static bool spawn_mesh_entity(WorldEntityBuilder *b, const char *name, const float pos[3],
                              float yaw_deg, const float scale[3], const char *mesh_path,
                              const float color[3], const char *palette_color, bool cast_shadow,
                              bool receive_shadow, bool outline) {
    TtEntity e = tt_entity_create(b->world);
    if (e == TT_ENTITY_NULL) {
        return false;
    }
    TtName nm;
    memset(&nm, 0, sizeof nm);
    (void)tt_name_set(&nm, name);
    TtTransform tr = tt_transform_identity();
    memcpy(tr.position, pos, sizeof tr.position);
    yaw_quat(yaw_deg, tr.rotation_xyzw);
    memcpy(tr.scale, scale, sizeof tr.scale);
    TtMeshComp mc;
    memset(&mc, 0, sizeof mc);
    snprintf(mc.path, sizeof mc.path, "%s", mesh_path);
    mc.color[0] = color[0];
    mc.color[1] = color[1];
    mc.color[2] = color[2];
    if (palette_color != NULL && palette_color[0] != '\0') {
        snprintf(mc.palette_color, sizeof mc.palette_color, "%s", palette_color);
    }
    mc.cast_shadow = cast_shadow;
    mc.receive_shadow = receive_shadow;
    mc.outline = outline;
    if (tt_component_set(b->world, e, b->name_id, &nm) == NULL ||
        tt_component_set(b->world, e, b->transform_id, &tr) == NULL ||
        tt_component_set(b->world, e, b->mesh_id, &mc) == NULL) {
        (void)tt_entity_destroy(b->world, e);
        return false;
    }
    return builder_push_entity(b, e);
}

static bool is_prop_removed(const TtWorldOverrides *ov, const char *id) {
    for (size_t i = 0; i < ov->remove_prop_count; ++i) {
        if (strcmp(ov->remove_props[i].id, id) == 0) {
            return true;
        }
    }
    return false;
}

static const TtPropMoveOverride *find_prop_move(const TtWorldOverrides *ov, const char *id) {
    const TtPropMoveOverride *found = NULL;
    for (size_t i = 0; i < ov->move_prop_count; ++i) {
        if (strcmp(ov->move_props[i].id, id) == 0) {
            found = &ov->move_props[i];
        }
    }
    return found;
}

typedef struct PlacedPt {
    float x;
    float z;
} PlacedPt;

static bool spacing_ok(const PlacedPt *pts, size_t count, const int32_t *head, const int32_t *next,
                       uint32_t grid_n, float half, float cell, float x, float z,
                       float min_dist_sq) {
    int32_t cx = (int32_t)floorf((x + half) / cell);
    int32_t cz = (int32_t)floorf((z + half) / cell);
    if (cx < 0) {
        cx = 0;
    } else if (cx >= (int32_t)grid_n) {
        cx = (int32_t)grid_n - 1;
    }
    if (cz < 0) {
        cz = 0;
    } else if (cz >= (int32_t)grid_n) {
        cz = (int32_t)grid_n - 1;
    }
    for (int32_t dz = -1; dz <= 1; ++dz) {
        int32_t nz = cz + dz;
        if (nz < 0 || nz >= (int32_t)grid_n) {
            continue;
        }
        for (int32_t dx = -1; dx <= 1; ++dx) {
            int32_t nx = cx + dx;
            if (nx < 0 || nx >= (int32_t)grid_n) {
                continue;
            }
            int32_t idx = head[(size_t)nz * grid_n + (size_t)nx];
            while (idx >= 0 && (size_t)idx < count) {
                float ddx = pts[idx].x - x;
                float ddz = pts[idx].z - z;
                if (ddx * ddx + ddz * ddz < min_dist_sq) {
                    return false;
                }
                idx = next[idx];
            }
        }
    }
    return true;
}

bool tt_world_build(const TtWorldSpec *spec, const char *source_path, TtWorld *world,
                    TtScene *scene, TtWorldBuildStats *out_stats, TtDiagnostics *diags) {
    if (scene != NULL) {
        tt_scene_init(scene);
    }
    if (out_stats != NULL) {
        memset(out_stats, 0, sizeof *out_stats);
    }

    TtHeightfield hf;
    tt_heightfield_init(&hf);
    if (!tt_heightfield_build(&hf, spec->seed, &spec->terrain, spec->overrides.height_tweaks,
                              spec->overrides.height_tweak_count)) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, source_path != NULL ? source_path : "<world>", 1u,
                    1u, "failed to build terrain heightfield");
        return false;
    }

    TtWorldBuildStats stats;
    memset(&stats, 0, sizeof stats);
    stats.terrain_vertices = (hf.resolution + 1u) * (hf.resolution + 1u);
    stats.terrain_triangles = hf.resolution * hf.resolution * 2u;
    stats.min_height = hf.min_height;
    stats.max_height = hf.max_height;

    if (scene != NULL) {
        if (spec->style_path != NULL && spec->style_path[0] != '\0') {
            scene->style_path = tt_path_resolve_asset(source_path, spec->style_path);
            if (scene->style_path == NULL) {
                diags->out_of_memory = true;
                tt_heightfield_free(&hf);
                return false;
            }
        }
        if (spec->overrides_file != NULL && spec->overrides_file[0] != '\0') {
            scene->overrides_path = tt_path_resolve_asset(source_path, spec->overrides_file);
            if (scene->overrides_path == NULL) {
                diags->out_of_memory = true;
                tt_heightfield_free(&hf);
                tt_scene_free(scene);
                return false;
            }
        }
        if (source_path != NULL) {
            scene->source_path = dup_str(source_path);
            if (scene->source_path == NULL) {
                diags->out_of_memory = true;
                tt_heightfield_free(&hf);
                tt_scene_free(scene);
                return false;
            }
        }
        TtMeshData terrain_mesh;
        if (!tt_world_mesh_build_terrain(&hf, spec->seed, &spec->terrain, &spec->water,
                                         &terrain_mesh) ||
            !tt_scene_add_procedural_mesh(scene, "@world/terrain", &terrain_mesh)) {
            tt_mesh_free(&terrain_mesh);
            diags->out_of_memory = true;
            tt_heightfield_free(&hf);
            tt_scene_free(scene);
            return false;
        }
        if (spec->water.enabled) {
            TtMeshData water_mesh;
            if (!tt_world_mesh_build_water(&hf, spec->seed, &spec->terrain, &spec->water,
                                           &water_mesh) ||
                !tt_scene_add_procedural_mesh(scene, "@world/water", &water_mesh)) {
                tt_mesh_free(&water_mesh);
                diags->out_of_memory = true;
                tt_heightfield_free(&hf);
                tt_scene_free(scene);
                return false;
            }
        }
    }

    if (world == NULL) {
        tt_heightfield_free(&hf);
        if (out_stats != NULL) {
            *out_stats = stats;
        }
        return true;
    }

    WorldEntityBuilder b;
    memset(&b, 0, sizeof b);
    b.world = world;
    b.scene = scene;
    const TtComponentSchema *s_name = tt_schema_find(TT_NAME_COMPONENT, strlen(TT_NAME_COMPONENT));
    const TtComponentSchema *s_tr =
        tt_schema_find(TT_TRANSFORM_COMPONENT, strlen(TT_TRANSFORM_COMPONENT));
    const TtComponentSchema *s_cam =
        tt_schema_find(TT_CAMERA_COMPONENT, strlen(TT_CAMERA_COMPONENT));
    const TtComponentSchema *s_orb =
        tt_schema_find(TT_ORBIT_CAMERA_COMPONENT, strlen(TT_ORBIT_CAMERA_COMPONENT));
    const TtComponentSchema *s_mesh = tt_schema_find(TT_MESH_COMPONENT, strlen(TT_MESH_COMPONENT));
    b.name_id = s_name != NULL ? tt_schema_ensure_registered(world, s_name) : TT_COMPONENT_INVALID;
    b.transform_id = s_tr != NULL ? tt_schema_ensure_registered(world, s_tr) : TT_COMPONENT_INVALID;
    b.camera_id = s_cam != NULL ? tt_schema_ensure_registered(world, s_cam) : TT_COMPONENT_INVALID;
    b.orbit_id = s_orb != NULL ? tt_schema_ensure_registered(world, s_orb) : TT_COMPONENT_INVALID;
    b.mesh_id = s_mesh != NULL ? tt_schema_ensure_registered(world, s_mesh) : TT_COMPONENT_INVALID;
    if (b.name_id == TT_COMPONENT_INVALID || b.transform_id == TT_COMPONENT_INVALID ||
        b.camera_id == TT_COMPONENT_INVALID || b.orbit_id == TT_COMPONENT_INVALID ||
        b.mesh_id == TT_COMPONENT_INVALID) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, source_path != NULL ? source_path : "<world>", 1u,
                    1u, "builtin components are not registered on the world");
        tt_heightfield_free(&hf);
        if (scene != NULL) {
            tt_scene_free(scene);
        }
        return false;
    }

    bool ok = spawn_camera_entity(&b, "aerial", &spec->aerial_camera) &&
              spawn_camera_entity(&b, "orbit", &spec->orbit_camera);

    static const float zero_pos[3] = {0.0f, 0.0f, 0.0f};
    static const float unit_scale[3] = {1.0f, 1.0f, 1.0f};
    static const float white[3] = {1.0f, 1.0f, 1.0f};

    if (ok) {
        ok = spawn_mesh_entity(&b, "terrain", zero_pos, 0.0f, unit_scale, "@world/terrain", white,
                               NULL, false, true, false);
    }
    if (ok && spec->water.enabled) {
        ok = spawn_mesh_entity(&b, "water", zero_pos, 0.0f, unit_scale, "@world/water", white, NULL,
                               false, true, false);
    }

    size_t move_mesh_counter = 0u;
    for (size_t r = 0; ok && r < spec->scatter_count; ++r) {
        const TtScatterRule *rule = &spec->scatter[r];
        if (rule->density <= 0.0f) {
            continue;
        }
        char rule_mesh_key[64];
        const char *mesh_path = rule->mesh_path;
        if (rule->kind != TT_PROP_MESH) {
            snprintf(rule_mesh_key, sizeof rule_mesh_key, "@world/scatter_%zu", r);
            mesh_path = rule_mesh_key;
            if (scene != NULL) {
                TtMeshData prop_mesh;
                if (!build_prop_mesh(rule->kind, rule->color, rule->trunk_color, &prop_mesh) ||
                    !tt_scene_add_procedural_mesh(scene, rule_mesh_key, &prop_mesh)) {
                    tt_mesh_free(&prop_mesh);
                    ok = false;
                    break;
                }
            }
        }

        float area = spec->terrain.size * spec->terrain.size;
        uint32_t target = (uint32_t)ceilf(rule->density * area);
        if (target > WORLD_MAX_PROPS_PER_RULE) {
            target = WORLD_MAX_PROPS_PER_RULE;
        }
        if (target == 0u) {
            continue;
        }
        uint32_t attempts = target * 4u;
        float cell = rule->min_spacing > 0.25f ? rule->min_spacing : 0.25f;
        uint32_t grid_n = (uint32_t)ceilf(spec->terrain.size / cell);
        if (grid_n < 1u) {
            grid_n = 1u;
        }
        if (grid_n > 256u) {
            grid_n = 256u;
            cell = spec->terrain.size / (float)grid_n;
        }
        size_t grid_cells = (size_t)grid_n * (size_t)grid_n;
        int32_t *grid_head = malloc(grid_cells * sizeof *grid_head);
        int32_t *pt_next = malloc((size_t)target * sizeof *pt_next);
        PlacedPt *pts = malloc((size_t)target * sizeof *pts);
        if (grid_head == NULL || pt_next == NULL || pts == NULL) {
            free(grid_head);
            free(pt_next);
            free(pts);
            ok = false;
            break;
        }
        for (size_t g = 0; g < grid_cells; ++g) {
            grid_head[g] = -1;
        }

        uint64_t rule_seed = tt_rng_derive_seed(spec->seed, tt_rng_key_from_string(rule->name));
        TtRng rng = tt_rng_make(rule_seed, (uint64_t)r + 1u);
        float min_dist_sq = rule->min_spacing * rule->min_spacing;
        float margin = hf.half_size * 0.96f;
        size_t placed = 0u;

        for (uint32_t a = 0; a < attempts && placed < target; ++a) {
            float x = tt_rng_range_f32(&rng, -margin, margin);
            float z = tt_rng_range_f32(&rng, -margin, margin);
            float yaw = tt_rng_range_f32(&rng, 0.0f, 360.0f);
            float sc = tt_rng_range_f32(&rng, rule->scale_min, rule->scale_max);
            float h = 0.0f;
            float slope = 0.0f;
            if (!tt_heightfield_sample(&hf, x, z, &h, &slope)) {
                continue;
            }
            if (h < rule->min_height || h > rule->max_height || slope > rule->max_slope) {
                continue;
            }
            if (!spacing_ok(pts, placed, grid_head, pt_next, grid_n, hf.half_size, cell, x, z,
                            min_dist_sq)) {
                continue;
            }

            int32_t cx = (int32_t)floorf((x + hf.half_size) / cell);
            int32_t cz = (int32_t)floorf((z + hf.half_size) / cell);
            if (cx < 0) {
                cx = 0;
            } else if (cx >= (int32_t)grid_n) {
                cx = (int32_t)grid_n - 1;
            }
            if (cz < 0) {
                cz = 0;
            } else if (cz >= (int32_t)grid_n) {
                cz = (int32_t)grid_n - 1;
            }
            size_t cell_idx = (size_t)cz * grid_n + (size_t)cx;
            pts[placed].x = x;
            pts[placed].z = z;
            pt_next[placed] = grid_head[cell_idx];
            grid_head[cell_idx] = (int32_t)placed;

            char prop_id[TT_NAME_CAPACITY];
            snprintf(prop_id, sizeof prop_id, "%s_%u", rule->name, (unsigned int)a);
            placed += 1u;
            stats.scattered_count += 1u;

            if (is_prop_removed(&spec->overrides, prop_id)) {
                stats.removed_count += 1u;
                continue;
            }

            float pos[3] = {x, h, z};
            float prop_scale[3] = {sc, sc, sc};
            float prop_color[3] = {1.0f, 1.0f, 1.0f};
            if (rule->kind == TT_PROP_MESH) {
                memcpy(prop_color, rule->color, sizeof prop_color);
            }
            const char *use_mesh = mesh_path;
            char moved_mesh_key[64];

            const TtPropMoveOverride *mv = find_prop_move(&spec->overrides, prop_id);
            if (mv != NULL) {
                stats.moved_count += 1u;
                if (mv->has_position) {
                    pos[0] = mv->position[0];
                    pos[2] = mv->position[2];
                    if (mv->snap_to_terrain) {
                        float snapped_h = 0.0f;
                        (void)tt_heightfield_sample(&hf, pos[0], pos[2], &snapped_h, NULL);
                        pos[1] = snapped_h + mv->position[1];
                    } else {
                        pos[1] = mv->position[1];
                    }
                }
                if (mv->has_yaw) {
                    yaw = mv->yaw_deg;
                }
                if (mv->has_scale) {
                    memcpy(prop_scale, mv->scale, sizeof prop_scale);
                }
                if (mv->has_color) {
                    if (rule->kind == TT_PROP_MESH) {
                        memcpy(prop_color, mv->color, sizeof prop_color);
                    } else {
                        snprintf(moved_mesh_key, sizeof moved_mesh_key, "@world/move_%zu",
                                 move_mesh_counter++);
                        use_mesh = moved_mesh_key;
                        if (scene != NULL) {
                            TtMeshData custom_mesh;
                            if (!build_prop_mesh(rule->kind, mv->color, rule->trunk_color,
                                                 &custom_mesh) ||
                                !tt_scene_add_procedural_mesh(scene, moved_mesh_key,
                                                              &custom_mesh)) {
                                tt_mesh_free(&custom_mesh);
                                ok = false;
                                break;
                            }
                        }
                    }
                }
            }

            if (!spawn_mesh_entity(&b, prop_id, pos, yaw, prop_scale, use_mesh, prop_color,
                                   rule->palette_color, rule->cast_shadow, true, rule->outline)) {
                ok = false;
                break;
            }
            stats.total_props += 1u;
        }

        free(grid_head);
        free(pt_next);
        free(pts);
    }

    for (size_t i = 0; ok && i < spec->overrides.add_prop_count; ++i) {
        const TtPropAddOverride *ap = &spec->overrides.add_props[i];
        float pos[3] = {ap->position[0], ap->position[1], ap->position[2]};
        if (ap->snap_to_terrain) {
            float snapped_h = 0.0f;
            (void)tt_heightfield_sample(&hf, pos[0], pos[2], &snapped_h, NULL);
            pos[1] = snapped_h + ap->position[1];
        }
        char add_mesh_key[64];
        const char *use_mesh = ap->mesh_path;
        float ent_color[3] = {1.0f, 1.0f, 1.0f};
        if (ap->kind != TT_PROP_MESH) {
            snprintf(add_mesh_key, sizeof add_mesh_key, "@world/add_%zu", i);
            use_mesh = add_mesh_key;
            if (scene != NULL) {
                TtMeshData add_mesh;
                if (!build_prop_mesh(ap->kind, ap->color, ap->trunk_color, &add_mesh) ||
                    !tt_scene_add_procedural_mesh(scene, add_mesh_key, &add_mesh)) {
                    tt_mesh_free(&add_mesh);
                    ok = false;
                    break;
                }
            }
        } else {
            memcpy(ent_color, ap->color, sizeof ent_color);
        }
        if (!spawn_mesh_entity(&b, ap->name, pos, ap->yaw_deg, ap->scale, use_mesh, ent_color,
                               ap->palette_color, ap->cast_shadow, true, ap->outline)) {
            ok = false;
            break;
        }
        stats.added_count += 1u;
        stats.total_props += 1u;
    }

    tt_heightfield_free(&hf);

    if (!ok) {
        for (size_t i = 0; i < b.count; ++i) {
            (void)tt_entity_destroy(world, b.entities[i]);
        }
        free(b.entities);
        if (scene != NULL) {
            tt_scene_free(scene);
        }
        diags->out_of_memory = true;
        return false;
    }

    stats.entity_count = b.count;
    if (scene != NULL) {
        scene->entities = b.entities;
        scene->entity_count = b.count;
    } else {
        free(b.entities);
    }
    tt_camera_rig_sync(world);
    if (out_stats != NULL) {
        *out_stats = stats;
    }
    return true;
}

bool tt_world_load_file(TtWorld *world, const char *path, TtScene *scene, TtDiagnostics *diags) {
    TtWorldSpec spec;
    if (!tt_world_spec_load_file(path, &spec, true, diags)) {
        return false;
    }
    bool ok = tt_world_build(&spec, path, world, scene, NULL, diags);
    tt_world_spec_free(&spec);
    return ok;
}
