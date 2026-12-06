#ifndef TATTIE_GPU_SURFACE_H
#define TATTIE_GPU_SURFACE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "gpu.h"

typedef struct TtSurface {
    WGPUSurface surface;
    WGPUTextureFormat format;
    WGPUPresentMode present_mode;
    WGPUCompositeAlphaMode alpha_mode;
    uint32_t width;
    uint32_t height;
    bool configured;
} TtSurface;

typedef enum TtSurfaceAcquire {
    TT_SURFACE_ACQUIRED,
    TT_SURFACE_SKIP,
    TT_SURFACE_FAILED
} TtSurfaceAcquire;

bool tt_surface_select_config(TtSurface *surface, const TtGpu *gpu, char *err, size_t err_size);
bool tt_surface_configure(TtSurface *surface, const TtGpu *gpu, uint32_t width, uint32_t height,
                          char *err, size_t err_size);
TtSurfaceAcquire tt_surface_acquire(TtSurface *surface, const TtGpu *gpu, WGPUTexture *out_texture,
                                    char *err, size_t err_size);
void tt_surface_present(TtSurface *surface);
void tt_surface_release(TtSurface *surface);

#endif
