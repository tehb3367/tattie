#include "cli_util.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "components.h"
#include "diag.h"
#include "ecs.h"
#include "fs.h"
#include "json_out.h"
#include "platform.h"
#include "scene.h"
#include "strbuf.h"
#include "world_gen.h"

#define WORLD_USAGE                                                                                \
    "usage: tattie world gen [--seed <u64>] [-o <out.world.jsonc>] [--name <name>] "               \
    "[--style <path>] [--size <f>] [--resolution <n>] [--height <f>] [--overrides-file <path>] "   \
    "[--reset-overrides] [--json]"
#define WORLD_DEFAULT_OUTPUT "worlds/island.world.jsonc"
#define WORLD_DEFAULT_SEED 42u

typedef struct WorldGenOptions {
    uint64_t seed;
    const char *output;
    const char *name;
    const char *style;
    const char *overrides_file;
    bool has_size;
    float size;
    bool has_resolution;
    uint32_t resolution;
    bool has_height;
    float height_scale;
    bool reset_overrides;
} WorldGenOptions;

static bool parse_u64(const char *text, uint64_t *out) {
    unsigned int base = 10u;
    const char *digits = text;
    if (text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
        base = 16u;
        digits = text + 2;
    }
    if (*digits == '\0') {
        return false;
    }
    uint64_t value = 0u;
    for (const char *p = digits; *p != '\0'; ++p) {
        unsigned int digit;
        unsigned char c = (unsigned char)*p;
        if (isdigit(c)) {
            digit = (unsigned int)(c - '0');
        } else if (base == 16u && isxdigit(c)) {
            digit = (unsigned int)(tolower(c) - 'a') + 10u;
        } else {
            return false;
        }
        if (value > (UINT64_MAX - digit) / base) {
            return false;
        }
        value = value * base + digit;
    }
    *out = value;
    return true;
}

static bool parse_f32_range(const char *text, double lo, double hi, float *out) {
    if (text == NULL || text[0] == '\0' || isspace((unsigned char)text[0])) {
        return false;
    }
    errno = 0;
    char *end = NULL;
    double v = strtod(text, &end);
    if (errno != 0 || end == text || *end != '\0' || !isfinite(v) || v < lo || v > hi) {
        return false;
    }
    *out = (float)v;
    return true;
}

static int option_value(int argc, char **argv, int *index, bool json_mode, const char **out) {
    const char *name = argv[*index];
    if (*index + 1 >= argc) {
        return tt_cli_usage_error(json_mode, "world", "option %s needs a value (%s)", name,
                                  WORLD_USAGE);
    }
    *index += 1;
    *out = argv[*index];
    return TT_EXIT_OK;
}

static int once(bool *seen, const char *name, bool json_mode) {
    if (*seen) {
        return tt_cli_usage_error(json_mode, "world", "option %s given more than once", name);
    }
    *seen = true;
    return TT_EXIT_OK;
}

static char *dup_str(const char *s) {
    if (s == NULL) {
        return NULL;
    }
    size_t len = strlen(s);
    char *copy = malloc(len + 1u);
    if (copy != NULL) {
        memcpy(copy, s, len + 1u);
    }
    return copy;
}

static bool ensure_parent_dir(const char *path, char *err, size_t err_size) {
    const char *slash = NULL;
    for (const char *p = path; *p != '\0'; ++p) {
        if (*p == '/' || *p == '\\') {
            slash = p;
        }
    }
    if (slash == NULL || slash == path) {
        return true;
    }
    size_t len = (size_t)(slash - path);
    char *dir = malloc(len + 1u);
    if (dir == NULL) {
        snprintf(err, err_size, "out of memory");
        return false;
    }
    memcpy(dir, path, len);
    dir[len] = '\0';
    bool ok = tt_platform_make_dirs(dir, err, err_size);
    free(dir);
    return ok;
}

static bool write_text_file(const char *path, const char *data, size_t len, char *err,
                            size_t err_size) {
    if (!ensure_parent_dir(path, err, err_size)) {
        return false;
    }
    FILE *fp = fopen(path, "wb");
    if (fp == NULL) {
        snprintf(err, err_size, "cannot open '%s' for writing: %s", path, strerror(errno));
        return false;
    }
    bool ok = len == 0u || fwrite(data, 1u, len, fp) == len;
    if (!ok) {
        snprintf(err, err_size, "failed writing '%s': %s", path, strerror(errno));
    }
    if (fclose(fp) != 0 && ok) {
        snprintf(err, err_size, "failed closing '%s': %s", path, strerror(errno));
        ok = false;
    }
    return ok;
}

static int report_diagnostics(bool json_mode, const char *path, const TtDiagnostics *diags) {
    if (json_mode) {
        fputs("{\"ok\":false,\"command\":\"world\",\"action\":\"gen\",\"output\":", stdout);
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

static int parse_gen_options(int argc, char **argv, bool json_mode, WorldGenOptions *opt) {
    bool seen[9] = {false, false, false, false, false, false, false, false, false};
    for (int i = 0; i < argc; ++i) {
        const char *arg = argv[i];
        const char *val = NULL;
        int rc = TT_EXIT_OK;
        if (tt_cli_is_json_flag(arg)) {
            continue;
        }
        if (strcmp(arg, "--seed") == 0) {
            if ((rc = once(&seen[0], arg, json_mode)) != TT_EXIT_OK ||
                (rc = option_value(argc, argv, &i, json_mode, &val)) != TT_EXIT_OK) {
                return rc;
            }
            if (!parse_u64(val, &opt->seed)) {
                return tt_cli_usage_error(json_mode, "world",
                                          "--seed expects an unsigned 64-bit integer, got '%s'",
                                          val);
            }
            continue;
        }
        if (strcmp(arg, "-o") == 0 || strcmp(arg, "--output") == 0) {
            if ((rc = once(&seen[1], "-o", json_mode)) != TT_EXIT_OK ||
                (rc = option_value(argc, argv, &i, json_mode, &val)) != TT_EXIT_OK) {
                return rc;
            }
            if (!tt_is_world_path(val)) {
                return tt_cli_usage_error(json_mode, "world",
                                          "-o expects a path ending in %s, got '%s'",
                                          TT_WORLD_EXTENSION, val);
            }
            opt->output = val;
            continue;
        }
        if (strcmp(arg, "--name") == 0) {
            if ((rc = once(&seen[2], arg, json_mode)) != TT_EXIT_OK ||
                (rc = option_value(argc, argv, &i, json_mode, &val)) != TT_EXIT_OK) {
                return rc;
            }
            if (val[0] == '\0' || strlen(val) >= TT_WORLD_NAME_CAPACITY) {
                return tt_cli_usage_error(json_mode, "world",
                                          "--name expects a non-empty string under %u chars",
                                          (unsigned int)TT_WORLD_NAME_CAPACITY);
            }
            opt->name = val;
            continue;
        }
        if (strcmp(arg, "--style") == 0) {
            if ((rc = once(&seen[3], arg, json_mode)) != TT_EXIT_OK ||
                (rc = option_value(argc, argv, &i, json_mode, &val)) != TT_EXIT_OK) {
                return rc;
            }
            if (val[0] == '\0') {
                return tt_cli_usage_error(json_mode, "world", "--style expects a style file path");
            }
            opt->style = val;
            continue;
        }
        if (strcmp(arg, "--size") == 0) {
            if ((rc = once(&seen[4], arg, json_mode)) != TT_EXIT_OK ||
                (rc = option_value(argc, argv, &i, json_mode, &val)) != TT_EXIT_OK) {
                return rc;
            }
            if (!parse_f32_range(val, 8.0, 512.0, &opt->size)) {
                return tt_cli_usage_error(json_mode, "world",
                                          "--size expects a number from 8 to 512, got '%s'", val);
            }
            opt->has_size = true;
            continue;
        }
        if (strcmp(arg, "--resolution") == 0) {
            if ((rc = once(&seen[5], arg, json_mode)) != TT_EXIT_OK ||
                (rc = option_value(argc, argv, &i, json_mode, &val)) != TT_EXIT_OK) {
                return rc;
            }
            uint64_t r = 0u;
            if (!parse_u64(val, &r) || r < 8u || r > 256u) {
                return tt_cli_usage_error(json_mode, "world",
                                          "--resolution expects a whole number from 8 to 256, "
                                          "got '%s'",
                                          val);
            }
            opt->resolution = (uint32_t)r;
            opt->has_resolution = true;
            continue;
        }
        if (strcmp(arg, "--height") == 0) {
            if ((rc = once(&seen[6], arg, json_mode)) != TT_EXIT_OK ||
                (rc = option_value(argc, argv, &i, json_mode, &val)) != TT_EXIT_OK) {
                return rc;
            }
            if (!parse_f32_range(val, 0.5, 128.0, &opt->height_scale)) {
                return tt_cli_usage_error(json_mode, "world",
                                          "--height expects a number from 0.5 to 128, got '%s'",
                                          val);
            }
            opt->has_height = true;
            continue;
        }
        if (strcmp(arg, "--overrides-file") == 0) {
            if ((rc = once(&seen[7], arg, json_mode)) != TT_EXIT_OK ||
                (rc = option_value(argc, argv, &i, json_mode, &val)) != TT_EXIT_OK) {
                return rc;
            }
            if (val[0] == '\0') {
                return tt_cli_usage_error(json_mode, "world",
                                          "--overrides-file expects a non-empty path");
            }
            opt->overrides_file = val;
            continue;
        }
        if (strcmp(arg, "--reset-overrides") == 0) {
            if ((rc = once(&seen[8], arg, json_mode)) != TT_EXIT_OK) {
                return rc;
            }
            opt->reset_overrides = true;
            continue;
        }
        return tt_cli_usage_error(json_mode, "world", "unexpected argument '%s' (%s)", arg,
                                  WORLD_USAGE);
    }
    return TT_EXIT_OK;
}

static int run_world_gen(int argc, char **argv, bool json_mode) {
    WorldGenOptions opt;
    memset(&opt, 0, sizeof opt);
    opt.seed = WORLD_DEFAULT_SEED;
    opt.output = WORLD_DEFAULT_OUTPUT;

    int rc = parse_gen_options(argc, argv, json_mode, &opt);
    if (rc != TT_EXIT_OK) {
        return rc;
    }

    TtWorldSpec spec;
    tt_world_spec_default(&spec, opt.seed);
    bool regenerated = false;
    bool preserved_overrides = false;

    TtDiagnostics diags;
    tt_diag_init(&diags);

    if (tt_fs_path_kind(opt.output) == TT_PATH_FILE) {
        regenerated = true;
        TtWorldSpec existing;
        if (!tt_world_spec_load_file(opt.output, &existing, false, &diags)) {
            rc = report_diagnostics(json_mode, opt.output, &diags);
            tt_diag_free(&diags);
            tt_world_spec_free(&spec);
            return rc;
        }
        if (opt.name == NULL && existing.name[0] != '\0') {
            snprintf(spec.name, sizeof spec.name, "%s", existing.name);
        }
        if (opt.style == NULL && existing.style_path != NULL && existing.style_path[0] != '\0') {
            free(spec.style_path);
            spec.style_path = dup_str(existing.style_path);
        }
        if (!opt.reset_overrides) {
            if (!tt_world_overrides_is_empty(&existing.overrides)) {
                if (!tt_world_overrides_copy(&spec.overrides, &existing.overrides)) {
                    tt_world_spec_free(&existing);
                    tt_world_spec_free(&spec);
                    tt_diag_free(&diags);
                    tt_cli_error(json_mode, "world", "out of memory preserving overrides");
                    return TT_EXIT_FAILURE;
                }
                preserved_overrides = true;
            }
            if (opt.overrides_file == NULL && existing.overrides_file != NULL &&
                existing.overrides_file[0] != '\0') {
                spec.overrides_file = dup_str(existing.overrides_file);
                preserved_overrides = true;
            }
        }
        tt_world_spec_free(&existing);
    }

    if (opt.name != NULL) {
        snprintf(spec.name, sizeof spec.name, "%s", opt.name);
    }
    if (opt.style != NULL) {
        free(spec.style_path);
        spec.style_path = dup_str(opt.style);
    }
    if (opt.overrides_file != NULL) {
        free(spec.overrides_file);
        spec.overrides_file = dup_str(opt.overrides_file);
    }
    if (opt.has_size) {
        spec.terrain.size = opt.size;
        spec.water.size = opt.size * 4.0f;
        spec.aerial_camera.distance = opt.size * 0.925f;
        spec.orbit_camera.distance = opt.size * 0.55f;
    }
    if (opt.has_resolution) {
        spec.terrain.resolution = opt.resolution;
    }
    if (opt.has_height) {
        spec.terrain.height_scale = opt.height_scale;
    }

    TtStrBuf sb;
    tt_sb_init(&sb);
    if (!tt_world_spec_format_jsonc(&spec, &sb)) {
        tt_sb_free(&sb);
        tt_world_spec_free(&spec);
        tt_diag_free(&diags);
        tt_cli_error(json_mode, "world", "out of memory formatting world JSONC");
        return TT_EXIT_FAILURE;
    }

    char io_err[512];
    io_err[0] = '\0';
    if (!write_text_file(opt.output, tt_sb_cstr(&sb), sb.len, io_err, sizeof io_err)) {
        tt_sb_free(&sb);
        tt_world_spec_free(&spec);
        tt_diag_free(&diags);
        tt_cli_error(json_mode, "world", "%s", io_err);
        return TT_EXIT_FAILURE;
    }
    tt_sb_free(&sb);
    tt_world_spec_free(&spec);

    TtWorldSpec verified;
    if (!tt_world_spec_load_file(opt.output, &verified, true, &diags)) {
        rc = report_diagnostics(json_mode, opt.output, &diags);
        tt_diag_free(&diags);
        return rc;
    }
    TtWorld *world = tt_world_create();
    TtScene scene;
    tt_scene_init(&scene);
    TtWorldBuildStats stats;
    memset(&stats, 0, sizeof stats);
    bool built = world != NULL && tt_builtin_components_register(world, NULL) &&
                 tt_world_build(&verified, opt.output, world, &scene, &stats, &diags);
    tt_scene_free(&scene);
    tt_world_destroy(world);
    if (!built) {
        if (diags.count > 0u) {
            rc = report_diagnostics(json_mode, opt.output, &diags);
        } else {
            tt_cli_error(json_mode, "world", "failed to build generated world '%s'", opt.output);
            rc = TT_EXIT_FAILURE;
        }
        tt_world_spec_free(&verified);
        tt_diag_free(&diags);
        return rc;
    }

    if (json_mode) {
        fputs("{\"ok\":true,\"command\":\"world\",\"action\":\"gen\",\"output\":", stdout);
        tt_json_write_string(stdout, opt.output);
        fputs(",\"name\":", stdout);
        tt_json_write_string(stdout, verified.name);
        printf(",\"seed\":%llu,\"regenerated\":%s,\"preserved_overrides\":%s,"
               "\"terrain\":{\"size\":",
               (unsigned long long)verified.seed, regenerated ? "true" : "false",
               preserved_overrides ? "true" : "false");
        tt_json_write_float(stdout, verified.terrain.size);
        printf(",\"resolution\":%u,\"vertices\":%u,\"triangles\":%u,\"min_height\":",
               (unsigned int)verified.terrain.resolution, (unsigned int)stats.terrain_vertices,
               (unsigned int)stats.terrain_triangles);
        tt_json_write_float(stdout, stats.min_height);
        fputs(",\"max_height\":", stdout);
        tt_json_write_float(stdout, stats.max_height);
        printf("},\"props\":{\"scattered\":%zu,\"moved\":%zu,\"removed\":%zu,\"added\":%zu,"
               "\"total\":%zu},\"entities\":%zu,\"cameras\":[\"aerial\",\"orbit\"]}\n",
               stats.scattered_count, stats.moved_count, stats.removed_count, stats.added_count,
               stats.total_props, stats.entity_count);
    } else {
        printf("%s %s (seed %llu%s): %ux%u terrain (%u tris), %zu props (%zu scattered, %zu moved, "
               "%zu removed, %zu added), cameras: aerial, orbit\n",
               regenerated ? "regenerated" : "generated", opt.output,
               (unsigned long long)verified.seed,
               preserved_overrides ? ", preserved overrides" : "",
               (unsigned int)verified.terrain.resolution,
               (unsigned int)verified.terrain.resolution, (unsigned int)stats.terrain_triangles,
               stats.total_props, stats.scattered_count, stats.moved_count, stats.removed_count,
               stats.added_count);
    }

    tt_world_spec_free(&verified);
    tt_diag_free(&diags);
    return TT_EXIT_OK;
}

int tt_cmd_world(int argc, char **argv, bool json_mode) {
    int action_index = -1;
    for (int i = 0; i < argc; ++i) {
        if (tt_cli_is_json_flag(argv[i])) {
            continue;
        }
        action_index = i;
        break;
    }
    if (action_index < 0) {
        return tt_cli_usage_error(json_mode, "world", "missing world subcommand (%s)", WORLD_USAGE);
    }
    const char *action = argv[action_index];
    if (strcmp(action, "gen") == 0) {
        return run_world_gen(argc - (action_index + 1), argv + action_index + 1, json_mode);
    }
    return tt_cli_usage_error(json_mode, "world", "unknown world subcommand '%s' (%s)", action,
                              WORLD_USAGE);
}
