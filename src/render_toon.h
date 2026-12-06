#ifndef TATTIE_RENDER_TOON_H
#define TATTIE_RENDER_TOON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <webgpu/webgpu.h>

#include "components.h"
#include "ecs.h"
#include "mesh.h"
#include "style.h"

#define TT_TOON_DEPTH_FORMAT WGPUTextureFormat_Depth24Plus
#define TT_TOON_SHADOW_FORMAT WGPUTextureFormat_Depth32Float
#define TT_TOON_BUILTIN_COUNT 3u
#define TT_TOON_BASE_PATH_CAPACITY 512u

typedef struct TtToonBuiltinMesh {
    uint32_t first_index;
    uint32_t index_count;
    int32_t base_vertex;
} TtToonBuiltinMesh;

typedef struct TtToonGpuTexture {
    WGPUTexture texture;
    WGPUTextureView view;
    WGPUBindGroup bind_group;
} TtToonGpuTexture;

typedef struct TtToonGpuPrimitive {
    uint32_t first_index;
    uint32_t index_count;
    int32_t base_vertex;
    float base_color_factor[4];
    int32_t base_color_texture;
    bool double_sided;
} TtToonGpuPrimitive;

typedef struct TtToonDrawItem {
    uint32_t uniform_index;
    uint32_t sort_key;
    uint32_t mesh_index;
    uint32_t primitive_index;
    uint8_t builtin_kind;
    uint8_t pipeline_kind;
    bool is_builtin;
} TtToonDrawItem;

typedef struct TtToonEntityDraw {
    uint32_t uniform_index;
    uint32_t mesh_index;
    uint8_t builtin_kind;
    bool is_builtin;
    bool cast_shadow;
    bool outline;
    bool mirrored;
} TtToonEntityDraw;

typedef struct TtToonRawPathEntry {
    char *raw_path;
    uint32_t hash;
    int32_t mesh_index;
} TtToonRawPathEntry;

typedef struct TtToonGpuMesh {
    char *path;
    WGPUBuffer vertex_buffer;
    WGPUBuffer index_buffer;
    uint32_t total_index_count;
    TtToonGpuPrimitive *primitives;
    uint32_t primitive_count;
    TtToonGpuTexture *textures;
    uint32_t texture_count;
    float bounds_min[3];
    float bounds_max[3];
    float bounds_center[3];
    float bounds_radius;
} TtToonGpuMesh;

typedef struct TtToonStyleCache {
    float light_dir[3];
    float light_color[3];
    float ambient_color[3];
    float shadow_tint[3];
    float rim_color[4];
    float outline_color[4];
    float palette_linear[TT_STYLE_MAX_PALETTE][3];
    WGPUColor clear_color;
} TtToonStyleCache;

typedef struct TtToonRenderer {
    WGPUDevice device;
    WGPUQueue queue;
    WGPUTextureFormat color_format;
    bool shader_encodes_srgb;
    WGPUBindGroupLayout frame_layout;
    WGPUBindGroupLayout object_layout;
    WGPUBindGroupLayout material_layout;
    WGPUBindGroupLayout shadow_frame_layout;
    WGPURenderPipeline toon_pipeline;
    WGPURenderPipeline toon_double_sided_pipeline;
    WGPURenderPipeline toon_mirrored_pipeline;
    WGPURenderPipeline outline_pipeline;
    WGPURenderPipeline outline_mirrored_pipeline;
    WGPURenderPipeline shadow_pipeline;
    WGPUBuffer builtin_vb;
    WGPUBuffer builtin_ib;
    TtToonBuiltinMesh builtin_meshes[TT_TOON_BUILTIN_COUNT];
    WGPUBuffer frame_buffer;
    WGPUBuffer shadow_frame_buffer;
    WGPUBuffer object_buffer;
    uint32_t object_stride;
    uint32_t object_capacity;
    unsigned char *object_staging;
    unsigned char *object_uploaded;
    uint32_t last_object_count;
    bool has_last_objects;
    TtToonDrawItem *draw_items;
    uint32_t draw_items_capacity;
    uint64_t *sort_keys_a;
    uint64_t *sort_keys_b;
    uint32_t sort_keys_capacity;
    TtToonEntityDraw *entity_draws;
    uint32_t entity_draws_capacity;
    WGPUBindGroup frame_bind_group;
    WGPUBindGroup object_bind_group;
    WGPUBindGroup shadow_frame_bind_group;
    WGPUSampler ramp_sampler_nearest;
    WGPUSampler ramp_sampler_linear;
    WGPUTexture ramp_texture;
    WGPUTextureView ramp_view;
    uint32_t ramp_width;
    TtRampFilter ramp_filter;
    unsigned char last_ramp_pixels[TT_STYLE_MAX_RAMP_STOPS * 4u];
    uint32_t last_ramp_width;
    bool has_last_ramp;
    WGPUTexture shadow_texture;
    WGPUTextureView shadow_view;
    uint32_t shadow_resolution;
    WGPUSampler shadow_sampler;
    WGPUTexture white_texture;
    WGPUTextureView white_view;
    WGPUSampler material_sampler;
    WGPUBindGroup white_material_bind_group;
    TtToonGpuMesh *mesh_cache;
    size_t mesh_cache_count;
    size_t mesh_cache_capacity;
    TtToonRawPathEntry *raw_path_cache;
    size_t raw_path_count;
    size_t raw_path_capacity;
    char **failed_mesh_paths;
    size_t failed_mesh_count;
    size_t failed_mesh_capacity;
    bool skip_failed_meshes;
    bool has_style;
    TtStyle style;
    TtToonStyleCache style_cache;
    unsigned char last_frame_bytes[1344];
    size_t last_frame_size;
    bool has_last_frame;
    float last_shadow_vp[16];
    bool has_last_shadow_vp;
    char base_path[TT_TOON_BASE_PATH_CAPACITY];
} TtToonRenderer;

bool tt_toon_renderer_init(TtToonRenderer *t, WGPUDevice device, WGPUQueue queue,
                           WGPUTextureFormat color_format, char *err, size_t err_size);
bool tt_toon_renderer_set_style(TtToonRenderer *t, const TtStyle *style, char *err,
                                size_t err_size);
void tt_toon_renderer_clear_style(TtToonRenderer *t);
void tt_toon_renderer_set_base_path(TtToonRenderer *t, const char *scene_path);
void tt_toon_renderer_clear_cache(TtToonRenderer *t);
void tt_toon_renderer_set_skip_failed_meshes(TtToonRenderer *t, bool skip);
bool tt_toon_renderer_register_mesh(TtToonRenderer *t, const char *key, const TtMeshData *data,
                                    char *err, size_t err_size);
bool tt_toon_renderer_encode(TtToonRenderer *t, WGPUCommandEncoder encoder,
                             WGPUTextureView color_target, WGPUTextureView depth_target,
                             uint32_t width, uint32_t height, TtWorld *world,
                             const TtTransform *eye, const TtCamera *lens,
                             uint32_t *out_object_count, char *err, size_t err_size);
void tt_toon_renderer_release(TtToonRenderer *t);

#endif
