#ifndef TATTIE_IMAGE_DIFF_H
#define TATTIE_IMAGE_DIFF_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct TtImageDiffStats {
    uint64_t pixels;
    uint64_t differing;
    uint64_t edge_shifted;
    double ratio;
    double max_delta;
} TtImageDiffStats;

void tt_image_diff(const unsigned char *golden, const unsigned char *actual, uint32_t width,
                   uint32_t height, double threshold, unsigned char *diff_rgba,
                   TtImageDiffStats *out);

#endif
