#include "cli_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "components.h"
#include "diag.h"
#include "fs.h"
#include "json_out.h"
#include "jsonc.h"
#include "mesh.h"
#include "scene.h"
#include "style.h"
#include "test_file.h"

#define TT_SCENE_EXTENSION ".jsonc"
#define TT_GLTF_EXTENSION ".gltf"
#define TT_GLB_EXTENSION ".glb"

static bool is_mesh_path(const char *path) {
    return tt_path_has_extension(path, TT_GLTF_EXTENSION) ||
           tt_path_has_extension(path, TT_GLB_EXTENSION);
}

static bool is_checkable_path(const char *path) {
    return tt_path_has_extension(path, TT_SCENE_EXTENSION) || is_mesh_path(path);
}

static bool collect_extension(const char *dir, const char *extension, TtPathList *files,
                              TtDiagnostics *diags) {
    TtPathList found;
    tt_path_list_init(&found);
    bool ok = tt_fs_collect_files(dir, extension, &found, diags);
    for (size_t i = 0; ok && i < found.count; ++i) {
        if (!tt_path_list_contains(files, found.items[i])) {
            ok = tt_path_list_push(files, found.items[i]);
        }
    }
    tt_path_list_free(&found);
    return ok;
}

static bool add_target(const char *path, TtPathList *files, TtDiagnostics *diags) {
    TtPathKind kind = tt_fs_path_kind(path);
    if (kind == TT_PATH_DIRECTORY) {
        return collect_extension(path, TT_SCENE_EXTENSION, files, diags) &&
               collect_extension(path, TT_GLTF_EXTENSION, files, diags) &&
               collect_extension(path, TT_GLB_EXTENSION, files, diags);
    }
    if (!is_checkable_path(path)) {
        return true;
    }
    if (tt_path_list_contains(files, path)) {
        return true;
    }
    return tt_path_list_push(files, path);
}

static char *resolve_mesh_ref(const char *scene_path, const char *relative) {
    char *resolved = tt_path_resolve(scene_path, relative);
    if (resolved == NULL) {
        return NULL;
    }
    if (tt_fs_path_kind(resolved) == TT_PATH_FILE) {
        return resolved;
    }
    if (relative[0] != '.' && relative[0] != '/' && relative[0] != '\\' &&
        tt_fs_path_kind(relative) == TT_PATH_FILE) {
        free(resolved);
        size_t len = strlen(relative);
        char *copy = malloc(len + 1u);
        if (copy != NULL) {
            memcpy(copy, relative, len + 1u);
        }
        return copy;
    }
    return resolved;
}

static void check_scene_meshes(const char *scene_path, TtDiagnostics *diags) {
    char *data = NULL;
    size_t len = 0u;
    char reason[256];
    if (!tt_fs_read_file(scene_path, &data, &len, reason, sizeof reason)) {
        return;
    }
    TtJsoncError parse_err;
    TtJsoncDoc *doc = tt_jsonc_parse(data, len, &parse_err);
    if (doc == NULL) {
        free(data);
        return;
    }
    const TtJsoncValue *root = tt_jsonc_root(doc);
    const TtJsoncValue *entities = root->kind == TT_JSONC_OBJECT ? tt_jsonc_get(root, "entities")
                                                                 : NULL;
    if (entities != NULL && entities->kind == TT_JSONC_ARRAY) {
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
            if (mesh_path == NULL || mesh_path->kind != TT_JSONC_STRING ||
                mesh_path->as.string.len == 0u ||
                memchr(mesh_path->as.string.data, '\0', mesh_path->as.string.len) != NULL ||
                !is_mesh_path(mesh_path->as.string.data)) {
                continue;
            }
            char *resolved = resolve_mesh_ref(scene_path, mesh_path->as.string.data);
            if (resolved == NULL) {
                diags->out_of_memory = true;
                break;
            }
            if (tt_fs_path_kind(resolved) == TT_PATH_FILE) {
                char err[512];
                err[0] = '\0';
                if (!tt_mesh_validate(resolved, err, sizeof err)) {
                    tt_diag_add(diags, TT_SEVERITY_ERROR, scene_path, mesh_path->line,
                                mesh_path->col, "invalid mesh '%s': %s", resolved,
                                err[0] != '\0' ? err : "failed to load glTF");
                    tt_diag_hint(diags, "run 'tattie check %s' to validate the glTF asset directly",
                                 resolved);
                }
            }
            free(resolved);
        }
    }
    tt_jsonc_free(doc);
    free(data);
}

static void check_file(const char *path, TtDiagnostics *diags) {
    if (is_mesh_path(path)) {
        char err[512];
        err[0] = '\0';
        if (!tt_mesh_validate(path, err, sizeof err)) {
            tt_diag_add(diags, TT_SEVERITY_ERROR, path, 0u, 0u, "invalid mesh: %s",
                        err[0] != '\0' ? err : "failed to load glTF");
        }
        return;
    }
    if (tt_path_has_extension(path, TT_STYLE_EXTENSION)) {
        (void)tt_style_load_file(path, NULL, diags);
        return;
    }
    if (!tt_path_has_extension(path, TT_TEST_EXTENSION)) {
        (void)tt_scene_check_file(path, diags);
        check_scene_meshes(path, diags);
        return;
    }
    TtTestFile test_file;
    (void)tt_test_file_load(path, &test_file, diags);
    (void)tt_test_file_check_scene(path, &test_file, diags);
    tt_test_file_free(&test_file);
}

static void print_summary(size_t files, const TtDiagnostics *diags) {
    size_t warnings = diags->count - diags->error_count;
    printf("%zu %s checked", files, files == 1u ? "file" : "files");
    if (diags->error_count == 0u) {
        fputs(", no errors", stdout);
    } else {
        printf(", %zu %s", diags->error_count, diags->error_count == 1u ? "error" : "errors");
    }
    if (warnings > 0u) {
        printf(", %zu %s", warnings, warnings == 1u ? "warning" : "warnings");
    }
    fputc('\n', stdout);
}

int tt_cmd_check(int argc, char **argv, bool json_mode) {
    TtPathList targets;
    tt_path_list_init(&targets);
    bool paths_only = false;
    bool ok = true;
    for (int i = 0; i < argc && ok; ++i) {
        const char *arg = argv[i];
        if (!paths_only && tt_cli_is_json_flag(arg)) {
            continue;
        }
        if (!paths_only && strcmp(arg, "--") == 0) {
            paths_only = true;
            continue;
        }
        if (!paths_only && arg[0] == '-' && arg[1] != '\0') {
            tt_path_list_free(&targets);
            return tt_cli_usage_error(json_mode, "check",
                                      "unknown option for check: '%s' (expected paths, --json)",
                                      arg);
        }
        ok = tt_path_list_push(&targets, arg);
    }
    if (ok && targets.count == 0u) {
        ok = tt_path_list_push(&targets, ".");
    }

    TtDiagnostics diags;
    tt_diag_init(&diags);
    TtPathList files;
    tt_path_list_init(&files);
    for (size_t i = 0; ok && i < targets.count; ++i) {
        ok = add_target(targets.items[i], &files, &diags);
    }
    for (size_t i = 0; ok && i < files.count; ++i) {
        check_file(files.items[i], &diags);
    }
    if (!ok || diags.out_of_memory) {
        tt_cli_error(json_mode, "check", "out of memory");
        tt_diag_free(&diags);
        tt_path_list_free(&files);
        tt_path_list_free(&targets);
        return TT_EXIT_FAILURE;
    }

    bool clean = diags.error_count == 0u;
    if (json_mode) {
        printf("{\"ok\":%s,\"command\":\"check\",\"files\":%zu,\"diagnostics\":",
               clean ? "true" : "false", files.count);
        tt_diag_write_json_array(stdout, &diags);
        fputs("}\n", stdout);
    } else {
        tt_diag_print_all_text(stdout, &diags);
        print_summary(files.count, &diags);
    }
    tt_diag_free(&diags);
    tt_path_list_free(&files);
    tt_path_list_free(&targets);
    return clean ? TT_EXIT_OK : TT_EXIT_FAILURE;
}
