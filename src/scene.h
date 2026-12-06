#ifndef TATTIE_SCENE_H
#define TATTIE_SCENE_H

#include <stdbool.h>
#include <stddef.h>

#include "diag.h"
#include "ecs.h"
#include "mesh.h"

#define TT_SCENE_VERSION 1

typedef struct TtSceneProceduralMesh {
    char *key;
    TtMeshData mesh;
} TtSceneProceduralMesh;

typedef struct TtScene {
    TtEntity *entities;
    size_t entity_count;
    char *style_path;
    char *source_path;
    char *overrides_path;
    TtSceneProceduralMesh *procedural_meshes;
    size_t procedural_mesh_count;
    size_t procedural_mesh_capacity;
} TtScene;

void tt_scene_init(TtScene *scene);
void tt_scene_free(TtScene *scene);
bool tt_scene_add_procedural_mesh(TtScene *scene, const char *key, TtMeshData *mesh);

struct TtJsoncDoc;

bool tt_scene_load_doc(TtWorld *world, const char *file, const struct TtJsoncDoc *doc,
                       TtScene *scene, TtDiagnostics *diags);
bool tt_scene_load_buffer(TtWorld *world, const char *file, const char *src, size_t len,
                          TtScene *scene, TtDiagnostics *diags);
bool tt_scene_spawn_buffer(TtWorld *world, TtScene *scene, const char *file, const char *src,
                           size_t len, TtEntity *out_entity, TtDiagnostics *diags);
bool tt_scene_load_file(TtWorld *world, const char *path, TtScene *scene, TtDiagnostics *diags);
bool tt_scene_check_file(const char *path, TtDiagnostics *diags);

TtEntity tt_scene_find_entity(TtWorld *world, const TtScene *scene, const char *name);
const char *tt_scene_entity_name(TtWorld *world, TtEntity entity);

#endif
