#include "scene.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "components.h"
#include "fs.h"
#include "jsonc.h"
#include "schema.h"

#define TT_SCENE_INLINE_ENTITIES 8u
#define TT_SCENE_INLINE_SLOTS 64u
#define TT_SCENE_INLINE_COMP_BYTES 2048u
#define TT_SCENE_NAME_HT_THRESHOLD 16u
#define TT_SCENE_MAX_SLAB_BYTES ((size_t)1048576u)

typedef struct NameRecord {
    const char *name;
    uint32_t line;
    uint32_t col;
} NameRecord;

typedef struct SceneCompSlab {
    struct SceneCompSlab *next;
    size_t cap;
} SceneCompSlab;

typedef struct SceneBuild {
    const char *file;
    TtDiagnostics *diags;
    const TtComponentSchema *schemas;
    size_t schema_count;
    size_t name_schema_index;
    size_t entity_count;
    void **slots;
    const TtJsoncValue **entity_values;
    NameRecord *names;
    size_t name_count;
    size_t *name_ht;
    size_t name_ht_cap;
    SceneCompSlab *slabs;
    unsigned char *slab_ptr;
    unsigned char *slab_end;
    size_t next_slab_cap;
    char *style_path;
    bool need_style_path;
    bool ok;
    void *inline_slots[TT_SCENE_INLINE_SLOTS];
    const TtJsoncValue *inline_entity_values[TT_SCENE_INLINE_ENTITIES];
    NameRecord inline_names[TT_SCENE_INLINE_ENTITIES];
    union {
        unsigned char bytes[TT_SCENE_INLINE_COMP_BYTES];
        double align_d;
        void *align_p;
    } inline_comp;
} SceneBuild;

static const char *const top_level_keys[] = {"version", "style", "entities"};

void tt_scene_init(TtScene *scene) {
    scene->entities = NULL;
    scene->entity_count = 0;
    scene->style_path = NULL;
    scene->source_path = NULL;
    scene->overrides_path = NULL;
    scene->procedural_meshes = NULL;
    scene->procedural_mesh_count = 0u;
    scene->procedural_mesh_capacity = 0u;
}

void tt_scene_free(TtScene *scene) {
    free(scene->entities);
    free(scene->style_path);
    free(scene->source_path);
    free(scene->overrides_path);
    for (size_t i = 0; i < scene->procedural_mesh_count; ++i) {
        free(scene->procedural_meshes[i].key);
        tt_mesh_free(&scene->procedural_meshes[i].mesh);
    }
    free(scene->procedural_meshes);
    tt_scene_init(scene);
}

bool tt_scene_add_procedural_mesh(TtScene *scene, const char *key, TtMeshData *mesh) {
    if (scene == NULL || key == NULL || key[0] == '\0' || mesh == NULL) {
        return false;
    }
    if (scene->procedural_mesh_count == scene->procedural_mesh_capacity) {
        size_t next = scene->procedural_mesh_capacity == 0u ? 8u
                                                            : scene->procedural_mesh_capacity * 2u;
        TtSceneProceduralMesh *grown = realloc(scene->procedural_meshes, next * sizeof *grown);
        if (grown == NULL) {
            return false;
        }
        scene->procedural_meshes = grown;
        scene->procedural_mesh_capacity = next;
    }
    size_t len = strlen(key);
    char *copy = malloc(len + 1u);
    if (copy == NULL) {
        return false;
    }
    memcpy(copy, key, len + 1u);
    TtSceneProceduralMesh *slot = &scene->procedural_meshes[scene->procedural_mesh_count++];
    slot->key = copy;
    slot->mesh = *mesh;
    memset(mesh, 0, sizeof *mesh);
    return true;
}

static char *dup_text(const char *text) {
    if (text == NULL) {
        return NULL;
    }
    size_t len = strlen(text);
    char *copy = malloc(len + 1u);
    if (copy != NULL) {
        memcpy(copy, text, len + 1u);
    }
    return copy;
}

static char *resolve_asset_path(const char *scene_file, const char *relative) {
    if (scene_file == NULL || scene_file[0] == '\0') {
        return dup_text(relative);
    }
    char *resolved = tt_path_resolve(scene_file, relative);
    if (resolved == NULL) {
        return NULL;
    }
    if (tt_fs_path_kind(resolved) == TT_PATH_FILE) {
        return resolved;
    }
    if (relative[0] != '.' && relative[0] != '/' && relative[0] != '\\' &&
        tt_fs_path_kind(relative) == TT_PATH_FILE) {
        free(resolved);
        return dup_text(relative);
    }
    return resolved;
}

static bool key_is(const TtJsoncMember *member, const char *key) {
    return strlen(key) == member->key_len && memcmp(member->key, key, member->key_len) == 0;
}

static void error_at(SceneBuild *build, uint32_t line, uint32_t col, const char *message) {
    build->ok = false;
    tt_diag_add(build->diags, TT_SEVERITY_ERROR, build->file, line, col, "%s", message);
}

static void *slab_alloc(SceneBuild *build, size_t size, size_t align) {
    if (align < 8u) {
        align = 8u;
    }
    uintptr_t cur = (uintptr_t)build->slab_ptr;
    uintptr_t aligned = (cur + (align - 1u)) & ~(uintptr_t)(align - 1u);
    unsigned char *res = (unsigned char *)aligned;
    if (res <= build->slab_end && size <= (size_t)(build->slab_end - res)) {
        build->slab_ptr = res + size;
        return res;
    }
    size_t cap = size + align;
    if (cap < build->next_slab_cap) {
        cap = build->next_slab_cap;
    }
    if (build->next_slab_cap < TT_SCENE_MAX_SLAB_BYTES) {
        size_t doubled = build->next_slab_cap * 2u;
        build->next_slab_cap =
            doubled > TT_SCENE_MAX_SLAB_BYTES ? TT_SCENE_MAX_SLAB_BYTES : doubled;
    }
    if (cap > SIZE_MAX - sizeof(SceneCompSlab)) {
        return NULL;
    }
    SceneCompSlab *slab = malloc(sizeof(SceneCompSlab) + cap);
    if (slab == NULL) {
        return NULL;
    }
    slab->cap = cap;
    slab->next = build->slabs;
    build->slabs = slab;
    unsigned char *base = (unsigned char *)(slab + 1);
    uintptr_t addr = ((uintptr_t)base + (align - 1u)) & ~(uintptr_t)(align - 1u);
    res = (unsigned char *)addr;
    build->slab_ptr = res + size;
    build->slab_end = base + cap;
    return res;
}

static void free_build_mem(SceneBuild *build) {
    SceneCompSlab *slab = build->slabs;
    while (slab != NULL) {
        SceneCompSlab *next = slab->next;
        free(slab);
        slab = next;
    }
    build->slabs = NULL;
    if (build->slots != build->inline_slots) {
        free(build->slots);
    }
    build->slots = NULL;
    if (build->entity_values != build->inline_entity_values) {
        free(build->entity_values);
    }
    build->entity_values = NULL;
    if (build->names != build->inline_names) {
        free(build->names);
    }
    build->names = NULL;
    free(build->name_ht);
    build->name_ht = NULL;
}

static uint32_t hash_cstr(const char *s) {
    uint32_t h = 2166136261u;
    for (const unsigned char *p = (const unsigned char *)s; *p != 0u; ++p) {
        h ^= *p;
        h *= 16777619u;
    }
    h ^= h >> 16;
    h *= 0x85EBCA6Bu;
    h ^= h >> 13;
    return h;
}

static size_t find_name_index(const SceneBuild *build, const char *name) {
    if (build->name_ht != NULL) {
        size_t mask = build->name_ht_cap - 1u;
        size_t slot = hash_cstr(name) & mask;
        for (;;) {
            size_t entry = build->name_ht[slot];
            if (entry == 0u) {
                return SIZE_MAX;
            }
            size_t idx = entry - 1u;
            if (strcmp(build->names[idx].name, name) == 0) {
                return idx;
            }
            slot = (slot + 1u) & mask;
        }
    }
    for (size_t i = 0; i < build->name_count; ++i) {
        if (strcmp(build->names[i].name, name) == 0) {
            return i;
        }
    }
    return SIZE_MAX;
}

static void check_version(SceneBuild *build, const TtJsoncValue *root, const TtJsoncValue *value) {
    if (value == NULL) {
        error_at(build, root->line, root->col, "missing required key 'version'");
        tt_diag_hint(build->diags, "add \"version\": %d at the top of the scene", TT_SCENE_VERSION);
        return;
    }
    if (value->kind != TT_JSONC_NUMBER) {
        build->ok = false;
        tt_diag_add(build->diags, TT_SEVERITY_ERROR, build->file, value->line, value->col,
                    "expected 'version' to be a number, got %s", tt_jsonc_kind_name(value->kind));
        tt_diag_hint(build->diags, "write it as \"version\": %d", TT_SCENE_VERSION);
        return;
    }
    if (value->as.number.value != (double)TT_SCENE_VERSION) {
        build->ok = false;
        tt_diag_add(build->diags, TT_SEVERITY_ERROR, build->file, value->line, value->col,
                    "unsupported scene version %g", value->as.number.value);
        tt_diag_hint(build->diags, "the only supported version is %d", TT_SCENE_VERSION);
    }
}

static void check_style(SceneBuild *build, const TtJsoncValue *value) {
    if (value->kind != TT_JSONC_STRING || value->as.string.len == 0u ||
        memchr(value->as.string.data, '\0', value->as.string.len) != NULL) {
        build->ok = false;
        tt_diag_add(build->diags, TT_SEVERITY_ERROR, build->file, value->line, value->col,
                    "expected 'style' to be a non-empty style file path");
        tt_diag_hint(build->diags,
                     "write it as \"style\": \"../styles/street.style.jsonc\" (relative to this "
                     "scene)");
        return;
    }
    if (!build->need_style_path) {
        return;
    }
    build->style_path = resolve_asset_path(build->file, value->as.string.data);
    if (build->style_path == NULL) {
        build->ok = false;
        build->diags->out_of_memory = true;
    }
}

static void hint_unknown_component(SceneBuild *build, const TtJsoncMember *member) {
    const char *names[TT_SCHEMA_MAX_COMPONENTS];
    size_t count = tt_schema_names(names, TT_SCHEMA_MAX_COMPONENTS);
    const char *suggestion = tt_closest_name(member->key, member->key_len, names, count);
    if (suggestion != NULL) {
        tt_diag_hint(build->diags, "did you mean '%s'?", suggestion);
        return;
    }
    for (size_t i = 0; i < count; ++i) {
        const TtComponentSchema *schema = &build->schemas[i];
        if (!schema->shorthand &&
            tt_schema_field_find(schema, member->key, member->key_len) != NULL) {
            tt_diag_hint(build->diags,
                         "'%.*s' is a field of component '%s'; write it as \"%s\": { \"%.*s\": "
                         "... }",
                         (int)member->key_len, member->key, schema->name, schema->name,
                         (int)member->key_len, member->key);
            return;
        }
    }
    char joined[512];
    tt_join_names(joined, sizeof joined, names, count);
    tt_diag_hint(build->diags, "known components: %s", joined);
}

static bool push_name(SceneBuild *build, const char *name, const TtJsoncValue *value) {
    if (build->name_ht != NULL) {
        size_t mask = build->name_ht_cap - 1u;
        size_t slot = hash_cstr(name) & mask;
        for (;;) {
            size_t entry = build->name_ht[slot];
            if (entry == 0u) {
                size_t idx = build->name_count++;
                NameRecord *record = &build->names[idx];
                record->name = name;
                record->line = value->line;
                record->col = value->col;
                build->name_ht[slot] = idx + 1u;
                return true;
            }
            size_t idx = entry - 1u;
            if (strcmp(build->names[idx].name, name) == 0) {
                build->ok = false;
                tt_diag_add(build->diags, TT_SEVERITY_ERROR, build->file, value->line, value->col,
                            "duplicate entity name '%s'", name);
                tt_diag_hint(build->diags,
                             "'%s' is already used by the entity at line %u:%u; entity names must "
                             "be unique within a scene",
                             name, (unsigned int)build->names[idx].line,
                             (unsigned int)build->names[idx].col);
                return false;
            }
            slot = (slot + 1u) & mask;
        }
    }
    for (size_t i = 0; i < build->name_count; ++i) {
        if (strcmp(build->names[i].name, name) == 0) {
            build->ok = false;
            tt_diag_add(build->diags, TT_SEVERITY_ERROR, build->file, value->line, value->col,
                        "duplicate entity name '%s'", name);
            tt_diag_hint(build->diags,
                         "'%s' is already used by the entity at line %u:%u; entity names must be "
                         "unique within a scene",
                         name, (unsigned int)build->names[i].line,
                         (unsigned int)build->names[i].col);
            return false;
        }
    }
    NameRecord *record = &build->names[build->name_count++];
    record->name = name;
    record->line = value->line;
    record->col = value->col;
    return true;
}

static void decode_entity(SceneBuild *build, size_t index, const TtJsoncValue *entity) {
    if (entity->kind != TT_JSONC_OBJECT) {
        build->ok = false;
        tt_diag_add(build->diags, TT_SEVERITY_ERROR, build->file, entity->line, entity->col,
                    "expected entity to be an object, got %s", tt_jsonc_kind_name(entity->kind));
        tt_diag_hint(build->diags,
                     "write each entity as { \"name\": \"...\", \"transform\": { ... } }");
        return;
    }
    void **slots = &build->slots[index * build->schema_count];
    const TtJsoncValue *name_value = NULL;
    void *name_data = NULL;
    bool saw_name = false;
    const TtJsoncMember *members = entity->as.object.members;
    size_t member_count = entity->as.object.count;
    for (size_t i = 0; i < member_count; ++i) {
        const TtJsoncMember *member = &members[i];
        const TtComponentSchema *schema = tt_schema_find(member->key, member->key_len);
        if (schema == NULL) {
            build->ok = false;
            tt_diag_add(build->diags, TT_SEVERITY_ERROR, build->file, member->key_line,
                        member->key_col, "unknown component '%.*s'", (int)member->key_len,
                        member->key);
            hint_unknown_component(build, member);
            continue;
        }
        size_t schema_index = (size_t)(schema - build->schemas);
        if (schema_index == build->name_schema_index) {
            saw_name = true;
        }
        void *data = slab_alloc(build, schema->size, schema->alignment);
        if (data == NULL) {
            build->ok = false;
            error_at(build, member->key_line, member->key_col, "out of memory");
            continue;
        }
        tt_schema_init_defaults(schema, data);
        if (!tt_schema_decode_component(schema, &member->value, data, build->file, build->diags)) {
            build->ok = false;
            continue;
        }
        slots[schema_index] = data;
        if (schema_index == build->name_schema_index) {
            name_value = &member->value;
            name_data = data;
        }
    }
    if (!saw_name) {
        error_at(build, entity->line, entity->col, "entity is missing required 'name'");
        tt_diag_hint(build->diags, "add \"name\": \"<unique name>\"; names identify entities for "
                                   "'tattie inspect --entity' and cameras");
        return;
    }
    if (name_data == NULL) {
        return;
    }
    const TtName *name = name_data;
    if (name->value[0] == '\0') {
        build->ok = false;
        tt_diag_add(build->diags, TT_SEVERITY_ERROR, build->file, name_value->line,
                    name_value->col, "entity name must not be empty");
        return;
    }
    (void)push_name(build, name->value, name_value);
}

static bool commit(SceneBuild *build, TtWorld *world, TtScene *scene) {
    TtEntity *entities = NULL;
    if (build->entity_count > 0u) {
        entities = calloc(build->entity_count, sizeof *entities);
        if (entities == NULL) {
            error_at(build, 1u, 1u, "out of memory");
            return false;
        }
    }
    TtComponentId comp_ids[TT_SCHEMA_MAX_COMPONENTS];
    size_t cached_limit = build->schema_count < TT_SCHEMA_MAX_COMPONENTS ? build->schema_count
                                                                         : TT_SCHEMA_MAX_COMPONENTS;
    for (size_t c = 0; c < cached_limit; ++c) {
        comp_ids[c] = TT_COMPONENT_INVALID;
    }
    size_t created = 0;
    for (size_t e = 0; e < build->entity_count; ++e) {
        const TtJsoncValue *where = build->entity_values[e];
        TtEntity entity = tt_entity_create(world);
        if (entity == TT_ENTITY_NULL) {
            error_at(build, where->line, where->col, "failed to create entity (world is full)");
            break;
        }
        entities[created++] = entity;
        bool ok = true;
        void **slots = &build->slots[e * build->schema_count];
        for (size_t c = 0; c < build->schema_count && ok; ++c) {
            void *data = slots[c];
            if (data == NULL) {
                continue;
            }
            const TtComponentSchema *schema = &build->schemas[c];
            TtComponentId id;
            if (c < cached_limit && comp_ids[c] != TT_COMPONENT_INVALID) {
                id = comp_ids[c];
            } else {
                id = tt_schema_ensure_registered(world, schema);
                if (c < cached_limit) {
                    comp_ids[c] = id;
                }
            }
            if (id == TT_COMPONENT_INVALID) {
                build->ok = false;
                tt_diag_add(build->diags, TT_SEVERITY_ERROR, build->file, where->line, where->col,
                            "failed to register component '%s'", schema->name);
                ok = false;
            } else if (tt_component_set(world, entity, id, data) == NULL) {
                build->ok = false;
                tt_diag_add(build->diags, TT_SEVERITY_ERROR, build->file, where->line, where->col,
                            "failed to add component '%s'", schema->name);
                ok = false;
            }
        }
        if (!ok) {
            break;
        }
    }
    if (!build->ok) {
        for (size_t i = 0; i < created; ++i) {
            (void)tt_entity_destroy(world, entities[i]);
        }
        free(entities);
        return false;
    }
    if (scene != NULL) {
        scene->entities = entities;
        scene->entity_count = build->entity_count;
        scene->style_path = build->style_path;
        build->style_path = NULL;
        scene->source_path = dup_text(build->file);
        if (build->file != NULL && scene->source_path == NULL) {
            build->diags->out_of_memory = true;
            tt_scene_free(scene);
            return false;
        }
    } else {
        free(entities);
    }
    tt_camera_rig_sync(world);
    return true;
}

static void check_camera_target_ref(SceneBuild *build, const TtJsoncValue *entity_val,
                                    const char *component_name, const char *target_name) {
    if (target_name == NULL || target_name[0] == '\0') {
        return;
    }
    if (find_name_index(build, target_name) != SIZE_MAX) {
        return;
    }
    const TtJsoncValue *comp = tt_jsonc_get(entity_val, component_name);
    const TtJsoncValue *field = comp != NULL ? tt_jsonc_get(comp, "target_entity") : NULL;
    const TtJsoncValue *where = field != NULL ? field : (comp != NULL ? comp : entity_val);
    build->ok = false;
    tt_diag_add(build->diags, TT_SEVERITY_ERROR, build->file, where->line, where->col,
                "%s 'target_entity' references unknown entity '%s'", component_name, target_name);
    if (build->name_count > 0u) {
        const char **names = malloc(build->name_count * sizeof *names);
        if (names != NULL) {
            for (size_t i = 0; i < build->name_count; ++i) {
                names[i] = build->names[i].name;
            }
            const char *suggestion =
                tt_closest_name(target_name, strlen(target_name), names, build->name_count);
            if (suggestion != NULL) {
                tt_diag_hint(build->diags, "did you mean '%s'?", suggestion);
            } else {
                char joined[512];
                tt_join_names(joined, sizeof joined, names, build->name_count);
                tt_diag_hint(build->diags, "entities in this scene: %s", joined);
            }
            free(names);
        }
    }
}

static void validate_camera_targets(SceneBuild *build) {
    const TtComponentSchema *orbit_schema =
        tt_schema_find(TT_ORBIT_CAMERA_COMPONENT, strlen(TT_ORBIT_CAMERA_COMPONENT));
    const TtComponentSchema *follow_schema =
        tt_schema_find(TT_FOLLOW_CAMERA_COMPONENT, strlen(TT_FOLLOW_CAMERA_COMPONENT));
    size_t orbit_index = orbit_schema != NULL ? (size_t)(orbit_schema - build->schemas)
                                              : build->schema_count;
    size_t follow_index = follow_schema != NULL ? (size_t)(follow_schema - build->schemas)
                                                : build->schema_count;
    for (size_t e = 0; e < build->entity_count; ++e) {
        void **slots = &build->slots[e * build->schema_count];
        if (orbit_index < build->schema_count && slots[orbit_index] != NULL) {
            const TtOrbitCamera *orbit = slots[orbit_index];
            check_camera_target_ref(build, build->entity_values[e], TT_ORBIT_CAMERA_COMPONENT,
                                    orbit->target_entity);
        }
        if (follow_index < build->schema_count && slots[follow_index] != NULL) {
            const TtFollowCamera *follow = slots[follow_index];
            check_camera_target_ref(build, build->entity_values[e], TT_FOLLOW_CAMERA_COMPONENT,
                                    follow->target_entity);
        }
    }
}

static void decode_entities(SceneBuild *build, const TtJsoncValue *value) {
    if (value->kind != TT_JSONC_ARRAY) {
        build->ok = false;
        tt_diag_add(build->diags, TT_SEVERITY_ERROR, build->file, value->line, value->col,
                    "expected 'entities' to be an array, got %s", tt_jsonc_kind_name(value->kind));
        tt_diag_hint(build->diags, "write it as \"entities\": [ { \"name\": \"...\" } ]");
        return;
    }
    size_t count = value->as.array.count;
    if (count == 0u) {
        return;
    }
    size_t slot_total = count * build->schema_count;
    if (slot_total <= TT_SCENE_INLINE_SLOTS) {
        memset(build->inline_slots, 0, slot_total * sizeof *build->inline_slots);
        build->slots = build->inline_slots;
    } else {
        build->slots = calloc(slot_total, sizeof *build->slots);
    }
    if (count <= TT_SCENE_INLINE_ENTITIES) {
        build->entity_values = build->inline_entity_values;
        build->names = build->inline_names;
    } else {
        build->entity_values = malloc(count * sizeof *build->entity_values);
        build->names = malloc(count * sizeof *build->names);
    }
    if (count > TT_SCENE_NAME_HT_THRESHOLD) {
        size_t cap = 64u;
        while (cap < count * 2u) {
            cap *= 2u;
        }
        build->name_ht = calloc(cap, sizeof *build->name_ht);
        build->name_ht_cap = cap;
        if (build->name_ht == NULL) {
            error_at(build, value->line, value->col, "out of memory");
            return;
        }
    }
    if (build->slots == NULL || build->entity_values == NULL || build->names == NULL) {
        error_at(build, value->line, value->col, "out of memory");
        return;
    }
    size_t est_comp = count * 256u;
    if (est_comp > TT_SCENE_MAX_SLAB_BYTES) {
        est_comp = TT_SCENE_MAX_SLAB_BYTES;
    }
    if (est_comp > build->next_slab_cap) {
        build->next_slab_cap = est_comp;
    }
    build->entity_count = count;
    const TtJsoncValue *items = value->as.array.items;
    for (size_t i = 0; i < count; ++i) {
        build->entity_values[i] = &items[i];
        decode_entity(build, i, &items[i]);
    }
    validate_camera_targets(build);
}

static void init_build(SceneBuild *build, const char *file, TtDiagnostics *diags,
                       bool need_style_path) {
    build->file = file;
    build->diags = diags;
    build->schemas = tt_builtin_component_schemas(&build->schema_count);
    const TtComponentSchema *name_schema =
        tt_schema_find(TT_NAME_COMPONENT, strlen(TT_NAME_COMPONENT));
    build->name_schema_index =
        name_schema != NULL ? (size_t)(name_schema - build->schemas) : build->schema_count;
    build->entity_count = 0u;
    build->slots = NULL;
    build->entity_values = NULL;
    build->names = NULL;
    build->name_count = 0u;
    build->name_ht = NULL;
    build->name_ht_cap = 0u;
    build->slabs = NULL;
    build->slab_ptr = build->inline_comp.bytes;
    build->slab_end = build->inline_comp.bytes + sizeof build->inline_comp.bytes;
    build->next_slab_cap = 16384u;
    build->style_path = NULL;
    build->need_style_path = need_style_path;
    build->ok = true;
}

bool tt_scene_load_doc(TtWorld *world, const char *file, const TtJsoncDoc *doc, TtScene *scene,
                       TtDiagnostics *diags) {
    if (scene != NULL) {
        tt_scene_init(scene);
    }
    SceneBuild build;
    init_build(&build, file, diags, scene != NULL);

    const TtJsoncValue *root = tt_jsonc_root(doc);
    if (root->kind != TT_JSONC_OBJECT) {
        build.ok = false;
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, root->line, root->col,
                    "expected the scene to be an object, got %s", tt_jsonc_kind_name(root->kind));
        tt_diag_hint(diags, "a scene looks like { \"version\": 1, \"entities\": [ ... ] }");
        return false;
    }

    const TtJsoncValue *version = NULL;
    const TtJsoncValue *style = NULL;
    const TtJsoncValue *entities = NULL;
    for (size_t i = 0; i < root->as.object.count; ++i) {
        const TtJsoncMember *member = &root->as.object.members[i];
        if (key_is(member, "version")) {
            version = &member->value;
        } else if (key_is(member, "style")) {
            style = &member->value;
        } else if (key_is(member, "entities")) {
            entities = &member->value;
        } else {
            build.ok = false;
            tt_diag_add(diags, TT_SEVERITY_ERROR, file, member->key_line, member->key_col,
                        "unknown top-level key '%.*s'", (int)member->key_len, member->key);
            const char *suggestion =
                tt_closest_name(member->key, member->key_len, top_level_keys,
                                sizeof top_level_keys / sizeof top_level_keys[0]);
            if (suggestion != NULL) {
                tt_diag_hint(diags, "did you mean '%s'?", suggestion);
            } else {
                tt_diag_hint(diags, "valid top-level keys are 'version', 'style' and 'entities'");
            }
        }
    }
    check_version(&build, root, version);
    if (style != NULL) {
        check_style(&build, style);
    }
    if (entities != NULL) {
        decode_entities(&build, entities);
    }

    bool ok = build.ok && !diags->out_of_memory;
    if (ok && world != NULL) {
        ok = commit(&build, world, scene);
    } else if (ok && scene != NULL) {
        scene->style_path = build.style_path;
        build.style_path = NULL;
        scene->source_path = dup_text(file);
        if (file != NULL && scene->source_path == NULL) {
            diags->out_of_memory = true;
            ok = false;
        }
    }
    free(build.style_path);
    free_build_mem(&build);
    return ok;
}

bool tt_scene_load_buffer(TtWorld *world, const char *file, const char *src, size_t len,
                          TtScene *scene, TtDiagnostics *diags) {
    if (scene != NULL) {
        tt_scene_init(scene);
    }
    TtJsoncError err;
    TtJsoncDoc *doc = tt_jsonc_parse(src, len, &err);
    if (doc == NULL) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, err.line, err.col, "%s", err.message);
        tt_diag_hint_parse_error(diags, err.message);
        return false;
    }
    bool ok = tt_scene_load_doc(world, file, doc, scene, diags);
    tt_jsonc_free(doc);
    return ok;
}

static void check_spawn_target(SceneBuild *build, TtWorld *world, const TtScene *scene,
                               const TtJsoncValue *entity_val, const char *component_name,
                               const char *target_name) {
    if (target_name == NULL || target_name[0] == '\0') {
        return;
    }
    if (build->name_count == 1u && strcmp(build->names[0].name, target_name) == 0) {
        return;
    }
    if (tt_scene_find_entity(world, scene, target_name) != TT_ENTITY_NULL) {
        return;
    }
    const TtJsoncValue *comp = tt_jsonc_get(entity_val, component_name);
    const TtJsoncValue *field = comp != NULL ? tt_jsonc_get(comp, "target_entity") : NULL;
    const TtJsoncValue *where = field != NULL ? field : (comp != NULL ? comp : entity_val);
    build->ok = false;
    tt_diag_add(build->diags, TT_SEVERITY_ERROR, build->file, where->line, where->col,
                "%s 'target_entity' references unknown entity '%s'", component_name, target_name);
    tt_diag_hint(build->diags, "spawn '%s' first or name an entity already in the scene",
                 target_name);
}

static void validate_spawn_targets(SceneBuild *build, TtWorld *world, const TtScene *scene) {
    const TtComponentSchema *orbit_schema =
        tt_schema_find(TT_ORBIT_CAMERA_COMPONENT, strlen(TT_ORBIT_CAMERA_COMPONENT));
    const TtComponentSchema *follow_schema =
        tt_schema_find(TT_FOLLOW_CAMERA_COMPONENT, strlen(TT_FOLLOW_CAMERA_COMPONENT));
    if (orbit_schema != NULL) {
        const TtOrbitCamera *orbit = build->slots[orbit_schema - build->schemas];
        if (orbit != NULL) {
            check_spawn_target(build, world, scene, build->entity_values[0],
                               TT_ORBIT_CAMERA_COMPONENT, orbit->target_entity);
        }
    }
    if (follow_schema != NULL) {
        const TtFollowCamera *follow = build->slots[follow_schema - build->schemas];
        if (follow != NULL) {
            check_spawn_target(build, world, scene, build->entity_values[0],
                               TT_FOLLOW_CAMERA_COMPONENT, follow->target_entity);
        }
    }
}

bool tt_scene_spawn_buffer(TtWorld *world, TtScene *scene, const char *file, const char *src,
                           size_t len, TtEntity *out_entity, TtDiagnostics *diags) {
    *out_entity = TT_ENTITY_NULL;
    TtJsoncError err;
    TtJsoncDoc *doc = tt_jsonc_parse(src, len, &err);
    if (doc == NULL) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, err.line, err.col, "%s", err.message);
        tt_diag_hint_parse_error(diags, err.message);
        return false;
    }
    SceneBuild build;
    init_build(&build, file, diags, false);
    const TtJsoncValue *root = tt_jsonc_root(doc);
    if (build.schema_count <= TT_SCENE_INLINE_SLOTS) {
        memset(build.inline_slots, 0, build.schema_count * sizeof *build.inline_slots);
        build.slots = build.inline_slots;
    } else {
        build.slots = calloc(build.schema_count, sizeof *build.slots);
    }
    if (build.slots == NULL) {
        error_at(&build, root->line, root->col, "out of memory");
    } else {
        build.entity_count = 1u;
        build.inline_entity_values[0] = root;
        build.entity_values = build.inline_entity_values;
        build.names = build.inline_names;
        decode_entity(&build, 0u, root);
    }
    if (build.ok && build.name_count == 1u &&
        tt_scene_find_entity(world, scene, build.names[0].name) != TT_ENTITY_NULL) {
        build.ok = false;
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, build.names[0].line, build.names[0].col,
                    "an entity named '%s' already exists in the scene", build.names[0].name);
        tt_diag_hint(diags, "entity names must be unique; pick another name");
    }
    if (build.ok) {
        validate_spawn_targets(&build, world, scene);
    }
    TtScene spawned;
    tt_scene_init(&spawned);
    bool ok = build.ok && !diags->out_of_memory;
    TtEntity *grown = NULL;
    if (ok) {
        grown = realloc(scene->entities, (scene->entity_count + 1u) * sizeof *grown);
        if (grown == NULL) {
            error_at(&build, root->line, root->col, "out of memory");
            ok = false;
        } else {
            scene->entities = grown;
        }
    }
    if (ok) {
        ok = commit(&build, world, &spawned);
    }
    if (ok) {
        scene->entities[scene->entity_count++] = spawned.entities[0];
        *out_entity = spawned.entities[0];
    }
    tt_scene_free(&spawned);
    free_build_mem(&build);
    tt_jsonc_free(doc);
    return ok;
}

const char *tt_scene_entity_name(TtWorld *world, TtEntity entity) {
    TtComponentId id = tt_component_find(world, TT_NAME_COMPONENT);
    if (id == TT_COMPONENT_INVALID) {
        return NULL;
    }
    const TtName *name = tt_component_get(world, entity, id);
    return name != NULL ? name->value : NULL;
}

TtEntity tt_scene_find_entity(TtWorld *world, const TtScene *scene, const char *name) {
    TtComponentId id = tt_component_find(world, TT_NAME_COMPONENT);
    if (id == TT_COMPONENT_INVALID) {
        return TT_ENTITY_NULL;
    }
    for (size_t i = 0; i < scene->entity_count; ++i) {
        const TtName *entity_name = tt_component_get(world, scene->entities[i], id);
        if (entity_name != NULL && strcmp(entity_name->value, name) == 0) {
            return scene->entities[i];
        }
    }
    return TT_ENTITY_NULL;
}
