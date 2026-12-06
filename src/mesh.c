#include "mesh.h"

#include <float.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cglm/cglm.h>

#include "fs.h"

#define CGLTF_IMPLEMENTATION
#include "cgltf.h"

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_NO_SIMD
#define STBI_MALLOC(size) malloc(size)
#define STBI_REALLOC(pointer, size) realloc(pointer, size)
#define STBI_FREE(pointer) free(pointer)
#include "stb_image.h"

#define MESH_MAX_TEXTURE_SIDE 16384

typedef struct ImageMapEntry {
    const cgltf_image *image;
    int32_t texture_index;
} ImageMapEntry;

typedef struct MeshLoader {
    const char *path;
    TtMeshData *out;
    ImageMapEntry *image_map;
    uint32_t image_map_count;
    uint32_t image_map_capacity;
    uint32_t primitive_capacity;
    uint32_t texture_capacity;
    char *err;
    size_t err_size;
} MeshLoader;

static void set_error(char *err, size_t err_size, const char *fmt, ...) {
    if (err == NULL || err_size == 0u) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, err_size, fmt, ap);
    va_end(ap);
}

static bool read_file_bytes(const char *path, char **out_data, size_t *out_len, char *err,
                            size_t err_size) {
    if (tt_fs_read_file(path, out_data, out_len, err, err_size)) {
        return true;
    }
#if defined(TATTIE_PLATFORM_WEB)
    if (path != NULL && path[0] != '/' && path[0] != '\0') {
        size_t len = strlen(path);
        char *rooted = malloc(len + 2u);
        if (rooted != NULL) {
            rooted[0] = '/';
            memcpy(rooted + 1u, path, len + 1u);
            bool ok = tt_fs_read_file(rooted, out_data, out_len, err, err_size);
            free(rooted);
            if (ok) {
                return true;
            }
        }
    }
#endif
    return false;
}

static cgltf_result mesh_cgltf_read(const struct cgltf_memory_options *memory_options,
                                    const struct cgltf_file_options *file_options, const char *path,
                                    cgltf_size *size, void **data) {
    (void)memory_options;
    (void)file_options;
    if (path == NULL || size == NULL || data == NULL) {
        return cgltf_result_invalid_options;
    }
    char *buf = NULL;
    size_t len = 0u;
    char reason[128];
    if (!read_file_bytes(path, &buf, &len, reason, sizeof reason)) {
        return cgltf_result_file_not_found;
    }
    *size = (cgltf_size)len;
    *data = buf;
    return cgltf_result_success;
}

static void mesh_cgltf_release(const struct cgltf_memory_options *memory_options,
                               const struct cgltf_file_options *file_options, void *data) {
    (void)memory_options;
    (void)file_options;
    free(data);
}

static const char *cgltf_result_string(cgltf_result result) {
    switch (result) {
    case cgltf_result_success:
        return "success";
    case cgltf_result_data_too_short:
        return "data too short";
    case cgltf_result_unknown_format:
        return "unknown format";
    case cgltf_result_invalid_json:
        return "invalid JSON";
    case cgltf_result_invalid_gltf:
        return "invalid glTF";
    case cgltf_result_invalid_options:
        return "invalid options";
    case cgltf_result_file_not_found:
        return "file not found";
    case cgltf_result_io_error:
        return "I/O error";
    case cgltf_result_out_of_memory:
        return "out of memory";
    case cgltf_result_legacy_gltf:
        return "legacy glTF 1.0 is not supported";
    default:
        return "unknown error";
    }
}

static void normalize_vec3(float v[3]) {
    float len_sq = v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
    if (len_sq > 1e-20f && isfinite(len_sq)) {
        float inv = 1.0f / sqrtf(len_sq);
        v[0] *= inv;
        v[1] *= inv;
        v[2] *= inv;
    } else {
        v[0] = 0.0f;
        v[1] = 1.0f;
        v[2] = 0.0f;
    }
}

static bool decode_image_bytes(const unsigned char *bytes, size_t byte_len, TtTextureData *out_tex,
                               char *err, size_t err_size) {
    if (bytes == NULL || byte_len == 0u || byte_len > (size_t)INT32_MAX) {
        set_error(err, err_size, "invalid texture image size");
        return false;
    }
    int width = 0;
    int height = 0;
    int channels = 0;
    unsigned char *pixels =
        stbi_load_from_memory((const stbi_uc *)bytes, (int)byte_len, &width, &height, &channels, 4);
    if (pixels == NULL) {
        set_error(err, err_size, "failed to decode texture image (%s)", stbi_failure_reason());
        return false;
    }
    if (width <= 0 || height <= 0 || width > MESH_MAX_TEXTURE_SIDE ||
        height > MESH_MAX_TEXTURE_SIDE) {
        free(pixels);
        set_error(err, err_size, "unsupported texture size %dx%d", width, height);
        return false;
    }
    out_tex->width = (uint32_t)width;
    out_tex->height = (uint32_t)height;
    out_tex->pixels = pixels;
    return true;
}

static bool decode_data_uri(const char *uri, unsigned char **out_bytes, size_t *out_len, char *err,
                            size_t err_size) {
    const char *comma = strchr(uri, ',');
    if (comma == NULL) {
        set_error(err, err_size, "malformed texture data URI");
        return false;
    }
    const char *meta_end = comma;
    const char *base64_tag = strstr(uri, ";base64");
    if (base64_tag == NULL || base64_tag > meta_end) {
        set_error(err, err_size, "unsupported non-base64 texture data URI");
        return false;
    }
    const char *payload = comma + 1;
    size_t payload_len = strlen(payload);
    if (payload_len == 0u) {
        set_error(err, err_size, "empty texture data URI");
        return false;
    }
    size_t padding = 0u;
    if (payload_len >= 1u && payload[payload_len - 1u] == '=') {
        padding += 1u;
    }
    if (payload_len >= 2u && payload[payload_len - 2u] == '=') {
        padding += 1u;
    }
    size_t decoded_len = (payload_len / 4u) * 3u;
    if (decoded_len < padding) {
        set_error(err, err_size, "invalid base64 texture data URI");
        return false;
    }
    decoded_len -= padding;
    if (decoded_len == 0u) {
        set_error(err, err_size, "empty decoded texture data URI");
        return false;
    }
    cgltf_options options;
    memset(&options, 0, sizeof options);
    void *decoded = NULL;
    cgltf_result res = cgltf_load_buffer_base64(&options, decoded_len, payload, &decoded);
    if (res != cgltf_result_success || decoded == NULL) {
        free(decoded);
        set_error(err, err_size, "failed to decode base64 texture data URI");
        return false;
    }
    *out_bytes = (unsigned char *)decoded;
    *out_len = decoded_len;
    return true;
}

static bool load_image_texture(MeshLoader *loader, const cgltf_image *image, int32_t *out_index) {
    *out_index = -1;
    if (image == NULL) {
        return true;
    }
    for (uint32_t i = 0u; i < loader->image_map_count; ++i) {
        if (loader->image_map[i].image == image) {
            *out_index = loader->image_map[i].texture_index;
            return true;
        }
    }

    TtTextureData tex;
    memset(&tex, 0, sizeof tex);
    bool decoded = false;

    if (image->buffer_view != NULL) {
        const uint8_t *bytes = cgltf_buffer_view_data(image->buffer_view);
        if (bytes == NULL) {
            set_error(loader->err, loader->err_size, "missing buffer view data for texture");
            return false;
        }
        decoded = decode_image_bytes(bytes, (size_t)image->buffer_view->size, &tex, loader->err,
                                     loader->err_size);
    } else if (image->uri != NULL) {
        if (strncmp(image->uri, "data:", 5u) == 0) {
            unsigned char *bytes = NULL;
            size_t byte_len = 0u;
            if (!decode_data_uri(image->uri, &bytes, &byte_len, loader->err, loader->err_size)) {
                return false;
            }
            decoded = decode_image_bytes(bytes, byte_len, &tex, loader->err, loader->err_size);
            free(bytes);
        } else {
            size_t uri_len = strlen(image->uri);
            char *uri_copy = malloc(uri_len + 1u);
            if (uri_copy == NULL) {
                set_error(loader->err, loader->err_size, "out of memory resolving texture URI");
                return false;
            }
            memcpy(uri_copy, image->uri, uri_len + 1u);
            cgltf_decode_uri(uri_copy);
            char *resolved = tt_path_resolve(loader->path, uri_copy);
            free(uri_copy);
            if (resolved == NULL) {
                set_error(loader->err, loader->err_size, "out of memory resolving texture path");
                return false;
            }
            char *file_bytes = NULL;
            size_t file_len = 0u;
            char reason[128];
            if (!read_file_bytes(resolved, &file_bytes, &file_len, reason, sizeof reason)) {
                set_error(loader->err, loader->err_size, "cannot read texture '%s': %s", resolved,
                          reason);
                free(resolved);
                return false;
            }
            free(resolved);
            decoded = decode_image_bytes((const unsigned char *)file_bytes, file_len, &tex,
                                         loader->err, loader->err_size);
            free(file_bytes);
        }
    } else {
        set_error(loader->err, loader->err_size, "glTF image has neither bufferView nor uri");
        return false;
    }

    if (!decoded) {
        return false;
    }

    if (loader->out->texture_count == loader->texture_capacity) {
        uint32_t next_cap = loader->texture_capacity == 0u ? 4u : loader->texture_capacity * 2u;
        TtTextureData *next = realloc(loader->out->textures, (size_t)next_cap * sizeof *next);
        if (next == NULL) {
            free(tex.pixels);
            set_error(loader->err, loader->err_size, "out of memory storing texture");
            return false;
        }
        loader->out->textures = next;
        loader->texture_capacity = next_cap;
    }

    if (loader->image_map_count == loader->image_map_capacity) {
        uint32_t next_cap =
            loader->image_map_capacity == 0u ? 4u : loader->image_map_capacity * 2u;
        ImageMapEntry *next = realloc(loader->image_map, (size_t)next_cap * sizeof *next);
        if (next == NULL) {
            free(tex.pixels);
            set_error(loader->err, loader->err_size, "out of memory storing texture map");
            return false;
        }
        loader->image_map = next;
        loader->image_map_capacity = next_cap;
    }

    int32_t index = (int32_t)loader->out->texture_count;
    loader->out->textures[loader->out->texture_count++] = tex;
    loader->image_map[loader->image_map_count].image = image;
    loader->image_map[loader->image_map_count].texture_index = index;
    loader->image_map_count += 1u;
    *out_index = index;
    return true;
}

static const cgltf_accessor *find_attribute(const cgltf_primitive *prim, cgltf_attribute_type type,
                                            cgltf_int index) {
    for (cgltf_size i = 0u; i < prim->attributes_count; ++i) {
        if (prim->attributes[i].type == type && prim->attributes[i].index == index) {
            return prim->attributes[i].data;
        }
    }
    return NULL;
}

static void compute_normal_matrix(mat4 world_mat, mat3 out_normal, bool *out_flip_winding) {
    mat3 upper;
    glm_mat4_pick3(world_mat, upper);
    float det = glm_mat3_det(upper);
    *out_flip_winding = det < 0.0f;
    if (fabsf(det) > 1e-12f && isfinite(det)) {
        mat3 inv;
        glm_mat3_inv(upper, inv);
        glm_mat3_transpose_to(inv, out_normal);
    } else {
        glm_mat3_copy(upper, out_normal);
    }
}

static void compute_missing_normals(TtMeshVertex *vertices, uint32_t vertex_count,
                                    const uint32_t *indices, uint32_t index_count) {
    for (uint32_t i = 0u; i < vertex_count; ++i) {
        vertices[i].normal[0] = 0.0f;
        vertices[i].normal[1] = 0.0f;
        vertices[i].normal[2] = 0.0f;
    }
    for (uint32_t t = 0u; t + 2u < index_count; t += 3u) {
        uint32_t i0 = indices[t];
        uint32_t i1 = indices[t + 1u];
        uint32_t i2 = indices[t + 2u];
        vec3 p0 = {vertices[i0].pos[0], vertices[i0].pos[1], vertices[i0].pos[2]};
        vec3 p1 = {vertices[i1].pos[0], vertices[i1].pos[1], vertices[i1].pos[2]};
        vec3 p2 = {vertices[i2].pos[0], vertices[i2].pos[1], vertices[i2].pos[2]};
        vec3 e1;
        vec3 e2;
        vec3 fn;
        glm_vec3_sub(p1, p0, e1);
        glm_vec3_sub(p2, p0, e2);
        glm_vec3_cross(e1, e2, fn);
        for (int k = 0; k < 3; ++k) {
            vertices[i0].normal[k] += fn[k];
            vertices[i1].normal[k] += fn[k];
            vertices[i2].normal[k] += fn[k];
        }
    }
    for (uint32_t i = 0u; i < vertex_count; ++i) {
        normalize_vec3(vertices[i].normal);
    }
}

static bool append_primitive(MeshLoader *loader, const cgltf_primitive *cprim, mat4 world_mat,
                             mat3 normal_mat, bool flip_winding) {
    if (cprim->type != cgltf_primitive_type_triangles) {
        return true;
    }
    const cgltf_accessor *pos_acc = find_attribute(cprim, cgltf_attribute_type_position, 0);
    if (pos_acc == NULL || pos_acc->count == 0u) {
        return true;
    }
    if (pos_acc->count > (cgltf_size)UINT32_MAX) {
        set_error(loader->err, loader->err_size, "primitive has too many vertices");
        return false;
    }
    uint32_t vertex_count = (uint32_t)pos_acc->count;

    cgltf_int uv_set = 0;
    const cgltf_image *base_image = NULL;
    float base_color[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    bool double_sided = false;

    if (cprim->material != NULL) {
        double_sided = cprim->material->double_sided != 0;
        if (cprim->material->has_pbr_metallic_roughness) {
            const cgltf_pbr_metallic_roughness *pbr = &cprim->material->pbr_metallic_roughness;
            for (int k = 0; k < 4; ++k) {
                base_color[k] = pbr->base_color_factor[k];
            }
            if (pbr->base_color_texture.texture != NULL) {
                base_image = pbr->base_color_texture.texture->image;
                uv_set = pbr->base_color_texture.texcoord;
            }
        } else if (cprim->material->has_pbr_specular_glossiness) {
            const cgltf_pbr_specular_glossiness *sg = &cprim->material->pbr_specular_glossiness;
            for (int k = 0; k < 4; ++k) {
                base_color[k] = sg->diffuse_factor[k];
            }
            if (sg->diffuse_texture.texture != NULL) {
                base_image = sg->diffuse_texture.texture->image;
                uv_set = sg->diffuse_texture.texcoord;
            }
        }
    }

    const cgltf_accessor *norm_acc = find_attribute(cprim, cgltf_attribute_type_normal, 0);
    if (norm_acc != NULL && norm_acc->count < pos_acc->count) {
        norm_acc = NULL;
    }
    const cgltf_accessor *uv_acc = find_attribute(cprim, cgltf_attribute_type_texcoord, uv_set);
    if (uv_acc == NULL && uv_set != 0) {
        uv_acc = find_attribute(cprim, cgltf_attribute_type_texcoord, 0);
    }
    if (uv_acc != NULL && uv_acc->count < pos_acc->count) {
        uv_acc = NULL;
    }

    uint32_t raw_index_count = 0u;
    if (cprim->indices != NULL) {
        if (cprim->indices->count > (cgltf_size)UINT32_MAX) {
            set_error(loader->err, loader->err_size, "primitive has too many indices");
            return false;
        }
        raw_index_count = (uint32_t)cprim->indices->count;
    } else {
        raw_index_count = vertex_count;
    }
    uint32_t index_count = (raw_index_count / 3u) * 3u;
    if (index_count == 0u) {
        return true;
    }

    TtMeshVertex *vertices = malloc((size_t)vertex_count * sizeof *vertices);
    uint32_t *indices = malloc((size_t)index_count * sizeof *indices);
    if (vertices == NULL || indices == NULL) {
        free(vertices);
        free(indices);
        set_error(loader->err, loader->err_size, "out of memory allocating primitive geometry");
        return false;
    }

    for (uint32_t i = 0u; i < vertex_count; ++i) {
        cgltf_float raw_pos[3] = {0.0f, 0.0f, 0.0f};
        cgltf_accessor_read_float(pos_acc, i, raw_pos, 3u);
        vec3 p_in = {raw_pos[0], raw_pos[1], raw_pos[2]};
        vec3 p_out;
        glm_mat4_mulv3(world_mat, p_in, 1.0f, p_out);
        vertices[i].pos[0] = isfinite(p_out[0]) ? p_out[0] : 0.0f;
        vertices[i].pos[1] = isfinite(p_out[1]) ? p_out[1] : 0.0f;
        vertices[i].pos[2] = isfinite(p_out[2]) ? p_out[2] : 0.0f;

        if (norm_acc != NULL) {
            cgltf_float raw_norm[3] = {0.0f, 1.0f, 0.0f};
            cgltf_accessor_read_float(norm_acc, i, raw_norm, 3u);
            vec3 n_in = {raw_norm[0], raw_norm[1], raw_norm[2]};
            vec3 n_out;
            glm_mat3_mulv(normal_mat, n_in, n_out);
            vertices[i].normal[0] = n_out[0];
            vertices[i].normal[1] = n_out[1];
            vertices[i].normal[2] = n_out[2];
            normalize_vec3(vertices[i].normal);
        } else {
            vertices[i].normal[0] = 0.0f;
            vertices[i].normal[1] = 1.0f;
            vertices[i].normal[2] = 0.0f;
        }

        if (uv_acc != NULL) {
            cgltf_float raw_uv[2] = {0.0f, 0.0f};
            cgltf_accessor_read_float(uv_acc, i, raw_uv, 2u);
            vertices[i].uv[0] = isfinite(raw_uv[0]) ? raw_uv[0] : 0.0f;
            vertices[i].uv[1] = isfinite(raw_uv[1]) ? raw_uv[1] : 0.0f;
        } else {
            vertices[i].uv[0] = 0.0f;
            vertices[i].uv[1] = 0.0f;
        }
    }

    if (cprim->indices != NULL) {
        for (uint32_t i = 0u; i < index_count; ++i) {
            cgltf_size idx = cgltf_accessor_read_index(cprim->indices, i);
            if (idx >= vertex_count) {
                free(vertices);
                free(indices);
                set_error(loader->err, loader->err_size,
                          "primitive index %zu out of vertex range (%u)", (size_t)idx,
                          vertex_count);
                return false;
            }
            indices[i] = (uint32_t)idx;
        }
    } else {
        for (uint32_t i = 0u; i < index_count; ++i) {
            indices[i] = i;
        }
    }

    if (flip_winding) {
        for (uint32_t t = 0u; t + 2u < index_count; t += 3u) {
            uint32_t tmp = indices[t + 1u];
            indices[t + 1u] = indices[t + 2u];
            indices[t + 2u] = tmp;
        }
    }

    if (norm_acc == NULL) {
        compute_missing_normals(vertices, vertex_count, indices, index_count);
    }

    int32_t tex_index = -1;
    if (base_image != NULL) {
        if (!load_image_texture(loader, base_image, &tex_index)) {
            free(vertices);
            free(indices);
            return false;
        }
    }

    if (loader->out->primitive_count == loader->primitive_capacity) {
        uint32_t next_cap = loader->primitive_capacity == 0u ? 8u : loader->primitive_capacity * 2u;
        TtPrimitive *next = realloc(loader->out->primitives, (size_t)next_cap * sizeof *next);
        if (next == NULL) {
            free(vertices);
            free(indices);
            set_error(loader->err, loader->err_size, "out of memory storing primitives");
            return false;
        }
        loader->out->primitives = next;
        loader->primitive_capacity = next_cap;
    }

    TtPrimitive *dst = &loader->out->primitives[loader->out->primitive_count++];
    dst->vertices = vertices;
    dst->vertex_count = vertex_count;
    dst->indices = indices;
    dst->index_count = index_count;
    for (int k = 0; k < 4; ++k) {
        dst->base_color_factor[k] = base_color[k];
    }
    dst->base_color_texture = tex_index;
    dst->double_sided = double_sided;
    return true;
}

static bool process_mesh_with_transform(MeshLoader *loader, const cgltf_mesh *mesh,
                                        mat4 world_mat) {
    mat3 normal_mat;
    bool flip_winding = false;
    compute_normal_matrix(world_mat, normal_mat, &flip_winding);
    for (cgltf_size i = 0u; i < mesh->primitives_count; ++i) {
        if (!append_primitive(loader, &mesh->primitives[i], world_mat, normal_mat, flip_winding)) {
            return false;
        }
    }
    return true;
}

static bool process_node_recursive(MeshLoader *loader, const cgltf_node *node) {
    if (node->mesh != NULL) {
        cgltf_float raw_mat[16];
        cgltf_node_transform_world(node, raw_mat);
        mat4 world_mat;
        memcpy(world_mat, raw_mat, sizeof world_mat);
        if (!process_mesh_with_transform(loader, node->mesh, world_mat)) {
            return false;
        }
    }
    for (cgltf_size i = 0u; i < node->children_count; ++i) {
        if (!process_node_recursive(loader, node->children[i])) {
            return false;
        }
    }
    return true;
}

static void compute_bounds(TtMeshData *mesh) {
    float min_v[3] = {FLT_MAX, FLT_MAX, FLT_MAX};
    float max_v[3] = {-FLT_MAX, -FLT_MAX, -FLT_MAX};
    bool has_any = false;

    for (uint32_t p = 0u; p < mesh->primitive_count; ++p) {
        const TtPrimitive *prim = &mesh->primitives[p];
        for (uint32_t i = 0u; i < prim->vertex_count; ++i) {
            const float *pos = prim->vertices[i].pos;
            for (int k = 0; k < 3; ++k) {
                if (pos[k] < min_v[k]) {
                    min_v[k] = pos[k];
                }
                if (pos[k] > max_v[k]) {
                    max_v[k] = pos[k];
                }
            }
            has_any = true;
        }
    }

    if (!has_any) {
        for (int k = 0; k < 3; ++k) {
            mesh->bounds_min[k] = 0.0f;
            mesh->bounds_max[k] = 0.0f;
            mesh->bounds_center[k] = 0.0f;
        }
        mesh->bounds_radius = 0.0f;
        return;
    }

    for (int k = 0; k < 3; ++k) {
        mesh->bounds_min[k] = min_v[k];
        mesh->bounds_max[k] = max_v[k];
        mesh->bounds_center[k] = 0.5f * (min_v[k] + max_v[k]);
    }

    float max_dist_sq = 0.0f;
    for (uint32_t p = 0u; p < mesh->primitive_count; ++p) {
        const TtPrimitive *prim = &mesh->primitives[p];
        for (uint32_t i = 0u; i < prim->vertex_count; ++i) {
            const float *pos = prim->vertices[i].pos;
            float dx = pos[0] - mesh->bounds_center[0];
            float dy = pos[1] - mesh->bounds_center[1];
            float dz = pos[2] - mesh->bounds_center[2];
            float dist_sq = dx * dx + dy * dy + dz * dz;
            if (dist_sq > max_dist_sq) {
                max_dist_sq = dist_sq;
            }
        }
    }
    mesh->bounds_radius = sqrtf(max_dist_sq);
}

void tt_mesh_free(TtMeshData *mesh) {
    if (mesh == NULL) {
        return;
    }
    for (uint32_t i = 0u; i < mesh->primitive_count; ++i) {
        free(mesh->primitives[i].vertices);
        free(mesh->primitives[i].indices);
    }
    free(mesh->primitives);
    for (uint32_t i = 0u; i < mesh->texture_count; ++i) {
        free(mesh->textures[i].pixels);
    }
    free(mesh->textures);
    memset(mesh, 0, sizeof *mesh);
}

bool tt_mesh_load(const char *path, TtMeshData *out, char *err, size_t err_size) {
    if (out == NULL) {
        set_error(err, err_size, "output mesh pointer is NULL");
        return false;
    }
    memset(out, 0, sizeof *out);
    if (path == NULL || path[0] == '\0') {
        set_error(err, err_size, "mesh path is empty");
        return false;
    }

    cgltf_options options;
    memset(&options, 0, sizeof options);
    options.file.read = mesh_cgltf_read;
    options.file.release = mesh_cgltf_release;

    cgltf_data *data = NULL;
    cgltf_result res = cgltf_parse_file(&options, path, &data);
    if (res != cgltf_result_success) {
        set_error(err, err_size, "failed to parse glTF '%s': %s", path, cgltf_result_string(res));
        return false;
    }

    res = cgltf_load_buffers(&options, data, path);
    if (res != cgltf_result_success) {
        cgltf_free(data);
        set_error(err, err_size, "failed to load glTF buffers for '%s': %s", path,
                  cgltf_result_string(res));
        return false;
    }

    res = cgltf_validate(data);
    if (res != cgltf_result_success) {
        cgltf_free(data);
        set_error(err, err_size, "invalid glTF '%s': %s", path, cgltf_result_string(res));
        return false;
    }

    MeshLoader loader;
    memset(&loader, 0, sizeof loader);
    loader.path = path;
    loader.out = out;
    loader.err = err;
    loader.err_size = err_size;

    bool ok = true;
    const cgltf_scene *scene = data->scene;
    if (scene == NULL && data->scenes_count > 0u) {
        scene = &data->scenes[0];
    }

    if (scene != NULL && scene->nodes_count > 0u) {
        for (cgltf_size i = 0u; i < scene->nodes_count && ok; ++i) {
            ok = process_node_recursive(&loader, scene->nodes[i]);
        }
    } else if (data->nodes_count > 0u) {
        for (cgltf_size i = 0u; i < data->nodes_count && ok; ++i) {
            if (data->nodes[i].parent == NULL) {
                ok = process_node_recursive(&loader, &data->nodes[i]);
            }
        }
    } else if (data->meshes_count > 0u) {
        mat4 identity;
        glm_mat4_identity(identity);
        for (cgltf_size i = 0u; i < data->meshes_count && ok; ++i) {
            ok = process_mesh_with_transform(&loader, &data->meshes[i], identity);
        }
    }

    free(loader.image_map);
    cgltf_free(data);

    if (!ok) {
        tt_mesh_free(out);
        return false;
    }

    if (out->primitive_count == 0u) {
        tt_mesh_free(out);
        set_error(err, err_size, "glTF '%s' contains no triangle primitives", path);
        return false;
    }

    compute_bounds(out);
    return true;
}

bool tt_mesh_validate(const char *path, char *err, size_t err_size) {
    TtMeshData mesh;
    if (!tt_mesh_load(path, &mesh, err, err_size)) {
        return false;
    }
    tt_mesh_free(&mesh);
    return true;
}

void tt_mesh_cache_init(TtMeshCache *cache) {
    if (cache == NULL) {
        return;
    }
    cache->entries = NULL;
    cache->count = 0u;
    cache->capacity = 0u;
}

void tt_mesh_cache_free(TtMeshCache *cache) {
    if (cache == NULL) {
        return;
    }
    for (size_t i = 0u; i < cache->count; ++i) {
        free(cache->entries[i]->path);
        tt_mesh_free(&cache->entries[i]->mesh);
        free(cache->entries[i]);
    }
    free(cache->entries);
    tt_mesh_cache_init(cache);
}

const TtMeshData *tt_mesh_cache_get(TtMeshCache *cache, const char *path, char *err,
                                    size_t err_size) {
    if (cache == NULL || path == NULL || path[0] == '\0') {
        set_error(err, err_size, "invalid mesh cache lookup");
        return NULL;
    }
    for (size_t i = 0u; i < cache->count; ++i) {
        if (strcmp(cache->entries[i]->path, path) == 0) {
            return &cache->entries[i]->mesh;
        }
    }

    TtMeshCacheEntry *entry = calloc(1u, sizeof *entry);
    if (entry == NULL) {
        set_error(err, err_size, "out of memory allocating mesh cache entry");
        return NULL;
    }
    size_t path_len = strlen(path);
    entry->path = malloc(path_len + 1u);
    if (entry->path == NULL) {
        free(entry);
        set_error(err, err_size, "out of memory duplicating mesh path");
        return NULL;
    }
    memcpy(entry->path, path, path_len + 1u);

    if (!tt_mesh_load(path, &entry->mesh, err, err_size)) {
        free(entry->path);
        free(entry);
        return NULL;
    }

    if (cache->count == cache->capacity) {
        size_t next_cap = cache->capacity == 0u ? 8u : cache->capacity * 2u;
        TtMeshCacheEntry **next = realloc(cache->entries, next_cap * sizeof *next);
        if (next == NULL) {
            free(entry->path);
            tt_mesh_free(&entry->mesh);
            free(entry);
            set_error(err, err_size, "out of memory growing mesh cache");
            return NULL;
        }
        cache->entries = next;
        cache->capacity = next_cap;
    }

    cache->entries[cache->count++] = entry;
    return &entry->mesh;
}
