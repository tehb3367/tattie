#include "cli_util.h"

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "diag.h"
#include "headless.h"
#include "json_out.h"
#include "world_state.h"

#define RUN_USAGE "usage: tattie run <scene> --frames <n> [--seed <u64>] [--hz <ticks/sec>] [--json]"

typedef struct RunOptions {
    const char *scene;
    uint64_t frames;
    uint64_t seed;
    uint32_t hz;
    bool has_frames;
} RunOptions;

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

static int option_value(int argc, char **argv, int *index, bool json_mode, const char **out) {
    const char *name = argv[*index];
    if (*index + 1 >= argc) {
        return tt_cli_usage_error(json_mode, "run", "option %s needs a value (%s)", name,
                                  RUN_USAGE);
    }
    *index += 1;
    *out = argv[*index];
    return TT_EXIT_OK;
}

static int parse_options(int argc, char **argv, bool json_mode, RunOptions *options) {
    bool has_seed = false;
    bool has_hz = false;
    bool paths_only = false;
    for (int i = 0; i < argc; ++i) {
        const char *arg = argv[i];
        const char *value = NULL;
        if (!paths_only && tt_cli_is_json_flag(arg)) {
            continue;
        }
        if (!paths_only && strcmp(arg, "--") == 0) {
            paths_only = true;
            continue;
        }
        if (!paths_only && strcmp(arg, "--input") == 0) {
            return tt_cli_usage_error(json_mode, "run",
                                      "--input is not available yet: there is no input system to "
                                      "replay into; run without it for now");
        }
        if (!paths_only && strcmp(arg, "--frames") == 0) {
            int rc = option_value(argc, argv, &i, json_mode, &value);
            if (rc != TT_EXIT_OK) {
                return rc;
            }
            if (options->has_frames) {
                return tt_cli_usage_error(json_mode, "run", "option --frames given more than once");
            }
            if (!parse_u64(value, &options->frames) || options->frames > UINT32_MAX) {
                return tt_cli_usage_error(json_mode, "run",
                                          "--frames expects a whole number from 0 to %u, got '%s'",
                                          (unsigned int)UINT32_MAX, value);
            }
            options->has_frames = true;
            continue;
        }
        if (!paths_only && strcmp(arg, "--seed") == 0) {
            int rc = option_value(argc, argv, &i, json_mode, &value);
            if (rc != TT_EXIT_OK) {
                return rc;
            }
            if (has_seed) {
                return tt_cli_usage_error(json_mode, "run", "option --seed given more than once");
            }
            if (!parse_u64(value, &options->seed)) {
                return tt_cli_usage_error(json_mode, "run",
                                          "--seed expects an unsigned 64-bit integer (decimal or "
                                          "0x hex), got '%s'",
                                          value);
            }
            has_seed = true;
            continue;
        }
        if (!paths_only && strcmp(arg, "--hz") == 0) {
            int rc = option_value(argc, argv, &i, json_mode, &value);
            if (rc != TT_EXIT_OK) {
                return rc;
            }
            if (has_hz) {
                return tt_cli_usage_error(json_mode, "run", "option --hz given more than once");
            }
            uint64_t hz = 0u;
            if (!parse_u64(value, &hz) || hz == 0u || hz > TT_SIM_MAX_TICKS_PER_SECOND) {
                return tt_cli_usage_error(json_mode, "run",
                                          "--hz expects ticks per second from 1 to %u, got '%s'",
                                          (unsigned int)TT_SIM_MAX_TICKS_PER_SECOND, value);
            }
            options->hz = (uint32_t)hz;
            has_hz = true;
            continue;
        }
        if (!paths_only && arg[0] == '-' && arg[1] != '\0') {
            return tt_cli_usage_error(json_mode, "run", "unknown option for run: '%s' (%s)", arg,
                                      RUN_USAGE);
        }
        if (options->scene != NULL) {
            return tt_cli_usage_error(json_mode, "run", "run takes one scene, got '%s' and '%s'",
                                      options->scene, arg);
        }
        options->scene = arg;
    }
    if (options->scene == NULL) {
        return tt_cli_usage_error(json_mode, "run", "missing scene path (%s)", RUN_USAGE);
    }
    if (!options->has_frames) {
        return tt_cli_usage_error(json_mode, "run", "missing --frames <n> (%s)", RUN_USAGE);
    }
    return TT_EXIT_OK;
}

static int report_scene_errors(bool json_mode, const char *path, const TtDiagnostics *diags) {
    if (json_mode) {
        fputs("{\"ok\":false,\"command\":\"run\",\"scene\":", stdout);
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

static void print_result(bool json_mode, const RunOptions *options, TtHeadless *run,
                         const TtEntityList *entities) {
    char hash[TT_HASH_TEXT_CAPACITY];
    tt_format_hash(hash, sizeof hash, tt_world_state_hash(run->world, &run->sim));
    double seconds = (double)options->frames / (double)options->hz;
    if (json_mode) {
        fputs("{\"ok\":true,\"command\":\"run\",\"scene\":", stdout);
        tt_json_write_string(stdout, options->scene);
        printf(",\"seed\":%llu,\"hz\":%u,\"frames\":%llu,\"time\":",
               (unsigned long long)options->seed, (unsigned int)options->hz,
               (unsigned long long)options->frames);
        tt_json_write_double(stdout, seconds);
        printf(",\"hash\":\"%s\",\"entities\":[", hash);
        for (size_t i = 0; i < entities->count; ++i) {
            if (i > 0u) {
                fputc(',', stdout);
            }
            tt_world_write_entity_json(stdout, run->world, entities->items[i]);
        }
        fputs("]}\n", stdout);
        return;
    }
    char time_text[TT_NUMBER_TEXT_CAPACITY];
    tt_format_double(time_text, sizeof time_text, seconds);
    printf("%s: ran %llu %s at %u Hz, seed %llu, time %s s\n", options->scene,
           (unsigned long long)options->frames, options->frames == 1u ? "frame" : "frames",
           (unsigned int)options->hz, (unsigned long long)options->seed, time_text);
    printf("hash %s\n", hash);
    printf("%zu live %s\n", entities->count, entities->count == 1u ? "entity" : "entities");
    for (size_t i = 0; i < entities->count; ++i) {
        fputc('\n', stdout);
        tt_world_print_entity_text(stdout, run->world, entities->items[i]);
    }
}

int tt_cmd_run(int argc, char **argv, bool json_mode) {
    RunOptions options = {
        .scene = NULL,
        .frames = 0u,
        .seed = TT_HEADLESS_DEFAULT_SEED,
        .hz = TT_SIM_DEFAULT_TICKS_PER_SECOND,
        .has_frames = false,
    };
    int rc = parse_options(argc, argv, json_mode, &options);
    if (rc != TT_EXIT_OK) {
        return rc;
    }

    TtDiagnostics diags;
    tt_diag_init(&diags);
    TtHeadless run;
    TtHeadlessStatus status = tt_headless_start(&run, options.scene, options.seed, options.hz,
                                                &diags);
    if (status == TT_HEADLESS_SCENE_ERROR && diags.count > 0u) {
        rc = report_scene_errors(json_mode, options.scene, &diags);
    } else if (status != TT_HEADLESS_OK) {
        tt_cli_error(json_mode, "run", "failed to set up the simulation for '%s'", options.scene);
        rc = TT_EXIT_FAILURE;
    } else {
        tt_headless_step(&run, options.frames);
        TtEntityList entities;
        if (!tt_world_live_entities(run.world, &entities)) {
            tt_cli_error(json_mode, "run", "out of memory");
            rc = TT_EXIT_FAILURE;
        } else {
            print_result(json_mode, &options, &run, &entities);
            tt_entity_list_free(&entities);
        }
    }
    tt_headless_free(&run);
    tt_diag_free(&diags);
    return rc;
}
