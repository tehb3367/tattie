#include "offscreen.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void tt_image_free(TtImage *image) {
    free(image->rgba);
    image->rgba = NULL;
    image->width = 0u;
    image->height = 0u;
}

#if !defined(TATTIE_PLATFORM_WEB)

#define OFFSCREEN_WAIT_TIMEOUT_NS (30ull * 1000ull * 1000ull * 1000ull)
#define COPY_ROW_ALIGNMENT 256u
#define BYTES_PER_PIXEL 4u

typedef struct MapResult {
    bool done;
    WGPUMapAsyncStatus status;
    char message[256];
} MapResult;

typedef struct ScopeResult {
    bool done;
    WGPUPopErrorScopeStatus status;
    WGPUErrorType type;
    char message[512];
} ScopeResult;

static void on_mapped(WGPUMapAsyncStatus status, WGPUStringView message, void *userdata1,
                      void *userdata2) {
    (void)userdata2;
    MapResult *result = userdata1;
    result->done = true;
    result->status = status;
    tt_gpu_string_view_copy(message, result->message, sizeof result->message);
}

static void on_scope(WGPUPopErrorScopeStatus status, WGPUErrorType type, WGPUStringView message,
                     void *userdata1, void *userdata2) {
    (void)userdata2;
    ScopeResult *result = userdata1;
    result->done = true;
    result->status = status;
    result->type = type;
    tt_gpu_string_view_copy(message, result->message, sizeof result->message);
}

static bool wait_future(TtGpu *gpu, WGPUFuture future) {
    WGPUFutureWaitInfo wait = {future, WGPU_FALSE};
    WGPUWaitStatus status = wgpuInstanceWaitAny(gpu->instance, 1u, &wait, OFFSCREEN_WAIT_TIMEOUT_NS);
    return status == WGPUWaitStatus_Success && wait.completed;
}

static bool pop_scope(TtGpu *gpu, const char *what, char *err, size_t err_size, bool report) {
    ScopeResult result;
    memset(&result, 0, sizeof result);
    WGPUPopErrorScopeCallbackInfo cb = WGPU_POP_ERROR_SCOPE_CALLBACK_INFO_INIT;
    cb.mode = WGPUCallbackMode_WaitAnyOnly;
    cb.callback = on_scope;
    cb.userdata1 = &result;
    WGPUFuture future = wgpuDevicePopErrorScope(gpu->device, cb);
    if (!wait_future(gpu, future) || !result.done) {
        if (report) {
            snprintf(err, err_size, "timed out waiting for the GPU %s error scope", what);
        }
        return false;
    }
    if (result.status != WGPUPopErrorScopeStatus_Success) {
        if (report) {
            snprintf(err, err_size, "could not read the GPU %s error scope", what);
        }
        return false;
    }
    if (result.type != WGPUErrorType_NoError) {
        if (report) {
            snprintf(err, err_size, "GPU %s error while rendering: %s", what,
                     result.message[0] != '\0' ? result.message : "(no message)");
        }
        return false;
    }
    return true;
}

static WGPUTexture create_target(TtGpu *gpu, uint32_t width, uint32_t height) {
    WGPUTextureDescriptor desc = WGPU_TEXTURE_DESCRIPTOR_INIT;
    desc.label = tt_gpu_string_view("offscreen color");
    desc.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_CopySrc;
    desc.dimension = WGPUTextureDimension_2D;
    desc.size.width = width;
    desc.size.height = height;
    desc.size.depthOrArrayLayers = 1u;
    desc.format = TT_OFFSCREEN_FORMAT;
    desc.mipLevelCount = 1u;
    desc.sampleCount = 1u;
    return wgpuDeviceCreateTexture(gpu->device, &desc);
}

static WGPUBuffer create_readback(TtGpu *gpu, uint64_t size) {
    WGPUBufferDescriptor desc = WGPU_BUFFER_DESCRIPTOR_INIT;
    desc.label = tt_gpu_string_view("offscreen readback");
    desc.usage = WGPUBufferUsage_CopyDst | WGPUBufferUsage_MapRead;
    desc.size = size;
    return wgpuDeviceCreateBuffer(gpu->device, &desc);
}

static bool submit_frame(TtGpu *gpu, TtSceneRenderer *renderer, TtWorld *world,
                         const TtTransform *eye, const TtCamera *lens, WGPUTexture texture,
                         WGPUBuffer readback, uint32_t width, uint32_t height,
                         uint32_t padded_row, char *err, size_t err_size) {
    WGPUTextureView view = wgpuTextureCreateView(texture, NULL);
    WGPUCommandEncoderDescriptor encoder_desc = WGPU_COMMAND_ENCODER_DESCRIPTOR_INIT;
    encoder_desc.label = tt_gpu_string_view("offscreen encoder");
    WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(gpu->device, &encoder_desc);
    if (view == NULL || encoder == NULL) {
        snprintf(err, err_size, "could not create the offscreen command encoder");
        if (encoder != NULL) {
            wgpuCommandEncoderRelease(encoder);
        }
        if (view != NULL) {
            wgpuTextureViewRelease(view);
        }
        return false;
    }
    bool ok = tt_scene_renderer_encode_eye(renderer, encoder, view, width, height, world, eye,
                                           lens, err, err_size);
    if (ok) {
        WGPUTexelCopyTextureInfo source = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
        source.texture = texture;
        WGPUTexelCopyBufferInfo destination = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
        destination.buffer = readback;
        destination.layout.offset = 0u;
        destination.layout.bytesPerRow = padded_row;
        destination.layout.rowsPerImage = height;
        WGPUExtent3D extent = {width, height, 1u};
        wgpuCommandEncoderCopyTextureToBuffer(encoder, &source, &destination, &extent);
        WGPUCommandBufferDescriptor command_desc = WGPU_COMMAND_BUFFER_DESCRIPTOR_INIT;
        command_desc.label = tt_gpu_string_view("offscreen commands");
        WGPUCommandBuffer commands = wgpuCommandEncoderFinish(encoder, &command_desc);
        if (commands == NULL) {
            snprintf(err, err_size, "could not finish the offscreen command buffer");
            ok = false;
        } else {
            wgpuQueueSubmit(gpu->queue, 1u, &commands);
            wgpuCommandBufferRelease(commands);
        }
    }
    wgpuCommandEncoderRelease(encoder);
    wgpuTextureViewRelease(view);
    return ok;
}

static bool map_readback(TtGpu *gpu, WGPUBuffer readback, uint64_t size, char *err,
                         size_t err_size) {
    MapResult result;
    memset(&result, 0, sizeof result);
    WGPUBufferMapCallbackInfo cb = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
    cb.mode = WGPUCallbackMode_WaitAnyOnly;
    cb.callback = on_mapped;
    cb.userdata1 = &result;
    WGPUFuture future = wgpuBufferMapAsync(readback, WGPUMapMode_Read, 0u, (size_t)size, cb);
    if (!wait_future(gpu, future) || !result.done) {
        snprintf(err, err_size, "timed out waiting for the GPU to finish the frame");
        return false;
    }
    if (result.status != WGPUMapAsyncStatus_Success) {
        snprintf(err, err_size, "could not read the rendered frame back from the GPU: %s",
                 result.message[0] != '\0' ? result.message : "map failed");
        return false;
    }
    return true;
}

bool tt_offscreen_render(TtGpu *gpu, TtSceneRenderer *renderer, TtWorld *world, TtEntity camera,
                         uint32_t width, uint32_t height, TtImage *out, char *err,
                         size_t err_size) {
    memset(out, 0, sizeof *out);
    TtTransform eye;
    TtCamera lens;
    if (!tt_scene_eye_from_entity(world, camera, &eye, &lens)) {
        snprintf(err, err_size, "the camera entity has no camera component");
        return false;
    }
    return tt_offscreen_render_eye(gpu, renderer, world, &eye, &lens, width, height, out, err,
                                   err_size);
}

bool tt_offscreen_render_eye(TtGpu *gpu, TtSceneRenderer *renderer, TtWorld *world,
                             const TtTransform *eye, const TtCamera *lens, uint32_t width,
                             uint32_t height, TtImage *out, char *err, size_t err_size) {
    memset(out, 0, sizeof *out);
    if (width == 0u || height == 0u || width > TT_OFFSCREEN_MAX_SIZE ||
        height > TT_OFFSCREEN_MAX_SIZE) {
        snprintf(err, err_size, "image size %ux%u is out of range (1 to %u per side)",
                 (unsigned int)width, (unsigned int)height, (unsigned int)TT_OFFSCREEN_MAX_SIZE);
        return false;
    }
    if (renderer->color_format != TT_OFFSCREEN_FORMAT) {
        snprintf(err, err_size, "the scene renderer was not created for offscreen rendering");
        return false;
    }
    uint32_t row = width * BYTES_PER_PIXEL;
    uint32_t padded_row = (row + COPY_ROW_ALIGNMENT - 1u) / COPY_ROW_ALIGNMENT * COPY_ROW_ALIGNMENT;
    uint64_t size = (uint64_t)padded_row * height;
    unsigned char *pixels = malloc((size_t)row * height);
    if (pixels == NULL) {
        snprintf(err, err_size, "out of memory for a %ux%u image", (unsigned int)width,
                 (unsigned int)height);
        return false;
    }

    wgpuDevicePushErrorScope(gpu->device, WGPUErrorFilter_OutOfMemory);
    wgpuDevicePushErrorScope(gpu->device, WGPUErrorFilter_Validation);
    WGPUTexture texture = create_target(gpu, width, height);
    WGPUBuffer readback = create_readback(gpu, size);
    bool ok = texture != NULL && readback != NULL;
    if (!ok) {
        snprintf(err, err_size, "could not create the offscreen target");
    } else {
        ok = submit_frame(gpu, renderer, world, eye, lens, texture, readback, width, height,
                          padded_row, err, err_size);
    }
    bool validation_ok = pop_scope(gpu, "validation", err, err_size, ok);
    bool memory_ok = pop_scope(gpu, "out-of-memory", err, err_size, ok && validation_ok);
    ok = ok && validation_ok && memory_ok;
    if (ok && gpu->device_lost) {
        snprintf(err, err_size, "the GPU device was lost while rendering");
        ok = false;
    }
    if (ok) {
        ok = map_readback(gpu, readback, size, err, err_size);
    }
    if (ok) {
        const unsigned char *mapped = wgpuBufferGetConstMappedRange(readback, 0u, (size_t)size);
        if (mapped == NULL) {
            snprintf(err, err_size, "could not access the mapped frame");
            ok = false;
        } else {
            for (uint32_t y = 0; y < height; ++y) {
                memcpy(pixels + (size_t)y * row, mapped + (size_t)y * padded_row, row);
            }
        }
        wgpuBufferUnmap(readback);
    }
    if (readback != NULL) {
        wgpuBufferRelease(readback);
    }
    if (texture != NULL) {
        wgpuTextureRelease(texture);
    }
    if (!ok) {
        free(pixels);
        return false;
    }
    out->width = width;
    out->height = height;
    out->rgba = pixels;
    return true;
}

#endif
