#ifndef TATTIE_RENDER_TRIANGLE_H
#define TATTIE_RENDER_TRIANGLE_H

#include <stdbool.h>
#include <stddef.h>

#include <webgpu/webgpu.h>

typedef struct TtTriangleRenderer {
    WGPURenderPipeline pipeline;
    WGPUTextureFormat format;
} TtTriangleRenderer;

bool tt_triangle_renderer_init(TtTriangleRenderer *r, WGPUDevice device, WGPUTextureFormat format,
                               char *err, size_t err_size);
void tt_triangle_renderer_encode(const TtTriangleRenderer *r, WGPUCommandEncoder encoder,
                                 WGPUTextureView target, WGPUColor clear);
void tt_triangle_renderer_release(TtTriangleRenderer *r);

#endif
