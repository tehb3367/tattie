#include "gpu_surface_sdl.h"

#include <stdio.h>
#include <string.h>

#if defined(__APPLE__) && !defined(TATTIE_PLATFORM_WEB)
#include <SDL3/SDL_metal.h>
#endif

SDL_WindowFlags tt_sdl_surface_window_flags(void) {
#if defined(__APPLE__) && !defined(TATTIE_PLATFORM_WEB)
    return SDL_WINDOW_METAL | SDL_WINDOW_HIGH_PIXEL_DENSITY;
#else
    return SDL_WINDOW_HIGH_PIXEL_DENSITY;
#endif
}

#if defined(TATTIE_PLATFORM_WEB)

static WGPUSurface create_web_surface(TtSdlSurface *out, WGPUInstance instance, char *err,
                                      size_t err_size) {
    (void)out;
    WGPUEmscriptenSurfaceSourceCanvasHTMLSelector source =
        WGPU_EMSCRIPTEN_SURFACE_SOURCE_CANVAS_HTML_SELECTOR_INIT;
    source.selector = tt_gpu_string_view("#canvas");
    WGPUSurfaceDescriptor desc = WGPU_SURFACE_DESCRIPTOR_INIT;
    desc.nextInChain = &source.chain;
    WGPUSurface surface = wgpuInstanceCreateSurface(instance, &desc);
    if (surface == NULL) {
        snprintf(err, err_size, "could not create a WebGPU surface for canvas '#canvas'");
    }
    return surface;
}

#elif defined(__APPLE__)

static WGPUSurface create_metal_surface(TtSdlSurface *out, WGPUInstance instance, char *err,
                                        size_t err_size) {
    SDL_MetalView view = SDL_Metal_CreateView(out->window);
    if (view == NULL) {
        snprintf(err, err_size, "SDL_Metal_CreateView failed: %s", SDL_GetError());
        return NULL;
    }
    out->metal_view = view;
    void *layer = SDL_Metal_GetLayer(view);
    if (layer == NULL) {
        snprintf(err, err_size, "SDL_Metal_GetLayer returned no CAMetalLayer");
        return NULL;
    }
    WGPUSurfaceSourceMetalLayer source = WGPU_SURFACE_SOURCE_METAL_LAYER_INIT;
    source.layer = layer;
    WGPUSurfaceDescriptor desc = WGPU_SURFACE_DESCRIPTOR_INIT;
    desc.nextInChain = &source.chain;
    WGPUSurface surface = wgpuInstanceCreateSurface(instance, &desc);
    if (surface == NULL) {
        snprintf(err, err_size, "could not create a WebGPU surface for the Metal layer");
    }
    return surface;
}

#elif defined(_WIN32)

static WGPUSurface create_win32_surface(TtSdlSurface *out, WGPUInstance instance, char *err,
                                        size_t err_size) {
    SDL_PropertiesID props = SDL_GetWindowProperties(out->window);
    void *hwnd = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);
    void *hinstance = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WIN32_INSTANCE_POINTER, NULL);
    if (hwnd == NULL || hinstance == NULL) {
        snprintf(err, err_size, "SDL window has no Win32 HWND/HINSTANCE: %s", SDL_GetError());
        return NULL;
    }
    WGPUSurfaceSourceWindowsHWND source = WGPU_SURFACE_SOURCE_WINDOWS_HWND_INIT;
    source.hwnd = hwnd;
    source.hinstance = hinstance;
    WGPUSurfaceDescriptor desc = WGPU_SURFACE_DESCRIPTOR_INIT;
    desc.nextInChain = &source.chain;
    WGPUSurface surface = wgpuInstanceCreateSurface(instance, &desc);
    if (surface == NULL) {
        snprintf(err, err_size, "could not create a WebGPU surface for the HWND");
    }
    return surface;
}

#elif defined(__linux__)

static WGPUSurface create_linux_surface(TtSdlSurface *out, WGPUInstance instance, char *err,
                                        size_t err_size) {
    SDL_PropertiesID props = SDL_GetWindowProperties(out->window);
    const char *driver = SDL_GetCurrentVideoDriver();
    WGPUSurfaceDescriptor desc = WGPU_SURFACE_DESCRIPTOR_INIT;
    WGPUSurfaceSourceWaylandSurface wayland = WGPU_SURFACE_SOURCE_WAYLAND_SURFACE_INIT;
    WGPUSurfaceSourceXlibWindow xlib = WGPU_SURFACE_SOURCE_XLIB_WINDOW_INIT;
    if (driver != NULL && strcmp(driver, "wayland") == 0) {
        wayland.display =
            SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER, NULL);
        wayland.surface =
            SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, NULL);
        desc.nextInChain = &wayland.chain;
    } else if (driver != NULL && strcmp(driver, "x11") == 0) {
        xlib.display = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, NULL);
        xlib.window =
            (uint64_t)SDL_GetNumberProperty(props, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0);
        desc.nextInChain = &xlib.chain;
    } else {
        snprintf(err, err_size, "unsupported SDL video driver '%s'", driver != NULL ? driver : "");
        return NULL;
    }
    WGPUSurface surface = wgpuInstanceCreateSurface(instance, &desc);
    if (surface == NULL) {
        snprintf(err, err_size, "could not create a WebGPU surface for the %s window", driver);
    }
    return surface;
}

#endif

bool tt_sdl_surface_create(TtSdlSurface *out, WGPUInstance instance, SDL_Window *window, char *err,
                           size_t err_size) {
    memset(out, 0, sizeof *out);
    out->window = window;
#if defined(TATTIE_PLATFORM_WEB)
    out->surface.surface = create_web_surface(out, instance, err, err_size);
#elif defined(__APPLE__)
    out->surface.surface = create_metal_surface(out, instance, err, err_size);
#elif defined(_WIN32)
    out->surface.surface = create_win32_surface(out, instance, err, err_size);
#elif defined(__linux__)
    out->surface.surface = create_linux_surface(out, instance, err, err_size);
#else
    (void)instance;
    snprintf(err, err_size, "no WebGPU surface support for this platform");
#endif
    if (out->surface.surface == NULL) {
        tt_sdl_surface_destroy(out);
        return false;
    }
    return true;
}

void tt_sdl_surface_pixel_size(const TtSdlSurface *s, uint32_t *width, uint32_t *height) {
    int w = 0;
    int h = 0;
    if (!SDL_GetWindowSizeInPixels(s->window, &w, &h)) {
        w = 0;
        h = 0;
    }
    *width = w > 0 ? (uint32_t)w : 0u;
    *height = h > 0 ? (uint32_t)h : 0u;
}

bool tt_sdl_surface_sync_size(TtSdlSurface *s, const TtGpu *gpu, char *err, size_t err_size) {
    uint32_t width = 0u;
    uint32_t height = 0u;
    tt_sdl_surface_pixel_size(s, &width, &height);
    if (s->surface.configured && width == s->surface.width && height == s->surface.height) {
        return true;
    }
    return tt_surface_configure(&s->surface, gpu, width, height, err, err_size);
}

void tt_sdl_surface_destroy(TtSdlSurface *s) {
    tt_surface_release(&s->surface);
#if defined(__APPLE__) && !defined(TATTIE_PLATFORM_WEB)
    if (s->metal_view != NULL) {
        SDL_Metal_DestroyView((SDL_MetalView)s->metal_view);
    }
#endif
    s->metal_view = NULL;
    s->window = NULL;
}
