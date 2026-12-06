#include "render_scene.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cglm/cglm.h>
#include <cglm/clipspace/persp_rh_zo.h>

#include "components.h"
#include "gpu.h"

#define SPHERE_RINGS 24u
#define SPHERE_SEGMENTS 48u
#define CUBE_VERTEX_COUNT 24u
#define CUBE_INDEX_COUNT 36u
#define PLANE_VERTEX_COUNT 4u
#define PLANE_INDEX_COUNT 6u
#define SPHERE_VERTEX_COUNT ((SPHERE_RINGS + 1u) * (SPHERE_SEGMENTS + 1u))
#define SPHERE_INDEX_COUNT (SPHERE_RINGS * SPHERE_SEGMENTS * 6u)
#define TOTAL_VERTEX_COUNT (CUBE_VERTEX_COUNT + SPHERE_VERTEX_COUNT + PLANE_VERTEX_COUNT)
#define TOTAL_INDEX_COUNT (CUBE_INDEX_COUNT + SPHERE_INDEX_COUNT + PLANE_INDEX_COUNT)
#define VERTEX_FLOATS 6u
#define MIN_OBJECT_CAPACITY 64u
#define DEFAULT_UNIFORM_ALIGNMENT 256u
#define RENDER_PI 3.14159265358979323846f

typedef struct FrameUniforms {
    float view_proj[16];
    float light_dir[4];
    float sun_color[4];
    float sky_ambient[4];
    float ground_ambient[4];
    float params[4];
} FrameUniforms;

typedef struct ObjectUniforms {
    float model[16];
    float normal[16];
    float color[4];
} ObjectUniforms;

typedef struct MeshBuilder {
    float *vertices;
    uint32_t *indices;
    uint32_t vertex_count;
    uint32_t index_count;
} MeshBuilder;

static const float sky_srgb[3] = {0.66f, 0.80f, 0.93f};
static const float light_to_sun[3] = {-0.45f, 0.80f, 0.40f};
static const float sun_color[3] = {1.00f, 0.95f, 0.86f};
static const float sky_ambient[3] = {0.30f, 0.36f, 0.45f};
static const float ground_ambient[3] = {0.16f, 0.14f, 0.12f};

static const char scene_wgsl[] =
    "struct Frame {\n"
    "    view_proj: mat4x4f,\n"
    "    light_dir: vec4f,\n"
    "    sun_color: vec4f,\n"
    "    sky_ambient: vec4f,\n"
    "    ground_ambient: vec4f,\n"
    "    params: vec4f,\n"
    "};\n"
    "\n"
    "struct Instance {\n"
    "    model: mat4x4f,\n"
    "    normal: mat4x4f,\n"
    "    color: vec4f,\n"
    "};\n"
    "\n"
    "@group(0) @binding(0) var<uniform> frame_data: Frame;\n"
    "@group(0) @binding(1) var<uniform> instance: Instance;\n"
    "\n"
    "struct VertexIn {\n"
    "    @location(0) position: vec3f,\n"
    "    @location(1) normal: vec3f,\n"
    "};\n"
    "\n"
    "struct VertexOut {\n"
    "    @builtin(position) clip: vec4f,\n"
    "    @location(0) normal: vec3f,\n"
    "};\n"
    "\n"
    "@vertex\n"
    "fn vs_main(in: VertexIn) -> VertexOut {\n"
    "    var out: VertexOut;\n"
    "    let world = instance.model * vec4f(in.position, 1.0);\n"
    "    out.clip = frame_data.view_proj * world;\n"
    "    out.normal = (instance.normal * vec4f(in.normal, 0.0)).xyz;\n"
    "    return out;\n"
    "}\n"
    "\n"
    "fn srgb_encode(c: vec3f) -> vec3f {\n"
    "    let low = c * 12.92;\n"
    "    let high = 1.055 * pow(c, vec3f(1.0 / 2.4)) - 0.055;\n"
    "    return select(high, low, c <= vec3f(0.0031308));\n"
    "}\n"
    "\n"
    "@fragment\n"
    "fn fs_main(in: VertexOut, @builtin(front_facing) front: bool) -> @location(0) vec4f {\n"
    "    var n = normalize(in.normal);\n"
    "    if (!front) {\n"
    "        n = -n;\n"
    "    }\n"
    "    let diffuse = max(dot(n, frame_data.light_dir.xyz), 0.0);\n"
    "    let hemi = mix(frame_data.ground_ambient.rgb, frame_data.sky_ambient.rgb, n.y * 0.5 + "
    "0.5);\n"
    "    var color = instance.color.rgb * (hemi + frame_data.sun_color.rgb * diffuse);\n"
    "    color = clamp(color, vec3f(0.0), vec3f(1.0));\n"
    "    if (frame_data.params.x > 0.5) {\n"
    "        color = srgb_encode(color);\n"
    "    }\n"
    "    return vec4f(color, 1.0);\n"
    "}\n";

static void set_error(char *err, size_t err_size, const char *message) {
    if (err != NULL && err_size > 0u) {
        snprintf(err, err_size, "%s", message);
    }
}

bool tt_texture_format_is_srgb(WGPUTextureFormat format) {
    return format == WGPUTextureFormat_RGBA8UnormSrgb || format == WGPUTextureFormat_BGRA8UnormSrgb;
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

static void push_vertex(MeshBuilder *b, const float position[3], const float normal[3]) {
    float *v = &b->vertices[b->vertex_count * VERTEX_FLOATS];
    v[0] = position[0];
    v[1] = position[1];
    v[2] = position[2];
    v[3] = normal[0];
    v[4] = normal[1];
    v[5] = normal[2];
    b->vertex_count += 1u;
}

static void push_triangle(MeshBuilder *b, uint32_t a, uint32_t c, uint32_t d) {
    b->indices[b->index_count++] = a;
    b->indices[b->index_count++] = c;
    b->indices[b->index_count++] = d;
}

static void push_quad(MeshBuilder *b, uint32_t base, const float center[3], const float normal[3],
                      const float u[3]) {
    float v[3] = {
        normal[1] * u[2] - normal[2] * u[1],
        normal[2] * u[0] - normal[0] * u[2],
        normal[0] * u[1] - normal[1] * u[0],
    };
    static const float corners[4][2] = {{-0.5f, -0.5f}, {0.5f, -0.5f}, {0.5f, 0.5f}, {-0.5f, 0.5f}};
    uint32_t first = b->vertex_count - base;
    for (int i = 0; i < 4; ++i) {
        float p[3];
        for (int k = 0; k < 3; ++k) {
            p[k] = center[k] + corners[i][0] * u[k] + corners[i][1] * v[k];
        }
        push_vertex(b, p, normal);
    }
    push_triangle(b, first, first + 1u, first + 2u);
    push_triangle(b, first, first + 2u, first + 3u);
}

static void build_cube(MeshBuilder *b) {
    static const float faces[6][2][3] = {
        {{1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}},  {{-1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}},
        {{0.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 0.0f}},   {{0.0f, -1.0f, 0.0f}, {1.0f, 0.0f, 0.0f}},
        {{0.0f, 0.0f, 1.0f}, {1.0f, 0.0f, 0.0f}},   {{0.0f, 0.0f, -1.0f}, {-1.0f, 0.0f, 0.0f}},
    };
    uint32_t base = b->vertex_count;
    for (int f = 0; f < 6; ++f) {
        float center[3] = {faces[f][0][0] * 0.5f, faces[f][0][1] * 0.5f, faces[f][0][2] * 0.5f};
        push_quad(b, base, center, faces[f][0], faces[f][1]);
    }
}

static void build_plane(MeshBuilder *b) {
    static const float center[3] = {0.0f, 0.0f, 0.0f};
    static const float up[3] = {0.0f, 1.0f, 0.0f};
    static const float u[3] = {1.0f, 0.0f, 0.0f};
    push_quad(b, b->vertex_count, center, up, u);
}

static void build_sphere(MeshBuilder *b) {
    for (uint32_t ring = 0; ring <= SPHERE_RINGS; ++ring) {
        float theta = RENDER_PI * (float)ring / (float)SPHERE_RINGS;
        float st = sinf(theta);
        float ct = cosf(theta);
        for (uint32_t seg = 0; seg <= SPHERE_SEGMENTS; ++seg) {
            float phi = 2.0f * RENDER_PI * (float)seg / (float)SPHERE_SEGMENTS;
            float n[3] = {st * cosf(phi), ct, st * sinf(phi)};
            float p[3] = {n[0] * 0.5f, n[1] * 0.5f, n[2] * 0.5f};
            push_vertex(b, p, n);
        }
    }
    uint32_t row = SPHERE_SEGMENTS + 1u;
    for (uint32_t ring = 0; ring < SPHERE_RINGS; ++ring) {
        for (uint32_t seg = 0; seg < SPHERE_SEGMENTS; ++seg) {
            uint32_t a = ring * row + seg;
            uint32_t c = a + 1u;
            uint32_t d = a + row + 1u;
            uint32_t e = a + row;
            push_triangle(b, a, c, d);
            push_triangle(b, a, d, e);
        }
    }
}

static WGPUBuffer create_buffer(WGPUDevice device, const char *label, WGPUBufferUsage usage,
                                uint64_t size) {
    WGPUBufferDescriptor desc = WGPU_BUFFER_DESCRIPTOR_INIT;
    desc.label = tt_gpu_string_view(label);
    desc.usage = usage;
    desc.size = size;
    return wgpuDeviceCreateBuffer(device, &desc);
}

static bool create_meshes(TtSceneRenderer *r, char *err, size_t err_size) {
    MeshBuilder b;
    memset(&b, 0, sizeof b);
    b.vertices = malloc((size_t)TOTAL_VERTEX_COUNT * VERTEX_FLOATS * sizeof(float));
    b.indices = malloc((size_t)TOTAL_INDEX_COUNT * sizeof(uint32_t));
    if (b.vertices == NULL || b.indices == NULL) {
        free(b.vertices);
        free(b.indices);
        set_error(err, err_size, "out of memory building meshes");
        return false;
    }
    TtSceneMesh *cube = &r->meshes[TT_SHAPE_CUBE];
    cube->first_index = b.index_count;
    cube->base_vertex = (int32_t)b.vertex_count;
    build_cube(&b);
    cube->index_count = b.index_count - cube->first_index;

    TtSceneMesh *sphere = &r->meshes[TT_SHAPE_SPHERE];
    sphere->first_index = b.index_count;
    sphere->base_vertex = (int32_t)b.vertex_count;
    build_sphere(&b);
    sphere->index_count = b.index_count - sphere->first_index;

    TtSceneMesh *plane = &r->meshes[TT_SHAPE_PLANE];
    plane->first_index = b.index_count;
    plane->base_vertex = (int32_t)b.vertex_count;
    build_plane(&b);
    plane->index_count = b.index_count - plane->first_index;

    uint64_t vertex_bytes = (uint64_t)b.vertex_count * VERTEX_FLOATS * sizeof(float);
    uint64_t index_bytes = (uint64_t)b.index_count * sizeof(uint32_t);
    r->vertex_buffer = create_buffer(r->device, "scene vertices",
                                     WGPUBufferUsage_Vertex | WGPUBufferUsage_CopyDst,
                                     vertex_bytes);
    r->index_buffer = create_buffer(r->device, "scene indices",
                                    WGPUBufferUsage_Index | WGPUBufferUsage_CopyDst, index_bytes);
    bool ok = r->vertex_buffer != NULL && r->index_buffer != NULL;
    if (ok) {
        wgpuQueueWriteBuffer(r->queue, r->vertex_buffer, 0u, b.vertices, (size_t)vertex_bytes);
        wgpuQueueWriteBuffer(r->queue, r->index_buffer, 0u, b.indices, (size_t)index_bytes);
    } else {
        set_error(err, err_size, "could not create the scene mesh buffers");
    }
    free(b.vertices);
    free(b.indices);
    return ok;
}

static bool create_pipeline(TtSceneRenderer *r, char *err, size_t err_size) {
    WGPUShaderSourceWGSL wgsl = WGPU_SHADER_SOURCE_WGSL_INIT;
    wgsl.code = tt_gpu_string_view(scene_wgsl);
    WGPUShaderModuleDescriptor module_desc = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    module_desc.nextInChain = &wgsl.chain;
    module_desc.label = tt_gpu_string_view("scene shader");
    WGPUShaderModule module = wgpuDeviceCreateShaderModule(r->device, &module_desc);
    if (module == NULL) {
        set_error(err, err_size, "could not create the scene shader module");
        return false;
    }

    WGPUBindGroupLayoutEntry entries[2] = {WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT,
                                           WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT};
    entries[0].binding = 0u;
    entries[0].visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
    entries[0].buffer.type = WGPUBufferBindingType_Uniform;
    entries[0].buffer.minBindingSize = sizeof(FrameUniforms);
    entries[1].binding = 1u;
    entries[1].visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
    entries[1].buffer.type = WGPUBufferBindingType_Uniform;
    entries[1].buffer.hasDynamicOffset = WGPU_TRUE;
    entries[1].buffer.minBindingSize = sizeof(ObjectUniforms);
    WGPUBindGroupLayoutDescriptor layout_desc = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    layout_desc.label = tt_gpu_string_view("scene bind group layout");
    layout_desc.entryCount = 2u;
    layout_desc.entries = entries;
    r->bind_layout = wgpuDeviceCreateBindGroupLayout(r->device, &layout_desc);

    WGPUPipelineLayoutDescriptor pipeline_layout_desc = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pipeline_layout_desc.label = tt_gpu_string_view("scene pipeline layout");
    pipeline_layout_desc.bindGroupLayoutCount = 1u;
    pipeline_layout_desc.bindGroupLayouts = &r->bind_layout;
    WGPUPipelineLayout pipeline_layout =
        r->bind_layout != NULL ? wgpuDeviceCreatePipelineLayout(r->device, &pipeline_layout_desc)
                               : NULL;
    if (pipeline_layout == NULL) {
        wgpuShaderModuleRelease(module);
        set_error(err, err_size, "could not create the scene pipeline layout");
        return false;
    }

    WGPUVertexAttribute attributes[2] = {WGPU_VERTEX_ATTRIBUTE_INIT, WGPU_VERTEX_ATTRIBUTE_INIT};
    attributes[0].format = WGPUVertexFormat_Float32x3;
    attributes[0].offset = 0u;
    attributes[0].shaderLocation = 0u;
    attributes[1].format = WGPUVertexFormat_Float32x3;
    attributes[1].offset = 3u * sizeof(float);
    attributes[1].shaderLocation = 1u;
    WGPUVertexBufferLayout vertex_layout = WGPU_VERTEX_BUFFER_LAYOUT_INIT;
    vertex_layout.stepMode = WGPUVertexStepMode_Vertex;
    vertex_layout.arrayStride = VERTEX_FLOATS * sizeof(float);
    vertex_layout.attributeCount = 2u;
    vertex_layout.attributes = attributes;

    WGPUColorTargetState color_target = WGPU_COLOR_TARGET_STATE_INIT;
    color_target.format = r->color_format;
    color_target.writeMask = WGPUColorWriteMask_All;

    WGPUFragmentState fragment = WGPU_FRAGMENT_STATE_INIT;
    fragment.module = module;
    fragment.entryPoint = tt_gpu_string_view("fs_main");
    fragment.targetCount = 1u;
    fragment.targets = &color_target;

    WGPUDepthStencilState depth = WGPU_DEPTH_STENCIL_STATE_INIT;
    depth.format = TT_SCENE_DEPTH_FORMAT;
    depth.depthWriteEnabled = WGPUOptionalBool_True;
    depth.depthCompare = WGPUCompareFunction_Less;

    WGPURenderPipelineDescriptor desc = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    desc.label = tt_gpu_string_view("scene pipeline");
    desc.layout = pipeline_layout;
    desc.vertex.module = module;
    desc.vertex.entryPoint = tt_gpu_string_view("vs_main");
    desc.vertex.bufferCount = 1u;
    desc.vertex.buffers = &vertex_layout;
    desc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    desc.primitive.frontFace = WGPUFrontFace_CCW;
    desc.primitive.cullMode = WGPUCullMode_None;
    desc.depthStencil = &depth;
    desc.fragment = &fragment;

    r->pipeline = wgpuDeviceCreateRenderPipeline(r->device, &desc);
    wgpuPipelineLayoutRelease(pipeline_layout);
    wgpuShaderModuleRelease(module);
    if (r->pipeline == NULL) {
        set_error(err, err_size, "could not create the scene render pipeline");
        return false;
    }
    return true;
}

static bool create_bind_group(TtSceneRenderer *r) {
    if (r->bind_group != NULL) {
        wgpuBindGroupRelease(r->bind_group);
        r->bind_group = NULL;
    }
    WGPUBindGroupEntry entries[2] = {WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT};
    entries[0].binding = 0u;
    entries[0].buffer = r->frame_buffer;
    entries[0].offset = 0u;
    entries[0].size = sizeof(FrameUniforms);
    entries[1].binding = 1u;
    entries[1].buffer = r->object_buffer;
    entries[1].offset = 0u;
    entries[1].size = sizeof(ObjectUniforms);
    WGPUBindGroupDescriptor desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    desc.label = tt_gpu_string_view("scene bind group");
    desc.layout = r->bind_layout;
    desc.entryCount = 2u;
    desc.entries = entries;
    r->bind_group = wgpuDeviceCreateBindGroup(r->device, &desc);
    return r->bind_group != NULL;
}

static bool ensure_object_capacity(TtSceneRenderer *r, uint32_t count, char *err,
                                   size_t err_size) {
    if (count <= r->object_capacity && r->object_buffer != NULL) {
        return true;
    }
    uint32_t capacity = r->object_capacity > 0u ? r->object_capacity : MIN_OBJECT_CAPACITY;
    while (capacity < count) {
        capacity *= 2u;
    }
    size_t old_bytes = (size_t)r->object_capacity * r->object_stride;
    size_t new_bytes = (size_t)capacity * r->object_stride;
    unsigned char *staging = realloc(r->object_staging, new_bytes);
    if (staging == NULL) {
        set_error(err, err_size, "out of memory for scene objects");
        return false;
    }
    if (new_bytes > old_bytes) {
        memset(staging + old_bytes, 0, new_bytes - old_bytes);
    }
    r->object_staging = staging;
    unsigned char *uploaded = realloc(r->object_uploaded, new_bytes);
    if (uploaded == NULL) {
        set_error(err, err_size, "out of memory for scene objects");
        return false;
    }
    r->object_uploaded = uploaded;
    r->has_last_objects = false;
    if (r->object_buffer != NULL) {
        wgpuBufferRelease(r->object_buffer);
    }
    r->object_buffer = create_buffer(r->device, "scene objects",
                                     WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst,
                                     (uint64_t)capacity * r->object_stride);
    if (r->object_buffer == NULL || !create_bind_group(r)) {
        set_error(err, err_size, "could not create the scene object buffer");
        return false;
    }
    r->object_capacity = capacity;
    return true;
}

bool tt_scene_renderer_init(TtSceneRenderer *r, WGPUDevice device, WGPUQueue queue,
                            WGPUTextureFormat color_format, char *err, size_t err_size) {
    memset(r, 0, sizeof *r);
    r->device = device;
    r->queue = queue;
    r->color_format = color_format;
    r->shader_encodes_srgb = !tt_texture_format_is_srgb(color_format);

    WGPULimits limits = WGPU_LIMITS_INIT;
    uint32_t alignment = DEFAULT_UNIFORM_ALIGNMENT;
    if (wgpuDeviceGetLimits(device, &limits) == WGPUStatus_Success &&
        limits.minUniformBufferOffsetAlignment > 0u) {
        alignment = limits.minUniformBufferOffsetAlignment;
    }
    uint32_t size = (uint32_t)sizeof(ObjectUniforms);
    r->object_stride = (size + alignment - 1u) / alignment * alignment;

    r->frame_buffer = create_buffer(device, "scene frame",
                                    WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst,
                                    sizeof(FrameUniforms));
    if (r->frame_buffer == NULL) {
        set_error(err, err_size, "could not create the scene frame buffer");
        tt_scene_renderer_release(r);
        return false;
    }
    if (!create_meshes(r, err, err_size) || !create_pipeline(r, err, err_size) ||
        !ensure_object_capacity(r, MIN_OBJECT_CAPACITY, err, err_size) ||
        !tt_toon_renderer_init(&r->toon, device, queue, color_format, err, err_size)) {
        tt_scene_renderer_release(r);
        return false;
    }
    return true;
}

bool tt_scene_renderer_set_style(TtSceneRenderer *r, const TtStyle *style, char *err,
                                 size_t err_size) {
    return tt_toon_renderer_set_style(&r->toon, style, err, err_size);
}

void tt_scene_renderer_clear_style(TtSceneRenderer *r) {
    tt_toon_renderer_clear_style(&r->toon);
}

void tt_scene_renderer_set_base_path(TtSceneRenderer *r, const char *scene_path) {
    tt_toon_renderer_set_base_path(&r->toon, scene_path);
}

void tt_scene_renderer_clear_cache(TtSceneRenderer *r) {
    tt_toon_renderer_clear_cache(&r->toon);
}

void tt_scene_renderer_set_skip_failed_meshes(TtSceneRenderer *r, bool skip) {
    tt_toon_renderer_set_skip_failed_meshes(&r->toon, skip);
}

bool tt_scene_renderer_sync_scene(TtSceneRenderer *r, const TtScene *scene, char *err,
                                  size_t err_size) {
    if (scene == NULL) {
        return true;
    }
    for (size_t i = 0; i < scene->procedural_mesh_count; ++i) {
        const TtSceneProceduralMesh *entry = &scene->procedural_meshes[i];
        if (!tt_toon_renderer_register_mesh(&r->toon, entry->key, &entry->mesh, err, err_size)) {
            return false;
        }
    }
    return true;
}

static bool ensure_depth(TtSceneRenderer *r, uint32_t width, uint32_t height) {
    if (r->depth_view != NULL && r->depth_width == width && r->depth_height == height) {
        return true;
    }
    if (r->depth_view != NULL) {
        wgpuTextureViewRelease(r->depth_view);
        r->depth_view = NULL;
    }
    if (r->depth_texture != NULL) {
        wgpuTextureRelease(r->depth_texture);
        r->depth_texture = NULL;
    }
    WGPUTextureDescriptor desc = WGPU_TEXTURE_DESCRIPTOR_INIT;
    desc.label = tt_gpu_string_view("scene depth");
    desc.usage = WGPUTextureUsage_RenderAttachment;
    desc.dimension = WGPUTextureDimension_2D;
    desc.size.width = width;
    desc.size.height = height;
    desc.size.depthOrArrayLayers = 1u;
    desc.format = TT_SCENE_DEPTH_FORMAT;
    desc.mipLevelCount = 1u;
    desc.sampleCount = 1u;
    r->depth_texture = wgpuDeviceCreateTexture(r->device, &desc);
    if (r->depth_texture == NULL) {
        return false;
    }
    r->depth_view = wgpuTextureCreateView(r->depth_texture, NULL);
    if (r->depth_view == NULL) {
        return false;
    }
    r->depth_width = width;
    r->depth_height = height;
    return true;
}

static void transform_of(TtWorld *world, TtComponentId transform_id, TtEntity entity,
                         TtTransform *out) {
    const TtTransform *transform =
        transform_id != TT_COMPONENT_INVALID ? tt_component_get(world, entity, transform_id)
                                             : NULL;
    *out = transform != NULL ? *transform : tt_transform_identity();
}

static void rotation_matrix(const float xyzw[4], mat4 out) {
    versor q = {xyzw[0], xyzw[1], xyzw[2], xyzw[3]};
    glm_quat_normalize(q);
    glm_quat_mat4(q, out);
}

static void camera_view_proj(const TtTransform *transform, const TtCamera *camera, float aspect,
                             float out[16]) {
    mat4 rotation;
    rotation_matrix(transform->rotation_xyzw, rotation);
    mat4 inverse_rotation;
    glm_mat4_transpose_to(rotation, inverse_rotation);
    vec3 back = {-transform->position[0], -transform->position[1], -transform->position[2]};
    mat4 translation;
    glm_translate_make(translation, back);
    mat4 view;
    glm_mat4_mul(inverse_rotation, translation, view);
    mat4 projection;
    glm_perspective_rh_zo(camera->fov_radians, aspect, camera->near_plane, camera->far_plane,
                          projection);
    mat4 view_proj;
    glm_mat4_mul(projection, view, view_proj);
    memcpy(out, view_proj, 16u * sizeof(float));
}

static bool object_uniforms(const TtTransform *transform, const TtShape *shape,
                            ObjectUniforms *out) {
    const float *s = transform->scale;
    float sx = s[0];
    float sy = s[1];
    float sz = s[2];
    if (sx == 0.0f || sy == 0.0f || sz == 0.0f || !isfinite(sx) || !isfinite(sy) ||
        !isfinite(sz)) {
        return false;
    }
    float inv_sx = 1.0f / sx;
    float inv_sy = 1.0f / sy;
    float inv_sz = 1.0f / sz;
    const float *q = transform->rotation_xyzw;
    if (q[0] == 0.0f && q[1] == 0.0f && q[2] == 0.0f && q[3] != 0.0f) {
        memset(out->model, 0, sizeof out->model);
        out->model[0] = sx;
        out->model[5] = sy;
        out->model[10] = sz;
        out->model[12] = transform->position[0];
        out->model[13] = transform->position[1];
        out->model[14] = transform->position[2];
        out->model[15] = 1.0f;
        memset(out->normal, 0, sizeof out->normal);
        out->normal[0] = inv_sx;
        out->normal[5] = inv_sy;
        out->normal[10] = inv_sz;
        out->normal[15] = 1.0f;
    } else {
        mat4 rot;
        rotation_matrix(q, rot);
        out->model[0] = rot[0][0] * sx;
        out->model[1] = rot[0][1] * sx;
        out->model[2] = rot[0][2] * sx;
        out->model[3] = 0.0f;
        out->model[4] = rot[1][0] * sy;
        out->model[5] = rot[1][1] * sy;
        out->model[6] = rot[1][2] * sy;
        out->model[7] = 0.0f;
        out->model[8] = rot[2][0] * sz;
        out->model[9] = rot[2][1] * sz;
        out->model[10] = rot[2][2] * sz;
        out->model[11] = 0.0f;
        out->model[12] = transform->position[0];
        out->model[13] = transform->position[1];
        out->model[14] = transform->position[2];
        out->model[15] = 1.0f;

        out->normal[0] = rot[0][0] * inv_sx;
        out->normal[1] = rot[0][1] * inv_sx;
        out->normal[2] = rot[0][2] * inv_sx;
        out->normal[3] = 0.0f;
        out->normal[4] = rot[1][0] * inv_sy;
        out->normal[5] = rot[1][1] * inv_sy;
        out->normal[6] = rot[1][2] * inv_sy;
        out->normal[7] = 0.0f;
        out->normal[8] = rot[2][0] * inv_sz;
        out->normal[9] = rot[2][1] * inv_sz;
        out->normal[10] = rot[2][2] * inv_sz;
        out->normal[11] = 0.0f;
        out->normal[12] = 0.0f;
        out->normal[13] = 0.0f;
        out->normal[14] = 0.0f;
        out->normal[15] = 1.0f;
    }
    for (int i = 0; i < 3; ++i) {
        out->color[i] = srgb_to_linear(shape->color[i]);
    }
    out->color[3] = 1.0f;
    return true;
}

static void fill_frame(const TtSceneRenderer *r, const float view_proj[16], FrameUniforms *frame) {
    memset(frame, 0, sizeof *frame);
    memcpy(frame->view_proj, view_proj, sizeof frame->view_proj);
    float len = sqrtf(light_to_sun[0] * light_to_sun[0] + light_to_sun[1] * light_to_sun[1] +
                      light_to_sun[2] * light_to_sun[2]);
    for (int i = 0; i < 3; ++i) {
        frame->light_dir[i] = light_to_sun[i] / len;
        frame->sun_color[i] = sun_color[i];
        frame->sky_ambient[i] = sky_ambient[i];
        frame->ground_ambient[i] = ground_ambient[i];
    }
    frame->params[0] = r->shader_encodes_srgb ? 1.0f : 0.0f;
}

static WGPUColor clear_color(const TtSceneRenderer *r) {
    WGPUColor color = {sky_srgb[0], sky_srgb[1], sky_srgb[2], 1.0};
    if (!r->shader_encodes_srgb) {
        color.r = srgb_to_linear(sky_srgb[0]);
        color.g = srgb_to_linear(sky_srgb[1]);
        color.b = srgb_to_linear(sky_srgb[2]);
    }
    return color;
}

static void look_at_quat(const float eye[3], const float target[3], float out_xyzw[4]) {
    vec3 e = {eye[0], eye[1], eye[2]};
    vec3 c = {target[0], target[1], target[2]};
    vec3 up = {0.0f, 1.0f, 0.0f};
    vec3 dir;
    glm_vec3_sub(c, e, dir);
    float len = glm_vec3_norm(dir);
    if (len <= 1e-6f) {
        out_xyzw[0] = 0.0f;
        out_xyzw[1] = 0.0f;
        out_xyzw[2] = 0.0f;
        out_xyzw[3] = 1.0f;
        return;
    }
    if (fabsf(dir[1] / len) > 0.999f) {
        up[0] = 0.0f;
        up[1] = 0.0f;
        up[2] = -1.0f;
    }
    mat4 view;
    glm_lookat(e, c, up, view);
    mat4 inv_rot;
    glm_mat4_transpose_to(view, inv_rot);
    inv_rot[3][0] = 0.0f;
    inv_rot[3][1] = 0.0f;
    inv_rot[3][2] = 0.0f;
    inv_rot[0][3] = 0.0f;
    inv_rot[1][3] = 0.0f;
    inv_rot[2][3] = 0.0f;
    inv_rot[3][3] = 1.0f;
    versor q;
    glm_mat4_quat(inv_rot, q);
    glm_quat_normalize(q);
    out_xyzw[0] = q[0];
    out_xyzw[1] = q[1];
    out_xyzw[2] = q[2];
    out_xyzw[3] = q[3];
}

static bool target_position_of(TtWorld *world, TtComponentId transform_id, const char *name,
                               float out_pos[3]) {
    if (name == NULL || name[0] == '\0') {
        return false;
    }
    TtComponentId name_id = tt_component_find(world, TT_NAME_COMPONENT);
    if (name_id == TT_COMPONENT_INVALID) {
        return false;
    }
    TtQuery q = tt_query_begin(world, &name_id, 1u);
    while (tt_query_next(&q)) {
        const TtName *n = tt_query_term(&q, 0u);
        if (strcmp(n->value, name) == 0) {
            TtTransform tr;
            transform_of(world, transform_id, q.entity, &tr);
            memcpy(out_pos, tr.position, 3u * sizeof(float));
            return true;
        }
    }
    return false;
}

bool tt_scene_eye_from_entity(TtWorld *world, TtEntity camera, TtTransform *eye,
                              TtCamera *lens) {
    TtComponentId camera_id = tt_component_find(world, TT_CAMERA_COMPONENT);
    TtComponentId transform_id = tt_component_find(world, TT_TRANSFORM_COMPONENT);
    const TtCamera *found = camera_id != TT_COMPONENT_INVALID && tt_entity_is_alive(world, camera)
                                ? tt_component_get(world, camera, camera_id)
                                : NULL;
    if (found == NULL) {
        return false;
    }
    *lens = *found;
    const TtTransform *existing =
        transform_id != TT_COMPONENT_INVALID ? tt_component_get(world, camera, transform_id)
                                             : NULL;
    if (existing != NULL) {
        *eye = *existing;
        return true;
    }
    TtComponentId orbit_id = tt_component_find(world, TT_ORBIT_CAMERA_COMPONENT);
    const TtOrbitCamera *orbit =
        orbit_id != TT_COMPONENT_INVALID ? tt_component_get(world, camera, orbit_id) : NULL;
    if (orbit != NULL) {
        float target[3] = {orbit->target[0], orbit->target[1], orbit->target[2]};
        (void)target_position_of(world, transform_id, orbit->target_entity, target);
        *eye = tt_transform_identity();
        tt_orbit_camera_compute_transform(orbit, target, eye);
        return true;
    }
    TtComponentId follow_id = tt_component_find(world, TT_FOLLOW_CAMERA_COMPONENT);
    const TtFollowCamera *follow =
        follow_id != TT_COMPONENT_INVALID ? tt_component_get(world, camera, follow_id) : NULL;
    if (follow != NULL) {
        float target[3] = {0.0f, 0.0f, 0.0f};
        (void)target_position_of(world, transform_id, follow->target_entity, target);
        *eye = tt_transform_identity();
        float look_at[3];
        for (int k = 0; k < 3; ++k) {
            eye->position[k] = target[k] + follow->offset[k];
            look_at[k] = target[k] + follow->look_offset[k];
        }
        look_at_quat(eye->position, look_at, eye->rotation_xyzw);
        return true;
    }
    *eye = tt_transform_identity();
    return true;
}

bool tt_scene_renderer_encode(TtSceneRenderer *r, WGPUCommandEncoder encoder,
                              WGPUTextureView target, uint32_t width, uint32_t height,
                              TtWorld *world, TtEntity camera, char *err, size_t err_size) {
    TtTransform eye;
    TtCamera lens;
    if (!tt_scene_eye_from_entity(world, camera, &eye, &lens)) {
        set_error(err, err_size, "the camera entity has no camera component");
        return false;
    }
    return tt_scene_renderer_encode_eye(r, encoder, target, width, height, world, &eye, &lens, err,
                                        err_size);
}

bool tt_scene_renderer_encode_eye(TtSceneRenderer *r, WGPUCommandEncoder encoder,
                                  WGPUTextureView target, uint32_t width, uint32_t height,
                                  TtWorld *world, const TtTransform *eye, const TtCamera *lens,
                                  char *err, size_t err_size) {
    if (width == 0u || height == 0u) {
        set_error(err, err_size, "render target has zero size");
        return false;
    }
    TtComponentId transform_id = tt_component_find(world, TT_TRANSFORM_COMPONENT);
    TtComponentId shape_id = tt_component_find(world, TT_SHAPE_COMPONENT);
    if (!ensure_depth(r, width, height)) {
        set_error(err, err_size, "could not create the depth buffer");
        return false;
    }
    TtComponentId mesh_id = tt_component_find(world, TT_MESH_COMPONENT);
    uint32_t mesh_count =
        mesh_id != TT_COMPONENT_INVALID ? tt_component_instance_count(world, mesh_id) : 0u;
    if (r->toon.has_style || mesh_count > 0u) {
        return tt_toon_renderer_encode(&r->toon, encoder, target, r->depth_view, width, height,
                                       world, eye, lens, &r->last_object_count, err, err_size);
    }

    uint32_t count = shape_id != TT_COMPONENT_INVALID ? tt_component_instance_count(world, shape_id)
                                                      : 0u;
    if (!ensure_object_capacity(r, count, err, err_size)) {
        return false;
    }
    if (count > r->kind_capacity) {
        uint32_t next = r->kind_capacity > 0u ? r->kind_capacity : MIN_OBJECT_CAPACITY;
        while (next < count) {
            next *= 2u;
        }
        uint32_t *grown = realloc(r->kind_list, (size_t)next * sizeof *grown);
        if (grown == NULL) {
            set_error(err, err_size, "out of memory for scene objects");
            return false;
        }
        r->kind_list = grown;
        r->kind_capacity = next;
    }
    uint32_t *kind_list = r->kind_list;
    uint32_t drawn = 0u;
    if (shape_id != TT_COMPONENT_INVALID) {
        TtQuery query = tt_query_begin(world, &shape_id, 1u);
        while (tt_query_next(&query) && drawn < count) {
            const TtShape *shape = tt_query_term(&query, 0u);
            TtTransform transform;
            transform_of(world, transform_id, query.entity, &transform);
            ObjectUniforms *object =
                (ObjectUniforms *)(void *)(r->object_staging + (size_t)drawn * r->object_stride);
            if (!object_uniforms(&transform, shape, object)) {
                continue;
            }
            kind_list[drawn] = (uint32_t)tt_shape_kind(shape);
            drawn += 1u;
        }
    }

    float view_proj[16];
    camera_view_proj(eye, lens, (float)width / (float)height, view_proj);
    FrameUniforms frame;
    fill_frame(r, view_proj, &frame);
    wgpuQueueWriteBuffer(r->queue, r->frame_buffer, 0u, &frame, sizeof frame);
    if (drawn > 0u) {
        size_t obj_bytes = (size_t)drawn * r->object_stride;
        if (!r->has_last_objects || r->last_uploaded_objects != drawn ||
            memcmp(r->object_uploaded, r->object_staging, obj_bytes) != 0) {
            wgpuQueueWriteBuffer(r->queue, r->object_buffer, 0u, r->object_staging, obj_bytes);
            memcpy(r->object_uploaded, r->object_staging, obj_bytes);
            r->last_uploaded_objects = drawn;
            r->has_last_objects = true;
        }
    }

    WGPURenderPassColorAttachment color = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    color.view = target;
    color.loadOp = WGPULoadOp_Clear;
    color.storeOp = WGPUStoreOp_Store;
    color.clearValue = clear_color(r);

    WGPURenderPassDepthStencilAttachment depth = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
    depth.view = r->depth_view;
    depth.depthLoadOp = WGPULoadOp_Clear;
    depth.depthStoreOp = WGPUStoreOp_Discard;
    depth.depthClearValue = 1.0f;

    WGPURenderPassDescriptor pass_desc = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    pass_desc.label = tt_gpu_string_view("scene pass");
    pass_desc.colorAttachmentCount = 1u;
    pass_desc.colorAttachments = &color;
    pass_desc.depthStencilAttachment = &depth;

    WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(encoder, &pass_desc);
    wgpuRenderPassEncoderSetPipeline(pass, r->pipeline);
    wgpuRenderPassEncoderSetVertexBuffer(pass, 0u, r->vertex_buffer, 0u, WGPU_WHOLE_SIZE);
    wgpuRenderPassEncoderSetIndexBuffer(pass, r->index_buffer, WGPUIndexFormat_Uint32, 0u,
                                        WGPU_WHOLE_SIZE);
    for (uint32_t i = 0; i < drawn; ++i) {
        uint32_t offset = i * r->object_stride;
        const TtSceneMesh *mesh = &r->meshes[kind_list[i]];
        wgpuRenderPassEncoderSetBindGroup(pass, 0u, r->bind_group, 1u, &offset);
        wgpuRenderPassEncoderDrawIndexed(pass, mesh->index_count, 1u, mesh->first_index,
                                         mesh->base_vertex, 0u);
    }
    wgpuRenderPassEncoderEnd(pass);
    wgpuRenderPassEncoderRelease(pass);
    r->last_object_count = drawn;
    return true;
}

void tt_scene_renderer_release(TtSceneRenderer *r) {
    tt_toon_renderer_release(&r->toon);
    free(r->kind_list);
    if (r->depth_view != NULL) {
        wgpuTextureViewRelease(r->depth_view);
    }
    if (r->depth_texture != NULL) {
        wgpuTextureRelease(r->depth_texture);
    }
    if (r->bind_group != NULL) {
        wgpuBindGroupRelease(r->bind_group);
    }
    if (r->object_buffer != NULL) {
        wgpuBufferRelease(r->object_buffer);
    }
    if (r->frame_buffer != NULL) {
        wgpuBufferRelease(r->frame_buffer);
    }
    if (r->index_buffer != NULL) {
        wgpuBufferRelease(r->index_buffer);
    }
    if (r->vertex_buffer != NULL) {
        wgpuBufferRelease(r->vertex_buffer);
    }
    if (r->pipeline != NULL) {
        wgpuRenderPipelineRelease(r->pipeline);
    }
    if (r->bind_layout != NULL) {
        wgpuBindGroupLayoutRelease(r->bind_layout);
    }
    free(r->object_staging);
    free(r->object_uploaded);
    memset(r, 0, sizeof *r);
}

static bool is_camera(TtWorld *world, TtComponentId camera_id, TtEntity entity) {
    return camera_id != TT_COMPONENT_INVALID && tt_entity_is_alive(world, entity) &&
           tt_component_has(world, entity, camera_id);
}

TtCameraLookup tt_scene_camera_lookup(TtWorld *world, const TtScene *scene, const char *name,
                                      TtEntity *out_camera) {
    *out_camera = TT_ENTITY_NULL;
    TtComponentId camera_id = tt_component_find(world, TT_CAMERA_COMPONENT);
    if (name != NULL) {
        TtEntity entity = tt_scene_find_entity(world, scene, name);
        if (entity == TT_ENTITY_NULL) {
            return TT_CAMERA_UNKNOWN_NAME;
        }
        if (!is_camera(world, camera_id, entity)) {
            return TT_CAMERA_NOT_A_CAMERA;
        }
        *out_camera = entity;
        return TT_CAMERA_FOUND;
    }
    for (size_t i = 0; i < scene->entity_count; ++i) {
        if (is_camera(world, camera_id, scene->entities[i])) {
            *out_camera = scene->entities[i];
            return TT_CAMERA_FOUND;
        }
    }
    return TT_CAMERA_NONE_IN_SCENE;
}

void tt_scene_camera_names(TtWorld *world, const TtScene *scene, char *buf, size_t size) {
    if (size == 0u) {
        return;
    }
    buf[0] = '\0';
    TtComponentId camera_id = tt_component_find(world, TT_CAMERA_COMPONENT);
    size_t used = 0u;
    for (size_t i = 0; i < scene->entity_count && used < size; ++i) {
        TtEntity entity = scene->entities[i];
        if (!is_camera(world, camera_id, entity)) {
            continue;
        }
        const char *name = tt_scene_entity_name(world, entity);
        int n = snprintf(buf + used, size - used, "%s'%s'", used > 0u ? ", " : "",
                         name != NULL ? name : "?");
        if (n < 0) {
            break;
        }
        used += (size_t)n;
    }
}
