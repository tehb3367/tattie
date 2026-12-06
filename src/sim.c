#include "sim.h"

#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "components.h"
#include "detmath.h"
#include "schema.h"
#include "world_state.h"

#define SIM_MAIN_STREAM UINT64_C(0x7461747469657369)
#define CAMERA_EPSILON 1e-6f
#define CAMERA_UP_POLE 0.9999f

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

static float clamp_float(float value, float low, float high) {
    if (value < low) {
        return low;
    }
    if (value > high) {
        return high;
    }
    return value;
}

static void normalize_quat(float q[4]) {
    float len = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (!(len > CAMERA_EPSILON)) {
        q[0] = 0.0f;
        q[1] = 0.0f;
        q[2] = 0.0f;
        q[3] = 1.0f;
        return;
    }
    float inv = 1.0f / len;
    if (q[3] < 0.0f) {
        inv = -inv;
    }
    q[0] *= inv;
    q[1] *= inv;
    q[2] *= inv;
    q[3] *= inv;
}

static void quat_look_at(const float eye[3], const float target[3], float out_xyzw[4]) {
    float dx = target[0] - eye[0];
    float dy = target[1] - eye[1];
    float dz = target[2] - eye[2];
    float len = sqrtf(dx * dx + dy * dy + dz * dz);
    if (!(len > CAMERA_EPSILON)) {
        out_xyzw[0] = 0.0f;
        out_xyzw[1] = 0.0f;
        out_xyzw[2] = 0.0f;
        out_xyzw[3] = 1.0f;
        return;
    }
    float zx = -dx / len;
    float zy = -dy / len;
    float zz = -dz / len;

    float up_x = 0.0f;
    float up_y = 1.0f;
    float up_z = 0.0f;
    if (fabsf(zy) > CAMERA_UP_POLE) {
        up_x = 0.0f;
        up_y = 0.0f;
        up_z = -1.0f;
    }

    float rx = up_y * zz - up_z * zy;
    float ry = up_z * zx - up_x * zz;
    float rz = up_x * zy - up_y * zx;
    float rlen = sqrtf(rx * rx + ry * ry + rz * rz);
    if (!(rlen > CAMERA_EPSILON)) {
        out_xyzw[0] = 0.0f;
        out_xyzw[1] = 0.0f;
        out_xyzw[2] = 0.0f;
        out_xyzw[3] = 1.0f;
        return;
    }
    rx /= rlen;
    ry /= rlen;
    rz /= rlen;

    float ux = zy * rz - zz * ry;
    float uy = zz * rx - zx * rz;
    float uz = zx * ry - zy * rx;

    float m00 = rx;
    float m01 = ux;
    float m02 = zx;
    float m10 = ry;
    float m11 = uy;
    float m12 = zy;
    float m20 = rz;
    float m21 = uz;
    float m22 = zz;

    float trace = m00 + m11 + m22;
    if (trace > 0.0f) {
        float s = sqrtf(trace + 1.0f) * 2.0f;
        out_xyzw[3] = 0.25f * s;
        out_xyzw[0] = (m21 - m12) / s;
        out_xyzw[1] = (m02 - m20) / s;
        out_xyzw[2] = (m10 - m01) / s;
    } else if (m00 > m11 && m00 > m22) {
        float s = sqrtf(1.0f + m00 - m11 - m22) * 2.0f;
        out_xyzw[3] = (m21 - m12) / s;
        out_xyzw[0] = 0.25f * s;
        out_xyzw[1] = (m01 + m10) / s;
        out_xyzw[2] = (m02 + m20) / s;
    } else if (m11 > m22) {
        float s = sqrtf(1.0f + m11 - m00 - m22) * 2.0f;
        out_xyzw[3] = (m02 - m20) / s;
        out_xyzw[0] = (m01 + m10) / s;
        out_xyzw[1] = 0.25f * s;
        out_xyzw[2] = (m12 + m21) / s;
    } else {
        float s = sqrtf(1.0f + m22 - m00 - m11) * 2.0f;
        out_xyzw[3] = (m10 - m01) / s;
        out_xyzw[0] = (m02 + m20) / s;
        out_xyzw[1] = (m12 + m21) / s;
        out_xyzw[2] = 0.25f * s;
    }
    normalize_quat(out_xyzw);
}

void tt_orbit_camera_compute_transform(const TtOrbitCamera *orbit, const float target_pos[3],
                                       TtTransform *out) {
    if (orbit == NULL || target_pos == NULL || out == NULL) {
        return;
    }
    float pitch = clamp_float(orbit->pitch, orbit->min_pitch, orbit->max_pitch);
    float distance = clamp_float(orbit->distance, orbit->min_distance, orbit->max_distance);

    float sy;
    float cy;
    float sp;
    float cp;
    tt_sincosf(orbit->yaw, &sy, &cy);
    tt_sincosf(pitch, &sp, &cp);

    out->position[0] = target_pos[0] + distance * cp * sy;
    out->position[1] = target_pos[1] + distance * sp;
    out->position[2] = target_pos[2] + distance * cp * cy;

    float shy;
    float chy;
    float shp;
    float chp;
    tt_sincosf(orbit->yaw * 0.5f, &shy, &chy);
    tt_sincosf(-pitch * 0.5f, &shp, &chp);

    out->rotation_xyzw[0] = chy * shp;
    out->rotation_xyzw[1] = shy * chp;
    out->rotation_xyzw[2] = -shy * shp;
    out->rotation_xyzw[3] = chy * chp;
    normalize_quat(out->rotation_xyzw);

    if (out->scale[0] == 0.0f && out->scale[1] == 0.0f && out->scale[2] == 0.0f) {
        out->scale[0] = 1.0f;
        out->scale[1] = 1.0f;
        out->scale[2] = 1.0f;
    }
}

static TtTransform *pool_view_transform(const TtPoolView *view, TtEntity entity) {
    uint32_t idx = entity & TT_ENTITY_INDEX_MASK;
    if (idx >= view->sparse_capacity) {
        return NULL;
    }
    uint32_t dense = view->sparse[idx];
    if (dense >= view->count || view->dense_entities[dense] != entity) {
        return NULL;
    }
    return (TtTransform *)(void *)(view->dense_data + (size_t)dense * view->stride);
}

static bool resolve_target_entity(TtWorld *world, const TtPoolView *transform_view,
                                  bool has_transform_pool, const char *name, float out_pos[3]) {
    if (name == NULL || name[0] == '\0') {
        return false;
    }
    TtEntity target = tt_world_find_named_cstr(world, name);
    if (target == TT_ENTITY_NULL) {
        return false;
    }
    const TtTransform *t =
        has_transform_pool ? pool_view_transform(transform_view, target) : NULL;
    if (t != NULL) {
        out_pos[0] = t->position[0];
        out_pos[1] = t->position[1];
        out_pos[2] = t->position[2];
    } else {
        out_pos[0] = 0.0f;
        out_pos[1] = 0.0f;
        out_pos[2] = 0.0f;
    }
    return true;
}

static TtTransform *ensure_transform(TtWorld *world, TtEntity entity, TtComponentId *transform_id,
                                     TtPoolView *transform_view, bool *has_transform_pool,
                                     bool *existed) {
    if (*has_transform_pool) {
        TtTransform *existing = pool_view_transform(transform_view, entity);
        if (existing != NULL) {
            *existed = true;
            return existing;
        }
    }
    if (*transform_id == TT_COMPONENT_INVALID) {
        const TtComponentSchema *schema =
            tt_schema_find(TT_TRANSFORM_COMPONENT, strlen(TT_TRANSFORM_COMPONENT));
        if (schema == NULL) {
            return NULL;
        }
        *transform_id = tt_schema_ensure_registered(world, schema);
        if (*transform_id == TT_COMPONENT_INVALID) {
            return NULL;
        }
    }
    *existed = false;
    TtTransform identity = tt_transform_identity();
    TtTransform *added = tt_component_set(world, entity, *transform_id, &identity);
    *has_transform_pool = tt_world_pool_view(world, *transform_id, transform_view);
    return added;
}

static void sort_dense_by_slot(const TtEntity *entities, uint32_t *order, uint32_t count) {
    for (uint32_t gap = count / 2u; gap > 0u; gap /= 2u) {
        for (uint32_t i = gap; i < count; ++i) {
            uint32_t tmp = order[i];
            uint32_t tmp_slot = entities[tmp] & TT_ENTITY_INDEX_MASK;
            uint32_t j = i;
            while (j >= gap && (entities[order[j - gap]] & TT_ENTITY_INDEX_MASK) > tmp_slot) {
                order[j] = order[j - gap];
                j -= gap;
            }
            order[j] = tmp;
        }
    }
}

static const uint32_t *build_slot_order(const TtPoolView *view, uint32_t *stack_buf,
                                        uint32_t stack_cap, uint32_t **heap_buf) {
    *heap_buf = NULL;
    if (view->dense_sorted_by_slot || view->count <= 1u) {
        return NULL;
    }
    uint32_t *order = stack_buf;
    if (view->count > stack_cap) {
        order = malloc((size_t)view->count * sizeof *order);
        if (order == NULL) {
            return NULL;
        }
        *heap_buf = order;
    }
    for (uint32_t i = 0u; i < view->count; ++i) {
        order[i] = i;
    }
    sort_dense_by_slot(view->dense_entities, order, view->count);
    return order;
}

typedef struct SlotWalk {
    const TtPoolView *view;
    const uint32_t *order;
    bool select_by_slot;
    bool started;
    uint32_t last_slot;
} SlotWalk;

static SlotWalk slot_walk_begin(const TtPoolView *view, const uint32_t *order) {
    SlotWalk walk;
    walk.view = view;
    walk.order = order;
    walk.select_by_slot = order == NULL && !view->dense_sorted_by_slot && view->count > 1u;
    walk.started = false;
    walk.last_slot = 0u;
    return walk;
}

static uint32_t slot_walk_next(SlotWalk *walk, uint32_t i) {
    if (walk->order != NULL) {
        return walk->order[i];
    }
    if (!walk->select_by_slot) {
        return i;
    }
    uint32_t best = 0u;
    uint32_t best_slot = UINT32_MAX;
    for (uint32_t d = 0u; d < walk->view->count; ++d) {
        uint32_t slot = walk->view->dense_entities[d] & TT_ENTITY_INDEX_MASK;
        if ((!walk->started || slot > walk->last_slot) && slot <= best_slot) {
            best_slot = slot;
            best = d;
        }
    }
    walk->started = true;
    walk->last_slot = best_slot;
    return best;
}

static void update_camera_rigs(TtWorld *world, float dt, bool initial_sync) {
    if (world == NULL) {
        return;
    }
    TtComponentId orbit_id = tt_world_builtin_component(world, TT_BUILTIN_ORBIT_CAMERA);
    TtComponentId follow_id = tt_world_builtin_component(world, TT_BUILTIN_FOLLOW_CAMERA);
    if (orbit_id == TT_COMPONENT_INVALID && follow_id == TT_COMPONENT_INVALID) {
        return;
    }
    TtPoolView orbit_view;
    TtPoolView follow_view;
    bool has_orbit = orbit_id != TT_COMPONENT_INVALID &&
                     tt_world_pool_view(world, orbit_id, &orbit_view) && orbit_view.count > 0u;
    bool has_follow = follow_id != TT_COMPONENT_INVALID &&
                      tt_world_pool_view(world, follow_id, &follow_view) && follow_view.count > 0u;
    if (!has_orbit && !has_follow) {
        return;
    }

    TtComponentId transform_id = tt_world_builtin_component(world, TT_BUILTIN_TRANSFORM);
    TtPoolView transform_view;
    bool has_transform = transform_id != TT_COMPONENT_INVALID &&
                         tt_world_pool_view(world, transform_id, &transform_view);

    uint32_t stack_order[64];

    if (has_orbit) {
        uint32_t *heap_order = NULL;
        const uint32_t *order = build_slot_order(&orbit_view, stack_order, 64u, &heap_order);
        SlotWalk walk = slot_walk_begin(&orbit_view, order);
        for (uint32_t i = 0u; i < orbit_view.count; ++i) {
            uint32_t dense = slot_walk_next(&walk, i);
            TtEntity entity = orbit_view.dense_entities[dense];
            TtOrbitCamera *orbit =
                (TtOrbitCamera *)(void *)(orbit_view.dense_data + (size_t)dense * orbit_view.stride);
            if (!initial_sync && orbit->yaw_speed != 0.0f) {
                orbit->yaw += orbit->yaw_speed * dt;
            }
            orbit->pitch = clamp_float(orbit->pitch, orbit->min_pitch, orbit->max_pitch);
            orbit->distance =
                clamp_float(orbit->distance, orbit->min_distance, orbit->max_distance);

            float resolved[3];
            if (resolve_target_entity(world, &transform_view, has_transform, orbit->target_entity,
                                      resolved)) {
                orbit->target[0] = resolved[0];
                orbit->target[1] = resolved[1];
                orbit->target[2] = resolved[2];
            }
            bool existed = false;
            TtTransform *transform = ensure_transform(world, entity, &transform_id, &transform_view,
                                                      &has_transform, &existed);
            if (transform != NULL) {
                tt_orbit_camera_compute_transform(orbit, orbit->target, transform);
            }
        }
        free(heap_order);
    }

    if (has_follow) {
        uint32_t *heap_order = NULL;
        const uint32_t *order = build_slot_order(&follow_view, stack_order, 64u, &heap_order);
        SlotWalk walk = slot_walk_begin(&follow_view, order);
        for (uint32_t i = 0u; i < follow_view.count; ++i) {
            uint32_t dense = slot_walk_next(&walk, i);
            TtEntity entity = follow_view.dense_entities[dense];
            const TtFollowCamera *follow =
                (const TtFollowCamera *)(const void *)(follow_view.dense_data +
                                                       (size_t)dense * follow_view.stride);
            float target_pos[3];
            if (!resolve_target_entity(world, &transform_view, has_transform, follow->target_entity,
                                       target_pos)) {
                continue;
            }
            float desired[3] = {
                target_pos[0] + follow->offset[0],
                target_pos[1] + follow->offset[1],
                target_pos[2] + follow->offset[2],
            };
            float look_at[3] = {
                target_pos[0] + follow->look_offset[0],
                target_pos[1] + follow->look_offset[1],
                target_pos[2] + follow->look_offset[2],
            };
            bool existed = false;
            TtTransform *transform = ensure_transform(world, entity, &transform_id, &transform_view,
                                                      &has_transform, &existed);
            if (transform == NULL) {
                continue;
            }
            if (!existed || follow->damping <= 0.0f) {
                transform->position[0] = desired[0];
                transform->position[1] = desired[1];
                transform->position[2] = desired[2];
            } else if (!initial_sync && dt > 0.0f) {
                float k = follow->damping * dt;
                float alpha = k / (1.0f + k);
                transform->position[0] += (desired[0] - transform->position[0]) * alpha;
                transform->position[1] += (desired[1] - transform->position[1]) * alpha;
                transform->position[2] += (desired[2] - transform->position[2]) * alpha;
            }
            quat_look_at(transform->position, look_at, transform->rotation_xyzw);
        }
        free(heap_order);
    }
}

void tt_camera_rig_sync(TtWorld *world) {
    update_camera_rigs(world, 0.0f, true);
}

void tt_camera_rig_system(TtWorld *world, float dt, void *user) {
    (void)user;
    update_camera_rigs(world, dt, false);
}
