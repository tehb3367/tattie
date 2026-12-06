#include "scene.h"

#include <stdlib.h>
#include <string.h>

#include "components.h"
#include "fs.h"
#include "jsonc.h"
#include "style.h"

#define CANNOT_READ_PREFIX "cannot read file: "

static bool check_style_ref(const char *scene_path, const TtJsoncValue *style_val,
                            TtStyle *out_style, bool *out_loaded, TtDiagnostics *diags) {
    *out_loaded = false;
    if (style_val == NULL || style_val->kind != TT_JSONC_STRING ||
        style_val->as.string.len == 0u ||
        memchr(style_val->as.string.data, '\0', style_val->as.string.len) != NULL) {
        return true;
    }
    char *resolved = tt_path_resolve_asset(scene_path, style_val->as.string.data);
    if (resolved == NULL) {
        diags->out_of_memory = true;
        return false;
    }
    TtDiagnostics style_diags;
    tt_diag_init(&style_diags);
    bool ok = tt_style_load_file(resolved, out_style, &style_diags);
    if (!ok) {
        const TtDiagnostic *first = style_diags.count > 0u ? &style_diags.items[0] : NULL;
        if (first != NULL && first->line == 0u) {
            const char *reason = first->message;
            if (strncmp(reason, CANNOT_READ_PREFIX, strlen(CANNOT_READ_PREFIX)) == 0) {
                reason += strlen(CANNOT_READ_PREFIX);
            }
            tt_diag_add(diags, TT_SEVERITY_ERROR, scene_path, style_val->line, style_val->col,
                        "cannot read style '%s': %s", resolved, reason);
            tt_diag_hint(diags, "style paths are relative to the scene file");
        } else {
            tt_diag_add(diags, TT_SEVERITY_ERROR, scene_path, style_val->line, style_val->col,
                        "style '%s' has %zu %s", resolved, style_diags.error_count,
                        style_diags.error_count == 1u ? "error" : "errors");
            if (first != NULL) {
                tt_diag_hint(diags, "first: %s:%u:%u: %s; run 'tattie check %s'", first->file,
                             (unsigned int)first->line, (unsigned int)first->col, first->message,
                             resolved);
            }
        }
    } else {
        *out_loaded = true;
    }
    tt_diag_free(&style_diags);
    free(resolved);
    return ok;
}

static bool check_mesh_refs(const char *scene_path, const TtJsoncValue *entities,
                            const TtStyle *style, bool has_style, TtDiagnostics *diags) {
    if (entities == NULL || entities->kind != TT_JSONC_ARRAY) {
        return true;
    }
    bool ok = true;
    for (size_t i = 0; i < entities->as.array.count; ++i) {
        const TtJsoncValue *entity = &entities->as.array.items[i];
        if (entity->kind != TT_JSONC_OBJECT) {
            continue;
        }
        const TtJsoncValue *mesh = tt_jsonc_get(entity, TT_MESH_COMPONENT);
        if (mesh == NULL || mesh->kind != TT_JSONC_OBJECT) {
            continue;
        }
        const TtJsoncValue *mesh_path = tt_jsonc_get(mesh, "path");
        if (mesh_path != NULL && mesh_path->kind == TT_JSONC_STRING &&
            mesh_path->as.string.len > 0u &&
            memchr(mesh_path->as.string.data, '\0', mesh_path->as.string.len) == NULL) {
            const char *raw = mesh_path->as.string.data;
            if (!tt_path_has_extension(raw, ".gltf") && !tt_path_has_extension(raw, ".glb")) {
                ok = false;
                tt_diag_add(diags, TT_SEVERITY_ERROR, scene_path, mesh_path->line, mesh_path->col,
                            "mesh path '%s' must end in .gltf or .glb", raw);
                tt_diag_hint(diags, "use a glTF 2.0 model such as \"assets/mascot.glb\"");
            } else {
                char *resolved = tt_path_resolve_asset(scene_path, raw);
                if (resolved == NULL) {
                    diags->out_of_memory = true;
                    return false;
                }
                if (tt_fs_path_kind(resolved) != TT_PATH_FILE) {
                    ok = false;
                    tt_diag_add(diags, TT_SEVERITY_ERROR, scene_path, mesh_path->line,
                                mesh_path->col, "cannot find mesh file '%s'", resolved);
                    tt_diag_hint(diags, "mesh paths are relative to the scene file");
                }
                free(resolved);
            }
        }
        const TtJsoncValue *palette_val = tt_jsonc_get(mesh, "palette_color");
        if (has_style && palette_val != NULL && palette_val->kind == TT_JSONC_STRING &&
            palette_val->as.string.len > 0u &&
            memchr(palette_val->as.string.data, '\0', palette_val->as.string.len) == NULL) {
            if (!tt_style_resolve_palette(style, palette_val->as.string.data, NULL)) {
                ok = false;
                tt_diag_add(diags, TT_SEVERITY_ERROR, scene_path, palette_val->line,
                            palette_val->col, "unknown palette color '%s' in style '%s'",
                            palette_val->as.string.data, style->name);
                if (style->palette_count > 0u) {
                    const char *names[TT_STYLE_MAX_PALETTE];
                    for (size_t p = 0; p < style->palette_count; ++p) {
                        names[p] = style->palette[p].name;
                    }
                    const char *suggestion =
                        tt_closest_name(palette_val->as.string.data, palette_val->as.string.len,
                                        names, style->palette_count);
                    if (suggestion != NULL) {
                        tt_diag_hint(diags, "did you mean '%s'?", suggestion);
                    } else {
                        char joined[512];
                        tt_join_names(joined, sizeof joined, names, style->palette_count);
                        tt_diag_hint(diags, "palette colors in '%s': %s", style->name, joined);
                    }
                }
            }
        }
    }
    return ok;
}

bool tt_scene_load_file(TtWorld *world, const char *path, TtScene *scene, TtDiagnostics *diags) {
    if (scene != NULL) {
        tt_scene_init(scene);
    }
    char *data = NULL;
    size_t len = 0;
    char reason[256];
    if (!tt_fs_read_file(path, &data, &len, reason, sizeof reason)) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, path, 0u, 0u, "cannot read file: %s", reason);
        return false;
    }
    bool ok = tt_scene_load_buffer(world, path, data, len, scene, diags);
    free(data);
    return ok;
}

static void hint_parse_error(TtDiagnostics *diags, const char *message) {
    if (strncmp(message, "expected ',' or ']'", 19) == 0) {
        tt_diag_hint(diags, "is a ',' missing after the previous array element?");
    } else if (strncmp(message, "expected ',' or '}'", 19) == 0) {
        tt_diag_hint(diags, "is a ',' missing after the previous key/value pair?");
    } else if (strncmp(message, "object keys must be double-quoted", 33) == 0) {
        tt_diag_hint(diags, "wrap the key in double quotes, e.g. \"version\": 1");
    }
}

bool tt_scene_check_file(const char *path, TtDiagnostics *diags) {
    char *data = NULL;
    size_t len = 0;
    char reason[256];
    if (!tt_fs_read_file(path, &data, &len, reason, sizeof reason)) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, path, 0u, 0u, "cannot read file: %s", reason);
        return false;
    }
    TtJsoncError err;
    TtJsoncDoc *doc = tt_jsonc_parse(data, len, &err);
    free(data);
    if (doc == NULL) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, path, err.line, err.col, "%s", err.message);
        hint_parse_error(diags, err.message);
        return false;
    }
    bool ok = tt_scene_load_doc(NULL, path, doc, NULL, diags);
    const TtJsoncValue *root = tt_jsonc_root(doc);
    if (root->kind == TT_JSONC_OBJECT) {
        TtStyle style;
        bool has_style = false;
        bool style_ok =
            check_style_ref(path, tt_jsonc_get(root, "style"), &style, &has_style, diags);
        bool mesh_ok =
            check_mesh_refs(path, tt_jsonc_get(root, "entities"), &style, has_style, diags);
        ok = ok && style_ok && mesh_ok;
    }
    tt_jsonc_free(doc);
    return ok && !diags->out_of_memory;
}
