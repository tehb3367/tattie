#include "cli_util.h"

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "gpu.h"
#include "gpu_info.h"
#include "json_out.h"
#include "render_triangle.h"

#define TRIANGLE_USAGE "usage: tattie triangle [--frames <n>] [--json]"

typedef struct TriangleRun {
    bool json_mode;
    bool ready;
    TtTriangleRenderer renderer;
} TriangleRun;

static TtApp triangle_app;
static TriangleRun triangle_run;

static bool parse_frames(const char *text, uint64_t *out) {
    if (text[0] < '0' || text[0] > '9') {
        return false;
    }
    char *end = NULL;
    unsigned long long value = strtoull(text, &end, 10);
    if (end == text || *end != '\0' || value == 0u || value > UINT32_MAX) {
        return false;
    }
    *out = (uint64_t)value;
    return true;
}

static bool on_ready(TtApp *app, void *user, char *err, size_t err_size) {
    TriangleRun *run = user;
    run->ready = tt_triangle_renderer_init(&run->renderer, app->gpu.device,
                                           app->surface.surface.format, err, err_size);
    return run->ready;
}

static bool on_render(TtApp *app, void *user, WGPUCommandEncoder encoder, WGPUTextureView target,
                      uint32_t width, uint32_t height, char *err, size_t err_size) {
    (void)app;
    (void)width;
    (void)height;
    (void)err;
    (void)err_size;
    const TriangleRun *run = user;
    WGPUColor clear = {0.05, 0.11, 0.16, 1.0};
    tt_triangle_renderer_encode(&run->renderer, encoder, target, clear);
    return true;
}

static void on_release(TtApp *app, void *user) {
    (void)app;
    TriangleRun *run = user;
    if (run->ready) {
        tt_triangle_renderer_release(&run->renderer);
        run->ready = false;
    }
}

static int on_finish(TtApp *app, void *user) {
    const TriangleRun *run = user;
    if (app->failed) {
        tt_cli_error(run->json_mode, "triangle", "%s", app->error);
        return TT_EXIT_FAILURE;
    }

    TtGpuAdapterSummary summary;
    bool have_summary = tt_gpu_adapter_summary(&app->gpu, &summary);
    const TtSurface *surface = &app->surface.surface;
    if (run->json_mode) {
        fputs("{\"ok\":true,\"command\":\"triangle\",\"adapter\":", stdout);
        if (have_summary) {
            tt_gpu_adapter_summary_write_json(stdout, &summary, false);
        } else {
            fputs("null", stdout);
        }
        fputs(",\"surface\":{\"format\":", stdout);
        tt_json_write_string(stdout, tt_gpu_texture_format_name(surface->format));
        fprintf(stdout, ",\"width\":%" PRIu32 ",\"height\":%" PRIu32 "}", surface->width,
                surface->height);
        fprintf(stdout, ",\"frames\":%" PRIu64 "}\n", app->frames);
    } else {
        printf("tattie: triangle rendered %" PRIu64 " frame%s on %s (%s), %" PRIu32 "x%" PRIu32
               " %s\n",
               app->frames, app->frames == 1u ? "" : "s",
               have_summary && summary.device[0] != '\0' ? summary.device : "unknown adapter",
               have_summary ? summary.backend : "undefined", surface->width, surface->height,
               tt_gpu_texture_format_name(surface->format));
    }
    return TT_EXIT_OK;
}

int tt_cmd_triangle(int argc, char **argv, bool json_mode) {
    uint64_t max_frames = 0u;
    bool has_frames = false;
    for (int i = 0; i < argc; ++i) {
        const char *arg = argv[i];
        if (tt_cli_is_json_flag(arg)) {
            continue;
        }
        if (strcmp(arg, "--frames") == 0) {
            if (has_frames) {
                return tt_cli_usage_error(json_mode, "triangle",
                                          "option --frames given more than once");
            }
            if (i + 1 >= argc) {
                return tt_cli_usage_error(json_mode, "triangle", "missing value for --frames (%s)",
                                          TRIANGLE_USAGE);
            }
            const char *value = argv[++i];
            if (!parse_frames(value, &max_frames)) {
                return tt_cli_usage_error(json_mode, "triangle",
                                          "--frames expects a whole number from 1 to %u, got '%s'",
                                          (unsigned int)UINT32_MAX, value);
            }
            has_frames = true;
            continue;
        }
        return tt_cli_usage_error(json_mode, "triangle",
                                  "unexpected argument for triangle: '%s' (%s)", arg,
                                  TRIANGLE_USAGE);
    }

    memset(&triangle_run, 0, sizeof triangle_run);
    triangle_run.json_mode = json_mode;
    TtAppConfig config = {
        .title = "tattie triangle",
        .width = 960,
        .height = 640,
        .max_frames = max_frames,
        .on_ready = on_ready,
        .on_render = on_render,
        .on_release = on_release,
        .on_finish = on_finish,
        .user = &triangle_run,
    };
    if (!tt_app_start(&triangle_app, &config)) {
        return tt_app_finish(&triangle_app);
    }
    return tt_app_run(&triangle_app);
}
