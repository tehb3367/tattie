#include "app.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "diag.h"

void tt_app_fail(TtApp *app, const char *fmt, ...) {
    if (!app->failed) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(app->error, sizeof app->error, fmt, ap);
        va_end(ap);
    }
    app->failed = true;
    app->quit = true;
}

bool tt_app_start(TtApp *app, const TtAppConfig *config) {
    memset(app, 0, sizeof *app);
    app->config = *config;

    if (!SDL_Init(SDL_INIT_VIDEO)) {
        tt_app_fail(app, "SDL_Init failed: %s", SDL_GetError());
        return false;
    }
    app->sdl_initialized = true;

    SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | tt_sdl_surface_window_flags();
    app->window = SDL_CreateWindow(config->title, config->width, config->height, flags);
    if (app->window == NULL) {
        tt_app_fail(app, "SDL_CreateWindow failed: %s", SDL_GetError());
        return false;
    }
    if (config->raise) {
        SDL_RaiseWindow(app->window);
    }

    if (!tt_gpu_create_instance(&app->gpu)) {
        tt_app_fail(app, "%s", app->gpu.error);
        return false;
    }

    char err[TT_APP_ERROR_CAPACITY];
    if (!tt_sdl_surface_create(&app->surface, app->gpu.instance, app->window, err, sizeof err)) {
        tt_app_fail(app, "%s", err);
        return false;
    }
    app->surface_created = true;

    if (!tt_gpu_begin_init(&app->gpu, app->surface.surface.surface)) {
        tt_app_fail(app, "%s", app->gpu.error);
        return false;
    }
    return true;
}

static void pump_events(TtApp *app) {
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        switch (event.type) {
        case SDL_EVENT_QUIT:
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            app->quit = true;
            break;
#if !defined(TATTIE_PLATFORM_WEB)
        case SDL_EVENT_KEY_DOWN:
            if (event.key.key == SDLK_ESCAPE) {
                app->quit = true;
            }
            break;
#endif
        default:
            break;
        }
        if (!app->quit && app->config.on_event != NULL) {
            app->config.on_event(app, app->config.user, &event);
        }
    }
}

static bool prepare_renderer(TtApp *app) {
    char err[TT_APP_ERROR_CAPACITY];
    if (!tt_surface_select_config(&app->surface.surface, &app->gpu, err, sizeof err) ||
        !tt_sdl_surface_sync_size(&app->surface, &app->gpu, err, sizeof err)) {
        tt_app_fail(app, "%s", err);
        return false;
    }
    app->renderer_ready = true;
    err[0] = '\0';
    if (app->config.on_ready != NULL && !app->config.on_ready(app, app->config.user, err, sizeof err)) {
        tt_app_fail(app, "%s", err[0] != '\0' ? err : "renderer setup failed");
        return false;
    }
    app->last_ticks_ns = SDL_GetTicksNS();
    return true;
}

static void render(TtApp *app) {
    char err[TT_APP_ERROR_CAPACITY];
    if (!tt_sdl_surface_sync_size(&app->surface, &app->gpu, err, sizeof err)) {
        tt_app_fail(app, "%s", err);
        return;
    }
    WGPUTexture texture = NULL;
    TtSurfaceAcquire acquired =
        tt_surface_acquire(&app->surface.surface, &app->gpu, &texture, err, sizeof err);
    if (acquired == TT_SURFACE_FAILED) {
        tt_app_fail(app, "%s", err);
        return;
    }
    if (acquired == TT_SURFACE_SKIP) {
        return;
    }

    WGPUTextureView view = wgpuTextureCreateView(texture, NULL);
    WGPUCommandEncoderDescriptor encoder_desc = WGPU_COMMAND_ENCODER_DESCRIPTOR_INIT;
    encoder_desc.label = tt_gpu_string_view("frame encoder");
    WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(app->gpu.device, &encoder_desc);
    err[0] = '\0';
    bool ok = app->config.on_render(app, app->config.user, encoder, view,
                                    app->surface.surface.width, app->surface.surface.height, err,
                                    sizeof err);
    if (ok) {
        WGPUCommandBufferDescriptor cmd_desc = WGPU_COMMAND_BUFFER_DESCRIPTOR_INIT;
        cmd_desc.label = tt_gpu_string_view("frame commands");
        WGPUCommandBuffer commands = wgpuCommandEncoderFinish(encoder, &cmd_desc);
        wgpuQueueSubmit(app->gpu.queue, 1u, &commands);
        tt_surface_present(&app->surface.surface);
        wgpuCommandBufferRelease(commands);
    }
    wgpuCommandEncoderRelease(encoder);
    wgpuTextureViewRelease(view);
    wgpuTextureRelease(texture);
    if (!ok) {
        tt_app_fail(app, "%s", err[0] != '\0' ? err : "rendering failed");
        return;
    }

    app->frames += 1u;
    if (app->config.max_frames > 0u && app->frames >= app->config.max_frames) {
        app->quit = true;
    }
}

void tt_app_frame(void *arg) {
    TtApp *app = arg;
    if (app->quit) {
        return;
    }
    pump_events(app);
    if (app->quit) {
        return;
    }

    TtGpuState state = tt_gpu_poll(&app->gpu);
    if (state == TT_GPU_FAILED) {
        tt_app_fail(app, "%s", app->gpu.error);
        return;
    }
    if (state != TT_GPU_READY) {
        return;
    }
    if (!app->renderer_ready && !prepare_renderer(app)) {
        return;
    }

    uint64_t now = SDL_GetTicksNS();
    double seconds = now > app->last_ticks_ns ? (double)(now - app->last_ticks_ns) * 1e-9 : 0.0;
    app->last_ticks_ns = now;
    if (app->config.on_update != NULL) {
        app->config.on_update(app, app->config.user, seconds);
        if (app->quit) {
            return;
        }
    }

    render(app);

    if (app->gpu.device_lost) {
        tt_app_fail(app, "the WebGPU device was lost");
    } else if (app->gpu.uncaptured_error_count > 0u) {
        tt_app_fail(app, "WebGPU reported %u error(s)", (unsigned)app->gpu.uncaptured_error_count);
    }
}

void tt_app_request_quit(TtApp *app) {
    app->quit = true;
}

bool tt_app_done(const TtApp *app) {
    return app->quit;
}

bool tt_app_rendering(const TtApp *app) {
    return app->renderer_ready && app->surface.surface.configured;
}

int tt_app_finish(TtApp *app) {
    if (app->finished) {
        return app->failed ? 1 : 0;
    }
    app->finished = true;
    int rc = app->failed ? 1 : 0;
    if (app->config.on_finish != NULL) {
        rc = app->config.on_finish(app, app->config.user);
    }
    if (app->config.on_release != NULL) {
        app->config.on_release(app, app->config.user);
    }
    app->renderer_ready = false;
    if (app->surface_created) {
        tt_sdl_surface_destroy(&app->surface);
        app->surface_created = false;
    }
    tt_gpu_shutdown(&app->gpu);
    if (app->window != NULL) {
        SDL_DestroyWindow(app->window);
        app->window = NULL;
    }
    if (app->sdl_initialized) {
        SDL_Quit();
        app->sdl_initialized = false;
    }
    return rc;
}
