#include "cli_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "components.h"
#include "diag.h"
#include "fs.h"
#include "json_out.h"
#include "scene.h"
#include "schema.h"
#include "style.h"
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

static void write_rgb_json(FILE *out, const float rgb[3]) {
    fputc('[', out);
    for (int i = 0; i < 3; ++i) {
        if (i > 0) {
            fputc(',', out);
        }
        tt_json_write_float(out, rgb[i]);
    }
    fputc(']', out);
}

static void print_style(bool json_mode, const char *path, const TtStyle *style) {
    if (json_mode) {
        fputs("{\"ok\":true,\"command\":\"inspect\",\"style\":", stdout);
        tt_json_write_string(stdout, path);
        fputs(",\"name\":", stdout);
        tt_json_write_string(stdout, style->name);
        fputs(",\"background\":", stdout);
        write_rgb_json(stdout, style->background);
        fputs(",\"palette\":{", stdout);
        for (size_t i = 0; i < style->palette_count; ++i) {
            if (i > 0u) {
                fputc(',', stdout);
            }
            tt_json_write_string(stdout, style->palette[i].name);
            fputc(':', stdout);
            write_rgb_json(stdout, style->palette[i].color);
        }
        fputs("},\"light\":{\"direction\":", stdout);
        write_rgb_json(stdout, style->light.direction);
        fputs(",\"color\":", stdout);
        write_rgb_json(stdout, style->light.color);
        fputs(",\"ambient\":", stdout);
        write_rgb_json(stdout, style->light.ambient);
        fputs(",\"shadow_tint\":", stdout);
        write_rgb_json(stdout, style->light.shadow_tint);
        fputs("},\"ramp\":{\"filter\":", stdout);
        tt_json_write_string(stdout, tt_ramp_filter_name(style->ramp.filter));
        fputs(",\"stops\":[", stdout);
        for (size_t i = 0; i < style->ramp.stop_count; ++i) {
            if (i > 0u) {
                fputc(',', stdout);
            }
            write_rgb_json(stdout, style->ramp.stops[i]);
        }
        fputs("]},\"rim\":{\"color\":", stdout);
        write_rgb_json(stdout, style->rim.color);
        fputs(",\"power\":", stdout);
        tt_json_write_float(stdout, style->rim.power);
        fputs(",\"strength\":", stdout);
        tt_json_write_float(stdout, style->rim.strength);
        fputs("},\"outline\":{\"enabled\":", stdout);
        fputs(style->outline.enabled ? "true" : "false", stdout);
        fputs(",\"width\":", stdout);
        tt_json_write_float(stdout, style->outline.width);
        fputs(",\"color\":", stdout);
        write_rgb_json(stdout, style->outline.color);
        fputs("},\"shadow\":{\"mode\":", stdout);
        tt_json_write_string(stdout, tt_shadow_mode_name(style->shadow.mode));
        fputs(",\"blob_strength\":", stdout);
        tt_json_write_float(stdout, style->shadow.blob_strength);
        fputs(",\"blob_softness\":", stdout);
        tt_json_write_float(stdout, style->shadow.blob_softness);
        fputs(",\"blob_radius_scale\":", stdout);
        tt_json_write_float(stdout, style->shadow.blob_radius_scale);
        printf(",\"map_resolution\":%u,\"map_bias\":", (unsigned int)style->shadow.map_resolution);
        tt_json_write_float(stdout, style->shadow.map_bias);
        fputs(",\"map_strength\":", stdout);
        tt_json_write_float(stdout, style->shadow.map_strength);
        fputs("}}\n", stdout);
        return;
    }
    printf("%s: style '%s'\n", path, style->name);
    printf("  ramp: %s (%zu stops)\n", tt_ramp_filter_name(style->ramp.filter),
           style->ramp.stop_count);
    printf("  outline: %s (width %.4g)\n", style->outline.enabled ? "enabled" : "disabled",
           (double)style->outline.width);
    printf("  shadow: %s (map %u)\n", tt_shadow_mode_name(style->shadow.mode),
           (unsigned int)style->shadow.map_resolution);
    printf("  palette: %zu %s\n", style->palette_count,
           style->palette_count == 1u ? "color" : "colors");
}

static void print_scene(bool json_mode, const char *path, TtWorld *world, const TtScene *scene,
                        TtEntity only) {
    if (json_mode) {
        fputs("{\"ok\":true,\"command\":\"inspect\",\"scene\":", stdout);
        tt_json_write_string(stdout, path);
        if (scene->style_path != NULL) {
            fputs(",\"style\":", stdout);
            tt_json_write_string(stdout, scene->style_path);
        }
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
    if (scene->style_path != NULL) {
        printf("style: %s\n", scene->style_path);
    }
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

    if (tt_path_has_extension(path, TT_STYLE_EXTENSION)) {
        if (entity_name != NULL) {
            return tt_cli_usage_error(json_mode, "inspect",
                                      "--entity cannot be used when inspecting a style file");
        }
        TtDiagnostics diags;
        tt_diag_init(&diags);
        TtStyle style;
        int rc = TT_EXIT_OK;
        if (!tt_style_load_file(path, &style, &diags)) {
            rc = diags.count > 0u ? report_scene_errors(json_mode, path, &diags) : TT_EXIT_FAILURE;
            if (diags.count == 0u) {
                tt_cli_error(json_mode, "inspect", "failed to load style '%s'", path);
            }
        } else {
            print_style(json_mode, path, &style);
        }
        tt_diag_free(&diags);
        return rc;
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
