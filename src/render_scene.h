#ifndef TATTIE_RENDER_SCENE_H
#define TATTIE_RENDER_SCENE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <webgpu/webgpu.h>

#include "components.h"
#include "ecs.h"
#include "render_toon.h"
#include "scene.h"
#include "style.h"

#define TT_SCENE_DEPTH_FORMAT WGPUTextureFormat_Depth24Plus
#define TT_SCENE_MESH_COUNT 3u

typedef struct TtSceneMesh {
    uint32_t first_index;
    uint32_t index_count;
    int32_t base_vertex;
} TtSceneMesh;

typedef struct TtSceneRenderer {
    WGPUDevice device;
    WGPUQueue queue;
    WGPUTextureFormat color_format;
    bool shader_encodes_srgb;
    WGPURenderPipeline pipeline;
    WGPUBindGroupLayout bind_layout;
    WGPUBuffer vertex_buffer;
    WGPUBuffer index_buffer;
    TtSceneMesh meshes[TT_SCENE_MESH_COUNT];
    WGPUBuffer frame_buffer;
    WGPUBuffer object_buffer;
    WGPUBindGroup bind_group;
    uint32_t object_stride;
    uint32_t object_capacity;
    unsigned char *object_staging;
    unsigned char *object_uploaded;
    uint32_t last_uploaded_objects;
    bool has_last_objects;
    uint32_t *kind_list;
    uint32_t kind_capacity;
    WGPUTexture depth_texture;
    WGPUTextureView depth_view;
    uint32_t depth_width;
    uint32_t depth_height;
    uint32_t last_object_count;
    TtToonRenderer toon;
} TtSceneRenderer;

typedef enum TtCameraLookup {
    TT_CAMERA_FOUND,
    TT_CAMERA_NONE_IN_SCENE,
    TT_CAMERA_UNKNOWN_NAME,
    TT_CAMERA_NOT_A_CAMERA
} TtCameraLookup;

bool tt_scene_renderer_init(TtSceneRenderer *r, WGPUDevice device, WGPUQueue queue,
                            WGPUTextureFormat color_format, char *err, size_t err_size);
bool tt_scene_renderer_set_style(TtSceneRenderer *r, const TtStyle *style, char *err,
                                 size_t err_size);
void tt_scene_renderer_clear_style(TtSceneRenderer *r);
void tt_scene_renderer_set_base_path(TtSceneRenderer *r, const char *scene_path);
void tt_scene_renderer_clear_cache(TtSceneRenderer *r);
void tt_scene_renderer_set_skip_failed_meshes(TtSceneRenderer *r, bool skip);
bool tt_scene_renderer_sync_scene(TtSceneRenderer *r, const TtScene *scene, char *err,
                                  size_t err_size);
bool tt_scene_renderer_encode(TtSceneRenderer *r, WGPUCommandEncoder encoder,
                              WGPUTextureView target, uint32_t width, uint32_t height,
                              TtWorld *world, TtEntity camera, char *err, size_t err_size);
bool tt_scene_renderer_encode_eye(TtSceneRenderer *r, WGPUCommandEncoder encoder,
                                  WGPUTextureView target, uint32_t width, uint32_t height,
                                  TtWorld *world, const TtTransform *eye, const TtCamera *lens,
                                  char *err, size_t err_size);
bool tt_scene_eye_from_entity(TtWorld *world, TtEntity camera, TtTransform *eye,
                              TtCamera *lens);
void tt_scene_renderer_release(TtSceneRenderer *r);

bool tt_texture_format_is_srgb(WGPUTextureFormat format);

TtCameraLookup tt_scene_camera_lookup(TtWorld *world, const TtScene *scene, const char *name,
                                      TtEntity *out_camera);
void tt_scene_camera_names(TtWorld *world, const TtScene *scene, char *buf, size_t size);

#endif
