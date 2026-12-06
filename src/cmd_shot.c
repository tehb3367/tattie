#include "cli_util.h"

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "components.h"
#include "diag.h"
#include "fs.h"
#include "gpu.h"
#include "gpu_info.h"
#include "headless.h"
#include "json_out.h"
#include "offscreen.h"
#include "platform.h"
#include "png.h"
#include "render_scene.h"
#include "style.h"

#define SHOT_USAGE                                                                                 \
    "usage: tattie shot <scene> [--cam <name>] [--style <path>] [-o <out.png>] [--size <W>x<H>] " \
    "[--frames <n>] [--seed <u64>] [--hz <ticks/sec>] [--json]"
#define SHOT_DEFAULT_WIDTH 960u
#define SHOT_DEFAULT_HEIGHT 540u
#define SHOT_DIR "build/shots"
#define SHOT_ERROR_CAPACITY 1024u

typedef struct ShotOptions {
    const char *scene;
    const char *camera;
    const char *style;
    const char *output;
    uint64_t frames;
    uint64_t seed;
    uint32_t hz;
    uint32_t width;
    uint32_t height;
} ShotOptions;

#if defined(TATTIE_PLATFORM_WEB)

int tt_cmd_shot(int argc, char **argv, bool json_mode) {
    (void)argc;
    (void)argv;
    tt_cli_error(json_mode, "shot", "shot is only available in native builds");
    return TT_EXIT_FAILURE;
}

#else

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

static bool parse_dimension(const char *text, size_t len, uint32_t *out) {
    if (len == 0u || len > 5u) {
        return false;
    }
    uint32_t value = 0u;
    for (size_t i = 0; i < len; ++i) {
        if (!isdigit((unsigned char)text[i])) {
            return false;
        }
        value = value * 10u + (uint32_t)(text[i] - '0');
    }
    if (value == 0u || value > TT_OFFSCREEN_MAX_SIZE) {
        return false;
    }
    *out = value;
    return true;
}

static bool parse_size(const char *text, uint32_t *width, uint32_t *height) {
    const char *x = strchr(text, 'x');
    if (x == NULL) {
        x = strchr(text, 'X');
    }
    if (x == NULL) {
        return false;
    }
    return parse_dimension(text, (size_t)(x - text), width) &&
           parse_dimension(x + 1, strlen(x + 1), height);
}

static int option_value(int argc, char **argv, int *index, bool json_mode, const char **out) {
    const char *name = argv[*index];
    if (*index + 1 >= argc) {
        return tt_cli_usage_error(json_mode, "shot", "option %s needs a value (%s)", name,
                                  SHOT_USAGE);
    }
    *index += 1;
    *out = argv[*index];
    return TT_EXIT_OK;
}

static int once(bool *seen, const char *name, bool json_mode) {
    if (*seen) {
        return tt_cli_usage_error(json_mode, "shot", "option %s given more than once", name);
    }
    *seen = true;
    return TT_EXIT_OK;
}

static int parse_options(int argc, char **argv, bool json_mode, ShotOptions *options) {
    bool seen[7] = {false, false, false, false, false, false, false};
    bool paths_only = false;
    for (int i = 0; i < argc; ++i) {
        const char *arg = argv[i];
        const char *value = NULL;
        int rc = TT_EXIT_OK;
        if (!paths_only && tt_cli_is_json_flag(arg)) {
            continue;
        }
        if (!paths_only && strcmp(arg, "--") == 0) {
            paths_only = true;
            continue;
        }
        if (!paths_only && strcmp(arg, "--cam") == 0) {
            if ((rc = once(&seen[0], arg, json_mode)) != TT_EXIT_OK ||
                (rc = option_value(argc, argv, &i, json_mode, &value)) != TT_EXIT_OK) {
                return rc;
            }
            if (value[0] == '\0') {
                return tt_cli_usage_error(json_mode, "shot", "--cam expects an entity name");
            }
            options->camera = value;
            continue;
        }
        if (!paths_only && (strcmp(arg, "-o") == 0 || strcmp(arg, "--output") == 0)) {
            if ((rc = once(&seen[1], "-o", json_mode)) != TT_EXIT_OK ||
                (rc = option_value(argc, argv, &i, json_mode, &value)) != TT_EXIT_OK) {
                return rc;
            }
            if (!tt_path_has_extension(value, ".png")) {
                return tt_cli_usage_error(json_mode, "shot",
                                          "-o expects a path ending in .png, got '%s'", value);
            }
            options->output = value;
            continue;
        }
        if (!paths_only && strcmp(arg, "--size") == 0) {
            if ((rc = once(&seen[2], arg, json_mode)) != TT_EXIT_OK ||
                (rc = option_value(argc, argv, &i, json_mode, &value)) != TT_EXIT_OK) {
                return rc;
            }
            if (!parse_size(value, &options->width, &options->height)) {
                return tt_cli_usage_error(json_mode, "shot",
                                          "--size expects <W>x<H> with each side from 1 to %u, "
                                          "e.g. 960x540, got '%s'",
                                          (unsigned int)TT_OFFSCREEN_MAX_SIZE, value);
            }
            continue;
        }
        if (!paths_only && strcmp(arg, "--frames") == 0) {
            if ((rc = once(&seen[3], arg, json_mode)) != TT_EXIT_OK ||
                (rc = option_value(argc, argv, &i, json_mode, &value)) != TT_EXIT_OK) {
                return rc;
            }
            if (!parse_u64(value, &options->frames) || options->frames > UINT32_MAX) {
                return tt_cli_usage_error(json_mode, "shot",
                                          "--frames expects a whole number from 0 to %u, got '%s'",
                                          (unsigned int)UINT32_MAX, value);
            }
            continue;
        }
        if (!paths_only && strcmp(arg, "--seed") == 0) {
            if ((rc = once(&seen[4], arg, json_mode)) != TT_EXIT_OK ||
                (rc = option_value(argc, argv, &i, json_mode, &value)) != TT_EXIT_OK) {
                return rc;
            }
            if (!parse_u64(value, &options->seed)) {
                return tt_cli_usage_error(json_mode, "shot",
                                          "--seed expects an unsigned 64-bit integer (decimal or "
                                          "0x hex), got '%s'",
                                          value);
            }
            continue;
        }
        if (!paths_only && strcmp(arg, "--hz") == 0) {
            if ((rc = once(&seen[5], arg, json_mode)) != TT_EXIT_OK ||
                (rc = option_value(argc, argv, &i, json_mode, &value)) != TT_EXIT_OK) {
                return rc;
            }
            uint64_t hz = 0u;
            if (!parse_u64(value, &hz) || hz == 0u || hz > TT_SIM_MAX_TICKS_PER_SECOND) {
                return tt_cli_usage_error(json_mode, "shot",
                                          "--hz expects ticks per second from 1 to %u, got '%s'",
                                          (unsigned int)TT_SIM_MAX_TICKS_PER_SECOND, value);
            }
            options->hz = (uint32_t)hz;
            continue;
        }
        if (!paths_only && strcmp(arg, "--style") == 0) {
            if ((rc = once(&seen[6], arg, json_mode)) != TT_EXIT_OK ||
                (rc = option_value(argc, argv, &i, json_mode, &value)) != TT_EXIT_OK) {
                return rc;
            }
            if (value[0] == '\0') {
                return tt_cli_usage_error(json_mode, "shot", "--style expects a style file path");
            }
            options->style = value;
            continue;
        }
        if (!paths_only && arg[0] == '-' && arg[1] != '\0') {
            return tt_cli_usage_error(json_mode, "shot", "unknown option for shot: '%s' (%s)", arg,
                                      SHOT_USAGE);
        }
        if (options->scene != NULL) {
            return tt_cli_usage_error(json_mode, "shot", "shot takes one scene, got '%s' and '%s'",
                                      options->scene, arg);
        }
        options->scene = arg;
    }
    if (options->scene == NULL) {
        return tt_cli_usage_error(json_mode, "shot", "missing scene path (%s)", SHOT_USAGE);
    }
    return TT_EXIT_OK;
}

static char *default_output(const ShotOptions *options) {
    const char *scene = options->scene;
    const char *base = scene;
    for (const char *p = scene; *p != '\0'; ++p) {
        if (*p == '/' || *p == '\\') {
            base = p + 1;
        }
    }
    size_t stem_len = strlen(base);
    const char *dot = strrchr(base, '.');
    if (tt_path_has_extension(base, ".jsonc") || tt_path_has_extension(base, ".json")) {
        stem_len = (size_t)(dot - base);
    }
    if (stem_len == 0u) {
        base = "shot";
        stem_len = 4u;
    }
    const char *camera = options->camera;
    size_t size = sizeof SHOT_DIR + 1u + stem_len + (camera != NULL ? strlen(camera) + 1u : 0u) +
                  sizeof ".png";
    char *path = malloc(size);
    if (path == NULL) {
        return NULL;
    }
    if (camera != NULL) {
        snprintf(path, size, "%s/%.*s-%s.png", SHOT_DIR, (int)stem_len, base, camera);
    } else {
        snprintf(path, size, "%s/%.*s.png", SHOT_DIR, (int)stem_len, base);
    }
    for (char *p = path + sizeof SHOT_DIR; *p != '\0'; ++p) {
        unsigned char c = (unsigned char)*p;
        if (!(isalnum(c) || c == '-' || c == '_' || c == '.')) {
            *p = '_';
        }
    }
    return path;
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

static int report_diagnostics(bool json_mode, const char *path, const TtDiagnostics *diags) {
    if (json_mode) {
        fputs("{\"ok\":false,\"command\":\"shot\",\"scene\":", stdout);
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

static bool resolve_camera(TtHeadless *run, const ShotOptions *options, TtDiagnostics *diags,
                           TtEntity *out) {
    TtCameraLookup lookup =
        tt_scene_camera_lookup(run->world, &run->scene, options->camera, out);
    if (lookup == TT_CAMERA_FOUND) {
        return true;
    }
    char names[512];
    tt_scene_camera_names(run->world, &run->scene, names, sizeof names);
    switch (lookup) {
    case TT_CAMERA_NONE_IN_SCENE:
        tt_diag_add(diags, TT_SEVERITY_ERROR, options->scene, 1u, 1u,
                    "no entity has a camera component, so there is nothing to shoot from");
        tt_diag_hint(diags, "add \"camera\": { \"fov\": 60 } to an entity whose transform looks "
                            "down its -Z axis at the scene");
        break;
    case TT_CAMERA_UNKNOWN_NAME:
        tt_diag_add(diags, TT_SEVERITY_ERROR, options->scene, 1u, 1u, "no entity named '%s'",
                    options->camera);
        if (names[0] != '\0') {
            tt_diag_hint(diags, "camera entities in this scene: %s", names);
        } else {
            tt_diag_hint(diags, "this scene has no camera entities; add \"camera\": { } to one");
        }
        break;
    case TT_CAMERA_NOT_A_CAMERA:
        tt_diag_add(diags, TT_SEVERITY_ERROR, options->scene, 1u, 1u,
                    "entity '%s' has no camera component", options->camera);
        if (names[0] != '\0') {
            tt_diag_hint(diags, "camera entities in this scene: %s", names);
        } else {
            tt_diag_hint(diags, "add \"camera\": { \"fov\": 60 } to '%s'", options->camera);
        }
        break;
    case TT_CAMERA_FOUND:
        break;
    }
    return false;
}

static bool render_shot(TtHeadless *run, TtEntity camera, const ShotOptions *options,
                        bool has_style, const TtStyle *style, TtGpuAdapterSummary *summary,
                        bool *have_summary, uint32_t *objects, char *err, size_t err_size) {
    TtGpu gpu;
    if (!tt_gpu_create_instance(&gpu) || !tt_gpu_init_blocking(&gpu, NULL)) {
        snprintf(err, err_size, "%s", gpu.error);
        tt_gpu_shutdown(&gpu);
        return false;
    }
    *have_summary = tt_gpu_adapter_summary(&gpu, summary);
    TtSceneRenderer renderer;
    if (!tt_scene_renderer_init(&renderer, gpu.device, gpu.queue, TT_OFFSCREEN_FORMAT, err,
                                err_size)) {
        tt_gpu_shutdown(&gpu);
        return false;
    }
    tt_scene_renderer_set_base_path(&renderer, options->scene);
    if (!tt_scene_renderer_sync_scene(&renderer, &run->scene, err, err_size)) {
        tt_scene_renderer_release(&renderer);
        tt_gpu_shutdown(&gpu);
        return false;
    }
    if (has_style && !tt_scene_renderer_set_style(&renderer, style, err, err_size)) {
        tt_scene_renderer_release(&renderer);
        tt_gpu_shutdown(&gpu);
        return false;
    }
    TtImage image;
    bool ok = tt_offscreen_render(&gpu, &renderer, run->world, camera, options->width,
                                  options->height, &image, err, err_size);
    *objects = renderer.last_object_count;
    tt_scene_renderer_release(&renderer);
    tt_gpu_shutdown(&gpu);
    if (!ok) {
        return false;
    }
    ok = ensure_parent_dir(options->output, err, err_size);
    if (ok) {
        char reason[256];
        ok = tt_png_write_rgb(options->output, image.rgba, image.width, image.height, reason,
                              sizeof reason);
        if (!ok) {
            snprintf(err, err_size, "cannot write '%s': %s", options->output, reason);
        }
    } else {
        char reason[256];
        snprintf(reason, sizeof reason, "%s", err);
        snprintf(err, err_size, "cannot create the directory for '%s': %s", options->output,
                 reason);
    }
    tt_image_free(&image);
    return ok;
}

static const char *adapter_name(const TtGpuAdapterSummary *summary, bool have_summary) {
    if (!have_summary) {
        return "unknown";
    }
    if (summary->device[0] != '\0') {
        return summary->device;
    }
    if (summary->description[0] != '\0') {
        return summary->description;
    }
    return "unknown";
}

static void print_result(bool json_mode, const ShotOptions *options, const char *style_path,
                         const char *camera_name, const TtGpuAdapterSummary *summary,
                         bool have_summary, uint32_t objects) {
    const char *adapter = adapter_name(summary, have_summary);
    const char *backend = have_summary ? summary->backend : "undefined";
    if (json_mode) {
        fputs("{\"ok\":true,\"command\":\"shot\",\"scene\":", stdout);
        tt_json_write_string(stdout, options->scene);
        if (style_path != NULL) {
            fputs(",\"style\":", stdout);
            tt_json_write_string(stdout, style_path);
        }
        fputs(",\"camera\":", stdout);
        tt_json_write_string(stdout, camera_name);
        printf(",\"frames\":%llu,\"seed\":%llu,\"hz\":%u,\"width\":%u,\"height\":%u,\"objects\":%u",
               (unsigned long long)options->frames, (unsigned long long)options->seed,
               (unsigned int)options->hz, (unsigned int)options->width,
               (unsigned int)options->height, (unsigned int)objects);
        fputs(",\"output\":", stdout);
        tt_json_write_string(stdout, options->output);
        fputs(",\"adapter\":", stdout);
        tt_json_write_string(stdout, adapter);
        fputs(",\"backend\":", stdout);
        tt_json_write_string(stdout, backend);
        fputs("}\n", stdout);
        return;
    }
    printf("%s: shot camera '%s' after %llu %s (seed %llu, %u Hz): %u %s, %ux%u\n",
           options->scene, camera_name, (unsigned long long)options->frames,
           options->frames == 1u ? "frame" : "frames", (unsigned long long)options->seed,
           (unsigned int)options->hz, (unsigned int)objects, objects == 1u ? "shape" : "shapes",
           (unsigned int)options->width, (unsigned int)options->height);
    printf("wrote %s (%s, %s)\n", options->output, adapter, backend);
}

int tt_cmd_shot(int argc, char **argv, bool json_mode) {
    ShotOptions options = {
        .scene = NULL,
        .camera = NULL,
        .style = NULL,
        .output = NULL,
        .frames = 0u,
        .seed = TT_HEADLESS_DEFAULT_SEED,
        .hz = TT_SIM_DEFAULT_TICKS_PER_SECOND,
        .width = SHOT_DEFAULT_WIDTH,
        .height = SHOT_DEFAULT_HEIGHT,
    };
    int rc = parse_options(argc, argv, json_mode, &options);
    if (rc != TT_EXIT_OK) {
        return rc;
    }
    char *owned_output = NULL;
    if (options.output == NULL) {
        owned_output = default_output(&options);
        if (owned_output == NULL) {
            tt_cli_error(json_mode, "shot", "out of memory");
            return TT_EXIT_FAILURE;
        }
        options.output = owned_output;
    }

    TtDiagnostics diags;
    tt_diag_init(&diags);
    TtHeadless run;
    TtHeadlessStatus status =
        tt_headless_start(&run, options.scene, options.seed, options.hz, &diags);
    TtEntity camera = TT_ENTITY_NULL;
    if (status == TT_HEADLESS_SCENE_ERROR && diags.count > 0u) {
        rc = report_diagnostics(json_mode, options.scene, &diags);
    } else if (status != TT_HEADLESS_OK) {
        tt_cli_error(json_mode, "shot", "failed to set up the simulation for '%s'", options.scene);
        rc = TT_EXIT_FAILURE;
    } else if (!resolve_camera(&run, &options, &diags, &camera)) {
        rc = report_diagnostics(json_mode, options.scene, &diags);
    } else {
        const char *style_path = options.style != NULL ? options.style : run.scene.style_path;
        TtStyle style;
        tt_style_default(&style);
        bool has_style = false;
        if (style_path != NULL) {
            if (!tt_style_load_file(style_path, &style, &diags)) {
                rc = report_diagnostics(json_mode, style_path, &diags);
            } else {
                has_style = true;
            }
        }
        if (rc == TT_EXIT_OK) {
            tt_headless_step(&run, options.frames);
            const char *camera_name = tt_scene_entity_name(run.world, camera);
            char camera_copy[TT_NAME_CAPACITY];
            snprintf(camera_copy, sizeof camera_copy, "%s", camera_name != NULL ? camera_name : "");
            TtGpuAdapterSummary summary;
            memset(&summary, 0, sizeof summary);
            bool have_summary = false;
            uint32_t objects = 0u;
            char err[SHOT_ERROR_CAPACITY];
            err[0] = '\0';
            if (!tt_entity_is_alive(run.world, camera)) {
                tt_cli_error(json_mode, "shot", "camera '%s' was destroyed during the %llu frames",
                             camera_copy, (unsigned long long)options.frames);
                rc = TT_EXIT_FAILURE;
            } else if (!render_shot(&run, camera, &options, has_style, &style, &summary,
                                    &have_summary, &objects, err, sizeof err)) {
                tt_cli_error(json_mode, "shot", "%s", err[0] != '\0' ? err : "rendering failed");
                rc = TT_EXIT_FAILURE;
            } else {
                print_result(json_mode, &options, style_path, camera_copy, &summary, have_summary,
                             objects);
            }
        }
    }
    tt_headless_free(&run);
    tt_diag_free(&diags);
    free(owned_output);
    return rc;
}

#endif
