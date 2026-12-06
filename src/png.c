#include "png.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fs.h"
#include "platform.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include "stb_image_write.h"

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_NO_SIMD
#define STBI_MALLOC(size) malloc(size)
#define STBI_REALLOC(pointer, size) realloc(pointer, size)
#define STBI_FREE(pointer) free(pointer)
#include "stb_image.h"

#define PNG_MAX_SIDE 65535

typedef struct PngBuffer {
    unsigned char *data;
    size_t len;
    size_t capacity;
    bool failed;
} PngBuffer;

static void append(void *context, void *data, int size) {
    PngBuffer *buffer = context;
    if (buffer->failed || size <= 0) {
        return;
    }
    size_t need = buffer->len + (size_t)size;
    if (need > buffer->capacity) {
        size_t capacity = buffer->capacity > 0u ? buffer->capacity : 65536u;
        while (capacity < need) {
            capacity *= 2u;
        }
        unsigned char *grown = realloc(buffer->data, capacity);
        if (grown == NULL) {
            buffer->failed = true;
            return;
        }
        buffer->data = grown;
        buffer->capacity = capacity;
    }
    memcpy(buffer->data + buffer->len, data, (size_t)size);
    buffer->len = need;
}

bool tt_png_encode_rgb(const unsigned char *rgba, uint32_t width, uint32_t height,
                       unsigned char **out_data, size_t *out_len) {
    *out_data = NULL;
    *out_len = 0u;
    if (width == 0u || height == 0u || width > 65535u || height > 65535u) {
        return false;
    }
    size_t pixels = (size_t)width * height;
    unsigned char *rgb = malloc(pixels * 3u);
    if (rgb == NULL) {
        return false;
    }
    for (size_t i = 0; i < pixels; ++i) {
        rgb[i * 3u] = rgba[i * 4u];
        rgb[i * 3u + 1u] = rgba[i * 4u + 1u];
        rgb[i * 3u + 2u] = rgba[i * 4u + 2u];
    }
    PngBuffer buffer = {NULL, 0u, 0u, false};
    int ok = stbi_write_png_to_func(append, &buffer, (int)width, (int)height, 3, rgb,
                                    (int)(width * 3u));
    free(rgb);
    if (!ok || buffer.failed) {
        free(buffer.data);
        return false;
    }
    *out_data = buffer.data;
    *out_len = buffer.len;
    return true;
}

bool tt_png_write_rgb(const char *path, const unsigned char *rgba, uint32_t width,
                      uint32_t height, char *err, size_t err_size) {
    unsigned char *data = NULL;
    size_t len = 0u;
    if (!tt_png_encode_rgb(rgba, width, height, &data, &len)) {
        snprintf(err, err_size, "could not encode the PNG");
        return false;
    }
    bool ok = tt_platform_write_file(path, (const char *)data, len, err, err_size);
    free(data);
    return ok;
}

bool tt_png_read_rgba(const char *path, unsigned char **out_rgba, uint32_t *out_width,
                      uint32_t *out_height, char *err, size_t err_size) {
    *out_rgba = NULL;
    *out_width = 0u;
    *out_height = 0u;
    char *data = NULL;
    size_t len = 0u;
    if (!tt_fs_read_file(path, &data, &len, err, err_size)) {
        return false;
    }
    if (len > (size_t)INT32_MAX) {
        free(data);
        snprintf(err, err_size, "the file is too large");
        return false;
    }
    int width = 0;
    int height = 0;
    int channels = 0;
    unsigned char *pixels = stbi_load_from_memory((const stbi_uc *)data, (int)len, &width, &height,
                                                  &channels, 4);
    free(data);
    if (pixels == NULL) {
        snprintf(err, err_size, "not a readable PNG (%s)", stbi_failure_reason());
        return false;
    }
    if (width <= 0 || height <= 0 || width > PNG_MAX_SIDE || height > PNG_MAX_SIDE) {
        free(pixels);
        snprintf(err, err_size, "unsupported PNG size %dx%d", width, height);
        return false;
    }
    *out_rgba = pixels;
    *out_width = (uint32_t)width;
    *out_height = (uint32_t)height;
    return true;
}
