#ifndef TATTIE_WORLD_GEN_H
#define TATTIE_WORLD_GEN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "components.h"
#include "diag.h"
#include "ecs.h"
#include "scene.h"
#include "strbuf.h"
#include "world_mesh.h"
#include "world_noise.h"

#define TT_WORLD_VERSION 1
#define TT_WORLD_EXTENSION ".world.jsonc"
#define TT_WORLD_OVERRIDES_EXTENSION ".overrides.jsonc"
#define TT_WORLD_NAME_CAPACITY 64u
#define TT_WORLD_MAX_SCATTER 16u

typedef enum TtPropKind {
    TT_PROP_TREE,
    TT_PROP_ROCK,
    TT_PROP_FLOWER,
    TT_PROP_MESH
} TtPropKind;

typedef struct TtScatterRule {
    char name[TT_WORLD_NAME_CAPACITY];
    TtPropKind kind;
    char mesh_path[TT_MESH_PATH_CAPACITY];
    float density;
    float min_spacing;
    float min_height;
    float max_height;
    float max_slope;
    float scale_min;
    float scale_max;
    float color[3];
    float trunk_color[3];
    char palette_color[TT_PALETTE_COLOR_CAPACITY];
    bool cast_shadow;
    bool outline;
} TtScatterRule;

typedef struct TtWorldCameraSpec {
    float target[3];
    float yaw_deg;
    float pitch_deg;
    float distance;
    float fov_deg;
    float yaw_speed_deg;
} TtWorldCameraSpec;

typedef struct TtPropMoveOverride {
    char id[TT_NAME_CAPACITY];
    bool has_position;
    float position[3];
    bool snap_to_terrain;
    bool has_yaw;
    float yaw_deg;
    bool has_scale;
    float scale[3];
    bool has_color;
    float color[3];
} TtPropMoveOverride;

typedef struct TtPropRemoveOverride {
    char id[TT_NAME_CAPACITY];
} TtPropRemoveOverride;

typedef struct TtPropAddOverride {
    char name[TT_NAME_CAPACITY];
    TtPropKind kind;
    char mesh_path[TT_MESH_PATH_CAPACITY];
    float position[3];
    bool snap_to_terrain;
    float yaw_deg;
    float scale[3];
    float color[3];
    float trunk_color[3];
    char palette_color[TT_PALETTE_COLOR_CAPACITY];
    bool cast_shadow;
    bool outline;
} TtPropAddOverride;

typedef struct TtWorldOverrides {
    TtHeightTweak *height_tweaks;
    size_t height_tweak_count;
    TtPropMoveOverride *move_props;
    size_t move_prop_count;
    TtPropRemoveOverride *remove_props;
    size_t remove_prop_count;
    TtPropAddOverride *add_props;
    size_t add_prop_count;
} TtWorldOverrides;

typedef struct TtWorldSpec {
    char name[TT_WORLD_NAME_CAPACITY];
    uint64_t seed;
    char *style_path;
    char *overrides_file;
    TtTerrainConfig terrain;
    TtWaterConfig water;
    TtScatterRule scatter[TT_WORLD_MAX_SCATTER];
    size_t scatter_count;
    TtWorldCameraSpec aerial_camera;
    TtWorldCameraSpec orbit_camera;
    TtWorldOverrides overrides;
} TtWorldSpec;

typedef struct TtWorldBuildStats {
    uint32_t terrain_vertices;
    uint32_t terrain_triangles;
    float min_height;
    float max_height;
    size_t scattered_count;
    size_t moved_count;
    size_t removed_count;
    size_t added_count;
    size_t total_props;
    size_t entity_count;
} TtWorldBuildStats;

bool tt_is_world_path(const char *path);
bool tt_is_world_overrides_path(const char *path);
const char *tt_prop_kind_name(TtPropKind kind);
const char *tt_tweak_falloff_name(TtHeightTweakFalloff falloff);

void tt_world_overrides_init(TtWorldOverrides *ov);
void tt_world_overrides_free(TtWorldOverrides *ov);
bool tt_world_overrides_is_empty(const TtWorldOverrides *ov);
bool tt_world_overrides_copy(TtWorldOverrides *dst, const TtWorldOverrides *src);
bool tt_world_overrides_append(TtWorldOverrides *dst, const TtWorldOverrides *src);

void tt_world_spec_default(TtWorldSpec *spec, uint64_t seed);
void tt_world_spec_free(TtWorldSpec *spec);

bool tt_world_overrides_load_file(const char *path, TtWorldOverrides *out, TtDiagnostics *diags);
bool tt_world_spec_load_file(const char *path, TtWorldSpec *out, bool resolve_overrides_file,
                             TtDiagnostics *diags);
bool tt_world_check_file(const char *path, TtDiagnostics *diags);

bool tt_world_build(const TtWorldSpec *spec, const char *source_path, TtWorld *world,
                    TtScene *scene, TtWorldBuildStats *out_stats, TtDiagnostics *diags);
bool tt_world_load_file(TtWorld *world, const char *path, TtScene *scene, TtDiagnostics *diags);

bool tt_world_spec_format_jsonc(const TtWorldSpec *spec, TtStrBuf *out);

#endif
