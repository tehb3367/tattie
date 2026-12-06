#ifndef TATTIE_OFFSCREEN_H
#define TATTIE_OFFSCREEN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ecs.h"
#include "gpu.h"
#include "render_scene.h"

#define TT_OFFSCREEN_FORMAT WGPUTextureFormat_RGBA8UnormSrgb
#define TT_OFFSCREEN_MAX_SIZE 8192u

typedef struct TtImage {
    uint32_t width;
    uint32_t height;
    unsigned char *rgba;
} TtImage;

void tt_image_free(TtImage *image);

#if !defined(TATTIE_PLATFORM_WEB)
bool tt_offscreen_render(TtGpu *gpu, TtSceneRenderer *renderer, TtWorld *world, TtEntity camera,
                         uint32_t width, uint32_t height, TtImage *out, char *err,
                         size_t err_size);
bool tt_offscreen_render_eye(TtGpu *gpu, TtSceneRenderer *renderer, TtWorld *world,
                             const TtTransform *eye, const TtCamera *lens, uint32_t width,
                             uint32_t height, TtImage *out, char *err, size_t err_size);
#endif

#endif
