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
    WGPUBuffer vertex_buffer;
    WGPUBuffer index_buffer;
    uint32_t index_count;
    float base_color_factor[4];
    int32_t base_color_texture;
    bool double_sided;
} TtToonGpuPrimitive;

typedef struct TtToonGpuMesh {
    char *path;
    TtToonGpuPrimitive *primitives;
    uint32_t primitive_count;
    TtToonGpuTexture *textures;
    uint32_t texture_count;
    float bounds_min[3];
    float bounds_max[3];
    float bounds_center[3];
    float bounds_radius;
} TtToonGpuMesh;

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
    WGPUBindGroup frame_bind_group;
    WGPUBindGroup object_bind_group;
    WGPUBindGroup shadow_frame_bind_group;
    WGPUSampler ramp_sampler_nearest;
    WGPUSampler ramp_sampler_linear;
    WGPUTexture ramp_texture;
    WGPUTextureView ramp_view;
    uint32_t ramp_width;
    TtRampFilter ramp_filter;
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
    char **failed_mesh_paths;
    size_t failed_mesh_count;
    size_t failed_mesh_capacity;
    bool skip_failed_meshes;
    bool has_style;
    TtStyle style;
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
bool tt_toon_renderer_encode(TtToonRenderer *t, WGPUCommandEncoder encoder,
                             WGPUTextureView color_target, WGPUTextureView depth_target,
                             uint32_t width, uint32_t height, TtWorld *world,
                             const TtTransform *eye, const TtCamera *lens,
                             uint32_t *out_object_count, char *err, size_t err_size);
void tt_toon_renderer_release(TtToonRenderer *t);

#endif
