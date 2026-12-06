#ifndef TATTIE_GPU_SURFACE_SDL_H
#define TATTIE_GPU_SURFACE_SDL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <SDL3/SDL.h>

#include "gpu_surface.h"

typedef struct TtSdlSurface {
    TtSurface surface;
    SDL_Window *window;
    void *metal_view;
} TtSdlSurface;

SDL_WindowFlags tt_sdl_surface_window_flags(void);
bool tt_sdl_surface_create(TtSdlSurface *out, WGPUInstance instance, SDL_Window *window, char *err,
                           size_t err_size);
void tt_sdl_surface_pixel_size(const TtSdlSurface *s, uint32_t *width, uint32_t *height);
bool tt_sdl_surface_sync_size(TtSdlSurface *s, const TtGpu *gpu, char *err, size_t err_size);
void tt_sdl_surface_destroy(TtSdlSurface *s);

#endif
