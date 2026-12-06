#ifndef TATTIE_COMPONENTS_H
#define TATTIE_COMPONENTS_H

#include "ecs.h"
#include "schema.h"

#define TT_NAME_COMPONENT "name"
#define TT_TRANSFORM_COMPONENT "transform"
#define TT_VELOCITY_COMPONENT "velocity"
#define TT_CAMERA_COMPONENT "camera"
#define TT_SHAPE_COMPONENT "shape"
#define TT_MESH_COMPONENT "mesh"
#define TT_ORBIT_CAMERA_COMPONENT "orbit_camera"
#define TT_FOLLOW_CAMERA_COMPONENT "follow_camera"
#define TT_MOVEMENT_SYSTEM "movement"
#define TT_CAMERA_RIG_SYSTEM "camera_rig"

#define TT_NAME_CAPACITY 64u
#define TT_SHAPE_KIND_CAPACITY 16u
#define TT_MESH_PATH_CAPACITY 256u
#define TT_PALETTE_COLOR_CAPACITY 64u

typedef struct TtName {
    char value[TT_NAME_CAPACITY];
} TtName;

typedef struct TtTransform {
    float position[3];
    float rotation_xyzw[4];
    float scale[3];
} TtTransform;

typedef struct TtVelocity {
    float linear[3];
    float angular_radians_per_second[3];
} TtVelocity;

typedef struct TtCamera {
    float fov_radians;
    float near_plane;
    float far_plane;
} TtCamera;

typedef enum TtShapeKind {
    TT_SHAPE_CUBE,
    TT_SHAPE_SPHERE,
    TT_SHAPE_PLANE,
    TT_SHAPE_KIND_COUNT
} TtShapeKind;

typedef struct TtShape {
    char kind[TT_SHAPE_KIND_CAPACITY];
    float color[3];
} TtShape;

typedef struct TtMeshComp {
    char path[TT_MESH_PATH_CAPACITY];
    float color[3];
    char palette_color[TT_PALETTE_COLOR_CAPACITY];
    bool cast_shadow;
    bool receive_shadow;
    bool outline;
} TtMeshComp;

typedef struct TtOrbitCamera {
    float target[3];
    char target_entity[TT_NAME_CAPACITY];
    float yaw;
    float pitch;
    float distance;
    float min_distance;
    float max_distance;
    float min_pitch;
    float max_pitch;
    float yaw_speed;
} TtOrbitCamera;

typedef struct TtFollowCamera {
    char target_entity[TT_NAME_CAPACITY];
    float offset[3];
    float look_offset[3];
    float damping;
} TtFollowCamera;

typedef struct TtBuiltinComponents {
    TtComponentId name;
    TtComponentId transform;
    TtComponentId velocity;
} TtBuiltinComponents;

const TtComponentSchema *tt_builtin_component_schemas(size_t *count);
bool tt_builtin_components_register(TtWorld *world, TtBuiltinComponents *out_ids);
bool tt_builtin_systems_register(TtWorld *world);

bool tt_name_set(TtName *name, const char *text);
TtTransform tt_transform_identity(void);
TtShapeKind tt_shape_kind(const TtShape *shape);
const char *tt_shape_kind_name(TtShapeKind kind);

void tt_movement_system(TtWorld *world, float dt, void *user);
void tt_orbit_camera_compute_transform(const TtOrbitCamera *orbit, const float target_pos[3],
                                       TtTransform *out);
void tt_camera_rig_sync(TtWorld *world);
void tt_camera_rig_system(TtWorld *world, float dt, void *user);

#endif
