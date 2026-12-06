#include "components.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

#include "detmath.h"
#include "json_out.h"

#define SMALL_ROTATION_ANGLE 1e-9f

static const TtFieldDesc name_fields[] = {
    {.name = "value",
     .type = TT_FIELD_STRING,
     .unit = TT_UNIT_NONE,
     .offset = offsetof(TtName, value),
     .capacity = TT_NAME_CAPACITY},
};

static const TtFieldDesc transform_fields[] = {
    {.name = "position",
     .type = TT_FIELD_VEC3,
     .unit = TT_UNIT_NONE,
     .offset = offsetof(TtTransform, position),
     .default_value = {0.0f, 0.0f, 0.0f, 0.0f}},
    {.name = "rotation",
     .type = TT_FIELD_QUAT,
     .unit = TT_UNIT_NONE,
     .offset = offsetof(TtTransform, rotation_xyzw),
     .default_value = {0.0f, 0.0f, 0.0f, 1.0f}},
    {.name = "scale",
     .type = TT_FIELD_VEC3,
     .unit = TT_UNIT_NONE,
     .offset = offsetof(TtTransform, scale),
     .default_value = {1.0f, 1.0f, 1.0f, 0.0f}},
};

static const TtFieldDesc velocity_fields[] = {
    {.name = "linear",
     .type = TT_FIELD_VEC3,
     .unit = TT_UNIT_NONE,
     .offset = offsetof(TtVelocity, linear),
     .default_value = {0.0f, 0.0f, 0.0f, 0.0f}},
    {.name = "angular",
     .type = TT_FIELD_VEC3,
     .unit = TT_UNIT_DEGREES_PER_SECOND,
     .offset = offsetof(TtVelocity, angular_radians_per_second),
     .default_value = {0.0f, 0.0f, 0.0f, 0.0f}},
};

#define CAMERA_DEFAULT_FOV_RADIANS 1.04719755f
#define ORBIT_DEFAULT_PITCH_RADIANS 0.34906585f
#define ORBIT_MIN_PITCH_RADIANS (-1.48352986f)
#define ORBIT_MAX_PITCH_RADIANS 1.48352986f

static const TtFieldDesc camera_fields[] = {
    {.name = "fov",
     .type = TT_FIELD_FLOAT,
     .unit = TT_UNIT_DEGREES,
     .offset = offsetof(TtCamera, fov_radians),
     .default_value = {CAMERA_DEFAULT_FOV_RADIANS, 0.0f, 0.0f, 0.0f},
     .has_range = true,
     .min_value = 1.0,
     .max_value = 179.0},
    {.name = "near",
     .type = TT_FIELD_FLOAT,
     .unit = TT_UNIT_NONE,
     .offset = offsetof(TtCamera, near_plane),
     .default_value = {0.1f, 0.0f, 0.0f, 0.0f},
     .has_range = true,
     .min_value = 0.0001,
     .max_value = 1000000.0},
    {.name = "far",
     .type = TT_FIELD_FLOAT,
     .unit = TT_UNIT_NONE,
     .offset = offsetof(TtCamera, far_plane),
     .default_value = {1000.0f, 0.0f, 0.0f, 0.0f},
     .has_range = true,
     .min_value = 0.001,
     .max_value = 10000000.0},
};

static const char *const shape_kind_names[TT_SHAPE_KIND_COUNT] = {"cube", "sphere", "plane"};

static const TtFieldDesc shape_fields[] = {
    {.name = "kind",
     .type = TT_FIELD_STRING,
     .unit = TT_UNIT_NONE,
     .offset = offsetof(TtShape, kind),
     .capacity = TT_SHAPE_KIND_CAPACITY,
     .default_text = "cube",
     .choices = shape_kind_names,
     .choice_count = TT_SHAPE_KIND_COUNT},
    {.name = "color",
     .type = TT_FIELD_VEC3,
     .unit = TT_UNIT_NONE,
     .offset = offsetof(TtShape, color),
     .default_value = {0.8f, 0.8f, 0.8f, 0.0f},
     .has_range = true,
     .min_value = 0.0,
     .max_value = 1.0},
};

static const TtFieldDesc mesh_fields[] = {
    {.name = "path",
     .type = TT_FIELD_STRING,
     .unit = TT_UNIT_NONE,
     .offset = offsetof(TtMeshComp, path),
     .capacity = TT_MESH_PATH_CAPACITY},
    {.name = "color",
     .type = TT_FIELD_VEC3,
     .unit = TT_UNIT_NONE,
     .offset = offsetof(TtMeshComp, color),
     .default_value = {1.0f, 1.0f, 1.0f, 0.0f},
     .has_range = true,
     .min_value = 0.0,
     .max_value = 1.0},
    {.name = "palette_color",
     .type = TT_FIELD_STRING,
     .unit = TT_UNIT_NONE,
     .offset = offsetof(TtMeshComp, palette_color),
     .capacity = TT_PALETTE_COLOR_CAPACITY},
    {.name = "cast_shadow",
     .type = TT_FIELD_BOOL,
     .unit = TT_UNIT_NONE,
     .offset = offsetof(TtMeshComp, cast_shadow),
     .default_bool = true},
    {.name = "receive_shadow",
     .type = TT_FIELD_BOOL,
     .unit = TT_UNIT_NONE,
     .offset = offsetof(TtMeshComp, receive_shadow),
     .default_bool = true},
    {.name = "outline",
     .type = TT_FIELD_BOOL,
     .unit = TT_UNIT_NONE,
     .offset = offsetof(TtMeshComp, outline),
     .default_bool = true},
};

static const TtFieldDesc orbit_camera_fields[] = {
    {.name = "target",
     .type = TT_FIELD_VEC3,
     .unit = TT_UNIT_NONE,
     .offset = offsetof(TtOrbitCamera, target),
     .default_value = {0.0f, 0.0f, 0.0f, 0.0f}},
    {.name = "target_entity",
     .type = TT_FIELD_STRING,
     .unit = TT_UNIT_NONE,
     .offset = offsetof(TtOrbitCamera, target_entity),
     .capacity = TT_NAME_CAPACITY},
    {.name = "yaw",
     .type = TT_FIELD_FLOAT,
     .unit = TT_UNIT_DEGREES,
     .offset = offsetof(TtOrbitCamera, yaw),
     .default_value = {0.0f, 0.0f, 0.0f, 0.0f}},
    {.name = "pitch",
     .type = TT_FIELD_FLOAT,
     .unit = TT_UNIT_DEGREES,
     .offset = offsetof(TtOrbitCamera, pitch),
     .default_value = {ORBIT_DEFAULT_PITCH_RADIANS, 0.0f, 0.0f, 0.0f},
     .has_range = true,
     .min_value = -89.0,
     .max_value = 89.0},
    {.name = "distance",
     .type = TT_FIELD_FLOAT,
     .unit = TT_UNIT_NONE,
     .offset = offsetof(TtOrbitCamera, distance),
     .default_value = {5.0f, 0.0f, 0.0f, 0.0f},
     .has_range = true,
     .min_value = 0.01,
     .max_value = 10000.0},
    {.name = "min_distance",
     .type = TT_FIELD_FLOAT,
     .unit = TT_UNIT_NONE,
     .offset = offsetof(TtOrbitCamera, min_distance),
     .default_value = {0.5f, 0.0f, 0.0f, 0.0f},
     .has_range = true,
     .min_value = 0.01,
     .max_value = 10000.0},
    {.name = "max_distance",
     .type = TT_FIELD_FLOAT,
     .unit = TT_UNIT_NONE,
     .offset = offsetof(TtOrbitCamera, max_distance),
     .default_value = {100.0f, 0.0f, 0.0f, 0.0f},
     .has_range = true,
     .min_value = 0.01,
     .max_value = 10000.0},
    {.name = "min_pitch",
     .type = TT_FIELD_FLOAT,
     .unit = TT_UNIT_DEGREES,
     .offset = offsetof(TtOrbitCamera, min_pitch),
     .default_value = {ORBIT_MIN_PITCH_RADIANS, 0.0f, 0.0f, 0.0f},
     .has_range = true,
     .min_value = -89.0,
     .max_value = 89.0},
    {.name = "max_pitch",
     .type = TT_FIELD_FLOAT,
     .unit = TT_UNIT_DEGREES,
     .offset = offsetof(TtOrbitCamera, max_pitch),
     .default_value = {ORBIT_MAX_PITCH_RADIANS, 0.0f, 0.0f, 0.0f},
     .has_range = true,
     .min_value = -89.0,
     .max_value = 89.0},
    {.name = "yaw_speed",
     .type = TT_FIELD_FLOAT,
     .unit = TT_UNIT_DEGREES_PER_SECOND,
     .offset = offsetof(TtOrbitCamera, yaw_speed),
     .default_value = {0.0f, 0.0f, 0.0f, 0.0f}},
};

static const TtFieldDesc follow_camera_fields[] = {
    {.name = "target_entity",
     .type = TT_FIELD_STRING,
     .unit = TT_UNIT_NONE,
     .offset = offsetof(TtFollowCamera, target_entity),
     .capacity = TT_NAME_CAPACITY},
    {.name = "offset",
     .type = TT_FIELD_VEC3,
     .unit = TT_UNIT_NONE,
     .offset = offsetof(TtFollowCamera, offset),
     .default_value = {0.0f, 3.0f, 6.0f, 0.0f}},
    {.name = "look_offset",
     .type = TT_FIELD_VEC3,
     .unit = TT_UNIT_NONE,
     .offset = offsetof(TtFollowCamera, look_offset),
     .default_value = {0.0f, 1.0f, 0.0f, 0.0f}},
    {.name = "damping",
     .type = TT_FIELD_FLOAT,
     .unit = TT_UNIT_NONE,
     .offset = offsetof(TtFollowCamera, damping),
     .default_value = {8.0f, 0.0f, 0.0f, 0.0f},
     .has_range = true,
     .min_value = 0.0,
     .max_value = 1000.0},
};

static bool validate_camera(const void *data, const TtJsoncValue *value, const char *file,
                            TtDiagnostics *diags) {
    const TtCamera *camera = data;
    if (camera->far_plane > camera->near_plane) {
        return true;
    }
    char near_text[TT_NUMBER_TEXT_CAPACITY];
    char far_text[TT_NUMBER_TEXT_CAPACITY];
    tt_format_float(near_text, sizeof near_text, camera->near_plane);
    tt_format_float(far_text, sizeof far_text, camera->far_plane);
    tt_diag_add(diags, TT_SEVERITY_ERROR, file, value->line, value->col,
                "camera 'far' (%s) must be greater than 'near' (%s)", far_text, near_text);
    tt_diag_hint(diags, "the defaults are \"near\": 0.1 and \"far\": 1000");
    return false;
}

static bool validate_mesh(const void *data, const TtJsoncValue *value, const char *file,
                          TtDiagnostics *diags) {
    const TtMeshComp *mesh = data;
    if (mesh->path[0] != '\0') {
        return true;
    }
    tt_diag_add(diags, TT_SEVERITY_ERROR, file, value->line, value->col,
                "mesh component requires a non-empty 'path'");
    tt_diag_hint(diags, "add \"path\": \"assets/mascot.glb\" to the mesh component");
    return false;
}

static bool validate_orbit_camera(const void *data, const TtJsoncValue *value, const char *file,
                                  TtDiagnostics *diags) {
    const TtOrbitCamera *orbit = data;
    bool ok = true;
    if (orbit->max_distance < orbit->min_distance) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, value->line, value->col,
                    "orbit_camera 'max_distance' must be greater than or equal to 'min_distance'");
        tt_diag_hint(diags, "set \"min_distance\" <= \"max_distance\"");
        ok = false;
    }
    if (orbit->max_pitch < orbit->min_pitch) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, value->line, value->col,
                    "orbit_camera 'max_pitch' must be greater than or equal to 'min_pitch'");
        tt_diag_hint(diags, "set \"min_pitch\" <= \"max_pitch\" (degrees from -89 to 89)");
        ok = false;
    }
    return ok;
}

static bool validate_follow_camera(const void *data, const TtJsoncValue *value, const char *file,
                                   TtDiagnostics *diags) {
    const TtFollowCamera *follow = data;
    if (follow->target_entity[0] != '\0') {
        return true;
    }
    tt_diag_add(diags, TT_SEVERITY_ERROR, file, value->line, value->col,
                "follow_camera requires a non-empty 'target_entity'");
    tt_diag_hint(diags, "add \"target_entity\": \"<entity name>\" to the follow_camera component");
    return false;
}

static const TtComponentSchema builtin_schemas[] = {
    {.name = TT_NAME_COMPONENT,
     .size = sizeof(TtName),
     .alignment = _Alignof(TtName),
     .fields = name_fields,
     .field_count = sizeof name_fields / sizeof name_fields[0],
     .shorthand = true},
    {.name = TT_TRANSFORM_COMPONENT,
     .size = sizeof(TtTransform),
     .alignment = _Alignof(TtTransform),
     .fields = transform_fields,
     .field_count = sizeof transform_fields / sizeof transform_fields[0],
     .shorthand = false},
    {.name = TT_VELOCITY_COMPONENT,
     .size = sizeof(TtVelocity),
     .alignment = _Alignof(TtVelocity),
     .fields = velocity_fields,
     .field_count = sizeof velocity_fields / sizeof velocity_fields[0],
     .shorthand = false},
    {.name = TT_CAMERA_COMPONENT,
     .size = sizeof(TtCamera),
     .alignment = _Alignof(TtCamera),
     .fields = camera_fields,
     .field_count = sizeof camera_fields / sizeof camera_fields[0],
     .shorthand = false,
     .validate = validate_camera},
    {.name = TT_SHAPE_COMPONENT,
     .size = sizeof(TtShape),
     .alignment = _Alignof(TtShape),
     .fields = shape_fields,
     .field_count = sizeof shape_fields / sizeof shape_fields[0],
     .shorthand = false},
    {.name = TT_MESH_COMPONENT,
     .size = sizeof(TtMeshComp),
     .alignment = _Alignof(TtMeshComp),
     .fields = mesh_fields,
     .field_count = sizeof mesh_fields / sizeof mesh_fields[0],
     .shorthand = false,
     .validate = validate_mesh},
    {.name = TT_ORBIT_CAMERA_COMPONENT,
     .size = sizeof(TtOrbitCamera),
     .alignment = _Alignof(TtOrbitCamera),
     .fields = orbit_camera_fields,
     .field_count = sizeof orbit_camera_fields / sizeof orbit_camera_fields[0],
     .shorthand = false,
     .validate = validate_orbit_camera},
    {.name = TT_FOLLOW_CAMERA_COMPONENT,
     .size = sizeof(TtFollowCamera),
     .alignment = _Alignof(TtFollowCamera),
     .fields = follow_camera_fields,
     .field_count = sizeof follow_camera_fields / sizeof follow_camera_fields[0],
     .shorthand = false,
     .validate = validate_follow_camera},
};

const TtComponentSchema *tt_builtin_component_schemas(size_t *count) {
    if (count != NULL) {
        *count = sizeof builtin_schemas / sizeof builtin_schemas[0];
    }
    return builtin_schemas;
}

static TtComponentId find_or_register(TtWorld *world, const char *name, size_t size,
                                      size_t alignment) {
    TtComponentId id = tt_component_find(world, name);
    if (id != TT_COMPONENT_INVALID) {
        return tt_component_size(world, id) == size ? id : TT_COMPONENT_INVALID;
    }
    return tt_component_register(world, name, size, alignment);
}

bool tt_builtin_components_register(TtWorld *world, TtBuiltinComponents *out_ids) {
    TtBuiltinComponents ids;
    ids.name = find_or_register(world, TT_NAME_COMPONENT, sizeof(TtName), _Alignof(TtName));
    ids.transform =
        find_or_register(world, TT_TRANSFORM_COMPONENT, sizeof(TtTransform), _Alignof(TtTransform));
    ids.velocity =
        find_or_register(world, TT_VELOCITY_COMPONENT, sizeof(TtVelocity), _Alignof(TtVelocity));
    if (out_ids != NULL) {
        *out_ids = ids;
    }
    return ids.name != TT_COMPONENT_INVALID && ids.transform != TT_COMPONENT_INVALID &&
           ids.velocity != TT_COMPONENT_INVALID;
}

bool tt_builtin_systems_register(TtWorld *world) {
    return tt_system_register(world, TT_MOVEMENT_SYSTEM, tt_movement_system, NULL) &&
           tt_system_register(world, TT_CAMERA_RIG_SYSTEM, tt_camera_rig_system, NULL);
}

bool tt_name_set(TtName *name, const char *text) {
    if (name == NULL) {
        return false;
    }
    tt_ecs_notify_name_mutation();
    memset(name->value, 0, sizeof name->value);
    if (text == NULL) {
        return true;
    }
    size_t length = strlen(text);
    bool fits = length < sizeof name->value;
    size_t copied = fits ? length : sizeof name->value - 1u;
    memcpy(name->value, text, copied);
    return fits;
}

TtTransform tt_transform_identity(void) {
    TtTransform transform = {
        .position = {0.0f, 0.0f, 0.0f},
        .rotation_xyzw = {0.0f, 0.0f, 0.0f, 1.0f},
        .scale = {1.0f, 1.0f, 1.0f},
    };
    return transform;
}

TtShapeKind tt_shape_kind(const TtShape *shape) {
    for (int kind = 0; kind < (int)TT_SHAPE_KIND_COUNT; ++kind) {
        if (strncmp(shape->kind, shape_kind_names[kind], sizeof shape->kind) == 0) {
            return (TtShapeKind)kind;
        }
    }
    return TT_SHAPE_CUBE;
}

const char *tt_shape_kind_name(TtShapeKind kind) {
    return (unsigned int)kind < TT_SHAPE_KIND_COUNT ? shape_kind_names[kind] : "cube";
}

static void quaternion_multiply(const float a[4], const float b[4], float out[4]) {
    float x = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    float y = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    float z = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
    float w = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
    out[0] = x;
    out[1] = y;
    out[2] = z;
    out[3] = w;
}

static void quaternion_normalize(float q[4]) {
    float length = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (length == 0.0f) {
        q[0] = 0.0f;
        q[1] = 0.0f;
        q[2] = 0.0f;
        q[3] = 1.0f;
        return;
    }
    q[0] /= length;
    q[1] /= length;
    q[2] /= length;
    q[3] /= length;
}

static void integrate_rotation(float rotation_xyzw[4], const float angular[3], float dt) {
    float ax = angular[0];
    float ay = angular[1];
    float az = angular[2];
    float speed_sq = ax * ax + ay * ay + az * az;
    if (speed_sq > 0.0f) {
        float speed = sqrtf(speed_sq);
        float angle = speed * dt;
        if (angle > SMALL_ROTATION_ANGLE || angle < -SMALL_ROTATION_ANGLE) {
            float sine;
            float cosine;
            tt_sincosf(angle * 0.5f, &sine, &cosine);
            float half_sine = sine / speed;
            float step[4] = {
                ax * half_sine,
                ay * half_sine,
                az * half_sine,
                cosine,
            };
            quaternion_multiply(step, rotation_xyzw, rotation_xyzw);
        }
    }
    quaternion_normalize(rotation_xyzw);
}

static void step_entity_movement(TtTransform *transform, const TtVelocity *velocity, float dt) {
    transform->position[0] += velocity->linear[0] * dt;
    transform->position[1] += velocity->linear[1] * dt;
    transform->position[2] += velocity->linear[2] * dt;
    integrate_rotation(transform->rotation_xyzw, velocity->angular_radians_per_second, dt);
}

void tt_movement_system(TtWorld *world, float dt, void *user) {
    (void)user;
    TtComponentId transform_id = tt_world_builtin_component(world, TT_BUILTIN_TRANSFORM);
    TtComponentId velocity_id = tt_world_builtin_component(world, TT_BUILTIN_VELOCITY);
    if (transform_id == TT_COMPONENT_INVALID || velocity_id == TT_COMPONENT_INVALID) {
        return;
    }
    TtPoolView tr_view;
    TtPoolView vel_view;
    if (!tt_world_pool_view(world, transform_id, &tr_view) || tr_view.count == 0u ||
        !tt_world_pool_view_const(world, velocity_id, &vel_view) || vel_view.count == 0u) {
        return;
    }
    if (vel_view.count <= tr_view.count) {
        const TtEntity *vel_entities = vel_view.dense_entities;
        const unsigned char *vel_data = vel_view.dense_data;
        size_t vel_stride = vel_view.stride;
        uint32_t vel_count = vel_view.count;
        const uint32_t *tr_sparse = tr_view.sparse;
        uint32_t tr_sparse_cap = tr_view.sparse_capacity;
        const TtEntity *tr_entities = tr_view.dense_entities;
        unsigned char *tr_data = tr_view.dense_data;
        size_t tr_stride = tr_view.stride;
        uint32_t tr_count = tr_view.count;
        for (uint32_t i = 0u; i < vel_count; ++i) {
            TtEntity entity = vel_entities[i];
            uint32_t idx = entity & TT_ENTITY_INDEX_MASK;
            if (idx >= tr_sparse_cap) {
                continue;
            }
            uint32_t tr_dense = tr_sparse[idx];
            if (tr_dense >= tr_count || tr_entities[tr_dense] != entity) {
                continue;
            }
            TtTransform *transform =
                (TtTransform *)(void *)(tr_data + (size_t)tr_dense * tr_stride);
            const TtVelocity *velocity =
                (const TtVelocity *)(const void *)(vel_data + (size_t)i * vel_stride);
            step_entity_movement(transform, velocity, dt);
        }
    } else {
        const TtEntity *tr_entities = tr_view.dense_entities;
        unsigned char *tr_data = tr_view.dense_data;
        size_t tr_stride = tr_view.stride;
        uint32_t tr_count = tr_view.count;
        const uint32_t *vel_sparse = vel_view.sparse;
        uint32_t vel_sparse_cap = vel_view.sparse_capacity;
        const TtEntity *vel_entities = vel_view.dense_entities;
        const unsigned char *vel_data = vel_view.dense_data;
        size_t vel_stride = vel_view.stride;
        uint32_t vel_count = vel_view.count;
        for (uint32_t i = 0u; i < tr_count; ++i) {
            TtEntity entity = tr_entities[i];
            uint32_t idx = entity & TT_ENTITY_INDEX_MASK;
            if (idx >= vel_sparse_cap) {
                continue;
            }
            uint32_t vel_dense = vel_sparse[idx];
            if (vel_dense >= vel_count || vel_entities[vel_dense] != entity) {
                continue;
            }
            TtTransform *transform =
                (TtTransform *)(void *)(tr_data + (size_t)i * tr_stride);
            const TtVelocity *velocity =
                (const TtVelocity *)(const void *)(vel_data + (size_t)vel_dense * vel_stride);
            step_entity_movement(transform, velocity, dt);
        }
    }
}
