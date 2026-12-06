#include "cli_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "components.h"
#include "diag.h"
#include "json_out.h"
#include "scene.h"
#include "schema.h"
#include "world_state.h"


static char *format_message(const char *prefix, const char *value, const char *suffix) {
    size_t len = strlen(prefix) + strlen(value) + strlen(suffix) + 1u;
    char *message = malloc(len);
    if (message != NULL) {
        snprintf(message, len, "%s%s%s", prefix, value, suffix);
    }
    return message;
}

static int report_unknown_entity(bool json_mode, const char *path, TtWorld *world,
                                 const TtScene *scene, const char *wanted) {
    size_t count = scene->entity_count;
    const char **names = calloc(count > 0u ? count : 1u, sizeof *names);
    if (names == NULL) {
        tt_cli_error(json_mode, "inspect", "out of memory");
        return TT_EXIT_FAILURE;
    }
    for (size_t i = 0; i < count; ++i) {
        const char *name = tt_scene_entity_name(world, scene->entities[i]);
        names[i] = name != NULL ? name : "";
    }
    const char *suggestion = tt_closest_name(wanted, strlen(wanted), names, count);
    char *message = format_message("unknown entity '", wanted, "'");
    char *hint = suggestion != NULL ? format_message("did you mean '", suggestion, "'?") : NULL;
    if (json_mode) {
        fputs("{\"ok\":false,\"command\":\"inspect\",\"scene\":", stdout);
        tt_json_write_string(stdout, path);
        fputs(",\"error\":", stdout);
        tt_json_write_string(stdout, message != NULL ? message : "unknown entity");
        fputs(",\"hint\":", stdout);
        tt_json_write_string(stdout, hint);
        fputs(",\"available\":[", stdout);
        for (size_t i = 0; i < count; ++i) {
            if (i > 0u) {
                fputc(',', stdout);
            }
            tt_json_write_string(stdout, names[i]);
        }
        fputs("]}\n", stdout);
    } else {
        fprintf(stderr, "tattie: error: %s\n", message != NULL ? message : "unknown entity");
        if (hint != NULL) {
            fprintf(stderr, "  hint: %s\n", hint);
        }
        fputs("  available entities:", stderr);
        for (size_t i = 0; i < count; ++i) {
            fprintf(stderr, "%s %s", i > 0u ? "," : "", names[i]);
        }
        fputs(count == 0u ? " (none)\n" : "\n", stderr);
    }
    free(hint);
    free(message);
    free(names);
    return TT_EXIT_FAILURE;
}

static int report_scene_errors(bool json_mode, const char *path, const TtDiagnostics *diags) {
    if (json_mode) {
        fputs("{\"ok\":false,\"command\":\"inspect\",\"scene\":", stdout);
        tt_json_write_string(stdout, path);
        fputs(",\"diagnostics\":", stdout);
        tt_diag_write_json_array(stdout, diags);
        fputs("}\n", stdout);
    } else {
        tt_diag_print_all_text(stderr, diags);
        fprintf(stderr, "tattie: error: %s has %zu %s\n", path, diags->error_count,
                diags->error_count == 1u ? "error" : "errors");
    }
    return TT_EXIT_FAILURE;
}

static void print_scene(bool json_mode, const char *path, TtWorld *world, const TtScene *scene,
                        TtEntity only) {
    if (json_mode) {
        fputs("{\"ok\":true,\"command\":\"inspect\",\"scene\":", stdout);
        tt_json_write_string(stdout, path);
        if (only != TT_ENTITY_NULL) {
            fputs(",\"entity\":", stdout);
            tt_world_write_entity_json(stdout, world, only);
        } else {
            fputs(",\"entities\":[", stdout);
            for (size_t i = 0; i < scene->entity_count; ++i) {
                if (i > 0u) {
                    fputc(',', stdout);
                }
                tt_world_write_entity_json(stdout, world, scene->entities[i]);
            }
            fputc(']', stdout);
        }
        fputs("}\n", stdout);
        return;
    }
    if (only != TT_ENTITY_NULL) {
        tt_world_print_entity_text(stdout, world, only);
        return;
    }
    printf("%s: %zu %s\n", path, scene->entity_count,
           scene->entity_count == 1u ? "entity" : "entities");
    for (size_t i = 0; i < scene->entity_count; ++i) {
        fputc('\n', stdout);
        tt_world_print_entity_text(stdout, world, scene->entities[i]);
    }
}

int tt_cmd_inspect(int argc, char **argv, bool json_mode) {
    const char *path = NULL;
    const char *entity_name = NULL;
    bool paths_only = false;
    for (int i = 0; i < argc; ++i) {
        const char *arg = argv[i];
        if (!paths_only && tt_cli_is_json_flag(arg)) {
            continue;
        }
        if (!paths_only && strcmp(arg, "--") == 0) {
            paths_only = true;
            continue;
        }
        if (!paths_only && strcmp(arg, "--entity") == 0) {
            if (i + 1 >= argc) {
                return tt_cli_usage_error(json_mode, "inspect", "option --entity needs a name");
            }
            if (entity_name != NULL) {
                return tt_cli_usage_error(json_mode, "inspect",
                                          "option --entity given more than once");
            }
            entity_name = argv[++i];
            continue;
        }
        if (!paths_only && arg[0] == '-' && arg[1] != '\0') {
            return tt_cli_usage_error(
                json_mode, "inspect",
                "unknown option for inspect: '%s' (expected <scene>, --entity <name>, --json)",
                arg);
        }
        if (path != NULL) {
            return tt_cli_usage_error(json_mode, "inspect",
                                      "inspect takes one scene, got '%s' and '%s'", path, arg);
        }
        path = arg;
    }
    if (path == NULL) {
        return tt_cli_usage_error(json_mode, "inspect",
                                  "missing scene path (usage: tattie inspect <scene> "
                                  "[--entity <name>] [--json])");
    }

    TtWorld *world = tt_world_create();
    if (world == NULL || !tt_builtin_components_register(world, NULL)) {
        tt_world_destroy(world);
        tt_cli_error(json_mode, "inspect", "failed to create world");
        return TT_EXIT_FAILURE;
    }
    TtDiagnostics diags;
    tt_diag_init(&diags);
    TtScene scene;
    int rc = TT_EXIT_OK;
    if (!tt_scene_load_file(world, path, &scene, &diags)) {
        rc = diags.count > 0u ? report_scene_errors(json_mode, path, &diags) : TT_EXIT_FAILURE;
        if (diags.count == 0u) {
            tt_cli_error(json_mode, "inspect", "failed to load scene '%s'", path);
        }
    } else {
        TtEntity only = TT_ENTITY_NULL;
        if (entity_name != NULL) {
            only = tt_scene_find_entity(world, &scene, entity_name);
        }
        if (entity_name != NULL && only == TT_ENTITY_NULL) {
            rc = report_unknown_entity(json_mode, path, world, &scene, entity_name);
        } else {
            print_scene(json_mode, path, world, &scene, only);
        }
    }
    tt_scene_free(&scene);
    tt_diag_free(&diags);
    tt_world_destroy(world);
    return rc;
}
