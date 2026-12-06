#include "render_toon.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cglm/cglm.h>
#include <cglm/clipspace/ortho_rh_zo.h>
#include <cglm/clipspace/persp_rh_zo.h>

#include "fs.h"
#include "gpu.h"
#include "render_scene.h"

#define TOON_SPHERE_RINGS 24u
#define TOON_SPHERE_SEGMENTS 48u
#define TOON_CUBE_VERTS 24u
#define TOON_CUBE_INDICES 36u
#define TOON_PLANE_VERTS 4u
#define TOON_PLANE_INDICES 6u
#define TOON_SPHERE_VERTS ((TOON_SPHERE_RINGS + 1u) * (TOON_SPHERE_SEGMENTS + 1u))
#define TOON_SPHERE_INDICES (TOON_SPHERE_RINGS * TOON_SPHERE_SEGMENTS * 6u)
#define TOON_BUILTIN_VERTS (TOON_CUBE_VERTS + TOON_SPHERE_VERTS + TOON_PLANE_VERTS)
#define TOON_BUILTIN_INDICES (TOON_CUBE_INDICES + TOON_SPHERE_INDICES + TOON_PLANE_INDICES)
#define TOON_MIN_OBJECTS 64u
#define TOON_DEFAULT_ALIGN 256u
#define TOON_MAX_BLOBS 64u
#define TOON_DEFAULT_SHADOW_RES 1024u
#define TOON_MIN_SHADOW_RES 256u
#define TOON_MAX_SHADOW_RES 4096u
#define TOON_PI 3.14159265358979323846f

typedef struct ToonGpuVertex {
    float pos[3];
    float normal[3];
    float uv[2];
    float smooth_normal[3];
} ToonGpuVertex;

typedef struct ToonFrameUniforms {
    float view_proj[16];
    float light_view_proj[16];
    float camera_pos[4];
    float light_dir[4];
    float light_color[4];
    float ambient_color[4];
    float shadow_tint[4];
    float rim_color[4];
    float outline_color[4];
    float params[4];
    float shadow_params[4];
    float blob_params[4];
    uint32_t blob_count[4];
    float blobs[TOON_MAX_BLOBS][4];
} ToonFrameUniforms;

typedef struct ToonShadowFrameUniforms {
    float light_view_proj[16];
} ToonShadowFrameUniforms;

typedef struct ToonObjectUniforms {
    float model[16];
    float normal[16];
    float color[4];
    float flags[4];
} ToonObjectUniforms;

typedef struct ToonDrawItem {
    uint32_t uniform_index;
    bool is_builtin;
    uint32_t builtin_kind;
    uint32_t mesh_index;
    uint32_t primitive_index;
    bool cast_shadow;
    bool outline;
    bool double_sided;
    bool mirrored;
} ToonDrawItem;

typedef struct BuiltinBuilder {
    ToonGpuVertex *vertices;
    uint32_t *indices;
    uint32_t vertex_count;
    uint32_t index_count;
} BuiltinBuilder;

typedef struct SmoothSlot {
    bool used;
    int32_t qx;
    int32_t qy;
    int32_t qz;
    float nx;
    float ny;
    float nz;
} SmoothSlot;

static const char toon_wgsl_head[] =
    "struct Frame {\n"
    "    view_proj: mat4x4f,\n"
    "    light_view_proj: mat4x4f,\n"
    "    camera_pos: vec4f,\n"
    "    light_dir: vec4f,\n"
    "    light_color: vec4f,\n"
    "    ambient_color: vec4f,\n"
    "    shadow_tint: vec4f,\n"
    "    rim_color: vec4f,\n"
    "    outline_color: vec4f,\n"
    "    params: vec4f,\n"
    "    shadow_params: vec4f,\n"
    "    blob_params: vec4f,\n"
    "    blob_count: vec4u,\n"
    "    blobs: array<vec4f, 64>,\n"
    "};\n"
    "\n"
    "struct Object {\n"
    "    model: mat4x4f,\n"
    "    normal: mat4x4f,\n"
    "    color: vec4f,\n"
    "    flags: vec4f,\n"
    "};\n"
    "\n"
    "@group(0) @binding(0) var<uniform> frame_data: Frame;\n"
    "@group(0) @binding(1) var ramp_tex: texture_1d<f32>;\n"
    "@group(0) @binding(2) var ramp_sampler: sampler;\n"
    "@group(0) @binding(3) var shadow_map_tex: texture_depth_2d;\n"
    "@group(0) @binding(4) var shadow_sampler: sampler_comparison;\n"
    "\n"
    "@group(1) @binding(0) var<uniform> obj: Object;\n"
    "\n"
    "@group(2) @binding(0) var base_color_tex: texture_2d<f32>;\n"
    "@group(2) @binding(1) var base_color_sampler: sampler;\n"
    "\n"
    "struct VertexIn {\n"
    "    @location(0) position: vec3f,\n"
    "    @location(1) normal: vec3f,\n"
    "    @location(2) uv: vec2f,\n"
    "    @location(3) smooth_normal: vec3f,\n"
    "};\n"
    "\n"
    "struct VertexOut {\n"
    "    @builtin(position) clip: vec4f,\n"
    "    @location(0) world_pos: vec3f,\n"
    "    @location(1) world_normal: vec3f,\n"
    "    @location(2) uv: vec2f,\n"
    "};\n"
    "\n"
    "@vertex\n"
    "fn vs_main(in: VertexIn) -> VertexOut {\n"
    "    var out: VertexOut;\n"
    "    let world = obj.model * vec4f(in.position, 1.0);\n"
    "    out.clip = frame_data.view_proj * world;\n"
    "    out.world_pos = world.xyz;\n"
    "    out.world_normal = (obj.normal * vec4f(in.normal, 0.0)).xyz;\n"
    "    out.uv = in.uv;\n"
    "    return out;\n"
    "}\n"
    "\n"
    "fn srgb_encode(c: vec3f) -> vec3f {\n"
    "    let low = c * 12.92;\n"
    "    let high = 1.055 * pow(c, vec3f(1.0 / 2.4)) - 0.055;\n"
    "    return select(high, low, c <= vec3f(0.0031308));\n"
    "}\n";

static const char toon_wgsl_body[] =
    "\n"
    "@fragment\n"
    "fn fs_main(in: VertexOut, @builtin(front_facing) front: bool) -> @location(0) vec4f {\n"
    "    let raw_n = in.world_normal;\n"
    "    let n_len = length(raw_n);\n"
    "    var n = select(vec3f(0.0, 1.0, 0.0), raw_n / n_len, n_len > 1e-6);\n"
    "    if (!front) {\n"
    "        n = -n;\n"
    "    }\n"
    "    let tex_color = textureSample(base_color_tex, base_color_sampler, in.uv);\n"
    "    let albedo = tex_color.rgb * obj.color.rgb;\n"
    "    let l = normalize(frame_data.light_dir.xyz);\n"
    "    let view_vec = frame_data.camera_pos.xyz - in.world_pos;\n"
    "    let v_len = length(view_vec);\n"
    "    let v = select(vec3f(0.0, 0.0, 1.0), view_vec / v_len, v_len > 1e-6);\n"
    "    let ndl = dot(n, l);\n"
    "    let half_lambert = clamp(ndl * 0.5 + 0.5, 0.0, 1.0);\n"
    "    let n_stops = max(frame_data.params.z, 2.0);\n"
    "    let u_nearest = clamp(half_lambert, 0.0001, 0.9999);\n"
    "    let u_linear = (half_lambert * (n_stops - 1.0) + 0.5) / n_stops;\n"
    "    let u_ramp = select(u_nearest, u_linear, frame_data.params.w > 0.5);\n"
    "    let ramp_val = textureSample(ramp_tex, ramp_sampler, u_ramp).rgb;\n"
    "\n"
    "    let normal_bias = 0.02;\n"
    "    let light_clip = frame_data.light_view_proj * vec4f(in.world_pos + n * normal_bias, 1.0);\n"
    "    let light_ndc = light_clip.xyz / max(abs(light_clip.w), 1e-6);\n"
    "    let shadow_uv = vec2f(light_ndc.x * 0.5 + 0.5, -light_ndc.y * 0.5 + 0.5);\n"
    "    let ref_depth = clamp(light_ndc.z - frame_data.shadow_params.y, 0.0, 1.0);\n"
    "    let texel = frame_data.shadow_params.z;\n"
    "    var pcf = 0.0;\n"
    "    for (var sy: i32 = -1; sy <= 1; sy = sy + 1) {\n"
    "        for (var sx: i32 = -1; sx <= 1; sx = sx + 1) {\n"
    "            let sample_uv = clamp(shadow_uv + vec2f(f32(sx), f32(sy)) * texel,\n"
    "                                  vec2f(0.0), vec2f(1.0));\n"
    "            pcf = pcf + textureSampleCompare(shadow_map_tex, shadow_sampler,\n"
    "                                             sample_uv, ref_depth);\n"
    "        }\n"
    "    }\n"
    "    pcf = pcf / 9.0;\n"
    "    let in_bounds = shadow_uv.x >= 0.0 && shadow_uv.x <= 1.0 &&\n"
    "                    shadow_uv.y >= 0.0 && shadow_uv.y <= 1.0 &&\n"
    "                    light_ndc.z >= 0.0 && light_ndc.z <= 1.0;\n"
    "    let map_enabled = frame_data.shadow_params.w > 0.5 && obj.flags.x > 0.5 && in_bounds;\n"
    "    let map_vis = select(1.0, mix(1.0, pcf, frame_data.shadow_params.x), map_enabled);\n"
    "\n"
    "    var blob_occ = 0.0;\n"
    "    if (frame_data.blob_params.z > 0.5 && obj.flags.x > 0.5) {\n"
    "        let self_idx = i32(obj.flags.z);\n"
    "        let up_face = smoothstep(0.1, 0.5, n.y);\n"
    "        let soft = clamp(frame_data.blob_params.y, 0.02, 1.0);\n"
    "        let inner = max(0.0, 1.0 - soft);\n"
    "        let count = frame_data.blob_count.x;\n"
    "        for (var i: u32 = 0u; i < count; i = i + 1u) {\n"
    "            if (i32(i) == self_idx) {\n"
    "                continue;\n"
    "            }\n"
    "            let blob = frame_data.blobs[i];\n"
    "            let dy = blob.y - in.world_pos.y;\n"
    "            let below = smoothstep(-0.25, 0.02, dy);\n"
    "            let height_fade = clamp(1.0 - max(dy, 0.0) / max(blob.w * 4.5, 2.0), 0.0, 1.0);\n"
    "            let dist = length(in.world_pos.xz - blob.xz) / max(blob.w, 0.001);\n"
    "            let disc = 1.0 - smoothstep(inner, 1.0, dist);\n"
    "            blob_occ = max(blob_occ, disc * below * height_fade * up_face *\n"
    "                           frame_data.blob_params.x);\n"
    "        }\n"
    "    }\n"
    "    let blob_vis = 1.0 - clamp(blob_occ, 0.0, 1.0);\n"
    "    let shadow_vis = map_vis * blob_vis;\n"
    "\n"
    "    let base_light = ramp_val * frame_data.light_color.rgb +\n"
    "                     frame_data.ambient_color.rgb * (vec3f(1.0) - ramp_val);\n"
    "    let shadowed_light = base_light * mix(frame_data.shadow_tint.rgb, vec3f(1.0), shadow_vis);\n"
    "    var color = albedo * shadowed_light;\n"
    "\n"
    "    let ndv = max(dot(n, v), 0.0);\n"
    "    let rim_power = max(frame_data.params.y, 0.5);\n"
    "    let rim_raw = pow(1.0 - ndv, rim_power);\n"
    "    let rim_mask = smoothstep(-0.25, 0.45, ndl) * 0.65 + 0.35;\n"
    "    let rim_term = rim_raw * rim_mask * frame_data.rim_color.w * (0.4 + 0.6 * shadow_vis);\n"
    "    color = color + frame_data.rim_color.rgb * rim_term;\n"
    "\n"
    "    color = clamp(color, vec3f(0.0), vec3f(1.0));\n"
    "    if (frame_data.params.x > 0.5) {\n"
    "        color = srgb_encode(color);\n"
    "    }\n"
    "    return vec4f(color, 1.0);\n"
    "}\n";

static const char outline_wgsl[] =
    "struct Frame {\n"
    "    view_proj: mat4x4f,\n"
    "    light_view_proj: mat4x4f,\n"
    "    camera_pos: vec4f,\n"
    "    light_dir: vec4f,\n"
    "    light_color: vec4f,\n"
    "    ambient_color: vec4f,\n"
    "    shadow_tint: vec4f,\n"
    "    rim_color: vec4f,\n"
    "    outline_color: vec4f,\n"
    "    params: vec4f,\n"
    "    shadow_params: vec4f,\n"
    "    blob_params: vec4f,\n"
    "    blob_count: vec4u,\n"
    "    blobs: array<vec4f, 64>,\n"
    "};\n"
    "\n"
    "struct Object {\n"
    "    model: mat4x4f,\n"
    "    normal: mat4x4f,\n"
    "    color: vec4f,\n"
    "    flags: vec4f,\n"
    "};\n"
    "\n"
    "@group(0) @binding(0) var<uniform> frame_data: Frame;\n"
    "@group(1) @binding(0) var<uniform> obj: Object;\n"
    "\n"
    "struct VertexIn {\n"
    "    @location(0) position: vec3f,\n"
    "    @location(1) normal: vec3f,\n"
    "    @location(2) uv: vec2f,\n"
    "    @location(3) smooth_normal: vec3f,\n"
    "};\n"
    "\n"
    "@vertex\n"
    "fn vs_outline(in: VertexIn) -> @builtin(position) vec4f {\n"
    "    let world_pos = (obj.model * vec4f(in.position, 1.0)).xyz;\n"
    "    let raw_n = (obj.normal * vec4f(in.smooth_normal, 0.0)).xyz;\n"
    "    let n_len = length(raw_n);\n"
    "    let world_n = select(vec3f(0.0), raw_n / n_len, n_len > 1e-6);\n"
    "    let to_cam = frame_data.camera_pos.xyz - world_pos;\n"
    "    let cam_len = length(to_cam);\n"
    "    let view_dir = select(vec3f(0.0, 0.0, 1.0), to_cam / cam_len, cam_len > 1e-6);\n"
    "    let width = frame_data.outline_color.w * obj.flags.w;\n"
    "    let extruded = world_pos + world_n * width - view_dir * (width * 1.15);\n"
    "    return frame_data.view_proj * vec4f(extruded, 1.0);\n"
    "}\n"
    "\n"
    "fn srgb_encode(c: vec3f) -> vec3f {\n"
    "    let low = c * 12.92;\n"
    "    let high = 1.055 * pow(c, vec3f(1.0 / 2.4)) - 0.055;\n"
    "    return select(high, low, c <= vec3f(0.0031308));\n"
    "}\n"
    "\n"
    "@fragment\n"
    "fn fs_outline() -> @location(0) vec4f {\n"
    "    var color = clamp(frame_data.outline_color.rgb, vec3f(0.0), vec3f(1.0));\n"
    "    if (frame_data.params.x > 0.5) {\n"
    "        color = srgb_encode(color);\n"
    "    }\n"
    "    return vec4f(color, 1.0);\n"
    "}\n";

static const char shadow_wgsl[] =
    "struct ShadowFrame {\n"
    "    light_view_proj: mat4x4f,\n"
    "};\n"
    "\n"
    "struct Object {\n"
    "    model: mat4x4f,\n"
    "    normal: mat4x4f,\n"
    "    color: vec4f,\n"
    "    flags: vec4f,\n"
    "};\n"
    "\n"
    "@group(0) @binding(0) var<uniform> shadow_frame: ShadowFrame;\n"
    "@group(1) @binding(0) var<uniform> obj: Object;\n"
    "\n"
    "struct VertexIn {\n"
    "    @location(0) position: vec3f,\n"
    "};\n"
    "\n"
    "@vertex\n"
    "fn vs_shadow(in: VertexIn) -> @builtin(position) vec4f {\n"
    "    let world = obj.model * vec4f(in.position, 1.0);\n"
    "    return shadow_frame.light_view_proj * world;\n"
    "}\n";

static void set_err(char *err, size_t err_size, const char *msg) {
    if (err != NULL && err_size > 0u) {
        snprintf(err, err_size, "%s", msg);
    }
}

static float clamp01(float x) {
    if (!isfinite(x) || x < 0.0f) {
        return 0.0f;
    }
    return x > 1.0f ? 1.0f : x;
}

static float srgb_to_linear(float c) {
    c = clamp01(c);
    if (c <= 0.04045f) {
        return c / 12.92f;
    }
    return powf((c + 0.055f) / 1.055f, 2.4f);
}

static unsigned char float_to_u8(float x) {
    float clamped = clamp01(x);
    int v = (int)floorf(clamped * 255.0f + 0.5f);
    if (v < 0) {
        return 0u;
    }
    if (v > 255) {
        return 255u;
    }
    return (unsigned char)v;
}

static WGPUBuffer create_gpu_buffer(WGPUDevice device, const char *label, WGPUBufferUsage usage,
                                    uint64_t size) {
    WGPUBufferDescriptor desc = WGPU_BUFFER_DESCRIPTOR_INIT;
    desc.label = tt_gpu_string_view(label);
    desc.usage = usage;
    desc.size = size;
    return wgpuDeviceCreateBuffer(device, &desc);
}

static void push_builtin_vertex(BuiltinBuilder *b, const float pos[3], const float normal[3],
                                const float uv[2], const float smooth_n[3]) {
    ToonGpuVertex *v = &b->vertices[b->vertex_count++];
    memcpy(v->pos, pos, sizeof v->pos);
    memcpy(v->normal, normal, sizeof v->normal);
    memcpy(v->uv, uv, sizeof v->uv);
    memcpy(v->smooth_normal, smooth_n, sizeof v->smooth_normal);
}

static void push_builtin_tri(BuiltinBuilder *b, uint32_t a, uint32_t c, uint32_t d) {
    b->indices[b->index_count++] = a;
    b->indices[b->index_count++] = c;
    b->indices[b->index_count++] = d;
}

static void push_builtin_quad(BuiltinBuilder *b, uint32_t base, const float center[3],
                              const float normal[3], const float u[3], bool radial_smooth) {
    float v[3] = {
        normal[1] * u[2] - normal[2] * u[1],
        normal[2] * u[0] - normal[0] * u[2],
        normal[0] * u[1] - normal[1] * u[0],
    };
    static const float corners[4][2] = {{-0.5f, -0.5f}, {0.5f, -0.5f}, {0.5f, 0.5f}, {-0.5f, 0.5f}};
    static const float uvs[4][2] = {{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}};
    uint32_t first = b->vertex_count - base;
    for (int i = 0; i < 4; ++i) {
        float p[3];
        for (int k = 0; k < 3; ++k) {
            p[k] = center[k] + corners[i][0] * u[k] + corners[i][1] * v[k];
        }
        float sn[3] = {normal[0], normal[1], normal[2]};
        if (radial_smooth) {
            float len = sqrtf(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
            if (len > 1e-6f) {
                sn[0] = p[0] / len;
                sn[1] = p[1] / len;
                sn[2] = p[2] / len;
            }
        }
        push_builtin_vertex(b, p, normal, uvs[i], sn);
    }
    push_builtin_tri(b, first, first + 1u, first + 2u);
    push_builtin_tri(b, first, first + 2u, first + 3u);
}

static void build_toon_cube(BuiltinBuilder *b) {
    static const float faces[6][2][3] = {
        {{1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}},  {{-1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}},
        {{0.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 0.0f}},   {{0.0f, -1.0f, 0.0f}, {1.0f, 0.0f, 0.0f}},
        {{0.0f, 0.0f, 1.0f}, {1.0f, 0.0f, 0.0f}},   {{0.0f, 0.0f, -1.0f}, {-1.0f, 0.0f, 0.0f}},
    };
    uint32_t base = b->vertex_count;
    for (int f = 0; f < 6; ++f) {
        float center[3] = {faces[f][0][0] * 0.5f, faces[f][0][1] * 0.5f, faces[f][0][2] * 0.5f};
        push_builtin_quad(b, base, center, faces[f][0], faces[f][1], true);
    }
}

static void build_toon_sphere(BuiltinBuilder *b) {
    for (uint32_t ring = 0; ring <= TOON_SPHERE_RINGS; ++ring) {
        float vf = (float)ring / (float)TOON_SPHERE_RINGS;
        float theta = TOON_PI * vf;
        float st = sinf(theta);
        float ct = cosf(theta);
        for (uint32_t seg = 0; seg <= TOON_SPHERE_SEGMENTS; ++seg) {
            float uf = (float)seg / (float)TOON_SPHERE_SEGMENTS;
            float phi = 2.0f * TOON_PI * uf;
            float n[3] = {st * cosf(phi), ct, st * sinf(phi)};
            float p[3] = {n[0] * 0.5f, n[1] * 0.5f, n[2] * 0.5f};
            float uv[2] = {uf, vf};
            push_builtin_vertex(b, p, n, uv, n);
        }
    }
    uint32_t row = TOON_SPHERE_SEGMENTS + 1u;
    for (uint32_t ring = 0; ring < TOON_SPHERE_RINGS; ++ring) {
        for (uint32_t seg = 0; seg < TOON_SPHERE_SEGMENTS; ++seg) {
            uint32_t a = ring * row + seg;
            uint32_t c = a + 1u;
            uint32_t d = a + row + 1u;
            uint32_t e = a + row;
            push_builtin_tri(b, a, c, d);
            push_builtin_tri(b, a, d, e);
        }
    }
}

static void build_toon_plane(BuiltinBuilder *b) {
    static const float center[3] = {0.0f, 0.0f, 0.0f};
    static const float up[3] = {0.0f, 1.0f, 0.0f};
    static const float u[3] = {1.0f, 0.0f, 0.0f};
    push_builtin_quad(b, b->vertex_count, center, up, u, false);
}

static bool create_builtin_meshes(TtToonRenderer *t, char *err, size_t err_size) {
    BuiltinBuilder b;
    memset(&b, 0, sizeof b);
    b.vertices = malloc((size_t)TOON_BUILTIN_VERTS * sizeof *b.vertices);
    b.indices = malloc((size_t)TOON_BUILTIN_INDICES * sizeof *b.indices);
    if (b.vertices == NULL || b.indices == NULL) {
        free(b.vertices);
        free(b.indices);
        set_err(err, err_size, "out of memory building toon meshes");
        return false;
    }
    TtToonBuiltinMesh *cube = &t->builtin_meshes[TT_SHAPE_CUBE];
    cube->first_index = b.index_count;
    cube->base_vertex = (int32_t)b.vertex_count;
    build_toon_cube(&b);
    cube->index_count = b.index_count - cube->first_index;

    TtToonBuiltinMesh *sphere = &t->builtin_meshes[TT_SHAPE_SPHERE];
    sphere->first_index = b.index_count;
    sphere->base_vertex = (int32_t)b.vertex_count;
    build_toon_sphere(&b);
    sphere->index_count = b.index_count - sphere->first_index;

    TtToonBuiltinMesh *plane = &t->builtin_meshes[TT_SHAPE_PLANE];
    plane->first_index = b.index_count;
    plane->base_vertex = (int32_t)b.vertex_count;
    build_toon_plane(&b);
    plane->index_count = b.index_count - plane->first_index;

    uint64_t vbytes = (uint64_t)b.vertex_count * sizeof *b.vertices;
    uint64_t ibytes = (uint64_t)b.index_count * sizeof *b.indices;
    t->builtin_vb = create_gpu_buffer(t->device, "toon builtin vertices",
                                      WGPUBufferUsage_Vertex | WGPUBufferUsage_CopyDst, vbytes);
    t->builtin_ib = create_gpu_buffer(t->device, "toon builtin indices",
                                      WGPUBufferUsage_Index | WGPUBufferUsage_CopyDst, ibytes);
    bool ok = t->builtin_vb != NULL && t->builtin_ib != NULL;
    if (ok) {
        wgpuQueueWriteBuffer(t->queue, t->builtin_vb, 0u, b.vertices, (size_t)vbytes);
        wgpuQueueWriteBuffer(t->queue, t->builtin_ib, 0u, b.indices, (size_t)ibytes);
    } else {
        set_err(err, err_size, "could not create toon built-in mesh buffers");
    }
    free(b.vertices);
    free(b.indices);
    return ok;
}

static bool create_layouts(TtToonRenderer *t, char *err, size_t err_size) {
    WGPUBindGroupLayoutEntry frame_entries[5] = {
        WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT,
        WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT,
        WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT};
    frame_entries[0].binding = 0u;
    frame_entries[0].visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
    frame_entries[0].buffer.type = WGPUBufferBindingType_Uniform;
    frame_entries[0].buffer.minBindingSize = sizeof(ToonFrameUniforms);

    frame_entries[1].binding = 1u;
    frame_entries[1].visibility = WGPUShaderStage_Fragment;
    frame_entries[1].texture.sampleType = WGPUTextureSampleType_Float;
    frame_entries[1].texture.viewDimension = WGPUTextureViewDimension_1D;

    frame_entries[2].binding = 2u;
    frame_entries[2].visibility = WGPUShaderStage_Fragment;
    frame_entries[2].sampler.type = WGPUSamplerBindingType_Filtering;

    frame_entries[3].binding = 3u;
    frame_entries[3].visibility = WGPUShaderStage_Fragment;
    frame_entries[3].texture.sampleType = WGPUTextureSampleType_Depth;
    frame_entries[3].texture.viewDimension = WGPUTextureViewDimension_2D;

    frame_entries[4].binding = 4u;
    frame_entries[4].visibility = WGPUShaderStage_Fragment;
    frame_entries[4].sampler.type = WGPUSamplerBindingType_Comparison;

    WGPUBindGroupLayoutDescriptor frame_desc = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    frame_desc.label = tt_gpu_string_view("toon frame layout");
    frame_desc.entryCount = 5u;
    frame_desc.entries = frame_entries;
    t->frame_layout = wgpuDeviceCreateBindGroupLayout(t->device, &frame_desc);

    WGPUBindGroupLayoutEntry obj_entry = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
    obj_entry.binding = 0u;
    obj_entry.visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
    obj_entry.buffer.type = WGPUBufferBindingType_Uniform;
    obj_entry.buffer.hasDynamicOffset = WGPU_TRUE;
    obj_entry.buffer.minBindingSize = sizeof(ToonObjectUniforms);
    WGPUBindGroupLayoutDescriptor obj_desc = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    obj_desc.label = tt_gpu_string_view("toon object layout");
    obj_desc.entryCount = 1u;
    obj_desc.entries = &obj_entry;
    t->object_layout = wgpuDeviceCreateBindGroupLayout(t->device, &obj_desc);

    WGPUBindGroupLayoutEntry mat_entries[2] = {WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT,
                                               WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT};
    mat_entries[0].binding = 0u;
    mat_entries[0].visibility = WGPUShaderStage_Fragment;
    mat_entries[0].texture.sampleType = WGPUTextureSampleType_Float;
    mat_entries[0].texture.viewDimension = WGPUTextureViewDimension_2D;
    mat_entries[1].binding = 1u;
    mat_entries[1].visibility = WGPUShaderStage_Fragment;
    mat_entries[1].sampler.type = WGPUSamplerBindingType_Filtering;
    WGPUBindGroupLayoutDescriptor mat_desc = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    mat_desc.label = tt_gpu_string_view("toon material layout");
    mat_desc.entryCount = 2u;
    mat_desc.entries = mat_entries;
    t->material_layout = wgpuDeviceCreateBindGroupLayout(t->device, &mat_desc);

    WGPUBindGroupLayoutEntry sf_entry = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
    sf_entry.binding = 0u;
    sf_entry.visibility = WGPUShaderStage_Vertex;
    sf_entry.buffer.type = WGPUBufferBindingType_Uniform;
    sf_entry.buffer.minBindingSize = sizeof(ToonShadowFrameUniforms);
    WGPUBindGroupLayoutDescriptor sf_desc = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    sf_desc.label = tt_gpu_string_view("toon shadow frame layout");
    sf_desc.entryCount = 1u;
    sf_desc.entries = &sf_entry;
    t->shadow_frame_layout = wgpuDeviceCreateBindGroupLayout(t->device, &sf_desc);

    if (t->frame_layout == NULL || t->object_layout == NULL || t->material_layout == NULL ||
        t->shadow_frame_layout == NULL) {
        set_err(err, err_size, "could not create toon bind group layouts");
        return false;
    }
    return true;
}

static WGPUShaderModule create_shader(WGPUDevice device, const char *label, const char *code) {
    WGPUShaderSourceWGSL wgsl = WGPU_SHADER_SOURCE_WGSL_INIT;
    wgsl.code = tt_gpu_string_view(code);
    WGPUShaderModuleDescriptor desc = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    desc.nextInChain = &wgsl.chain;
    desc.label = tt_gpu_string_view(label);
    return wgpuDeviceCreateShaderModule(device, &desc);
}

static WGPUShaderModule create_shader_pair(WGPUDevice device, const char *label, const char *a,
                                           const char *b) {
    size_t la = strlen(a);
    size_t lb = strlen(b);
    char *joined = malloc(la + lb + 1u);
    if (joined == NULL) {
        return NULL;
    }
    memcpy(joined, a, la);
    memcpy(joined + la, b, lb + 1u);
    WGPUShaderModule mod = create_shader(device, label, joined);
    free(joined);
    return mod;
}

static bool create_pipelines(TtToonRenderer *t, char *err, size_t err_size) {
    WGPUShaderModule toon_mod =
        create_shader_pair(t->device, "toon shader", toon_wgsl_head, toon_wgsl_body);
    WGPUShaderModule outline_mod = create_shader(t->device, "outline shader", outline_wgsl);
    WGPUShaderModule shadow_mod = create_shader(t->device, "shadow shader", shadow_wgsl);
    if (toon_mod == NULL || outline_mod == NULL || shadow_mod == NULL) {
        if (toon_mod != NULL) {
            wgpuShaderModuleRelease(toon_mod);
        }
        if (outline_mod != NULL) {
            wgpuShaderModuleRelease(outline_mod);
        }
        if (shadow_mod != NULL) {
            wgpuShaderModuleRelease(shadow_mod);
        }
        set_err(err, err_size, "could not create toon shader modules");
        return false;
    }

    WGPUVertexAttribute attrs[4] = {WGPU_VERTEX_ATTRIBUTE_INIT, WGPU_VERTEX_ATTRIBUTE_INIT,
                                    WGPU_VERTEX_ATTRIBUTE_INIT, WGPU_VERTEX_ATTRIBUTE_INIT};
    attrs[0].format = WGPUVertexFormat_Float32x3;
    attrs[0].offset = offsetof(ToonGpuVertex, pos);
    attrs[0].shaderLocation = 0u;
    attrs[1].format = WGPUVertexFormat_Float32x3;
    attrs[1].offset = offsetof(ToonGpuVertex, normal);
    attrs[1].shaderLocation = 1u;
    attrs[2].format = WGPUVertexFormat_Float32x2;
    attrs[2].offset = offsetof(ToonGpuVertex, uv);
    attrs[2].shaderLocation = 2u;
    attrs[3].format = WGPUVertexFormat_Float32x3;
    attrs[3].offset = offsetof(ToonGpuVertex, smooth_normal);
    attrs[3].shaderLocation = 3u;

    WGPUVertexBufferLayout vlayout = WGPU_VERTEX_BUFFER_LAYOUT_INIT;
    vlayout.stepMode = WGPUVertexStepMode_Vertex;
    vlayout.arrayStride = sizeof(ToonGpuVertex);
    vlayout.attributeCount = 4u;
    vlayout.attributes = attrs;

    WGPUColorTargetState color_target = WGPU_COLOR_TARGET_STATE_INIT;
    color_target.format = t->color_format;
    color_target.writeMask = WGPUColorWriteMask_All;

    WGPUBindGroupLayout toon_bgls[3] = {t->frame_layout, t->object_layout, t->material_layout};
    WGPUPipelineLayoutDescriptor toon_pl_desc = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    toon_pl_desc.label = tt_gpu_string_view("toon pipeline layout");
    toon_pl_desc.bindGroupLayoutCount = 3u;
    toon_pl_desc.bindGroupLayouts = toon_bgls;
    WGPUPipelineLayout toon_pl = wgpuDeviceCreatePipelineLayout(t->device, &toon_pl_desc);

    WGPUBindGroupLayout outline_bgls[2] = {t->frame_layout, t->object_layout};
    WGPUPipelineLayoutDescriptor outline_pl_desc = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    outline_pl_desc.label = tt_gpu_string_view("outline pipeline layout");
    outline_pl_desc.bindGroupLayoutCount = 2u;
    outline_pl_desc.bindGroupLayouts = outline_bgls;
    WGPUPipelineLayout outline_pl = wgpuDeviceCreatePipelineLayout(t->device, &outline_pl_desc);

    WGPUBindGroupLayout shadow_bgls[2] = {t->shadow_frame_layout, t->object_layout};
    WGPUPipelineLayoutDescriptor shadow_pl_desc = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    shadow_pl_desc.label = tt_gpu_string_view("shadow pipeline layout");
    shadow_pl_desc.bindGroupLayoutCount = 2u;
    shadow_pl_desc.bindGroupLayouts = shadow_bgls;
    WGPUPipelineLayout shadow_pl = wgpuDeviceCreatePipelineLayout(t->device, &shadow_pl_desc);

    if (toon_pl != NULL) {
        WGPUFragmentState frag = WGPU_FRAGMENT_STATE_INIT;
        frag.module = toon_mod;
        frag.entryPoint = tt_gpu_string_view("fs_main");
        frag.targetCount = 1u;
        frag.targets = &color_target;

        WGPUDepthStencilState depth = WGPU_DEPTH_STENCIL_STATE_INIT;
        depth.format = TT_TOON_DEPTH_FORMAT;
        depth.depthWriteEnabled = WGPUOptionalBool_True;
        depth.depthCompare = WGPUCompareFunction_Less;

        WGPURenderPipelineDescriptor desc = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
        desc.label = tt_gpu_string_view("toon pipeline");
        desc.layout = toon_pl;
        desc.vertex.module = toon_mod;
        desc.vertex.entryPoint = tt_gpu_string_view("vs_main");
        desc.vertex.bufferCount = 1u;
        desc.vertex.buffers = &vlayout;
        desc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
        desc.primitive.frontFace = WGPUFrontFace_CCW;
        desc.primitive.cullMode = WGPUCullMode_Back;
        desc.depthStencil = &depth;
        desc.fragment = &frag;
        t->toon_pipeline = wgpuDeviceCreateRenderPipeline(t->device, &desc);

        desc.label = tt_gpu_string_view("toon double sided pipeline");
        desc.primitive.cullMode = WGPUCullMode_None;
        t->toon_double_sided_pipeline = wgpuDeviceCreateRenderPipeline(t->device, &desc);

        desc.label = tt_gpu_string_view("toon mirrored pipeline");
        desc.primitive.frontFace = WGPUFrontFace_CW;
        desc.primitive.cullMode = WGPUCullMode_Back;
        t->toon_mirrored_pipeline = wgpuDeviceCreateRenderPipeline(t->device, &desc);
    }

    if (outline_pl != NULL) {
        WGPUFragmentState frag = WGPU_FRAGMENT_STATE_INIT;
        frag.module = outline_mod;
        frag.entryPoint = tt_gpu_string_view("fs_outline");
        frag.targetCount = 1u;
        frag.targets = &color_target;

        WGPUDepthStencilState depth = WGPU_DEPTH_STENCIL_STATE_INIT;
        depth.format = TT_TOON_DEPTH_FORMAT;
        depth.depthWriteEnabled = WGPUOptionalBool_True;
        depth.depthCompare = WGPUCompareFunction_LessEqual;

        WGPURenderPipelineDescriptor desc = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
        desc.label = tt_gpu_string_view("outline pipeline");
        desc.layout = outline_pl;
        desc.vertex.module = outline_mod;
        desc.vertex.entryPoint = tt_gpu_string_view("vs_outline");
        desc.vertex.bufferCount = 1u;
        desc.vertex.buffers = &vlayout;
        desc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
        desc.primitive.frontFace = WGPUFrontFace_CCW;
        desc.primitive.cullMode = WGPUCullMode_Front;
        desc.depthStencil = &depth;
        desc.fragment = &frag;
        t->outline_pipeline = wgpuDeviceCreateRenderPipeline(t->device, &desc);

        desc.label = tt_gpu_string_view("outline mirrored pipeline");
        desc.primitive.frontFace = WGPUFrontFace_CW;
        t->outline_mirrored_pipeline = wgpuDeviceCreateRenderPipeline(t->device, &desc);
    }

    if (shadow_pl != NULL) {
        WGPUVertexAttribute shadow_attr = WGPU_VERTEX_ATTRIBUTE_INIT;
        shadow_attr.format = WGPUVertexFormat_Float32x3;
        shadow_attr.offset = offsetof(ToonGpuVertex, pos);
        shadow_attr.shaderLocation = 0u;
        WGPUVertexBufferLayout shadow_vlayout = WGPU_VERTEX_BUFFER_LAYOUT_INIT;
        shadow_vlayout.stepMode = WGPUVertexStepMode_Vertex;
        shadow_vlayout.arrayStride = sizeof(ToonGpuVertex);
        shadow_vlayout.attributeCount = 1u;
        shadow_vlayout.attributes = &shadow_attr;

        WGPUDepthStencilState depth = WGPU_DEPTH_STENCIL_STATE_INIT;
        depth.format = TT_TOON_SHADOW_FORMAT;
        depth.depthWriteEnabled = WGPUOptionalBool_True;
        depth.depthCompare = WGPUCompareFunction_Less;
        depth.depthBias = 2;
        depth.depthBiasSlopeScale = 2.0f;

        WGPURenderPipelineDescriptor desc = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
        desc.label = tt_gpu_string_view("shadow pipeline");
        desc.layout = shadow_pl;
        desc.vertex.module = shadow_mod;
        desc.vertex.entryPoint = tt_gpu_string_view("vs_shadow");
        desc.vertex.bufferCount = 1u;
        desc.vertex.buffers = &shadow_vlayout;
        desc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
        desc.primitive.frontFace = WGPUFrontFace_CCW;
        desc.primitive.cullMode = WGPUCullMode_None;
        desc.depthStencil = &depth;
        desc.fragment = NULL;
        t->shadow_pipeline = wgpuDeviceCreateRenderPipeline(t->device, &desc);
    }

    if (toon_pl != NULL) {
        wgpuPipelineLayoutRelease(toon_pl);
    }
    if (outline_pl != NULL) {
        wgpuPipelineLayoutRelease(outline_pl);
    }
    if (shadow_pl != NULL) {
        wgpuPipelineLayoutRelease(shadow_pl);
    }
    wgpuShaderModuleRelease(toon_mod);
    wgpuShaderModuleRelease(outline_mod);
    wgpuShaderModuleRelease(shadow_mod);

    if (t->toon_pipeline == NULL || t->toon_double_sided_pipeline == NULL ||
        t->toon_mirrored_pipeline == NULL || t->outline_pipeline == NULL ||
        t->outline_mirrored_pipeline == NULL || t->shadow_pipeline == NULL) {
        set_err(err, err_size, "could not create toon render pipelines");
        return false;
    }
    return true;
}

static WGPUBindGroup create_material_bind_group(TtToonRenderer *t, WGPUTextureView view,
                                                const char *label) {
    WGPUBindGroupEntry entries[2] = {WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT};
    entries[0].binding = 0u;
    entries[0].textureView = view;
    entries[1].binding = 1u;
    entries[1].sampler = t->material_sampler;
    WGPUBindGroupDescriptor desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    desc.label = tt_gpu_string_view(label);
    desc.layout = t->material_layout;
    desc.entryCount = 2u;
    desc.entries = entries;
    return wgpuDeviceCreateBindGroup(t->device, &desc);
}

static bool create_samplers_and_defaults(TtToonRenderer *t, char *err, size_t err_size) {
    WGPUSamplerDescriptor samp = WGPU_SAMPLER_DESCRIPTOR_INIT;
    samp.addressModeU = WGPUAddressMode_ClampToEdge;
    samp.addressModeV = WGPUAddressMode_ClampToEdge;
    samp.addressModeW = WGPUAddressMode_ClampToEdge;
    samp.magFilter = WGPUFilterMode_Nearest;
    samp.minFilter = WGPUFilterMode_Nearest;
    samp.mipmapFilter = WGPUMipmapFilterMode_Nearest;
    samp.maxAnisotropy = 1u;
    samp.label = tt_gpu_string_view("toon ramp nearest");
    t->ramp_sampler_nearest = wgpuDeviceCreateSampler(t->device, &samp);

    samp.magFilter = WGPUFilterMode_Linear;
    samp.minFilter = WGPUFilterMode_Linear;
    samp.label = tt_gpu_string_view("toon ramp linear");
    t->ramp_sampler_linear = wgpuDeviceCreateSampler(t->device, &samp);

    WGPUSamplerDescriptor mat_samp = WGPU_SAMPLER_DESCRIPTOR_INIT;
    mat_samp.addressModeU = WGPUAddressMode_Repeat;
    mat_samp.addressModeV = WGPUAddressMode_Repeat;
    mat_samp.addressModeW = WGPUAddressMode_Repeat;
    mat_samp.magFilter = WGPUFilterMode_Linear;
    mat_samp.minFilter = WGPUFilterMode_Linear;
    mat_samp.mipmapFilter = WGPUMipmapFilterMode_Nearest;
    mat_samp.maxAnisotropy = 1u;
    mat_samp.label = tt_gpu_string_view("toon material sampler");
    t->material_sampler = wgpuDeviceCreateSampler(t->device, &mat_samp);

    WGPUSamplerDescriptor sh_samp = WGPU_SAMPLER_DESCRIPTOR_INIT;
    sh_samp.addressModeU = WGPUAddressMode_ClampToEdge;
    sh_samp.addressModeV = WGPUAddressMode_ClampToEdge;
    sh_samp.addressModeW = WGPUAddressMode_ClampToEdge;
    sh_samp.magFilter = WGPUFilterMode_Linear;
    sh_samp.minFilter = WGPUFilterMode_Linear;
    sh_samp.mipmapFilter = WGPUMipmapFilterMode_Nearest;
    sh_samp.compare = WGPUCompareFunction_LessEqual;
    sh_samp.maxAnisotropy = 1u;
    sh_samp.label = tt_gpu_string_view("toon shadow sampler");
    t->shadow_sampler = wgpuDeviceCreateSampler(t->device, &sh_samp);

    WGPUTextureDescriptor white_desc = WGPU_TEXTURE_DESCRIPTOR_INIT;
    white_desc.label = tt_gpu_string_view("toon default white");
    white_desc.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
    white_desc.dimension = WGPUTextureDimension_2D;
    white_desc.size.width = 1u;
    white_desc.size.height = 1u;
    white_desc.size.depthOrArrayLayers = 1u;
    white_desc.format = WGPUTextureFormat_RGBA8UnormSrgb;
    white_desc.mipLevelCount = 1u;
    white_desc.sampleCount = 1u;
    t->white_texture = wgpuDeviceCreateTexture(t->device, &white_desc);
    if (t->white_texture != NULL) {
        static const unsigned char white_px[4] = {255u, 255u, 255u, 255u};
        WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
        dst.texture = t->white_texture;
        WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
        layout.bytesPerRow = 4u;
        layout.rowsPerImage = 1u;
        WGPUExtent3D extent = {1u, 1u, 1u};
        wgpuQueueWriteTexture(t->queue, &dst, white_px, sizeof white_px, &layout, &extent);
        t->white_view = wgpuTextureCreateView(t->white_texture, NULL);
    }
    if (t->white_view != NULL && t->material_sampler != NULL) {
        t->white_material_bind_group =
            create_material_bind_group(t, t->white_view, "toon white material bind group");
    }

    if (t->ramp_sampler_nearest == NULL || t->ramp_sampler_linear == NULL ||
        t->material_sampler == NULL || t->shadow_sampler == NULL || t->white_texture == NULL ||
        t->white_view == NULL || t->white_material_bind_group == NULL) {
        set_err(err, err_size, "could not create toon samplers or default texture");
        return false;
    }
    return true;
}

static bool rebuild_frame_bind_group(TtToonRenderer *t) {
    if (t->frame_bind_group != NULL) {
        wgpuBindGroupRelease(t->frame_bind_group);
        t->frame_bind_group = NULL;
    }
    if (t->frame_buffer == NULL || t->ramp_view == NULL || t->shadow_view == NULL) {
        return false;
    }
    WGPUBindGroupEntry entries[5] = {WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT,
                                     WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT,
                                     WGPU_BIND_GROUP_ENTRY_INIT};
    entries[0].binding = 0u;
    entries[0].buffer = t->frame_buffer;
    entries[0].offset = 0u;
    entries[0].size = sizeof(ToonFrameUniforms);
    entries[1].binding = 1u;
    entries[1].textureView = t->ramp_view;
    entries[2].binding = 2u;
    entries[2].sampler =
        t->ramp_filter == TT_RAMP_LINEAR ? t->ramp_sampler_linear : t->ramp_sampler_nearest;
    entries[3].binding = 3u;
    entries[3].textureView = t->shadow_view;
    entries[4].binding = 4u;
    entries[4].sampler = t->shadow_sampler;

    WGPUBindGroupDescriptor desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    desc.label = tt_gpu_string_view("toon frame bind group");
    desc.layout = t->frame_layout;
    desc.entryCount = 5u;
    desc.entries = entries;
    t->frame_bind_group = wgpuDeviceCreateBindGroup(t->device, &desc);
    return t->frame_bind_group != NULL;
}

static bool ensure_shadow_map(TtToonRenderer *t, uint32_t resolution, char *err, size_t err_size) {
    if (resolution < TOON_MIN_SHADOW_RES) {
        resolution = TOON_MIN_SHADOW_RES;
    } else if (resolution > TOON_MAX_SHADOW_RES) {
        resolution = TOON_MAX_SHADOW_RES;
    }
    if (t->shadow_view != NULL && t->shadow_resolution == resolution) {
        return true;
    }
    WGPUTextureDescriptor desc = WGPU_TEXTURE_DESCRIPTOR_INIT;
    desc.label = tt_gpu_string_view("toon shadow map");
    desc.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding;
    desc.dimension = WGPUTextureDimension_2D;
    desc.size.width = resolution;
    desc.size.height = resolution;
    desc.size.depthOrArrayLayers = 1u;
    desc.format = TT_TOON_SHADOW_FORMAT;
    desc.mipLevelCount = 1u;
    desc.sampleCount = 1u;
    WGPUTexture texture = wgpuDeviceCreateTexture(t->device, &desc);
    if (texture == NULL) {
        set_err(err, err_size, "could not create shadow map texture");
        return false;
    }
    WGPUTextureView view = wgpuTextureCreateView(texture, NULL);
    if (view == NULL) {
        wgpuTextureRelease(texture);
        set_err(err, err_size, "could not create shadow map texture view");
        return false;
    }
    WGPUTexture old_texture = t->shadow_texture;
    WGPUTextureView old_view = t->shadow_view;
    uint32_t old_resolution = t->shadow_resolution;
    t->shadow_texture = texture;
    t->shadow_view = view;
    t->shadow_resolution = resolution;
    if (t->ramp_view != NULL && !rebuild_frame_bind_group(t)) {
        t->shadow_texture = old_texture;
        t->shadow_view = old_view;
        t->shadow_resolution = old_resolution;
        wgpuTextureViewRelease(view);
        wgpuTextureRelease(texture);
        if (old_view != NULL) {
            (void)rebuild_frame_bind_group(t);
        }
        set_err(err, err_size, "could not rebuild toon frame bind group");
        return false;
    }
    if (old_view != NULL) {
        wgpuTextureViewRelease(old_view);
    }
    if (old_texture != NULL) {
        wgpuTextureRelease(old_texture);
    }
    return true;
}

static bool upload_ramp_texture(TtToonRenderer *t, const TtStyleRamp *ramp, char *err,
                                size_t err_size) {
    uint32_t width = (uint32_t)ramp->stop_count;
    if (width < 2u) {
        width = 2u;
    } else if (width > TT_STYLE_MAX_RAMP_STOPS) {
        width = TT_STYLE_MAX_RAMP_STOPS;
    }
    bool need_recreate = t->ramp_texture == NULL || t->ramp_width != width;
    if (need_recreate) {
        if (t->ramp_view != NULL) {
            wgpuTextureViewRelease(t->ramp_view);
            t->ramp_view = NULL;
        }
        if (t->ramp_texture != NULL) {
            wgpuTextureRelease(t->ramp_texture);
            t->ramp_texture = NULL;
        }
        WGPUTextureDescriptor desc = WGPU_TEXTURE_DESCRIPTOR_INIT;
        desc.label = tt_gpu_string_view("toon ramp 1d");
        desc.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
        desc.dimension = WGPUTextureDimension_1D;
        desc.size.width = width;
        desc.size.height = 1u;
        desc.size.depthOrArrayLayers = 1u;
        desc.format = WGPUTextureFormat_RGBA8UnormSrgb;
        desc.mipLevelCount = 1u;
        desc.sampleCount = 1u;
        t->ramp_texture = wgpuDeviceCreateTexture(t->device, &desc);
        if (t->ramp_texture == NULL) {
            set_err(err, err_size, "could not create toon ramp texture");
            return false;
        }
        WGPUTextureViewDescriptor vdesc = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
        vdesc.dimension = WGPUTextureViewDimension_1D;
        vdesc.format = WGPUTextureFormat_RGBA8UnormSrgb;
        vdesc.mipLevelCount = 1u;
        vdesc.arrayLayerCount = 1u;
        t->ramp_view = wgpuTextureCreateView(t->ramp_texture, &vdesc);
        if (t->ramp_view == NULL) {
            set_err(err, err_size, "could not create toon ramp view");
            return false;
        }
        t->ramp_width = width;
    }

    unsigned char pixels[TT_STYLE_MAX_RAMP_STOPS * 4u];
    for (uint32_t i = 0; i < width; ++i) {
        uint32_t src = i < ramp->stop_count ? i : (ramp->stop_count > 0u ? ramp->stop_count - 1u : 0u);
        pixels[i * 4u + 0u] = float_to_u8(ramp->stops[src][0]);
        pixels[i * 4u + 1u] = float_to_u8(ramp->stops[src][1]);
        pixels[i * 4u + 2u] = float_to_u8(ramp->stops[src][2]);
        pixels[i * 4u + 3u] = 255u;
    }
    WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    dst.texture = t->ramp_texture;
    WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
    layout.bytesPerRow = width * 4u;
    layout.rowsPerImage = 1u;
    WGPUExtent3D extent = {width, 1u, 1u};
    wgpuQueueWriteTexture(t->queue, &dst, pixels, (size_t)width * 4u, &layout, &extent);

    bool filter_changed = t->ramp_filter != ramp->filter;
    t->ramp_filter = ramp->filter;
    if (need_recreate || filter_changed || t->frame_bind_group == NULL) {
        if (t->shadow_view != NULL && !rebuild_frame_bind_group(t)) {
            set_err(err, err_size, "could not build toon frame bind group");
            return false;
        }
    }
    return true;
}

static bool rebuild_object_bind_group(TtToonRenderer *t) {
    if (t->object_bind_group != NULL) {
        wgpuBindGroupRelease(t->object_bind_group);
        t->object_bind_group = NULL;
    }
    WGPUBindGroupEntry entry = WGPU_BIND_GROUP_ENTRY_INIT;
    entry.binding = 0u;
    entry.buffer = t->object_buffer;
    entry.offset = 0u;
    entry.size = sizeof(ToonObjectUniforms);
    WGPUBindGroupDescriptor desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    desc.label = tt_gpu_string_view("toon object bind group");
    desc.layout = t->object_layout;
    desc.entryCount = 1u;
    desc.entries = &entry;
    t->object_bind_group = wgpuDeviceCreateBindGroup(t->device, &desc);
    return t->object_bind_group != NULL;
}

static bool ensure_object_capacity(TtToonRenderer *t, uint32_t count, char *err, size_t err_size) {
    if (count <= t->object_capacity && t->object_buffer != NULL) {
        return true;
    }
    uint32_t cap = t->object_capacity > 0u ? t->object_capacity : TOON_MIN_OBJECTS;
    while (cap < count) {
        cap *= 2u;
    }
    unsigned char *staging = realloc(t->object_staging, (size_t)cap * t->object_stride);
    if (staging == NULL) {
        set_err(err, err_size, "out of memory for toon objects");
        return false;
    }
    t->object_staging = staging;
    if (t->object_buffer != NULL) {
        wgpuBufferRelease(t->object_buffer);
    }
    t->object_buffer = create_gpu_buffer(t->device, "toon objects",
                                         WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst,
                                         (uint64_t)cap * t->object_stride);
    if (t->object_buffer == NULL || !rebuild_object_bind_group(t)) {
        set_err(err, err_size, "could not create toon object buffer");
        return false;
    }
    t->object_capacity = cap;
    return true;
}

bool tt_toon_renderer_init(TtToonRenderer *t, WGPUDevice device, WGPUQueue queue,
                           WGPUTextureFormat color_format, char *err, size_t err_size) {
    memset(t, 0, sizeof *t);
    t->device = device;
    t->queue = queue;
    t->color_format = color_format;
    t->shader_encodes_srgb = !tt_texture_format_is_srgb(color_format);
    tt_style_default(&t->style);

    WGPULimits limits = WGPU_LIMITS_INIT;
    uint32_t alignment = TOON_DEFAULT_ALIGN;
    if (wgpuDeviceGetLimits(device, &limits) == WGPUStatus_Success &&
        limits.minUniformBufferOffsetAlignment > 0u) {
        alignment = limits.minUniformBufferOffsetAlignment;
    }
    uint32_t obj_size = (uint32_t)sizeof(ToonObjectUniforms);
    t->object_stride = (obj_size + alignment - 1u) / alignment * alignment;

    t->frame_buffer = create_gpu_buffer(device, "toon frame",
                                        WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst,
                                        sizeof(ToonFrameUniforms));
    t->shadow_frame_buffer = create_gpu_buffer(device, "toon shadow frame",
                                               WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst,
                                               sizeof(ToonShadowFrameUniforms));
    if (t->frame_buffer == NULL || t->shadow_frame_buffer == NULL) {
        set_err(err, err_size, "could not create toon frame buffers");
        tt_toon_renderer_release(t);
        return false;
    }

    if (!create_builtin_meshes(t, err, err_size) || !create_layouts(t, err, err_size) ||
        !create_pipelines(t, err, err_size) || !create_samplers_and_defaults(t, err, err_size) ||
        !ensure_object_capacity(t, TOON_MIN_OBJECTS, err, err_size)) {
        tt_toon_renderer_release(t);
        return false;
    }

    WGPUBindGroupEntry sf_entry = WGPU_BIND_GROUP_ENTRY_INIT;
    sf_entry.binding = 0u;
    sf_entry.buffer = t->shadow_frame_buffer;
    sf_entry.offset = 0u;
    sf_entry.size = sizeof(ToonShadowFrameUniforms);
    WGPUBindGroupDescriptor sf_desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    sf_desc.label = tt_gpu_string_view("toon shadow frame bind group");
    sf_desc.layout = t->shadow_frame_layout;
    sf_desc.entryCount = 1u;
    sf_desc.entries = &sf_entry;
    t->shadow_frame_bind_group = wgpuDeviceCreateBindGroup(t->device, &sf_desc);
    if (t->shadow_frame_bind_group == NULL) {
        set_err(err, err_size, "could not create toon shadow frame bind group");
        tt_toon_renderer_release(t);
        return false;
    }

    if (!ensure_shadow_map(t, TOON_DEFAULT_SHADOW_RES, err, err_size) ||
        !upload_ramp_texture(t, &t->style.ramp, err, err_size)) {
        tt_toon_renderer_release(t);
        return false;
    }
    return true;
}

bool tt_toon_renderer_set_style(TtToonRenderer *t, const TtStyle *style, char *err,
                                size_t err_size) {
    if (style == NULL) {
        tt_toon_renderer_clear_style(t);
        return true;
    }
    TtStyle previous = t->style;
    bool previous_has = t->has_style;
    t->style = *style;
    t->has_style = true;
    uint32_t res = style->shadow.map_resolution > 0u ? style->shadow.map_resolution
                                                     : TOON_DEFAULT_SHADOW_RES;
    if (!ensure_shadow_map(t, res, err, err_size) ||
        !upload_ramp_texture(t, &t->style.ramp, err, err_size)) {
        t->style = previous;
        t->has_style = previous_has;
        return false;
    }
    return true;
}

void tt_toon_renderer_clear_style(TtToonRenderer *t) {
    t->has_style = false;
    tt_style_default(&t->style);
    char ignored[64];
    (void)upload_ramp_texture(t, &t->style.ramp, ignored, sizeof ignored);
}

void tt_toon_renderer_set_base_path(TtToonRenderer *t, const char *scene_path) {
    if (scene_path == NULL) {
        t->base_path[0] = '\0';
        return;
    }
    snprintf(t->base_path, sizeof t->base_path, "%s", scene_path);
}

static void release_gpu_mesh(TtToonGpuMesh *m) {
    for (uint32_t i = 0; i < m->primitive_count; ++i) {
        if (m->primitives[i].vertex_buffer != NULL) {
            wgpuBufferRelease(m->primitives[i].vertex_buffer);
        }
        if (m->primitives[i].index_buffer != NULL) {
            wgpuBufferRelease(m->primitives[i].index_buffer);
        }
    }
    free(m->primitives);
    for (uint32_t i = 0; i < m->texture_count; ++i) {
        if (m->textures[i].bind_group != NULL) {
            wgpuBindGroupRelease(m->textures[i].bind_group);
        }
        if (m->textures[i].view != NULL) {
            wgpuTextureViewRelease(m->textures[i].view);
        }
        if (m->textures[i].texture != NULL) {
            wgpuTextureRelease(m->textures[i].texture);
        }
    }
    free(m->textures);
    free(m->path);
    memset(m, 0, sizeof *m);
}

void tt_toon_renderer_clear_cache(TtToonRenderer *t) {
    for (size_t i = 0; i < t->mesh_cache_count; ++i) {
        release_gpu_mesh(&t->mesh_cache[i]);
    }
    t->mesh_cache_count = 0u;
    for (size_t i = 0; i < t->failed_mesh_count; ++i) {
        free(t->failed_mesh_paths[i]);
    }
    t->failed_mesh_count = 0u;
}

void tt_toon_renderer_set_skip_failed_meshes(TtToonRenderer *t, bool skip) {
    t->skip_failed_meshes = skip;
}

static uint32_t hash_quantized(int32_t qx, int32_t qy, int32_t qz) {
    uint32_t h = (uint32_t)qx * 73856093u ^ (uint32_t)qy * 19349663u ^ (uint32_t)qz * 83492791u;
    h ^= h >> 16;
    h *= 0x7feb352du;
    h ^= h >> 15;
    return h;
}

static int32_t quantize_coord(float x) {
    double scaled = (double)x * 10000.0;
    if (scaled > 2.0e9) {
        return 2000000000;
    }
    if (scaled < -2.0e9) {
        return -2000000000;
    }
    return (int32_t)floor(scaled + 0.5);
}

static bool build_gpu_vertices(const TtMeshVertex *src, uint32_t count, ToonGpuVertex *dst) {
    size_t cap = 16u;
    while (cap < (size_t)count * 2u + 8u) {
        cap *= 2u;
    }
    SmoothSlot *table = calloc(cap, sizeof *table);
    if (table == NULL) {
        return false;
    }
    size_t mask = cap - 1u;
    for (uint32_t i = 0; i < count; ++i) {
        int32_t qx = quantize_coord(src[i].pos[0]);
        int32_t qy = quantize_coord(src[i].pos[1]);
        int32_t qz = quantize_coord(src[i].pos[2]);
        size_t idx = (size_t)hash_quantized(qx, qy, qz) & mask;
        while (table[idx].used &&
               (table[idx].qx != qx || table[idx].qy != qy || table[idx].qz != qz)) {
            idx = (idx + 1u) & mask;
        }
        if (!table[idx].used) {
            table[idx].used = true;
            table[idx].qx = qx;
            table[idx].qy = qy;
            table[idx].qz = qz;
        }
        table[idx].nx += src[i].normal[0];
        table[idx].ny += src[i].normal[1];
        table[idx].nz += src[i].normal[2];
    }
    for (uint32_t i = 0; i < count; ++i) {
        memcpy(dst[i].pos, src[i].pos, sizeof dst[i].pos);
        memcpy(dst[i].normal, src[i].normal, sizeof dst[i].normal);
        memcpy(dst[i].uv, src[i].uv, sizeof dst[i].uv);
        int32_t qx = quantize_coord(src[i].pos[0]);
        int32_t qy = quantize_coord(src[i].pos[1]);
        int32_t qz = quantize_coord(src[i].pos[2]);
        size_t idx = (size_t)hash_quantized(qx, qy, qz) & mask;
        while (table[idx].used &&
               (table[idx].qx != qx || table[idx].qy != qy || table[idx].qz != qz)) {
            idx = (idx + 1u) & mask;
        }
        float sx = table[idx].nx;
        float sy = table[idx].ny;
        float sz = table[idx].nz;
        float len = sqrtf(sx * sx + sy * sy + sz * sz);
        if (len > 1e-6f) {
            dst[i].smooth_normal[0] = sx / len;
            dst[i].smooth_normal[1] = sy / len;
            dst[i].smooth_normal[2] = sz / len;
        } else {
            memcpy(dst[i].smooth_normal, src[i].normal, sizeof dst[i].smooth_normal);
        }
    }
    free(table);
    return true;
}

static char *resolve_mesh_path(const TtToonRenderer *t, const char *raw_path) {
    if (raw_path == NULL || raw_path[0] == '\0') {
        return NULL;
    }
    return tt_path_resolve_asset(t->base_path, raw_path);
}

static bool upload_mesh_to_gpu(TtToonRenderer *t, const char *resolved_path, const TtMeshData *data,
                               TtToonGpuMesh *out, char *err, size_t err_size) {
    memset(out, 0, sizeof *out);
    size_t path_len = strlen(resolved_path);
    out->path = malloc(path_len + 1u);
    if (out->path == NULL) {
        set_err(err, err_size, "out of memory caching mesh path");
        return false;
    }
    memcpy(out->path, resolved_path, path_len + 1u);
    memcpy(out->bounds_min, data->bounds_min, sizeof out->bounds_min);
    memcpy(out->bounds_max, data->bounds_max, sizeof out->bounds_max);
    memcpy(out->bounds_center, data->bounds_center, sizeof out->bounds_center);
    out->bounds_radius = data->bounds_radius;

    if (data->texture_count > 0u) {
        out->textures = calloc(data->texture_count, sizeof *out->textures);
        if (out->textures == NULL) {
            release_gpu_mesh(out);
            set_err(err, err_size, "out of memory allocating GPU textures");
            return false;
        }
        out->texture_count = data->texture_count;
        for (uint32_t i = 0; i < data->texture_count; ++i) {
            const TtTextureData *td = &data->textures[i];
            if (td->width == 0u || td->height == 0u || td->pixels == NULL) {
                continue;
            }
            WGPUTextureDescriptor desc = WGPU_TEXTURE_DESCRIPTOR_INIT;
            desc.label = tt_gpu_string_view("gltf base color");
            desc.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
            desc.dimension = WGPUTextureDimension_2D;
            desc.size.width = td->width;
            desc.size.height = td->height;
            desc.size.depthOrArrayLayers = 1u;
            desc.format = WGPUTextureFormat_RGBA8UnormSrgb;
            desc.mipLevelCount = 1u;
            desc.sampleCount = 1u;
            WGPUTexture tex = wgpuDeviceCreateTexture(t->device, &desc);
            if (tex == NULL) {
                release_gpu_mesh(out);
                set_err(err, err_size, "could not create glTF GPU texture");
                return false;
            }
            WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
            dst.texture = tex;
            WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
            layout.bytesPerRow = td->width * 4u;
            layout.rowsPerImage = td->height;
            WGPUExtent3D extent = {td->width, td->height, 1u};
            wgpuQueueWriteTexture(t->queue, &dst, td->pixels,
                                  (size_t)td->width * td->height * 4u, &layout, &extent);
            WGPUTextureView view = wgpuTextureCreateView(tex, NULL);
            WGPUBindGroup bg =
                view != NULL ? create_material_bind_group(t, view, "gltf material bind group")
                             : NULL;
            out->textures[i].texture = tex;
            out->textures[i].view = view;
            out->textures[i].bind_group = bg;
            if (view == NULL || bg == NULL) {
                release_gpu_mesh(out);
                set_err(err, err_size, "could not create glTF texture bind group");
                return false;
            }
        }
    }

    if (data->primitive_count > 0u) {
        out->primitives = calloc(data->primitive_count, sizeof *out->primitives);
        if (out->primitives == NULL) {
            release_gpu_mesh(out);
            set_err(err, err_size, "out of memory allocating GPU primitives");
            return false;
        }
        out->primitive_count = data->primitive_count;
        for (uint32_t i = 0; i < data->primitive_count; ++i) {
            const TtPrimitive *p = &data->primitives[i];
            TtToonGpuPrimitive *gp = &out->primitives[i];
            memcpy(gp->base_color_factor, p->base_color_factor, sizeof gp->base_color_factor);
            gp->base_color_texture = p->base_color_texture;
            gp->double_sided = p->double_sided;
            gp->index_count = p->index_count;
            if (p->vertex_count == 0u || p->index_count == 0u) {
                continue;
            }
            ToonGpuVertex *verts = malloc((size_t)p->vertex_count * sizeof *verts);
            if (verts == NULL || !build_gpu_vertices(p->vertices, p->vertex_count, verts)) {
                free(verts);
                release_gpu_mesh(out);
                set_err(err, err_size, "out of memory building smooth normals");
                return false;
            }
            uint64_t vbytes = (uint64_t)p->vertex_count * sizeof *verts;
            uint64_t ibytes = (uint64_t)p->index_count * sizeof(uint32_t);
            gp->vertex_buffer = create_gpu_buffer(t->device, "gltf vertices",
                                                  WGPUBufferUsage_Vertex | WGPUBufferUsage_CopyDst,
                                                  vbytes);
            gp->index_buffer = create_gpu_buffer(t->device, "gltf indices",
                                                 WGPUBufferUsage_Index | WGPUBufferUsage_CopyDst,
                                                 ibytes);
            if (gp->vertex_buffer == NULL || gp->index_buffer == NULL) {
                free(verts);
                release_gpu_mesh(out);
                set_err(err, err_size, "could not create glTF GPU buffers");
                return false;
            }
            wgpuQueueWriteBuffer(t->queue, gp->vertex_buffer, 0u, verts, (size_t)vbytes);
            wgpuQueueWriteBuffer(t->queue, gp->index_buffer, 0u, p->indices, (size_t)ibytes);
            free(verts);
        }
    }
    return true;
}

static bool mesh_failed_before(const TtToonRenderer *t, const char *resolved) {
    for (size_t i = 0; i < t->failed_mesh_count; ++i) {
        if (strcmp(t->failed_mesh_paths[i], resolved) == 0) {
            return true;
        }
    }
    return false;
}

static void remember_failed_mesh(TtToonRenderer *t, char *resolved) {
    if (t->failed_mesh_count == t->failed_mesh_capacity) {
        size_t next = t->failed_mesh_capacity == 0u ? 4u : t->failed_mesh_capacity * 2u;
        char **grown = realloc(t->failed_mesh_paths, next * sizeof *grown);
        if (grown == NULL) {
            free(resolved);
            return;
        }
        t->failed_mesh_paths = grown;
        t->failed_mesh_capacity = next;
    }
    t->failed_mesh_paths[t->failed_mesh_count] = resolved;
    t->failed_mesh_count += 1u;
}

typedef enum ToonMeshLookup {
    TOON_MESH_READY,
    TOON_MESH_SKIPPED,
    TOON_MESH_ERROR
} ToonMeshLookup;

static ToonMeshLookup load_mesh_into_cache(TtToonRenderer *t, char *resolved,
                                           uint32_t *out_index, char *err, size_t err_size) {
    TtMeshData data;
    memset(&data, 0, sizeof data);
    if (!tt_mesh_load(resolved, &data, err, err_size)) {
        return TOON_MESH_ERROR;
    }
    if (t->mesh_cache_count == t->mesh_cache_capacity) {
        size_t next = t->mesh_cache_capacity == 0u ? 8u : t->mesh_cache_capacity * 2u;
        TtToonGpuMesh *grown = realloc(t->mesh_cache, next * sizeof *grown);
        if (grown == NULL) {
            tt_mesh_free(&data);
            set_err(err, err_size, "out of memory growing GPU mesh cache");
            return TOON_MESH_ERROR;
        }
        t->mesh_cache = grown;
        t->mesh_cache_capacity = next;
    }
    TtToonGpuMesh *slot = &t->mesh_cache[t->mesh_cache_count];
    bool ok = upload_mesh_to_gpu(t, resolved, &data, slot, err, err_size);
    tt_mesh_free(&data);
    if (!ok) {
        return TOON_MESH_ERROR;
    }
    *out_index = (uint32_t)t->mesh_cache_count;
    t->mesh_cache_count += 1u;
    return TOON_MESH_READY;
}

static ToonMeshLookup get_or_load_mesh(TtToonRenderer *t, const char *raw_path,
                                       uint32_t *out_index, char *err, size_t err_size) {
    char *resolved = resolve_mesh_path(t, raw_path);
    if (resolved == NULL) {
        set_err(err, err_size, "mesh component has an empty path");
        return TOON_MESH_ERROR;
    }
    for (size_t i = 0; i < t->mesh_cache_count; ++i) {
        if (strcmp(t->mesh_cache[i].path, resolved) == 0) {
            free(resolved);
            *out_index = (uint32_t)i;
            return TOON_MESH_READY;
        }
    }
    if (mesh_failed_before(t, resolved)) {
        free(resolved);
        return TOON_MESH_SKIPPED;
    }
    ToonMeshLookup result = load_mesh_into_cache(t, resolved, out_index, err, err_size);
    if (result == TOON_MESH_ERROR && t->skip_failed_meshes) {
        fprintf(stderr, "%s\n", err);
        remember_failed_mesh(t, resolved);
        return TOON_MESH_SKIPPED;
    }
    free(resolved);
    return result;
}

static void transform_of(TtWorld *world, TtComponentId transform_id, TtEntity entity,
                         TtTransform *out) {
    const TtTransform *tr =
        transform_id != TT_COMPONENT_INVALID ? tt_component_get(world, entity, transform_id)
                                             : NULL;
    *out = tr != NULL ? *tr : tt_transform_identity();
}

static void quat_to_mat4(const float xyzw[4], mat4 out) {
    versor q = {xyzw[0], xyzw[1], xyzw[2], xyzw[3]};
    glm_quat_normalize(q);
    glm_quat_mat4(q, out);
}

static void compute_view_proj(const TtTransform *eye, const TtCamera *lens, float aspect,
                              float out[16]) {
    mat4 rot;
    quat_to_mat4(eye->rotation_xyzw, rot);
    mat4 inv_rot;
    glm_mat4_transpose_to(rot, inv_rot);
    vec3 back = {-eye->position[0], -eye->position[1], -eye->position[2]};
    mat4 trans;
    glm_translate_make(trans, back);
    mat4 view;
    glm_mat4_mul(inv_rot, trans, view);
    mat4 proj;
    glm_perspective_rh_zo(lens->fov_radians, aspect, lens->near_plane, lens->far_plane, proj);
    mat4 vp;
    glm_mat4_mul(proj, view, vp);
    memcpy(out, vp, 16u * sizeof(float));
}

static bool is_mirrored(const TtTransform *tr) {
    return tr->scale[0] * tr->scale[1] * tr->scale[2] < 0.0f;
}

static bool build_model_normal(const TtTransform *tr, mat4 out_model, mat4 out_normal) {
    const float *s = tr->scale;
    if (s[0] == 0.0f || s[1] == 0.0f || s[2] == 0.0f || !isfinite(s[0]) || !isfinite(s[1]) ||
        !isfinite(s[2])) {
        return false;
    }
    mat4 rot;
    quat_to_mat4(tr->rotation_xyzw, rot);
    vec3 pos = {tr->position[0], tr->position[1], tr->position[2]};
    vec3 scale = {s[0], s[1], s[2]};
    vec3 inv_scale = {1.0f / s[0], 1.0f / s[1], 1.0f / s[2]};
    glm_translate_make(out_model, pos);
    glm_mat4_mul(out_model, rot, out_model);
    glm_scale(out_model, scale);
    glm_mat4_copy(rot, out_normal);
    glm_scale(out_normal, inv_scale);
    return true;
}

static void transform_aabb(mat4 model, const float lmin[3], const float lmax[3], float wmin[3],
                           float wmax[3]) {
    wmin[0] = 1e30f;
    wmin[1] = 1e30f;
    wmin[2] = 1e30f;
    wmax[0] = -1e30f;
    wmax[1] = -1e30f;
    wmax[2] = -1e30f;
    for (int i = 0; i < 8; ++i) {
        vec4 c = {
            (i & 1) ? lmax[0] : lmin[0],
            (i & 2) ? lmax[1] : lmin[1],
            (i & 4) ? lmax[2] : lmin[2],
            1.0f,
        };
        vec4 w;
        glm_mat4_mulv(model, c, w);
        for (int k = 0; k < 3; ++k) {
            if (w[k] < wmin[k]) {
                wmin[k] = w[k];
            }
            if (w[k] > wmax[k]) {
                wmax[k] = w[k];
            }
        }
    }
}

static void compute_light_view_proj(const float light_dir[3], bool has_casters,
                                    const float caster_min[3], const float caster_max[3],
                                    float out[16]) {
    vec3 center = {0.0f, 0.0f, 0.0f};
    float radius = 6.0f;
    if (has_casters) {
        for (int k = 0; k < 3; ++k) {
            center[k] = 0.5f * (caster_min[k] + caster_max[k]);
        }
        float dx = caster_max[0] - caster_min[0];
        float dy = caster_max[1] - caster_min[1];
        float dz = caster_max[2] - caster_min[2];
        float half_diag = 0.5f * sqrtf(dx * dx + dy * dy + dz * dz);
        radius = half_diag + 2.0f;
        if (radius < 3.0f) {
            radius = 3.0f;
        }
    }
    vec3 ldir = {light_dir[0], light_dir[1], light_dir[2]};
    float len = sqrtf(ldir[0] * ldir[0] + ldir[1] * ldir[1] + ldir[2] * ldir[2]);
    if (len > 1e-6f) {
        ldir[0] /= len;
        ldir[1] /= len;
        ldir[2] /= len;
    } else {
        ldir[0] = -0.45f;
        ldir[1] = 0.80f;
        ldir[2] = 0.40f;
        glm_vec3_normalize(ldir);
    }
    vec3 light_pos = {
        center[0] + ldir[0] * radius * 2.5f,
        center[1] + ldir[1] * radius * 2.5f,
        center[2] + ldir[2] * radius * 2.5f,
    };
    vec3 up = {0.0f, 1.0f, 0.0f};
    if (fabsf(ldir[1]) > 0.95f) {
        up[0] = 0.0f;
        up[1] = 0.0f;
        up[2] = 1.0f;
    }
    mat4 view;
    glm_lookat(light_pos, center, up, view);
    mat4 proj;
    glm_ortho_rh_zo(-radius, radius, -radius, radius, 0.1f, radius * 6.0f, proj);
    mat4 lvp;
    glm_mat4_mul(proj, view, lvp);
    memcpy(out, lvp, 16u * sizeof(float));
}

static WGPUColor toon_clear_color(const TtToonRenderer *t) {
    const float *bg = t->style.background;
    WGPUColor color = {clamp01(bg[0]), clamp01(bg[1]), clamp01(bg[2]), 1.0};
    if (!t->shader_encodes_srgb) {
        color.r = srgb_to_linear(bg[0]);
        color.g = srgb_to_linear(bg[1]);
        color.b = srgb_to_linear(bg[2]);
    }
    return color;
}

static bool push_draw_item(ToonDrawItem **items, uint32_t *count, uint32_t *cap,
                           const ToonDrawItem *item) {
    if (*count == *cap) {
        uint32_t next = *cap == 0u ? TOON_MIN_OBJECTS : (*cap * 2u);
        ToonDrawItem *grown = realloc(*items, (size_t)next * sizeof *grown);
        if (grown == NULL) {
            return false;
        }
        *items = grown;
        *cap = next;
    }
    (*items)[(*count)++] = *item;
    return true;
}

bool tt_toon_renderer_encode(TtToonRenderer *t, WGPUCommandEncoder encoder,
                             WGPUTextureView color_target, WGPUTextureView depth_target,
                             uint32_t width, uint32_t height, TtWorld *world,
                             const TtTransform *eye, const TtCamera *lens,
                             uint32_t *out_object_count, char *err, size_t err_size) {
    TtComponentId transform_id = tt_component_find(world, TT_TRANSFORM_COMPONENT);
    TtComponentId shape_id = tt_component_find(world, TT_SHAPE_COMPONENT);
    TtComponentId mesh_id = tt_component_find(world, TT_MESH_COMPONENT);

    ToonDrawItem *items = NULL;
    uint32_t item_count = 0u;
    uint32_t item_cap = 0u;
    uint32_t blob_count = 0u;
    float blobs[TOON_MAX_BLOBS][4];
    bool has_casters = false;
    float caster_min[3] = {1e30f, 1e30f, 1e30f};
    float caster_max[3] = {-1e30f, -1e30f, -1e30f};
    uint32_t entity_drawn = 0u;

    if (shape_id != TT_COMPONENT_INVALID) {
        TtQuery q = tt_query_begin(world, &shape_id, 1u);
        while (tt_query_next(&q)) {
            const TtShape *shape = tt_query_term(&q, 0u);
            TtTransform tr;
            transform_of(world, transform_id, q.entity, &tr);
            mat4 model;
            mat4 normal;
            if (!build_model_normal(&tr, model, normal)) {
                continue;
            }
            TtShapeKind kind = tt_shape_kind(shape);
            bool is_plane = kind == TT_SHAPE_PLANE;
            bool cast_shadow = !is_plane;
            int32_t self_blob = -1;
            if (cast_shadow) {
                static const float lmin[3] = {-0.5f, -0.5f, -0.5f};
                static const float lmax[3] = {0.5f, 0.5f, 0.5f};
                float wmin[3];
                float wmax[3];
                transform_aabb(model, lmin, lmax, wmin, wmax);
                for (int k = 0; k < 3; ++k) {
                    if (wmin[k] < caster_min[k]) {
                        caster_min[k] = wmin[k];
                    }
                    if (wmax[k] > caster_max[k]) {
                        caster_max[k] = wmax[k];
                    }
                }
                has_casters = true;
                if (blob_count < TOON_MAX_BLOBS) {
                    float dx = wmax[0] - wmin[0];
                    float dz = wmax[2] - wmin[2];
                    float rad = 0.55f * (dx > dz ? dx : dz) * t->style.shadow.blob_radius_scale;
                    blobs[blob_count][0] = 0.5f * (wmin[0] + wmax[0]);
                    blobs[blob_count][1] = wmin[1];
                    blobs[blob_count][2] = 0.5f * (wmin[2] + wmax[2]);
                    blobs[blob_count][3] = rad > 0.05f ? rad : 0.05f;
                    self_blob = (int32_t)blob_count;
                    blob_count += 1u;
                }
            }
            if (!ensure_object_capacity(t, item_count + 1u, err, err_size)) {
                free(items);
                return false;
            }
            ToonObjectUniforms obj;
            memset(&obj, 0, sizeof obj);
            memcpy(obj.model, model, sizeof obj.model);
            memcpy(obj.normal, normal, sizeof obj.normal);
            for (int k = 0; k < 3; ++k) {
                obj.color[k] = srgb_to_linear(shape->color[k]);
            }
            obj.color[3] = 1.0f;
            obj.flags[0] = 1.0f;
            obj.flags[1] = is_plane ? 0.0f : 1.0f;
            obj.flags[2] = (float)self_blob;
            obj.flags[3] = 1.0f;
            memcpy(t->object_staging + (size_t)item_count * t->object_stride, &obj, sizeof obj);

            ToonDrawItem item;
            memset(&item, 0, sizeof item);
            item.uniform_index = item_count;
            item.is_builtin = true;
            item.builtin_kind = (uint32_t)kind;
            item.cast_shadow = cast_shadow;
            item.outline = !is_plane;
            item.double_sided = is_plane;
            item.mirrored = is_mirrored(&tr);
            if (!push_draw_item(&items, &item_count, &item_cap, &item)) {
                free(items);
                set_err(err, err_size, "out of memory collecting draw items");
                return false;
            }
            entity_drawn += 1u;
        }
    }

    if (mesh_id != TT_COMPONENT_INVALID) {
        TtQuery q = tt_query_begin(world, &mesh_id, 1u);
        while (tt_query_next(&q)) {
            const TtMeshComp *mc = tt_query_term(&q, 0u);
            if (mc->path[0] == '\0') {
                continue;
            }
            TtTransform tr;
            transform_of(world, transform_id, q.entity, &tr);
            mat4 model;
            mat4 normal;
            if (!build_model_normal(&tr, model, normal)) {
                continue;
            }
            uint32_t mesh_index = 0u;
            ToonMeshLookup lookup = get_or_load_mesh(t, mc->path, &mesh_index, err, err_size);
            if (lookup == TOON_MESH_ERROR) {
                free(items);
                return false;
            }
            if (lookup == TOON_MESH_SKIPPED) {
                continue;
            }
            const TtToonGpuMesh *gpu_mesh = &t->mesh_cache[mesh_index];
            int32_t self_blob = -1;
            if (mc->cast_shadow) {
                float wmin[3];
                float wmax[3];
                transform_aabb(model, gpu_mesh->bounds_min, gpu_mesh->bounds_max, wmin, wmax);
                for (int k = 0; k < 3; ++k) {
                    if (wmin[k] < caster_min[k]) {
                        caster_min[k] = wmin[k];
                    }
                    if (wmax[k] > caster_max[k]) {
                        caster_max[k] = wmax[k];
                    }
                }
                has_casters = true;
                if (blob_count < TOON_MAX_BLOBS) {
                    float dx = wmax[0] - wmin[0];
                    float dz = wmax[2] - wmin[2];
                    float rad = 0.55f * (dx > dz ? dx : dz) * t->style.shadow.blob_radius_scale;
                    blobs[blob_count][0] = 0.5f * (wmin[0] + wmax[0]);
                    blobs[blob_count][1] = wmin[1];
                    blobs[blob_count][2] = 0.5f * (wmin[2] + wmax[2]);
                    blobs[blob_count][3] = rad > 0.05f ? rad : 0.05f;
                    self_blob = (int32_t)blob_count;
                    blob_count += 1u;
                }
            }

            float tint_lin[3] = {
                srgb_to_linear(mc->color[0]),
                srgb_to_linear(mc->color[1]),
                srgb_to_linear(mc->color[2]),
            };
            if (mc->palette_color[0] != '\0') {
                float pal_srgb[3];
                if (tt_style_resolve_palette(&t->style, mc->palette_color, pal_srgb)) {
                    tint_lin[0] *= srgb_to_linear(pal_srgb[0]);
                    tint_lin[1] *= srgb_to_linear(pal_srgb[1]);
                    tint_lin[2] *= srgb_to_linear(pal_srgb[2]);
                }
            }

            for (uint32_t p = 0; p < gpu_mesh->primitive_count; ++p) {
                const TtToonGpuPrimitive *gp = &gpu_mesh->primitives[p];
                if (gp->index_count == 0u || gp->vertex_buffer == NULL ||
                    gp->index_buffer == NULL) {
                    continue;
                }
                if (!ensure_object_capacity(t, item_count + 1u, err, err_size)) {
                    free(items);
                    return false;
                }
                ToonObjectUniforms obj;
                memset(&obj, 0, sizeof obj);
                memcpy(obj.model, model, sizeof obj.model);
                memcpy(obj.normal, normal, sizeof obj.normal);
                obj.color[0] = tint_lin[0] * gp->base_color_factor[0];
                obj.color[1] = tint_lin[1] * gp->base_color_factor[1];
                obj.color[2] = tint_lin[2] * gp->base_color_factor[2];
                obj.color[3] = gp->base_color_factor[3];
                obj.flags[0] = mc->receive_shadow ? 1.0f : 0.0f;
                obj.flags[1] = mc->outline ? 1.0f : 0.0f;
                obj.flags[2] = (float)self_blob;
                obj.flags[3] = 1.0f;
                memcpy(t->object_staging + (size_t)item_count * t->object_stride, &obj,
                       sizeof obj);

                ToonDrawItem item;
                memset(&item, 0, sizeof item);
                item.uniform_index = item_count;
                item.is_builtin = false;
                item.mesh_index = mesh_index;
                item.primitive_index = p;
                item.cast_shadow = mc->cast_shadow;
                item.outline = mc->outline;
                item.double_sided = gp->double_sided;
                item.mirrored = is_mirrored(&tr);
                if (!push_draw_item(&items, &item_count, &item_cap, &item)) {
                    free(items);
                    set_err(err, err_size, "out of memory collecting mesh draw items");
                    return false;
                }
            }
            entity_drawn += 1u;
        }
    }

    ToonFrameUniforms frame;
    memset(&frame, 0, sizeof frame);
    compute_view_proj(eye, lens, (float)width / (float)height, frame.view_proj);
    compute_light_view_proj(t->style.light.direction, has_casters, caster_min, caster_max,
                            frame.light_view_proj);
    frame.camera_pos[0] = eye->position[0];
    frame.camera_pos[1] = eye->position[1];
    frame.camera_pos[2] = eye->position[2];
    frame.camera_pos[3] = 1.0f;

    float ldx = t->style.light.direction[0];
    float ldy = t->style.light.direction[1];
    float ldz = t->style.light.direction[2];
    float llen = sqrtf(ldx * ldx + ldy * ldy + ldz * ldz);
    if (llen > 1e-6f) {
        frame.light_dir[0] = ldx / llen;
        frame.light_dir[1] = ldy / llen;
        frame.light_dir[2] = ldz / llen;
    } else {
        frame.light_dir[0] = -0.45f;
        frame.light_dir[1] = 0.80f;
        frame.light_dir[2] = 0.40f;
    }
    for (int k = 0; k < 3; ++k) {
        frame.light_color[k] = srgb_to_linear(t->style.light.color[k]);
        frame.ambient_color[k] = srgb_to_linear(t->style.light.ambient[k]);
        frame.shadow_tint[k] = srgb_to_linear(t->style.light.shadow_tint[k]);
        frame.rim_color[k] = srgb_to_linear(t->style.rim.color[k]);
        frame.outline_color[k] = srgb_to_linear(t->style.outline.color[k]);
    }
    frame.rim_color[3] = t->style.rim.strength > 0.0f ? t->style.rim.strength : 0.0f;
    frame.outline_color[3] = t->style.outline.width > 0.0f ? t->style.outline.width : 0.0f;

    frame.params[0] = t->shader_encodes_srgb ? 1.0f : 0.0f;
    frame.params[1] = t->style.rim.power > 0.1f ? t->style.rim.power : 3.0f;
    frame.params[2] = (float)(t->ramp_width >= 2u ? t->ramp_width : 2u);
    frame.params[3] = t->ramp_filter == TT_RAMP_LINEAR ? 1.0f : 0.0f;

    bool use_map = t->style.shadow.mode == TT_SHADOW_MAP || t->style.shadow.mode == TT_SHADOW_BOTH;
    bool use_blob =
        t->style.shadow.mode == TT_SHADOW_BLOB || t->style.shadow.mode == TT_SHADOW_BOTH;
    frame.shadow_params[0] = clamp01(t->style.shadow.map_strength);
    frame.shadow_params[1] = t->style.shadow.map_bias >= 0.0f ? t->style.shadow.map_bias : 0.002f;
    frame.shadow_params[2] = t->shadow_resolution > 0u ? (1.0f / (float)t->shadow_resolution) : 0.001f;
    frame.shadow_params[3] = use_map ? 1.0f : 0.0f;

    frame.blob_params[0] = clamp01(t->style.shadow.blob_strength);
    frame.blob_params[1] = clamp01(t->style.shadow.blob_softness);
    frame.blob_params[2] = use_blob ? 1.0f : 0.0f;
    frame.blob_params[3] = 0.0f;

    frame.blob_count[0] = blob_count;
    if (blob_count > 0u) {
        memcpy(frame.blobs, blobs, (size_t)blob_count * sizeof blobs[0]);
    }

    wgpuQueueWriteBuffer(t->queue, t->frame_buffer, 0u, &frame, sizeof frame);
    if (item_count > 0u) {
        wgpuQueueWriteBuffer(t->queue, t->object_buffer, 0u, t->object_staging,
                             (size_t)item_count * t->object_stride);
    }

    if (use_map) {
        ToonShadowFrameUniforms sframe;
        memcpy(sframe.light_view_proj, frame.light_view_proj, sizeof sframe.light_view_proj);
        wgpuQueueWriteBuffer(t->queue, t->shadow_frame_buffer, 0u, &sframe, sizeof sframe);

        WGPURenderPassDepthStencilAttachment sdepth = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
        sdepth.view = t->shadow_view;
        sdepth.depthLoadOp = WGPULoadOp_Clear;
        sdepth.depthStoreOp = WGPUStoreOp_Store;
        sdepth.depthClearValue = 1.0f;

        WGPURenderPassDescriptor spass_desc = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
        spass_desc.label = tt_gpu_string_view("toon shadow pass");
        spass_desc.colorAttachmentCount = 0u;
        spass_desc.depthStencilAttachment = &sdepth;

        WGPURenderPassEncoder spass = wgpuCommandEncoderBeginRenderPass(encoder, &spass_desc);
        wgpuRenderPassEncoderSetPipeline(spass, t->shadow_pipeline);
        wgpuRenderPassEncoderSetBindGroup(spass, 0u, t->shadow_frame_bind_group, 0u, NULL);
        for (uint32_t i = 0; i < item_count; ++i) {
            const ToonDrawItem *it = &items[i];
            if (!it->cast_shadow) {
                continue;
            }
            uint32_t offset = it->uniform_index * t->object_stride;
            wgpuRenderPassEncoderSetBindGroup(spass, 1u, t->object_bind_group, 1u, &offset);
            if (it->is_builtin) {
                const TtToonBuiltinMesh *bm = &t->builtin_meshes[it->builtin_kind];
                wgpuRenderPassEncoderSetVertexBuffer(spass, 0u, t->builtin_vb, 0u, WGPU_WHOLE_SIZE);
                wgpuRenderPassEncoderSetIndexBuffer(spass, t->builtin_ib, WGPUIndexFormat_Uint32,
                                                    0u, WGPU_WHOLE_SIZE);
                wgpuRenderPassEncoderDrawIndexed(spass, bm->index_count, 1u, bm->first_index,
                                                 bm->base_vertex, 0u);
            } else {
                const TtToonGpuPrimitive *gp =
                    &t->mesh_cache[it->mesh_index].primitives[it->primitive_index];
                wgpuRenderPassEncoderSetVertexBuffer(spass, 0u, gp->vertex_buffer, 0u,
                                                     WGPU_WHOLE_SIZE);
                wgpuRenderPassEncoderSetIndexBuffer(spass, gp->index_buffer, WGPUIndexFormat_Uint32,
                                                    0u, WGPU_WHOLE_SIZE);
                wgpuRenderPassEncoderDrawIndexed(spass, gp->index_count, 1u, 0u, 0, 0u);
            }
        }
        wgpuRenderPassEncoderEnd(spass);
        wgpuRenderPassEncoderRelease(spass);
    }

    WGPURenderPassColorAttachment color = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    color.view = color_target;
    color.loadOp = WGPULoadOp_Clear;
    color.storeOp = WGPUStoreOp_Store;
    color.clearValue = toon_clear_color(t);

    WGPURenderPassDepthStencilAttachment depth = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
    depth.view = depth_target;
    depth.depthLoadOp = WGPULoadOp_Clear;
    depth.depthStoreOp = WGPUStoreOp_Discard;
    depth.depthClearValue = 1.0f;

    WGPURenderPassDescriptor pass_desc = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    pass_desc.label = tt_gpu_string_view("toon main pass");
    pass_desc.colorAttachmentCount = 1u;
    pass_desc.colorAttachments = &color;
    pass_desc.depthStencilAttachment = &depth;

    WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(encoder, &pass_desc);
    wgpuRenderPassEncoderSetBindGroup(pass, 0u, t->frame_bind_group, 0u, NULL);

    for (uint32_t i = 0; i < item_count; ++i) {
        const ToonDrawItem *it = &items[i];
        uint32_t offset = it->uniform_index * t->object_stride;
        WGPURenderPipeline pipeline = t->toon_pipeline;
        if (it->double_sided) {
            pipeline = t->toon_double_sided_pipeline;
        } else if (it->mirrored) {
            pipeline = t->toon_mirrored_pipeline;
        }
        wgpuRenderPassEncoderSetPipeline(pass, pipeline);
        wgpuRenderPassEncoderSetBindGroup(pass, 1u, t->object_bind_group, 1u, &offset);
        if (it->is_builtin) {
            const TtToonBuiltinMesh *bm = &t->builtin_meshes[it->builtin_kind];
            wgpuRenderPassEncoderSetBindGroup(pass, 2u, t->white_material_bind_group, 0u, NULL);
            wgpuRenderPassEncoderSetVertexBuffer(pass, 0u, t->builtin_vb, 0u, WGPU_WHOLE_SIZE);
            wgpuRenderPassEncoderSetIndexBuffer(pass, t->builtin_ib, WGPUIndexFormat_Uint32, 0u,
                                                WGPU_WHOLE_SIZE);
            wgpuRenderPassEncoderDrawIndexed(pass, bm->index_count, 1u, bm->first_index,
                                             bm->base_vertex, 0u);
        } else {
            const TtToonGpuMesh *mesh = &t->mesh_cache[it->mesh_index];
            const TtToonGpuPrimitive *gp = &mesh->primitives[it->primitive_index];
            WGPUBindGroup mat_bg = t->white_material_bind_group;
            if (gp->base_color_texture >= 0 &&
                (uint32_t)gp->base_color_texture < mesh->texture_count &&
                mesh->textures[gp->base_color_texture].bind_group != NULL) {
                mat_bg = mesh->textures[gp->base_color_texture].bind_group;
            }
            wgpuRenderPassEncoderSetBindGroup(pass, 2u, mat_bg, 0u, NULL);
            wgpuRenderPassEncoderSetVertexBuffer(pass, 0u, gp->vertex_buffer, 0u, WGPU_WHOLE_SIZE);
            wgpuRenderPassEncoderSetIndexBuffer(pass, gp->index_buffer, WGPUIndexFormat_Uint32, 0u,
                                                WGPU_WHOLE_SIZE);
            wgpuRenderPassEncoderDrawIndexed(pass, gp->index_count, 1u, 0u, 0, 0u);
        }
    }

    if (t->style.outline.enabled && t->style.outline.width > 0.0f) {
        for (uint32_t i = 0; i < item_count; ++i) {
            const ToonDrawItem *it = &items[i];
            if (!it->outline) {
                continue;
            }
            wgpuRenderPassEncoderSetPipeline(pass, it->mirrored ? t->outline_mirrored_pipeline
                                                                : t->outline_pipeline);
            uint32_t offset = it->uniform_index * t->object_stride;
            wgpuRenderPassEncoderSetBindGroup(pass, 1u, t->object_bind_group, 1u, &offset);
            if (it->is_builtin) {
                const TtToonBuiltinMesh *bm = &t->builtin_meshes[it->builtin_kind];
                wgpuRenderPassEncoderSetVertexBuffer(pass, 0u, t->builtin_vb, 0u, WGPU_WHOLE_SIZE);
                wgpuRenderPassEncoderSetIndexBuffer(pass, t->builtin_ib, WGPUIndexFormat_Uint32, 0u,
                                                    WGPU_WHOLE_SIZE);
                wgpuRenderPassEncoderDrawIndexed(pass, bm->index_count, 1u, bm->first_index,
                                                 bm->base_vertex, 0u);
            } else {
                const TtToonGpuPrimitive *gp =
                    &t->mesh_cache[it->mesh_index].primitives[it->primitive_index];
                wgpuRenderPassEncoderSetVertexBuffer(pass, 0u, gp->vertex_buffer, 0u,
                                                     WGPU_WHOLE_SIZE);
                wgpuRenderPassEncoderSetIndexBuffer(pass, gp->index_buffer, WGPUIndexFormat_Uint32,
                                                    0u, WGPU_WHOLE_SIZE);
                wgpuRenderPassEncoderDrawIndexed(pass, gp->index_count, 1u, 0u, 0, 0u);
            }
        }
    }

    wgpuRenderPassEncoderEnd(pass);
    wgpuRenderPassEncoderRelease(pass);
    free(items);
    if (out_object_count != NULL) {
        *out_object_count = entity_drawn;
    }
    return true;
}

void tt_toon_renderer_release(TtToonRenderer *t) {
    tt_toon_renderer_clear_cache(t);
    free(t->mesh_cache);
    free(t->failed_mesh_paths);
    if (t->white_material_bind_group != NULL) {
        wgpuBindGroupRelease(t->white_material_bind_group);
    }
    if (t->material_sampler != NULL) {
        wgpuSamplerRelease(t->material_sampler);
    }
    if (t->white_view != NULL) {
        wgpuTextureViewRelease(t->white_view);
    }
    if (t->white_texture != NULL) {
        wgpuTextureRelease(t->white_texture);
    }
    if (t->shadow_sampler != NULL) {
        wgpuSamplerRelease(t->shadow_sampler);
    }
    if (t->shadow_view != NULL) {
        wgpuTextureViewRelease(t->shadow_view);
    }
    if (t->shadow_texture != NULL) {
        wgpuTextureRelease(t->shadow_texture);
    }
    if (t->ramp_view != NULL) {
        wgpuTextureViewRelease(t->ramp_view);
    }
    if (t->ramp_texture != NULL) {
        wgpuTextureRelease(t->ramp_texture);
    }
    if (t->ramp_sampler_linear != NULL) {
        wgpuSamplerRelease(t->ramp_sampler_linear);
    }
    if (t->ramp_sampler_nearest != NULL) {
        wgpuSamplerRelease(t->ramp_sampler_nearest);
    }
    if (t->shadow_frame_bind_group != NULL) {
        wgpuBindGroupRelease(t->shadow_frame_bind_group);
    }
    if (t->object_bind_group != NULL) {
        wgpuBindGroupRelease(t->object_bind_group);
    }
    if (t->frame_bind_group != NULL) {
        wgpuBindGroupRelease(t->frame_bind_group);
    }
    if (t->object_buffer != NULL) {
        wgpuBufferRelease(t->object_buffer);
    }
    if (t->shadow_frame_buffer != NULL) {
        wgpuBufferRelease(t->shadow_frame_buffer);
    }
    if (t->frame_buffer != NULL) {
        wgpuBufferRelease(t->frame_buffer);
    }
    if (t->builtin_ib != NULL) {
        wgpuBufferRelease(t->builtin_ib);
    }
    if (t->builtin_vb != NULL) {
        wgpuBufferRelease(t->builtin_vb);
    }
    if (t->shadow_pipeline != NULL) {
        wgpuRenderPipelineRelease(t->shadow_pipeline);
    }
    if (t->outline_mirrored_pipeline != NULL) {
        wgpuRenderPipelineRelease(t->outline_mirrored_pipeline);
    }
    if (t->toon_mirrored_pipeline != NULL) {
        wgpuRenderPipelineRelease(t->toon_mirrored_pipeline);
    }
    if (t->outline_pipeline != NULL) {
        wgpuRenderPipelineRelease(t->outline_pipeline);
    }
    if (t->toon_double_sided_pipeline != NULL) {
        wgpuRenderPipelineRelease(t->toon_double_sided_pipeline);
    }
    if (t->toon_pipeline != NULL) {
        wgpuRenderPipelineRelease(t->toon_pipeline);
    }
    if (t->shadow_frame_layout != NULL) {
        wgpuBindGroupLayoutRelease(t->shadow_frame_layout);
    }
    if (t->material_layout != NULL) {
        wgpuBindGroupLayoutRelease(t->material_layout);
    }
    if (t->object_layout != NULL) {
        wgpuBindGroupLayoutRelease(t->object_layout);
    }
    if (t->frame_layout != NULL) {
        wgpuBindGroupLayoutRelease(t->frame_layout);
    }
    free(t->object_staging);
    memset(t, 0, sizeof *t);
}
