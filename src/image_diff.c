#include "image_diff.h"

#include <math.h>
#include <string.h>

#define YIQ_MAX_DELTA 35215.0
#define DIFF_DIM 0.3

static double yiq_delta(const unsigned char *a, const unsigned char *b) {
    double r1 = (double)a[0];
    double g1 = (double)a[1];
    double b1 = (double)a[2];
    double r2 = (double)b[0];
    double g2 = (double)b[1];
    double b2 = (double)b[2];
    double y = (r1 * 0.29889531 + g1 * 0.58662247 + b1 * 0.11448223) -
               (r2 * 0.29889531 + g2 * 0.58662247 + b2 * 0.11448223);
    double i = (r1 * 0.59597799 - g1 * 0.27417610 - b1 * 0.32180189) -
               (r2 * 0.59597799 - g2 * 0.27417610 - b2 * 0.32180189);
    double q = (r1 * 0.21147017 - g1 * 0.52261711 + b1 * 0.31114694) -
               (r2 * 0.21147017 - g2 * 0.52261711 + b2 * 0.31114694);
    double delta = 0.5053 * y * y + 0.299 * i * i + 0.1957 * q * q;
    return delta < YIQ_MAX_DELTA ? delta : YIQ_MAX_DELTA;
}

static bool same_pixel(const unsigned char *a, const unsigned char *b) {
    return a[0] == b[0] && a[1] == b[1] && a[2] == b[2];
}

static bool matches_neighbour(const unsigned char *pixel, const unsigned char *other,
                              uint32_t width, uint32_t height, uint32_t x, uint32_t y,
                              double limit) {
    uint32_t x0 = x > 0u ? x - 1u : 0u;
    uint32_t y0 = y > 0u ? y - 1u : 0u;
    uint32_t x1 = x + 1u < width ? x + 1u : x;
    uint32_t y1 = y + 1u < height ? y + 1u : y;
    for (uint32_t ny = y0; ny <= y1; ++ny) {
        for (uint32_t nx = x0; nx <= x1; ++nx) {
            if (nx == x && ny == y) {
                continue;
            }
            const unsigned char *candidate = other + ((size_t)ny * width + nx) * 4u;
            if (same_pixel(pixel, candidate) || yiq_delta(pixel, candidate) <= limit) {
                return true;
            }
        }
    }
    return false;
}

static void paint(unsigned char *out, unsigned char r, unsigned char g, unsigned char b) {
    out[0] = r;
    out[1] = g;
    out[2] = b;
    out[3] = 255u;
}

static void paint_dimmed(unsigned char *out, const unsigned char *golden) {
    double luma = (double)golden[0] * 0.29889531 + (double)golden[1] * 0.58662247 +
                  (double)golden[2] * 0.11448223;
    double grey = 255.0 + (luma - 255.0) * DIFF_DIM;
    unsigned char value = (unsigned char)(grey < 0.0 ? 0.0 : grey > 255.0 ? 255.0 : grey + 0.5);
    paint(out, value, value, value);
}

void tt_image_diff(const unsigned char *golden, const unsigned char *actual, uint32_t width,
                   uint32_t height, double threshold, unsigned char *diff_rgba,
                   TtImageDiffStats *out) {
    memset(out, 0, sizeof *out);
    out->pixels = (uint64_t)width * height;
    if (out->pixels == 0u) {
        return;
    }
    double limit = YIQ_MAX_DELTA * threshold * threshold;
    double max_delta = 0.0;
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            size_t p = (size_t)y * width + x;
            const unsigned char *g = golden + p * 4u;
            const unsigned char *a = actual + p * 4u;
            unsigned char *d = diff_rgba != NULL ? diff_rgba + p * 4u : NULL;
            double delta = same_pixel(g, a) ? 0.0 : yiq_delta(g, a);
            bool over = delta > limit;
            if (over && matches_neighbour(a, golden, width, height, x, y, limit) &&
                matches_neighbour(g, actual, width, height, x, y, limit)) {
                out->edge_shifted += 1u;
                if (d != NULL) {
                    paint(d, 255u, 200u, 0u);
                }
                continue;
            }
            max_delta = delta > max_delta ? delta : max_delta;
            if (over) {
                out->differing += 1u;
            }
            if (d != NULL && over) {
                paint(d, 255u, 0u, 0u);
            } else if (d != NULL) {
                paint_dimmed(d, g);
            }
        }
    }
    out->ratio = (double)out->differing / (double)out->pixels;
    out->max_delta = sqrt(max_delta / YIQ_MAX_DELTA);
}
