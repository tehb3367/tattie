#ifndef TATTIE_STYLE_H
#define TATTIE_STYLE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "diag.h"

#define TT_STYLE_VERSION 1
#define TT_STYLE_EXTENSION ".style.jsonc"
#define TT_STYLE_MAX_RAMP_STOPS 16u
#define TT_STYLE_MAX_PALETTE 64u
#define TT_STYLE_NAME_CAPACITY 64u

typedef enum TtRampFilter {
    TT_RAMP_NEAREST,
    TT_RAMP_LINEAR
} TtRampFilter;

typedef enum TtShadowMode {
    TT_SHADOW_NONE,
    TT_SHADOW_BLOB,
    TT_SHADOW_MAP,
    TT_SHADOW_BOTH
} TtShadowMode;

typedef struct TtPaletteEntry {
    char name[TT_STYLE_NAME_CAPACITY];
    float color[3];
} TtPaletteEntry;

typedef struct TtStyleLight {
    float direction[3];
    float color[3];
    float ambient[3];
    float shadow_tint[3];
} TtStyleLight;

typedef struct TtStyleRamp {
    float stops[TT_STYLE_MAX_RAMP_STOPS][3];
    size_t stop_count;
    TtRampFilter filter;
} TtStyleRamp;

typedef struct TtStyleRim {
    float color[3];
    float power;
    float strength;
} TtStyleRim;

typedef struct TtStyleOutline {
    bool enabled;
    float width;
    float color[3];
} TtStyleOutline;

typedef struct TtStyleShadow {
    TtShadowMode mode;
    float blob_strength;
    float blob_softness;
    float blob_radius_scale;
    uint32_t map_resolution;
    float map_bias;
    float map_strength;
} TtStyleShadow;

typedef struct TtStyle {
    char name[TT_STYLE_NAME_CAPACITY];
    float background[3];
    TtPaletteEntry palette[TT_STYLE_MAX_PALETTE];
    size_t palette_count;
    TtStyleLight light;
    TtStyleRamp ramp;
    TtStyleRim rim;
    TtStyleOutline outline;
    TtStyleShadow shadow;
} TtStyle;

void tt_style_default(TtStyle *out);
bool tt_style_load_buffer(const char *file, const char *src, size_t len, TtStyle *out,
                          TtDiagnostics *diags);
bool tt_style_load_file(const char *path, TtStyle *out, TtDiagnostics *diags);
bool tt_style_resolve_palette(const TtStyle *style, const char *name, float out_rgb[3]);
const char *tt_ramp_filter_name(TtRampFilter filter);
const char *tt_shadow_mode_name(TtShadowMode mode);

#endif
