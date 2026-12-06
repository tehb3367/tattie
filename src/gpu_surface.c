#include "gpu_surface.h"

#include <stdio.h>

static bool has_format(const WGPUSurfaceCapabilities *caps, WGPUTextureFormat format) {
    for (size_t i = 0; i < caps->formatCount; ++i) {
        if (caps->formats[i] == format) {
            return true;
        }
    }
    return false;
}

static bool has_alpha_mode(const WGPUSurfaceCapabilities *caps, WGPUCompositeAlphaMode mode) {
    for (size_t i = 0; i < caps->alphaModeCount; ++i) {
        if (caps->alphaModes[i] == mode) {
            return true;
        }
    }
    return false;
}

bool tt_surface_select_config(TtSurface *surface, const TtGpu *gpu, char *err, size_t err_size) {
    WGPUSurfaceCapabilities caps = WGPU_SURFACE_CAPABILITIES_INIT;
    if (wgpuSurfaceGetCapabilities(surface->surface, gpu->adapter, &caps) != WGPUStatus_Success ||
        caps.formatCount == 0u) {
        snprintf(err, err_size, "the GPU adapter cannot present to this window surface");
        return false;
    }
    if (has_format(&caps, WGPUTextureFormat_BGRA8Unorm)) {
        surface->format = WGPUTextureFormat_BGRA8Unorm;
    } else if (has_format(&caps, WGPUTextureFormat_RGBA8Unorm)) {
        surface->format = WGPUTextureFormat_RGBA8Unorm;
    } else {
        surface->format = caps.formats[0];
    }
    surface->alpha_mode = has_alpha_mode(&caps, WGPUCompositeAlphaMode_Opaque)
                              ? WGPUCompositeAlphaMode_Opaque
                              : WGPUCompositeAlphaMode_Auto;
    surface->present_mode = WGPUPresentMode_Fifo;
    wgpuSurfaceCapabilitiesFreeMembers(caps);
    return true;
}

bool tt_surface_configure(TtSurface *surface, const TtGpu *gpu, uint32_t width, uint32_t height,
                          char *err, size_t err_size) {
    surface->width = width;
    surface->height = height;
    if (width == 0u || height == 0u) {
        if (surface->configured) {
            wgpuSurfaceUnconfigure(surface->surface);
            surface->configured = false;
        }
        return true;
    }
    if (gpu->device == NULL || surface->format == WGPUTextureFormat_Undefined) {
        snprintf(err, err_size, "surface configured before the GPU device was ready");
        return false;
    }
    WGPUSurfaceConfiguration config = WGPU_SURFACE_CONFIGURATION_INIT;
    config.device = gpu->device;
    config.format = surface->format;
    config.usage = WGPUTextureUsage_RenderAttachment;
    config.width = width;
    config.height = height;
    config.alphaMode = surface->alpha_mode;
    config.presentMode = surface->present_mode;
    wgpuSurfaceConfigure(surface->surface, &config);
    surface->configured = true;
    return true;
}

TtSurfaceAcquire tt_surface_acquire(TtSurface *surface, const TtGpu *gpu, WGPUTexture *out_texture,
                                    char *err, size_t err_size) {
    *out_texture = NULL;
    if (!surface->configured) {
        return TT_SURFACE_SKIP;
    }
    WGPUSurfaceTexture st = WGPU_SURFACE_TEXTURE_INIT;
    wgpuSurfaceGetCurrentTexture(surface->surface, &st);
    switch (st.status) {
    case WGPUSurfaceGetCurrentTextureStatus_SuccessOptimal:
    case WGPUSurfaceGetCurrentTextureStatus_SuccessSuboptimal:
        *out_texture = st.texture;
        return TT_SURFACE_ACQUIRED;
    case WGPUSurfaceGetCurrentTextureStatus_Timeout:
        if (st.texture != NULL) {
            wgpuTextureRelease(st.texture);
        }
        return TT_SURFACE_SKIP;
    case WGPUSurfaceGetCurrentTextureStatus_Outdated:
    case WGPUSurfaceGetCurrentTextureStatus_Lost:
        if (st.texture != NULL) {
            wgpuTextureRelease(st.texture);
        }
        return tt_surface_configure(surface, gpu, surface->width, surface->height, err, err_size)
                   ? TT_SURFACE_SKIP
                   : TT_SURFACE_FAILED;
    default:
        if (st.texture != NULL) {
            wgpuTextureRelease(st.texture);
        }
        snprintf(err, err_size, "could not acquire the next surface texture (status %d)",
                 (int)st.status);
        return TT_SURFACE_FAILED;
    }
}

void tt_surface_present(TtSurface *surface) {
#if defined(TATTIE_PLATFORM_WEB)
    (void)surface;
#else
    wgpuSurfacePresent(surface->surface);
#endif
}

void tt_surface_release(TtSurface *surface) {
    if (surface->surface != NULL) {
        if (surface->configured) {
            wgpuSurfaceUnconfigure(surface->surface);
        }
        wgpuSurfaceRelease(surface->surface);
    }
    surface->surface = NULL;
    surface->configured = false;
}
