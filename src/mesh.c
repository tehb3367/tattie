#include "mesh.h"

#include <errno.h>
#include <float.h>
#include <math.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cglm/cglm.h>

#include "fs.h"

#define CGLTF_IMPLEMENTATION
#include "cgltf.h"

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#ifndef STBI_ONLY_PNG
#define STBI_ONLY_PNG
#endif
#ifndef STBI_ONLY_JPEG
#define STBI_ONLY_JPEG
#endif
#ifndef STBI_NO_STDIO
#define STBI_NO_STDIO
#endif
#ifndef STBI_NO_LINEAR
#define STBI_NO_LINEAR
#endif
#ifndef STBI_NO_HDR
#define STBI_NO_HDR
#endif
#ifndef STBI_NO_SIMD
#define STBI_NO_SIMD
#endif
#define STBI_MALLOC(size) malloc(size)
#define STBI_REALLOC(pointer, size) realloc(pointer, size)
#define STBI_FREE(pointer) free(pointer)
#include "stb_image.h"

#define MESH_MAX_TEXTURE_SIDE 16384
#define MESH_ARENA_INLINE_SIZE 4096u
#define MESH_ARENA_BLOCK_SIZE 65536u
#define MESH_INLINE_IMAGE_MAP 64u

typedef struct ArenaBlock {
    struct ArenaBlock *next;
    size_t capacity;
    size_t used;
    size_t pad;
    unsigned char data[];
} ArenaBlock;

typedef struct CgltfArena {
    ArenaBlock *head;
    size_t inline_used;
    union {
        max_align_t align;
        unsigned char bytes[MESH_ARENA_INLINE_SIZE];
    } inline_buf;
} CgltfArena;

typedef enum XformKind {
    XFORM_IDENTITY = 0,
    XFORM_TRANSLATE = 1,
    XFORM_GENERAL = 2
} XformKind;

typedef struct MeshLoader {
    const char *path;
    const cgltf_data *data;
    TtMeshData *out;
    int32_t *image_to_tex;
    int32_t inline_image_to_tex[MESH_INLINE_IMAGE_MAP];
    uint32_t image_count;
    uint32_t primitive_capacity;
    uint32_t texture_capacity;
    float bounds_min[3];
    float bounds_max[3];
    bool has_bounds;
    char *err;
    size_t err_size;
} MeshLoader;

static void arena_init(CgltfArena *arena) {
    arena->head = NULL;
    arena->inline_used = 0u;
}

static void *arena_alloc(void *user, cgltf_size size) {
    CgltfArena *arena = (CgltfArena *)user;
    size_t req = (size_t)size;
    if (req == 0u) {
        req = 1u;
    }
    size_t aligned = (req + 15u) & ~(size_t)15u;
    if (aligned < req) {
        return NULL;
    }
    if (arena->inline_used + aligned <= MESH_ARENA_INLINE_SIZE) {
        void *ptr = arena->inline_buf.bytes + arena->inline_used;
        arena->inline_used += aligned;
        return ptr;
    }
    ArenaBlock *block = arena->head;
    if (block != NULL && block->capacity - block->used >= aligned) {
        void *ptr = block->data + block->used;
        block->used += aligned;
        return ptr;
    }
    size_t cap = aligned > MESH_ARENA_BLOCK_SIZE ? aligned : MESH_ARENA_BLOCK_SIZE;
    if (cap > SIZE_MAX - sizeof(ArenaBlock)) {
        return NULL;
    }
    ArenaBlock *next = malloc(sizeof(ArenaBlock) + cap);
    if (next == NULL) {
        return NULL;
    }
    next->capacity = cap;
    next->used = aligned;
    next->pad = 0u;
    if (aligned > MESH_ARENA_BLOCK_SIZE && arena->head != NULL) {
        next->next = arena->head->next;
        arena->head->next = next;
    } else {
        next->next = arena->head;
        arena->head = next;
    }
    return next->data;
}

static void arena_free_noop(void *user, void *ptr) {
    (void)user;
    (void)ptr;
}

static void arena_destroy(CgltfArena *arena) {
    ArenaBlock *block = arena->head;
    while (block != NULL) {
        ArenaBlock *next = block->next;
        free(block);
        block = next;
    }
    arena->head = NULL;
    arena->inline_used = 0u;
}

static void set_error(char *err, size_t err_size, const char *fmt, ...) {
    if (err == NULL || err_size == 0u) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, err_size, fmt, ap);
    va_end(ap);
}

static bool read_file_exact(const char *path, char **out_data, size_t *out_len, char *err,
                            size_t err_size) {
    *out_data = NULL;
    *out_len = 0u;
    errno = 0;
    FILE *file = fopen(path, "rb");
    if (file == NULL) {
        set_error(err, err_size, "%s", errno != 0 ? strerror(errno) : "cannot open file");
        return false;
    }
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return tt_fs_read_file(path, out_data, out_len, err, err_size);
    }
    long size = ftell(file);
    if (size < 0 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return tt_fs_read_file(path, out_data, out_len, err, err_size);
    }
    size_t byte_len = (size_t)size;
    char *buf = malloc(byte_len + 1u);
    if (buf == NULL) {
        fclose(file);
        set_error(err, err_size, "out of memory");
        return false;
    }
    size_t got = byte_len > 0u ? fread(buf, 1u, byte_len, file) : 0u;
    bool failed = ferror(file) != 0;
    fclose(file);
    if (failed) {
        free(buf);
        set_error(err, err_size, "read error");
        return false;
    }
    if (got != byte_len) {
        free(buf);
        return tt_fs_read_file(path, out_data, out_len, err, err_size);
    }
    buf[byte_len] = '\0';
    *out_data = buf;
    *out_len = byte_len;
    return true;
}

static bool read_file_bytes(const char *path, char **out_data, size_t *out_len, char *err,
                            size_t err_size) {
    if (read_file_exact(path, out_data, out_len, err, err_size)) {
        return true;
    }
#if defined(TATTIE_PLATFORM_WEB)
    if (path != NULL && path[0] != '/' && path[0] != '\0') {
        size_t len = strlen(path);
        char *rooted = malloc(len + 2u);
        if (rooted != NULL) {
            rooted[0] = '/';
            memcpy(rooted + 1u, path, len + 1u);
            bool ok = read_file_exact(rooted, out_data, out_len, err, err_size);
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

static uint32_t read_be32(const unsigned char *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) |
           (uint32_t)p[3];
}

static unsigned char png_paeth(unsigned char a, unsigned char b, unsigned char c) {
    int p = (int)a + (int)b - (int)c;
    int pa = p - (int)a;
    if (pa < 0) {
        pa = -pa;
    }
    int pb = p - (int)b;
    if (pb < 0) {
        pb = -pb;
    }
    int pc = p - (int)c;
    if (pc < 0) {
        pc = -pc;
    }
    if (pa <= pb && pa <= pc) {
        return a;
    }
    if (pb <= pc) {
        return b;
    }
    return c;
}

static bool decode_png_rgba8_inplace(const unsigned char *bytes, size_t byte_len,
                                     TtTextureData *out_tex) {
    if (byte_len < 33u || memcmp(bytes, "\x89PNG\r\n\x1a\n", 8u) != 0) {
        return false;
    }
    if (read_be32(bytes + 8u) != 13u || memcmp(bytes + 12u, "IHDR", 4u) != 0) {
        return false;
    }
    uint32_t w = read_be32(bytes + 16u);
    uint32_t h = read_be32(bytes + 20u);
    if (w == 0u || h == 0u || w > (uint32_t)MESH_MAX_TEXTURE_SIDE ||
        h > (uint32_t)MESH_MAX_TEXTURE_SIDE) {
        return false;
    }
    if (bytes[24u] != 8u || bytes[25u] != 6u || bytes[26u] != 0u || bytes[27u] != 0u ||
        bytes[28u] != 0u) {
        return false;
    }
    const unsigned char *idat = NULL;
    uint32_t idat_len = 0u;
    size_t pos = 33u;
    bool seen_iend = false;
    while (pos + 12u <= byte_len) {
        uint32_t clen = read_be32(bytes + pos);
        if ((size_t)clen > byte_len - pos - 12u) {
            return false;
        }
        const unsigned char *typ = bytes + pos + 4u;
        if (memcmp(typ, "IDAT", 4u) == 0) {
            if (idat != NULL) {
                return false;
            }
            idat = bytes + pos + 8u;
            idat_len = clen;
        } else if (memcmp(typ, "CgBI", 4u) == 0 || memcmp(typ, "tRNS", 4u) == 0) {
            return false;
        } else if (memcmp(typ, "IEND", 4u) == 0) {
            seen_iend = true;
            break;
        }
        pos += 12u + (size_t)clen;
    }
    if (!seen_iend || idat == NULL || idat_len == 0u || idat_len > (uint32_t)INT32_MAX) {
        return false;
    }
    size_t stride = (size_t)w * 4u;
    size_t row_raw = stride + 1u;
    if ((size_t)h > (size_t)INT32_MAX / row_raw) {
        return false;
    }
    size_t raw_len = row_raw * (size_t)h;
    unsigned char *buf = malloc(raw_len);
    if (buf == NULL) {
        return false;
    }
    int got = stbi_zlib_decode_buffer((char *)buf, (int)raw_len, (const char *)idat, (int)idat_len);
    if (got < (int)raw_len) {
        free(buf);
        return false;
    }
    for (uint32_t y = 0u; y < h; ++y) {
        const unsigned char *src = buf + (size_t)y * row_raw;
        unsigned char *dst = buf + (size_t)y * stride;
        unsigned char filter = src[0];
        const unsigned char *in = src + 1u;
        if (filter == 0u) {
            memmove(dst, in, stride);
        } else if (filter == 1u) {
            for (size_t k = 0u; k < 4u; ++k) {
                dst[k] = in[k];
            }
            for (size_t k = 4u; k < stride; ++k) {
                dst[k] = (unsigned char)(in[k] + dst[k - 4u]);
            }
        } else if (filter == 2u) {
            if (y == 0u) {
                memmove(dst, in, stride);
            } else {
                const unsigned char *prior = dst - stride;
                for (size_t k = 0u; k < stride; ++k) {
                    dst[k] = (unsigned char)(in[k] + prior[k]);
                }
            }
        } else if (filter == 3u) {
            if (y == 0u) {
                for (size_t k = 0u; k < 4u; ++k) {
                    dst[k] = in[k];
                }
                for (size_t k = 4u; k < stride; ++k) {
                    dst[k] = (unsigned char)(in[k] + (dst[k - 4u] >> 1));
                }
            } else {
                const unsigned char *prior = dst - stride;
                for (size_t k = 0u; k < 4u; ++k) {
                    dst[k] = (unsigned char)(in[k] + (prior[k] >> 1));
                }
                for (size_t k = 4u; k < stride; ++k) {
                    dst[k] =
                        (unsigned char)(in[k] + (((unsigned int)dst[k - 4u] + (unsigned int)prior[k]) >> 1));
                }
            }
        } else if (filter == 4u) {
            if (y == 0u) {
                for (size_t k = 0u; k < 4u; ++k) {
                    dst[k] = in[k];
                }
                for (size_t k = 4u; k < stride; ++k) {
                    dst[k] = (unsigned char)(in[k] + dst[k - 4u]);
                }
            } else {
                const unsigned char *prior = dst - stride;
                for (size_t k = 0u; k < 4u; ++k) {
                    dst[k] = (unsigned char)(in[k] + prior[k]);
                }
                for (size_t k = 4u; k < stride; ++k) {
                    dst[k] = (unsigned char)(in[k] + png_paeth(dst[k - 4u], prior[k], prior[k - 4u]));
                }
            }
        } else {
            free(buf);
            return false;
        }
    }
    out_tex->width = w;
    out_tex->height = h;
    out_tex->pixels = buf;
    return true;
}

static bool decode_image_bytes(const unsigned char *bytes, size_t byte_len, TtTextureData *out_tex,
                               char *err, size_t err_size) {
    if (bytes == NULL || byte_len == 0u || byte_len > (size_t)INT32_MAX) {
        set_error(err, err_size, "invalid texture image size");
        return false;
    }
    if (decode_png_rgba8_inplace(bytes, byte_len, out_tex)) {
        return true;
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
    ptrdiff_t img_offset = image - loader->data->images;
    bool valid_img_slot = img_offset >= 0 && (uint32_t)img_offset < loader->image_count;
    if (valid_img_slot && loader->image_to_tex[img_offset] >= 0) {
        *out_index = loader->image_to_tex[img_offset];
        return true;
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

    int32_t index = (int32_t)loader->out->texture_count;
    loader->out->textures[loader->out->texture_count++] = tex;
    if (valid_img_slot) {
        loader->image_to_tex[img_offset] = index;
    }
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

static XformKind classify_transform(mat4 m) {
    bool upper_id = (m[0][0] == 1.0f && m[0][1] == 0.0f && m[0][2] == 0.0f && m[1][0] == 0.0f &&
                     m[1][1] == 1.0f && m[1][2] == 0.0f && m[2][0] == 0.0f && m[2][1] == 0.0f &&
                     m[2][2] == 1.0f);
    if (!upper_id) {
        return XFORM_GENERAL;
    }
    if (m[3][0] == 0.0f && m[3][1] == 0.0f && m[3][2] == 0.0f) {
        return XFORM_IDENTITY;
    }
    return XFORM_TRANSLATE;
}

static bool accessor_fast_floats(const cgltf_accessor *acc, cgltf_type expected_type,
                                 const uint8_t **out_ptr, size_t *out_stride) {
    if (acc == NULL || acc->is_sparse || acc->buffer_view == NULL ||
        acc->component_type != cgltf_component_type_r_32f || acc->type != expected_type ||
        acc->normalized) {
        return false;
    }
    const uint8_t *base = cgltf_buffer_view_data(acc->buffer_view);
    if (base == NULL) {
        return false;
    }
    *out_ptr = base + acc->offset;
    *out_stride = (size_t)acc->stride;
    return true;
}

static bool unpack_indices_u32(const cgltf_accessor *idx_acc, uint32_t vertex_count,
                               uint32_t index_count, uint32_t *indices, char *err,
                               size_t err_size) {
    if (idx_acc == NULL) {
        for (uint32_t i = 0u; i < index_count; ++i) {
            indices[i] = i;
        }
        return true;
    }
    if (!idx_acc->is_sparse && idx_acc->buffer_view != NULL) {
        const uint8_t *base = cgltf_buffer_view_data(idx_acc->buffer_view);
        if (base != NULL) {
            const uint8_t *src = base + idx_acc->offset;
            size_t stride = (size_t)idx_acc->stride;
            if (idx_acc->component_type == cgltf_component_type_r_32u && stride == 4u) {
                memcpy(indices, src, (size_t)index_count * sizeof(uint32_t));
                uint32_t max_idx = 0u;
                for (uint32_t i = 0u; i < index_count; ++i) {
                    if (indices[i] > max_idx) {
                        max_idx = indices[i];
                    }
                }
                if (max_idx >= vertex_count) {
                    for (uint32_t i = 0u; i < index_count; ++i) {
                        if (indices[i] >= vertex_count) {
                            set_error(err, err_size,
                                      "primitive index %zu out of vertex range (%u)",
                                      (size_t)indices[i], vertex_count);
                            return false;
                        }
                    }
                }
                return true;
            }
            if (idx_acc->component_type == cgltf_component_type_r_16u && stride == 2u) {
                uint32_t max_idx = 0u;
                if (vertex_count > 65535u) {
                    for (uint32_t i = 0u; i < index_count; ++i) {
                        uint16_t raw = 0u;
                        memcpy(&raw, src + (size_t)i * 2u, 2u);
                        indices[i] = (uint32_t)raw;
                    }
                    return true;
                }
                for (uint32_t i = 0u; i < index_count; ++i) {
                    uint16_t raw = 0u;
                    memcpy(&raw, src + (size_t)i * 2u, 2u);
                    uint32_t v = (uint32_t)raw;
                    indices[i] = v;
                    if (v > max_idx) {
                        max_idx = v;
                    }
                }
                if (max_idx >= vertex_count) {
                    for (uint32_t i = 0u; i < index_count; ++i) {
                        if (indices[i] >= vertex_count) {
                            set_error(err, err_size,
                                      "primitive index %zu out of vertex range (%u)",
                                      (size_t)indices[i], vertex_count);
                            return false;
                        }
                    }
                }
                return true;
            }
            if (idx_acc->component_type == cgltf_component_type_r_8u && stride == 1u) {
                uint32_t max_idx = 0u;
                if (vertex_count > 255u) {
                    for (uint32_t i = 0u; i < index_count; ++i) {
                        indices[i] = (uint32_t)src[i];
                    }
                    return true;
                }
                for (uint32_t i = 0u; i < index_count; ++i) {
                    uint32_t v = (uint32_t)src[i];
                    indices[i] = v;
                    if (v > max_idx) {
                        max_idx = v;
                    }
                }
                if (max_idx >= vertex_count) {
                    for (uint32_t i = 0u; i < index_count; ++i) {
                        if (indices[i] >= vertex_count) {
                            set_error(err, err_size,
                                      "primitive index %zu out of vertex range (%u)",
                                      (size_t)indices[i], vertex_count);
                            return false;
                        }
                    }
                }
                return true;
            }
        }
    }
    for (uint32_t i = 0u; i < index_count; ++i) {
        cgltf_size idx = cgltf_accessor_read_index(idx_acc, i);
        if (idx >= vertex_count) {
            set_error(err, err_size, "primitive index %zu out of vertex range (%u)", (size_t)idx,
                      vertex_count);
            return false;
        }
        indices[i] = (uint32_t)idx;
    }
    return true;
}

static void compute_missing_normals(TtMeshVertex *vertices, uint32_t vertex_count,
                                    const uint32_t *indices, uint32_t index_count) {
    for (uint32_t t = 0u; t + 2u < index_count; t += 3u) {
        uint32_t i0 = indices[t];
        uint32_t i1 = indices[t + 1u];
        uint32_t i2 = indices[t + 2u];
        TtMeshVertex *v0 = &vertices[i0];
        TtMeshVertex *v1 = &vertices[i1];
        TtMeshVertex *v2 = &vertices[i2];
        float e1x = v1->pos[0] - v0->pos[0];
        float e1y = v1->pos[1] - v0->pos[1];
        float e1z = v1->pos[2] - v0->pos[2];
        float e2x = v2->pos[0] - v0->pos[0];
        float e2y = v2->pos[1] - v0->pos[1];
        float e2z = v2->pos[2] - v0->pos[2];
        float fx = e1y * e2z - e1z * e2y;
        float fy = e1z * e2x - e1x * e2z;
        float fz = e1x * e2y - e1y * e2x;
        v0->normal[0] += fx;
        v0->normal[1] += fy;
        v0->normal[2] += fz;
        v1->normal[0] += fx;
        v1->normal[1] += fy;
        v1->normal[2] += fz;
        v2->normal[0] += fx;
        v2->normal[1] += fy;
        v2->normal[2] += fz;
    }
    for (uint32_t i = 0u; i < vertex_count; ++i) {
        normalize_vec3(vertices[i].normal);
    }
}

static bool append_primitive(MeshLoader *loader, const cgltf_primitive *cprim, mat4 world_mat,
                             mat3 normal_mat, XformKind xform_kind, bool flip_winding) {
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

    float min_x = loader->bounds_min[0];
    float min_y = loader->bounds_min[1];
    float min_z = loader->bounds_min[2];
    float max_x = loader->bounds_max[0];
    float max_y = loader->bounds_max[1];
    float max_z = loader->bounds_max[2];

    const uint8_t *pos_ptr = NULL;
    size_t pos_stride = 0u;
    const uint8_t *norm_ptr = NULL;
    size_t norm_stride = 0u;
    const uint8_t *uv_ptr = NULL;
    size_t uv_stride = 0u;
    bool fast_pos = accessor_fast_floats(pos_acc, cgltf_type_vec3, &pos_ptr, &pos_stride);
    bool fast_norm = norm_acc != NULL &&
                     accessor_fast_floats(norm_acc, cgltf_type_vec3, &norm_ptr, &norm_stride);
    bool fast_uv = uv_acc != NULL &&
                   accessor_fast_floats(uv_acc, cgltf_type_vec2, &uv_ptr, &uv_stride);

    if (fast_pos && fast_norm && fast_uv) {
        if (xform_kind == XFORM_IDENTITY) {
            for (uint32_t i = 0u; i < vertex_count; ++i) {
                float p[3];
                float n[3];
                float uv[2];
                memcpy(p, pos_ptr, sizeof p);
                memcpy(n, norm_ptr, sizeof n);
                memcpy(uv, uv_ptr, sizeof uv);
                pos_ptr += pos_stride;
                norm_ptr += norm_stride;
                uv_ptr += uv_stride;
                float px = isfinite(p[0]) ? p[0] : 0.0f;
                float py = isfinite(p[1]) ? p[1] : 0.0f;
                float pz = isfinite(p[2]) ? p[2] : 0.0f;
                normalize_vec3(n);
                TtMeshVertex *v = &vertices[i];
                v->pos[0] = px;
                v->pos[1] = py;
                v->pos[2] = pz;
                v->normal[0] = n[0];
                v->normal[1] = n[1];
                v->normal[2] = n[2];
                v->uv[0] = isfinite(uv[0]) ? uv[0] : 0.0f;
                v->uv[1] = isfinite(uv[1]) ? uv[1] : 0.0f;
                if (px < min_x) {
                    min_x = px;
                }
                if (px > max_x) {
                    max_x = px;
                }
                if (py < min_y) {
                    min_y = py;
                }
                if (py > max_y) {
                    max_y = py;
                }
                if (pz < min_z) {
                    min_z = pz;
                }
                if (pz > max_z) {
                    max_z = pz;
                }
            }
        } else if (xform_kind == XFORM_TRANSLATE) {
            float tx = world_mat[3][0];
            float ty = world_mat[3][1];
            float tz = world_mat[3][2];
            for (uint32_t i = 0u; i < vertex_count; ++i) {
                float p[3];
                float n[3];
                float uv[2];
                memcpy(p, pos_ptr, sizeof p);
                memcpy(n, norm_ptr, sizeof n);
                memcpy(uv, uv_ptr, sizeof uv);
                pos_ptr += pos_stride;
                norm_ptr += norm_stride;
                uv_ptr += uv_stride;
                float ox = p[0] + tx;
                float oy = p[1] + ty;
                float oz = p[2] + tz;
                float px = isfinite(ox) ? ox : 0.0f;
                float py = isfinite(oy) ? oy : 0.0f;
                float pz = isfinite(oz) ? oz : 0.0f;
                normalize_vec3(n);
                TtMeshVertex *v = &vertices[i];
                v->pos[0] = px;
                v->pos[1] = py;
                v->pos[2] = pz;
                v->normal[0] = n[0];
                v->normal[1] = n[1];
                v->normal[2] = n[2];
                v->uv[0] = isfinite(uv[0]) ? uv[0] : 0.0f;
                v->uv[1] = isfinite(uv[1]) ? uv[1] : 0.0f;
                if (px < min_x) {
                    min_x = px;
                }
                if (px > max_x) {
                    max_x = px;
                }
                if (py < min_y) {
                    min_y = py;
                }
                if (py > max_y) {
                    max_y = py;
                }
                if (pz < min_z) {
                    min_z = pz;
                }
                if (pz > max_z) {
                    max_z = pz;
                }
            }
        } else {
            float m00 = world_mat[0][0];
            float m01 = world_mat[0][1];
            float m02 = world_mat[0][2];
            float m10 = world_mat[1][0];
            float m11 = world_mat[1][1];
            float m12 = world_mat[1][2];
            float m20 = world_mat[2][0];
            float m21 = world_mat[2][1];
            float m22 = world_mat[2][2];
            float m30 = world_mat[3][0];
            float m31 = world_mat[3][1];
            float m32 = world_mat[3][2];
            float n00 = normal_mat[0][0];
            float n01 = normal_mat[0][1];
            float n02 = normal_mat[0][2];
            float n10 = normal_mat[1][0];
            float n11 = normal_mat[1][1];
            float n12 = normal_mat[1][2];
            float n20 = normal_mat[2][0];
            float n21 = normal_mat[2][1];
            float n22 = normal_mat[2][2];
            for (uint32_t i = 0u; i < vertex_count; ++i) {
                float p[3];
                float raw_n[3];
                float uv[2];
                memcpy(p, pos_ptr, sizeof p);
                memcpy(raw_n, norm_ptr, sizeof raw_n);
                memcpy(uv, uv_ptr, sizeof uv);
                pos_ptr += pos_stride;
                norm_ptr += norm_stride;
                uv_ptr += uv_stride;
                float ox = m00 * p[0] + m10 * p[1] + m20 * p[2] + m30;
                float oy = m01 * p[0] + m11 * p[1] + m21 * p[2] + m31;
                float oz = m02 * p[0] + m12 * p[1] + m22 * p[2] + m32;
                float px = isfinite(ox) ? ox : 0.0f;
                float py = isfinite(oy) ? oy : 0.0f;
                float pz = isfinite(oz) ? oz : 0.0f;
                float n[3] = {
                    n00 * raw_n[0] + n10 * raw_n[1] + n20 * raw_n[2],
                    n01 * raw_n[0] + n11 * raw_n[1] + n21 * raw_n[2],
                    n02 * raw_n[0] + n12 * raw_n[1] + n22 * raw_n[2],
                };
                normalize_vec3(n);
                TtMeshVertex *v = &vertices[i];
                v->pos[0] = px;
                v->pos[1] = py;
                v->pos[2] = pz;
                v->normal[0] = n[0];
                v->normal[1] = n[1];
                v->normal[2] = n[2];
                v->uv[0] = isfinite(uv[0]) ? uv[0] : 0.0f;
                v->uv[1] = isfinite(uv[1]) ? uv[1] : 0.0f;
                if (px < min_x) {
                    min_x = px;
                }
                if (px > max_x) {
                    max_x = px;
                }
                if (py < min_y) {
                    min_y = py;
                }
                if (py > max_y) {
                    max_y = py;
                }
                if (pz < min_z) {
                    min_z = pz;
                }
                if (pz > max_z) {
                    max_z = pz;
                }
            }
        }
    } else if (fast_pos && norm_acc == NULL && uv_acc == NULL) {
        if (xform_kind == XFORM_IDENTITY) {
            for (uint32_t i = 0u; i < vertex_count; ++i) {
                float p[3];
                memcpy(p, pos_ptr, sizeof p);
                pos_ptr += pos_stride;
                float px = isfinite(p[0]) ? p[0] : 0.0f;
                float py = isfinite(p[1]) ? p[1] : 0.0f;
                float pz = isfinite(p[2]) ? p[2] : 0.0f;
                TtMeshVertex *v = &vertices[i];
                v->pos[0] = px;
                v->pos[1] = py;
                v->pos[2] = pz;
                v->normal[0] = 0.0f;
                v->normal[1] = 0.0f;
                v->normal[2] = 0.0f;
                v->uv[0] = 0.0f;
                v->uv[1] = 0.0f;
                if (px < min_x) {
                    min_x = px;
                }
                if (px > max_x) {
                    max_x = px;
                }
                if (py < min_y) {
                    min_y = py;
                }
                if (py > max_y) {
                    max_y = py;
                }
                if (pz < min_z) {
                    min_z = pz;
                }
                if (pz > max_z) {
                    max_z = pz;
                }
            }
        } else if (xform_kind == XFORM_TRANSLATE) {
            float tx = world_mat[3][0];
            float ty = world_mat[3][1];
            float tz = world_mat[3][2];
            for (uint32_t i = 0u; i < vertex_count; ++i) {
                float p[3];
                memcpy(p, pos_ptr, sizeof p);
                pos_ptr += pos_stride;
                float ox = p[0] + tx;
                float oy = p[1] + ty;
                float oz = p[2] + tz;
                float px = isfinite(ox) ? ox : 0.0f;
                float py = isfinite(oy) ? oy : 0.0f;
                float pz = isfinite(oz) ? oz : 0.0f;
                TtMeshVertex *v = &vertices[i];
                v->pos[0] = px;
                v->pos[1] = py;
                v->pos[2] = pz;
                v->normal[0] = 0.0f;
                v->normal[1] = 0.0f;
                v->normal[2] = 0.0f;
                v->uv[0] = 0.0f;
                v->uv[1] = 0.0f;
                if (px < min_x) {
                    min_x = px;
                }
                if (px > max_x) {
                    max_x = px;
                }
                if (py < min_y) {
                    min_y = py;
                }
                if (py > max_y) {
                    max_y = py;
                }
                if (pz < min_z) {
                    min_z = pz;
                }
                if (pz > max_z) {
                    max_z = pz;
                }
            }
        } else {
            float m00 = world_mat[0][0];
            float m01 = world_mat[0][1];
            float m02 = world_mat[0][2];
            float m10 = world_mat[1][0];
            float m11 = world_mat[1][1];
            float m12 = world_mat[1][2];
            float m20 = world_mat[2][0];
            float m21 = world_mat[2][1];
            float m22 = world_mat[2][2];
            float m30 = world_mat[3][0];
            float m31 = world_mat[3][1];
            float m32 = world_mat[3][2];
            for (uint32_t i = 0u; i < vertex_count; ++i) {
                float p[3];
                memcpy(p, pos_ptr, sizeof p);
                pos_ptr += pos_stride;
                float ox = m00 * p[0] + m10 * p[1] + m20 * p[2] + m30;
                float oy = m01 * p[0] + m11 * p[1] + m21 * p[2] + m31;
                float oz = m02 * p[0] + m12 * p[1] + m22 * p[2] + m32;
                float px = isfinite(ox) ? ox : 0.0f;
                float py = isfinite(oy) ? oy : 0.0f;
                float pz = isfinite(oz) ? oz : 0.0f;
                TtMeshVertex *v = &vertices[i];
                v->pos[0] = px;
                v->pos[1] = py;
                v->pos[2] = pz;
                v->normal[0] = 0.0f;
                v->normal[1] = 0.0f;
                v->normal[2] = 0.0f;
                v->uv[0] = 0.0f;
                v->uv[1] = 0.0f;
                if (px < min_x) {
                    min_x = px;
                }
                if (px > max_x) {
                    max_x = px;
                }
                if (py < min_y) {
                    min_y = py;
                }
                if (py > max_y) {
                    max_y = py;
                }
                if (pz < min_z) {
                    min_z = pz;
                }
                if (pz > max_z) {
                    max_z = pz;
                }
            }
        }
    } else {
        if (fast_pos) {
            if (xform_kind == XFORM_IDENTITY) {
                for (uint32_t i = 0u; i < vertex_count; ++i) {
                    float p[3];
                    memcpy(p, pos_ptr, sizeof p);
                    pos_ptr += pos_stride;
                    float px = isfinite(p[0]) ? p[0] : 0.0f;
                    float py = isfinite(p[1]) ? p[1] : 0.0f;
                    float pz = isfinite(p[2]) ? p[2] : 0.0f;
                    vertices[i].pos[0] = px;
                    vertices[i].pos[1] = py;
                    vertices[i].pos[2] = pz;
                    if (px < min_x) {
                        min_x = px;
                    }
                    if (px > max_x) {
                        max_x = px;
                    }
                    if (py < min_y) {
                        min_y = py;
                    }
                    if (py > max_y) {
                        max_y = py;
                    }
                    if (pz < min_z) {
                        min_z = pz;
                    }
                    if (pz > max_z) {
                        max_z = pz;
                    }
                }
            } else if (xform_kind == XFORM_TRANSLATE) {
                float tx = world_mat[3][0];
                float ty = world_mat[3][1];
                float tz = world_mat[3][2];
                for (uint32_t i = 0u; i < vertex_count; ++i) {
                    float p[3];
                    memcpy(p, pos_ptr, sizeof p);
                    pos_ptr += pos_stride;
                    float ox = p[0] + tx;
                    float oy = p[1] + ty;
                    float oz = p[2] + tz;
                    float px = isfinite(ox) ? ox : 0.0f;
                    float py = isfinite(oy) ? oy : 0.0f;
                    float pz = isfinite(oz) ? oz : 0.0f;
                    vertices[i].pos[0] = px;
                    vertices[i].pos[1] = py;
                    vertices[i].pos[2] = pz;
                    if (px < min_x) {
                        min_x = px;
                    }
                    if (px > max_x) {
                        max_x = px;
                    }
                    if (py < min_y) {
                        min_y = py;
                    }
                    if (py > max_y) {
                        max_y = py;
                    }
                    if (pz < min_z) {
                        min_z = pz;
                    }
                    if (pz > max_z) {
                        max_z = pz;
                    }
                }
            } else {
                float m00 = world_mat[0][0];
                float m01 = world_mat[0][1];
                float m02 = world_mat[0][2];
                float m10 = world_mat[1][0];
                float m11 = world_mat[1][1];
                float m12 = world_mat[1][2];
                float m20 = world_mat[2][0];
                float m21 = world_mat[2][1];
                float m22 = world_mat[2][2];
                float m30 = world_mat[3][0];
                float m31 = world_mat[3][1];
                float m32 = world_mat[3][2];
                for (uint32_t i = 0u; i < vertex_count; ++i) {
                    float p[3];
                    memcpy(p, pos_ptr, sizeof p);
                    pos_ptr += pos_stride;
                    float ox = m00 * p[0] + m10 * p[1] + m20 * p[2] + m30;
                    float oy = m01 * p[0] + m11 * p[1] + m21 * p[2] + m31;
                    float oz = m02 * p[0] + m12 * p[1] + m22 * p[2] + m32;
                    float px = isfinite(ox) ? ox : 0.0f;
                    float py = isfinite(oy) ? oy : 0.0f;
                    float pz = isfinite(oz) ? oz : 0.0f;
                    vertices[i].pos[0] = px;
                    vertices[i].pos[1] = py;
                    vertices[i].pos[2] = pz;
                    if (px < min_x) {
                        min_x = px;
                    }
                    if (px > max_x) {
                        max_x = px;
                    }
                    if (py < min_y) {
                        min_y = py;
                    }
                    if (py > max_y) {
                        max_y = py;
                    }
                    if (pz < min_z) {
                        min_z = pz;
                    }
                    if (pz > max_z) {
                        max_z = pz;
                    }
                }
            }
        } else {
            for (uint32_t i = 0u; i < vertex_count; ++i) {
                cgltf_float raw_pos[3] = {0.0f, 0.0f, 0.0f};
                cgltf_accessor_read_float(pos_acc, i, raw_pos, 3u);
                vec3 p_in = {raw_pos[0], raw_pos[1], raw_pos[2]};
                vec3 p_out;
                glm_mat4_mulv3(world_mat, p_in, 1.0f, p_out);
                float px = isfinite(p_out[0]) ? p_out[0] : 0.0f;
                float py = isfinite(p_out[1]) ? p_out[1] : 0.0f;
                float pz = isfinite(p_out[2]) ? p_out[2] : 0.0f;
                vertices[i].pos[0] = px;
                vertices[i].pos[1] = py;
                vertices[i].pos[2] = pz;
                if (px < min_x) {
                    min_x = px;
                }
                if (px > max_x) {
                    max_x = px;
                }
                if (py < min_y) {
                    min_y = py;
                }
                if (py > max_y) {
                    max_y = py;
                }
                if (pz < min_z) {
                    min_z = pz;
                }
                if (pz > max_z) {
                    max_z = pz;
                }
            }
        }

        if (norm_acc != NULL) {
            if (fast_norm) {
                if (xform_kind != XFORM_GENERAL) {
                    for (uint32_t i = 0u; i < vertex_count; ++i) {
                        float n[3];
                        memcpy(n, norm_ptr, sizeof n);
                        norm_ptr += norm_stride;
                        normalize_vec3(n);
                        vertices[i].normal[0] = n[0];
                        vertices[i].normal[1] = n[1];
                        vertices[i].normal[2] = n[2];
                    }
                } else {
                    float n00 = normal_mat[0][0];
                    float n01 = normal_mat[0][1];
                    float n02 = normal_mat[0][2];
                    float n10 = normal_mat[1][0];
                    float n11 = normal_mat[1][1];
                    float n12 = normal_mat[1][2];
                    float n20 = normal_mat[2][0];
                    float n21 = normal_mat[2][1];
                    float n22 = normal_mat[2][2];
                    for (uint32_t i = 0u; i < vertex_count; ++i) {
                        float raw[3];
                        memcpy(raw, norm_ptr, sizeof raw);
                        norm_ptr += norm_stride;
                        float n[3] = {
                            n00 * raw[0] + n10 * raw[1] + n20 * raw[2],
                            n01 * raw[0] + n11 * raw[1] + n21 * raw[2],
                            n02 * raw[0] + n12 * raw[1] + n22 * raw[2],
                        };
                        normalize_vec3(n);
                        vertices[i].normal[0] = n[0];
                        vertices[i].normal[1] = n[1];
                        vertices[i].normal[2] = n[2];
                    }
                }
            } else {
                for (uint32_t i = 0u; i < vertex_count; ++i) {
                    cgltf_float raw_norm[3] = {0.0f, 1.0f, 0.0f};
                    cgltf_accessor_read_float(norm_acc, i, raw_norm, 3u);
                    vec3 n_in = {raw_norm[0], raw_norm[1], raw_norm[2]};
                    vec3 n_out;
                    glm_mat3_mulv(normal_mat, n_in, n_out);
                    vertices[i].normal[0] = n_out[0];
                    vertices[i].normal[1] = n_out[1];
                    vertices[i].normal[2] = n_out[2];
                    normalize_vec3(vertices[i].normal);
                }
            }
        } else {
            for (uint32_t i = 0u; i < vertex_count; ++i) {
                vertices[i].normal[0] = 0.0f;
                vertices[i].normal[1] = 0.0f;
                vertices[i].normal[2] = 0.0f;
            }
        }

        if (uv_acc != NULL) {
            if (fast_uv) {
                for (uint32_t i = 0u; i < vertex_count; ++i) {
                    float uv[2];
                    memcpy(uv, uv_ptr, sizeof uv);
                    uv_ptr += uv_stride;
                    vertices[i].uv[0] = isfinite(uv[0]) ? uv[0] : 0.0f;
                    vertices[i].uv[1] = isfinite(uv[1]) ? uv[1] : 0.0f;
                }
            } else {
                for (uint32_t i = 0u; i < vertex_count; ++i) {
                    cgltf_float raw_uv[2] = {0.0f, 0.0f};
                    cgltf_accessor_read_float(uv_acc, i, raw_uv, 2u);
                    vertices[i].uv[0] = isfinite(raw_uv[0]) ? raw_uv[0] : 0.0f;
                    vertices[i].uv[1] = isfinite(raw_uv[1]) ? raw_uv[1] : 0.0f;
                }
            }
        } else {
            for (uint32_t i = 0u; i < vertex_count; ++i) {
                vertices[i].uv[0] = 0.0f;
                vertices[i].uv[1] = 0.0f;
            }
        }
    }

    loader->bounds_min[0] = min_x;
    loader->bounds_min[1] = min_y;
    loader->bounds_min[2] = min_z;
    loader->bounds_max[0] = max_x;
    loader->bounds_max[1] = max_y;
    loader->bounds_max[2] = max_z;
    loader->has_bounds = true;

    if (!unpack_indices_u32(cprim->indices, vertex_count, index_count, indices, loader->err,
                            loader->err_size)) {
        free(vertices);
        free(indices);
        return false;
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

static bool process_mesh_with_transform(MeshLoader *loader, const cgltf_mesh *mesh, mat4 world_mat,
                                        XformKind xform_kind) {
    mat3 normal_mat;
    bool flip_winding = false;
    if (xform_kind == XFORM_GENERAL) {
        compute_normal_matrix(world_mat, normal_mat, &flip_winding);
    } else {
        glm_mat3_identity(normal_mat);
    }
    for (cgltf_size i = 0u; i < mesh->primitives_count; ++i) {
        if (!append_primitive(loader, &mesh->primitives[i], world_mat, normal_mat, xform_kind,
                              flip_winding)) {
            return false;
        }
    }
    return true;
}

static void compose_node_transform(const cgltf_node *node, mat4 parent_world,
                                   XformKind parent_kind, mat4 out_world, XformKind *out_kind) {
    if (!node->has_matrix && !node->has_translation && !node->has_rotation && !node->has_scale) {
        memcpy(out_world, parent_world, sizeof(mat4));
        *out_kind = parent_kind;
        return;
    }
    if (!node->has_matrix && !node->has_rotation && !node->has_scale &&
        parent_kind != XFORM_GENERAL) {
        memcpy(out_world, parent_world, sizeof(mat4));
        out_world[3][0] += node->translation[0];
        out_world[3][1] += node->translation[1];
        out_world[3][2] += node->translation[2];
        *out_kind = classify_transform(out_world);
        return;
    }
    cgltf_float local_raw[16];
    cgltf_node_transform_local(node, local_raw);
    if (parent_kind == XFORM_IDENTITY) {
        memcpy(out_world, local_raw, sizeof(mat4));
        *out_kind = classify_transform(out_world);
        return;
    }
    for (int col = 0; col < 4; ++col) {
        float l0 = local_raw[col * 4 + 0];
        float l1 = local_raw[col * 4 + 1];
        float l2 = local_raw[col * 4 + 2];
        out_world[col][0] = l0 * parent_world[0][0] + l1 * parent_world[1][0] + l2 * parent_world[2][0];
        out_world[col][1] = l0 * parent_world[0][1] + l1 * parent_world[1][1] + l2 * parent_world[2][1];
        out_world[col][2] = l0 * parent_world[0][2] + l1 * parent_world[1][2] + l2 * parent_world[2][2];
        out_world[col][3] = 0.0f;
    }
    out_world[3][0] += parent_world[3][0];
    out_world[3][1] += parent_world[3][1];
    out_world[3][2] += parent_world[3][2];
    out_world[3][3] = 1.0f;
    *out_kind = classify_transform(out_world);
}

static bool process_node_recursive(MeshLoader *loader, const cgltf_node *node, mat4 parent_world,
                                   XformKind parent_kind, bool has_parent_mat) {
    mat4 world_mat;
    XformKind xform_kind;
    if (!has_parent_mat && node->parent != NULL) {
        cgltf_float raw_mat[16];
        cgltf_node_transform_world(node, raw_mat);
        memcpy(world_mat, raw_mat, sizeof world_mat);
        xform_kind = classify_transform(world_mat);
    } else {
        compose_node_transform(node, parent_world, parent_kind, world_mat, &xform_kind);
    }
    if (node->mesh != NULL) {
        if (!process_mesh_with_transform(loader, node->mesh, world_mat, xform_kind)) {
            return false;
        }
    }
    for (cgltf_size i = 0u; i < node->children_count; ++i) {
        if (!process_node_recursive(loader, node->children[i], world_mat, xform_kind, true)) {
            return false;
        }
    }
    return true;
}

static void compute_bounds(TtMeshData *mesh, const float min_v[3], const float max_v[3],
                           bool has_any) {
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

    float cx = mesh->bounds_center[0];
    float cy = mesh->bounds_center[1];
    float cz = mesh->bounds_center[2];
    float max_dist_sq = 0.0f;
    for (uint32_t p = 0u; p < mesh->primitive_count; ++p) {
        const TtPrimitive *prim = &mesh->primitives[p];
        const TtMeshVertex *verts = prim->vertices;
        uint32_t vc = prim->vertex_count;
        for (uint32_t i = 0u; i < vc; ++i) {
            float dx = verts[i].pos[0] - cx;
            float dy = verts[i].pos[1] - cy;
            float dz = verts[i].pos[2] - cz;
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

static uint32_t count_mesh_primitives(const cgltf_mesh *mesh) {
    uint32_t count = 0u;
    for (cgltf_size i = 0u; i < mesh->primitives_count; ++i) {
        if (mesh->primitives[i].type == cgltf_primitive_type_triangles) {
            count += 1u;
        }
    }
    return count;
}

static uint32_t count_node_primitives(const cgltf_node *node) {
    uint32_t count = node->mesh != NULL ? count_mesh_primitives(node->mesh) : 0u;
    for (cgltf_size i = 0u; i < node->children_count; ++i) {
        count += count_node_primitives(node->children[i]);
    }
    return count;
}

static uint32_t count_scene_primitives(const cgltf_data *data, const cgltf_scene *scene) {
    uint32_t count = 0u;
    if (scene != NULL && scene->nodes_count > 0u) {
        for (cgltf_size i = 0u; i < scene->nodes_count; ++i) {
            count += count_node_primitives(scene->nodes[i]);
        }
    } else if (data->nodes_count > 0u) {
        for (cgltf_size i = 0u; i < data->nodes_count; ++i) {
            if (data->nodes[i].parent == NULL) {
                count += count_node_primitives(&data->nodes[i]);
            }
        }
    } else if (data->meshes_count > 0u) {
        for (cgltf_size i = 0u; i < data->meshes_count; ++i) {
            count += count_mesh_primitives(&data->meshes[i]);
        }
    }
    return count;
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

    CgltfArena arena;
    arena_init(&arena);

    cgltf_options options;
    memset(&options, 0, sizeof options);
    options.memory.alloc_func = arena_alloc;
    options.memory.free_func = arena_free_noop;
    options.memory.user_data = &arena;
    options.file.read = mesh_cgltf_read;
    options.file.release = mesh_cgltf_release;

    cgltf_data *data = NULL;
    cgltf_result res = cgltf_parse_file(&options, path, &data);
    if (res != cgltf_result_success) {
        arena_destroy(&arena);
        set_error(err, err_size, "failed to parse glTF '%s': %s", path, cgltf_result_string(res));
        return false;
    }

    res = cgltf_load_buffers(&options, data, path);
    if (res != cgltf_result_success) {
        cgltf_free(data);
        arena_destroy(&arena);
        set_error(err, err_size, "failed to load glTF buffers for '%s': %s", path,
                  cgltf_result_string(res));
        return false;
    }

    res = cgltf_validate(data);
    if (res != cgltf_result_success) {
        cgltf_free(data);
        arena_destroy(&arena);
        set_error(err, err_size, "invalid glTF '%s': %s", path, cgltf_result_string(res));
        return false;
    }

    MeshLoader loader;
    memset(&loader, 0, sizeof loader);
    loader.path = path;
    loader.data = data;
    loader.out = out;
    loader.bounds_min[0] = FLT_MAX;
    loader.bounds_min[1] = FLT_MAX;
    loader.bounds_min[2] = FLT_MAX;
    loader.bounds_max[0] = -FLT_MAX;
    loader.bounds_max[1] = -FLT_MAX;
    loader.bounds_max[2] = -FLT_MAX;
    loader.err = err;
    loader.err_size = err_size;

    const cgltf_scene *scene = data->scene;
    if (scene == NULL && data->scenes_count > 0u) {
        scene = &data->scenes[0];
    }

    uint32_t est_prims = count_scene_primitives(data, scene);
    if (est_prims > 0u) {
        out->primitives = malloc((size_t)est_prims * sizeof *out->primitives);
        if (out->primitives == NULL) {
            cgltf_free(data);
            arena_destroy(&arena);
            set_error(err, err_size, "out of memory storing primitives");
            return false;
        }
        loader.primitive_capacity = est_prims;
    }

    if (data->images_count > 0u) {
        loader.image_count = (uint32_t)data->images_count;
        if (loader.image_count <= MESH_INLINE_IMAGE_MAP) {
            loader.image_to_tex = loader.inline_image_to_tex;
        } else {
            loader.image_to_tex = malloc((size_t)loader.image_count * sizeof *loader.image_to_tex);
            if (loader.image_to_tex == NULL) {
                cgltf_free(data);
                arena_destroy(&arena);
                tt_mesh_free(out);
                set_error(err, err_size, "out of memory storing texture map");
                return false;
            }
        }
        for (uint32_t i = 0u; i < loader.image_count; ++i) {
            loader.image_to_tex[i] = -1;
        }
        out->textures = malloc((size_t)loader.image_count * sizeof *out->textures);
        if (out->textures == NULL) {
            if (loader.image_to_tex != loader.inline_image_to_tex) {
                free(loader.image_to_tex);
            }
            cgltf_free(data);
            arena_destroy(&arena);
            tt_mesh_free(out);
            set_error(err, err_size, "out of memory storing texture");
            return false;
        }
        loader.texture_capacity = loader.image_count;
    }

    bool ok = true;
    mat4 identity;
    glm_mat4_identity(identity);
    if (scene != NULL && scene->nodes_count > 0u) {
        for (cgltf_size i = 0u; i < scene->nodes_count && ok; ++i) {
            ok = process_node_recursive(&loader, scene->nodes[i], identity, XFORM_IDENTITY, false);
        }
    } else if (data->nodes_count > 0u) {
        for (cgltf_size i = 0u; i < data->nodes_count && ok; ++i) {
            if (data->nodes[i].parent == NULL) {
                ok = process_node_recursive(&loader, &data->nodes[i], identity, XFORM_IDENTITY,
                                            false);
            }
        }
    } else if (data->meshes_count > 0u) {
        for (cgltf_size i = 0u; i < data->meshes_count && ok; ++i) {
            ok = process_mesh_with_transform(&loader, &data->meshes[i], identity, XFORM_IDENTITY);
        }
    }

    if (loader.image_to_tex != loader.inline_image_to_tex) {
        free(loader.image_to_tex);
    }
    cgltf_free(data);
    arena_destroy(&arena);

    if (!ok) {
        tt_mesh_free(out);
        return false;
    }

    if (out->primitive_count == 0u) {
        tt_mesh_free(out);
        set_error(err, err_size, "glTF '%s' contains no triangle primitives", path);
        return false;
    }

    compute_bounds(out, loader.bounds_min, loader.bounds_max, loader.has_bounds);
    return true;
}

static bool validate_png_chunks(const unsigned char *bytes, size_t byte_len) {
    if (byte_len < 33u) {
        return false;
    }
    size_t pos = 8u;
    bool has_idat = false;
    bool has_iend = false;
    while (pos + 12u <= byte_len) {
        uint32_t clen = read_be32(bytes + pos);
        if ((size_t)clen > byte_len - pos - 12u) {
            return false;
        }
        const unsigned char *typ = bytes + pos + 4u;
        if (memcmp(typ, "IDAT", 4u) == 0) {
            has_idat = true;
        } else if (memcmp(typ, "IEND", 4u) == 0) {
            has_iend = true;
            break;
        }
        pos += 12u + (size_t)clen;
    }
    return has_idat && has_iend;
}

static bool validate_image_bytes(const unsigned char *bytes, size_t byte_len, char *err,
                                 size_t err_size) {
    if (bytes == NULL || byte_len == 0u || byte_len > (size_t)INT32_MAX) {
        set_error(err, err_size, "invalid texture image size");
        return false;
    }
    int width = 0;
    int height = 0;
    int channels = 0;
    if (!stbi_info_from_memory((const stbi_uc *)bytes, (int)byte_len, &width, &height, &channels)) {
        set_error(err, err_size, "failed to decode texture image (%s)", stbi_failure_reason());
        return false;
    }
    if (width <= 0 || height <= 0 || width > MESH_MAX_TEXTURE_SIDE ||
        height > MESH_MAX_TEXTURE_SIDE) {
        set_error(err, err_size, "unsupported texture size %dx%d", width, height);
        return false;
    }
    if (byte_len >= 8u && memcmp(bytes, "\x89PNG\r\n\x1a\n", 8u) == 0) {
        if (!validate_png_chunks(bytes, byte_len)) {
            set_error(err, err_size, "failed to decode texture image (truncated PNG)");
            return false;
        }
    }
    return true;
}

static bool validate_indices_range(const cgltf_accessor *idx_acc, uint32_t vertex_count,
                                   uint32_t index_count, char *err, size_t err_size) {
    if (idx_acc == NULL) {
        return true;
    }
    if (!idx_acc->is_sparse && idx_acc->buffer_view != NULL) {
        const uint8_t *base = cgltf_buffer_view_data(idx_acc->buffer_view);
        if (base != NULL) {
            const uint8_t *src = base + idx_acc->offset;
            size_t stride = (size_t)idx_acc->stride;
            if (idx_acc->component_type == cgltf_component_type_r_32u && stride == 4u) {
                uint32_t max_idx = 0u;
                for (uint32_t i = 0u; i < index_count; ++i) {
                    uint32_t v = 0u;
                    memcpy(&v, src + (size_t)i * 4u, 4u);
                    if (v > max_idx) {
                        max_idx = v;
                    }
                }
                if (max_idx >= vertex_count) {
                    for (uint32_t i = 0u; i < index_count; ++i) {
                        uint32_t v = 0u;
                        memcpy(&v, src + (size_t)i * 4u, 4u);
                        if (v >= vertex_count) {
                            set_error(err, err_size,
                                      "primitive index %zu out of vertex range (%u)", (size_t)v,
                                      vertex_count);
                            return false;
                        }
                    }
                }
                return true;
            }
            if (idx_acc->component_type == cgltf_component_type_r_16u && stride == 2u) {
                if (vertex_count > 65535u) {
                    return true;
                }
                uint32_t max_idx = 0u;
                for (uint32_t i = 0u; i < index_count; ++i) {
                    uint16_t raw = 0u;
                    memcpy(&raw, src + (size_t)i * 2u, 2u);
                    if ((uint32_t)raw > max_idx) {
                        max_idx = (uint32_t)raw;
                    }
                }
                if (max_idx >= vertex_count) {
                    for (uint32_t i = 0u; i < index_count; ++i) {
                        uint16_t raw = 0u;
                        memcpy(&raw, src + (size_t)i * 2u, 2u);
                        if ((uint32_t)raw >= vertex_count) {
                            set_error(err, err_size,
                                      "primitive index %zu out of vertex range (%u)", (size_t)raw,
                                      vertex_count);
                            return false;
                        }
                    }
                }
                return true;
            }
            if (idx_acc->component_type == cgltf_component_type_r_8u && stride == 1u) {
                if (vertex_count > 255u) {
                    return true;
                }
                uint32_t max_idx = 0u;
                for (uint32_t i = 0u; i < index_count; ++i) {
                    if ((uint32_t)src[i] > max_idx) {
                        max_idx = (uint32_t)src[i];
                    }
                }
                if (max_idx >= vertex_count) {
                    for (uint32_t i = 0u; i < index_count; ++i) {
                        if ((uint32_t)src[i] >= vertex_count) {
                            set_error(err, err_size,
                                      "primitive index %zu out of vertex range (%u)",
                                      (size_t)src[i], vertex_count);
                            return false;
                        }
                    }
                }
                return true;
            }
        }
    }
    for (uint32_t i = 0u; i < index_count; ++i) {
        cgltf_size idx = cgltf_accessor_read_index(idx_acc, i);
        if (idx >= vertex_count) {
            set_error(err, err_size, "primitive index %zu out of vertex range (%u)", (size_t)idx,
                      vertex_count);
            return false;
        }
    }
    return true;
}

typedef struct MeshValidator {
    const char *path;
    const cgltf_data *data;
    uint8_t *image_checked;
    uint8_t inline_image_checked[MESH_INLINE_IMAGE_MAP];
    uint32_t image_count;
    int32_t *mesh_prim_counts;
    int32_t inline_mesh_prim_counts[MESH_INLINE_IMAGE_MAP];
    uint32_t mesh_count;
    uint32_t primitive_count;
    char *err;
    size_t err_size;
} MeshValidator;

static bool validate_image_ref(MeshValidator *val, const cgltf_image *image) {
    if (image == NULL) {
        return true;
    }
    ptrdiff_t img_offset = image - val->data->images;
    bool valid_img_slot = img_offset >= 0 && (uint32_t)img_offset < val->image_count;
    if (valid_img_slot && val->image_checked[img_offset] != 0u) {
        return true;
    }
    bool ok = false;
    if (image->buffer_view != NULL) {
        const uint8_t *bytes = cgltf_buffer_view_data(image->buffer_view);
        if (bytes == NULL) {
            set_error(val->err, val->err_size, "missing buffer view data for texture");
            return false;
        }
        ok = validate_image_bytes(bytes, (size_t)image->buffer_view->size, val->err, val->err_size);
    } else if (image->uri != NULL) {
        if (strncmp(image->uri, "data:", 5u) == 0) {
            unsigned char *bytes = NULL;
            size_t byte_len = 0u;
            if (!decode_data_uri(image->uri, &bytes, &byte_len, val->err, val->err_size)) {
                return false;
            }
            ok = validate_image_bytes(bytes, byte_len, val->err, val->err_size);
            free(bytes);
        } else {
            size_t uri_len = strlen(image->uri);
            char *uri_copy = malloc(uri_len + 1u);
            if (uri_copy == NULL) {
                set_error(val->err, val->err_size, "out of memory resolving texture URI");
                return false;
            }
            memcpy(uri_copy, image->uri, uri_len + 1u);
            cgltf_decode_uri(uri_copy);
            char *resolved = tt_path_resolve(val->path, uri_copy);
            free(uri_copy);
            if (resolved == NULL) {
                set_error(val->err, val->err_size, "out of memory resolving texture path");
                return false;
            }
            char *file_bytes = NULL;
            size_t file_len = 0u;
            char reason[128];
            if (!read_file_bytes(resolved, &file_bytes, &file_len, reason, sizeof reason)) {
                set_error(val->err, val->err_size, "cannot read texture '%s': %s", resolved,
                          reason);
                free(resolved);
                return false;
            }
            free(resolved);
            ok = validate_image_bytes((const unsigned char *)file_bytes, file_len, val->err,
                                      val->err_size);
            free(file_bytes);
        }
    } else {
        set_error(val->err, val->err_size, "glTF image has neither bufferView nor uri");
        return false;
    }
    if (ok && valid_img_slot) {
        val->image_checked[img_offset] = 1u;
    }
    return ok;
}

static bool validate_mesh_primitives(MeshValidator *val, const cgltf_mesh *mesh) {
    ptrdiff_t mesh_offset = mesh - val->data->meshes;
    bool valid_mesh_slot = mesh_offset >= 0 && (uint32_t)mesh_offset < val->mesh_count;
    if (valid_mesh_slot && val->mesh_prim_counts[mesh_offset] >= 0) {
        val->primitive_count += (uint32_t)val->mesh_prim_counts[mesh_offset];
        return true;
    }
    uint32_t local_prims = 0u;
    for (cgltf_size i = 0u; i < mesh->primitives_count; ++i) {
        const cgltf_primitive *cprim = &mesh->primitives[i];
        if (cprim->type != cgltf_primitive_type_triangles) {
            continue;
        }
        const cgltf_accessor *pos_acc = find_attribute(cprim, cgltf_attribute_type_position, 0);
        if (pos_acc == NULL || pos_acc->count == 0u) {
            continue;
        }
        if (pos_acc->count > (cgltf_size)UINT32_MAX) {
            set_error(val->err, val->err_size, "primitive has too many vertices");
            return false;
        }
        uint32_t vertex_count = (uint32_t)pos_acc->count;
        uint32_t raw_index_count = 0u;
        if (cprim->indices != NULL) {
            if (cprim->indices->count > (cgltf_size)UINT32_MAX) {
                set_error(val->err, val->err_size, "primitive has too many indices");
                return false;
            }
            raw_index_count = (uint32_t)cprim->indices->count;
        } else {
            raw_index_count = vertex_count;
        }
        uint32_t index_count = (raw_index_count / 3u) * 3u;
        if (index_count == 0u) {
            continue;
        }
        if (!validate_indices_range(cprim->indices, vertex_count, index_count, val->err,
                                    val->err_size)) {
            return false;
        }
        const cgltf_image *base_image = NULL;
        if (cprim->material != NULL) {
            if (cprim->material->has_pbr_metallic_roughness) {
                if (cprim->material->pbr_metallic_roughness.base_color_texture.texture != NULL) {
                    base_image =
                        cprim->material->pbr_metallic_roughness.base_color_texture.texture->image;
                }
            } else if (cprim->material->has_pbr_specular_glossiness) {
                if (cprim->material->pbr_specular_glossiness.diffuse_texture.texture != NULL) {
                    base_image =
                        cprim->material->pbr_specular_glossiness.diffuse_texture.texture->image;
                }
            }
        }
        if (base_image != NULL && !validate_image_ref(val, base_image)) {
            return false;
        }
        local_prims += 1u;
    }
    if (valid_mesh_slot) {
        val->mesh_prim_counts[mesh_offset] = (int32_t)local_prims;
    }
    val->primitive_count += local_prims;
    return true;
}

static bool validate_node_recursive(MeshValidator *val, const cgltf_node *node) {
    if (node->mesh != NULL) {
        if (!validate_mesh_primitives(val, node->mesh)) {
            return false;
        }
    }
    for (cgltf_size i = 0u; i < node->children_count; ++i) {
        if (!validate_node_recursive(val, node->children[i])) {
            return false;
        }
    }
    return true;
}

bool tt_mesh_validate(const char *path, char *err, size_t err_size) {
    if (path == NULL || path[0] == '\0') {
        set_error(err, err_size, "mesh path is empty");
        return false;
    }

    CgltfArena arena;
    arena_init(&arena);

    cgltf_options options;
    memset(&options, 0, sizeof options);
    options.memory.alloc_func = arena_alloc;
    options.memory.free_func = arena_free_noop;
    options.memory.user_data = &arena;
    options.file.read = mesh_cgltf_read;
    options.file.release = mesh_cgltf_release;

    cgltf_data *data = NULL;
    cgltf_result res = cgltf_parse_file(&options, path, &data);
    if (res != cgltf_result_success) {
        arena_destroy(&arena);
        set_error(err, err_size, "failed to parse glTF '%s': %s", path, cgltf_result_string(res));
        return false;
    }

    res = cgltf_load_buffers(&options, data, path);
    if (res != cgltf_result_success) {
        cgltf_free(data);
        arena_destroy(&arena);
        set_error(err, err_size, "failed to load glTF buffers for '%s': %s", path,
                  cgltf_result_string(res));
        return false;
    }

    res = cgltf_validate(data);
    if (res != cgltf_result_success) {
        cgltf_free(data);
        arena_destroy(&arena);
        set_error(err, err_size, "invalid glTF '%s': %s", path, cgltf_result_string(res));
        return false;
    }

    MeshValidator val;
    memset(&val, 0, sizeof val);
    val.path = path;
    val.data = data;
    val.err = err;
    val.err_size = err_size;

    if (data->images_count > 0u) {
        val.image_count = (uint32_t)data->images_count;
        if (val.image_count <= MESH_INLINE_IMAGE_MAP) {
            val.image_checked = val.inline_image_checked;
        } else {
            val.image_checked = calloc((size_t)val.image_count, sizeof *val.image_checked);
            if (val.image_checked == NULL) {
                cgltf_free(data);
                arena_destroy(&arena);
                set_error(err, err_size, "out of memory validating mesh");
                return false;
            }
        }
    }

    if (data->meshes_count > 0u) {
        val.mesh_count = (uint32_t)data->meshes_count;
        if (val.mesh_count <= MESH_INLINE_IMAGE_MAP) {
            val.mesh_prim_counts = val.inline_mesh_prim_counts;
        } else {
            val.mesh_prim_counts = malloc((size_t)val.mesh_count * sizeof *val.mesh_prim_counts);
            if (val.mesh_prim_counts == NULL) {
                if (val.image_checked != val.inline_image_checked) {
                    free(val.image_checked);
                }
                cgltf_free(data);
                arena_destroy(&arena);
                set_error(err, err_size, "out of memory validating mesh");
                return false;
            }
        }
        for (uint32_t i = 0u; i < val.mesh_count; ++i) {
            val.mesh_prim_counts[i] = -1;
        }
    }

    bool ok = true;
    const cgltf_scene *scene = data->scene;
    if (scene == NULL && data->scenes_count > 0u) {
        scene = &data->scenes[0];
    }
    if (scene != NULL && scene->nodes_count > 0u) {
        for (cgltf_size i = 0u; i < scene->nodes_count && ok; ++i) {
            ok = validate_node_recursive(&val, scene->nodes[i]);
        }
    } else if (data->nodes_count > 0u) {
        for (cgltf_size i = 0u; i < data->nodes_count && ok; ++i) {
            if (data->nodes[i].parent == NULL) {
                ok = validate_node_recursive(&val, &data->nodes[i]);
            }
        }
    } else if (data->meshes_count > 0u) {
        for (cgltf_size i = 0u; i < data->meshes_count && ok; ++i) {
            ok = validate_mesh_primitives(&val, &data->meshes[i]);
        }
    }

    if (val.mesh_prim_counts != val.inline_mesh_prim_counts) {
        free(val.mesh_prim_counts);
    }
    if (val.image_checked != val.inline_image_checked) {
        free(val.image_checked);
    }
    cgltf_free(data);
    arena_destroy(&arena);

    if (!ok) {
        return false;
    }
    if (val.primitive_count == 0u) {
        set_error(err, err_size, "glTF '%s' contains no triangle primitives", path);
        return false;
    }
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
