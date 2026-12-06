#ifndef TATTIE_MESH_H
#define TATTIE_MESH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct TtMeshVertex {
    float pos[3];
    float normal[3];
    float uv[2];
} TtMeshVertex;

typedef struct TtTextureData {
    uint32_t width;
    uint32_t height;
    unsigned char *pixels;
} TtTextureData;

typedef struct TtPrimitive {
    TtMeshVertex *vertices;
    uint32_t vertex_count;
    uint32_t *indices;
    uint32_t index_count;
    float base_color_factor[4];
    int32_t base_color_texture;
    bool double_sided;
} TtPrimitive;

typedef struct TtMeshData {
    TtPrimitive *primitives;
    uint32_t primitive_count;
    TtTextureData *textures;
    uint32_t texture_count;
    float bounds_min[3];
    float bounds_max[3];
    float bounds_center[3];
    float bounds_radius;
} TtMeshData;

typedef struct TtMeshCacheEntry {
    char *path;
    TtMeshData mesh;
} TtMeshCacheEntry;

typedef struct TtMeshCache {
    TtMeshCacheEntry **entries;
    size_t count;
    size_t capacity;
} TtMeshCache;

bool tt_mesh_load(const char *path, TtMeshData *out, char *err, size_t err_size);
void tt_mesh_free(TtMeshData *mesh);
bool tt_mesh_validate(const char *path, char *err, size_t err_size);

void tt_mesh_cache_init(TtMeshCache *cache);
void tt_mesh_cache_free(TtMeshCache *cache);
const TtMeshData *tt_mesh_cache_get(TtMeshCache *cache, const char *path, char *err,
                                    size_t err_size);

#endif
