#ifndef TATTIE_APP_H
#define TATTIE_APP_H

#include <stdbool.h>
#include <stdint.h>

#include <SDL3/SDL.h>

#include "diag.h"
#include "gpu.h"
#include "gpu_surface_sdl.h"

#define TT_APP_ERROR_CAPACITY 512u

typedef struct TtApp TtApp;

typedef bool (*TtAppReadyFn)(TtApp *app, void *user, char *err, size_t err_size);
typedef void (*TtAppEventFn)(TtApp *app, void *user, const SDL_Event *event);
typedef void (*TtAppUpdateFn)(TtApp *app, void *user, double seconds);
typedef bool (*TtAppRenderFn)(TtApp *app, void *user, WGPUCommandEncoder encoder,
                              WGPUTextureView target, uint32_t width, uint32_t height, char *err,
                              size_t err_size);
typedef void (*TtAppReleaseFn)(TtApp *app, void *user);
typedef int (*TtAppFinishFn)(TtApp *app, void *user);

typedef struct TtAppConfig {
    const char *title;
    int width;
    int height;
    uint64_t max_frames;
    bool raise;
    TtAppReadyFn on_ready;
    TtAppEventFn on_event;
    TtAppUpdateFn on_update;
    TtAppRenderFn on_render;
    TtAppReleaseFn on_release;
    TtAppFinishFn on_finish;
    void *user;
} TtAppConfig;

struct TtApp {
    TtAppConfig config;
    SDL_Window *window;
    bool sdl_initialized;
    TtGpu gpu;
    TtSdlSurface surface;
    bool surface_created;
    bool renderer_ready;
    bool quit;
    bool failed;
    bool finished;
    uint64_t frames;
    uint64_t last_ticks_ns;
    char error[TT_APP_ERROR_CAPACITY];
};

bool tt_app_start(TtApp *app, const TtAppConfig *config);
void tt_app_frame(void *app);
bool tt_app_done(const TtApp *app);
bool tt_app_rendering(const TtApp *app);
void tt_app_fail(TtApp *app, const char *fmt, ...) TT_PRINTF(2, 3);
void tt_app_request_quit(TtApp *app);
int tt_app_finish(TtApp *app);

int tt_app_run(TtApp *app);

#endif
