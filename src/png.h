#ifndef TATTIE_PNG_H
#define TATTIE_PNG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

bool tt_png_encode_rgb(const unsigned char *rgba, uint32_t width, uint32_t height,
                       unsigned char **out_data, size_t *out_len);
bool tt_png_write_rgb(const char *path, const unsigned char *rgba, uint32_t width,
                      uint32_t height, char *err, size_t err_size);
bool tt_png_read_rgba(const char *path, unsigned char **out_rgba, uint32_t *out_width,
                      uint32_t *out_height, char *err, size_t err_size);

#endif
