#ifndef TATTIE_COMPONENTS_H
#define TATTIE_COMPONENTS_H

#include "ecs.h"
#include "schema.h"

#define TT_NAME_COMPONENT "name"
#define TT_TRANSFORM_COMPONENT "transform"
#define TT_VELOCITY_COMPONENT "velocity"
#define TT_CAMERA_COMPONENT "camera"
#define TT_SHAPE_COMPONENT "shape"
#define TT_MOVEMENT_SYSTEM "movement"

#define TT_NAME_CAPACITY 64u
#define TT_SHAPE_KIND_CAPACITY 16u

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

#endif
