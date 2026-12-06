#include "style.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "fs.h"
#include "json_out.h"
#include "jsonc.h"

typedef struct StyleParser {
    const char *file;
    TtDiagnostics *diags;
    bool ok;
} StyleParser;

static const char *const top_level_keys[] = {
    "version", "name", "background", "palette", "light", "ramp", "rim", "outline", "shadow",
};
static const char *const light_keys[] = {"direction", "color", "ambient", "shadow_tint"};
static const char *const ramp_keys[] = {"stops", "filter"};
static const char *const rim_keys[] = {"color", "power", "strength"};
static const char *const outline_keys[] = {"enabled", "width", "color"};
static const char *const shadow_keys[] = {
    "mode",          "blob_strength", "blob_softness", "blob_radius_scale",
    "map_resolution", "map_bias",     "map_strength",
};
static const char *const filter_names[] = {"nearest", "linear"};
static const char *const shadow_mode_names[] = {"none", "blob", "map", "both"};

static bool key_is(const TtJsoncMember *member, const char *key) {
    return strlen(key) == member->key_len && memcmp(member->key, key, member->key_len) == 0;
}

static bool text_equals(const char *a, const char *b, size_t b_len) {
    return strlen(a) == b_len && memcmp(a, b, b_len) == 0;
}

static void copy_name(char dst[TT_STYLE_NAME_CAPACITY], const char *src, size_t len) {
    memset(dst, 0, TT_STYLE_NAME_CAPACITY);
    size_t n = len < TT_STYLE_NAME_CAPACITY - 1u ? len : TT_STYLE_NAME_CAPACITY - 1u;
    if (n > 0u) {
        memcpy(dst, src, n);
    }
}

static void normalize_vec3(float v[3]) {
    float len = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (len > 0.0f) {
        v[0] /= len;
        v[1] /= len;
        v[2] /= len;
    }
}

void tt_style_default(TtStyle *out) {
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof *out);
    copy_name(out->name, "default", 7u);
    out->background[0] = 0.66f;
    out->background[1] = 0.80f;
    out->background[2] = 0.93f;
    out->palette_count = 0u;
    out->light.direction[0] = -0.45f;
    out->light.direction[1] = 0.80f;
    out->light.direction[2] = 0.40f;
    normalize_vec3(out->light.direction);
    out->light.color[0] = 1.00f;
    out->light.color[1] = 0.95f;
    out->light.color[2] = 0.86f;
    out->light.ambient[0] = 0.25f;
    out->light.ambient[1] = 0.28f;
    out->light.ambient[2] = 0.34f;
    out->light.shadow_tint[0] = 0.35f;
    out->light.shadow_tint[1] = 0.40f;
    out->light.shadow_tint[2] = 0.55f;
    out->ramp.stop_count = 3u;
    out->ramp.stops[0][0] = 0.35f;
    out->ramp.stops[0][1] = 0.38f;
    out->ramp.stops[0][2] = 0.48f;
    out->ramp.stops[1][0] = 0.72f;
    out->ramp.stops[1][1] = 0.74f;
    out->ramp.stops[1][2] = 0.78f;
    out->ramp.stops[2][0] = 1.00f;
    out->ramp.stops[2][1] = 1.00f;
    out->ramp.stops[2][2] = 1.00f;
    out->ramp.filter = TT_RAMP_LINEAR;
    out->rim.color[0] = 1.00f;
    out->rim.color[1] = 0.98f;
    out->rim.color[2] = 0.92f;
    out->rim.power = 3.0f;
    out->rim.strength = 0.25f;
    out->outline.enabled = false;
    out->outline.width = 0.02f;
    out->outline.color[0] = 0.08f;
    out->outline.color[1] = 0.08f;
    out->outline.color[2] = 0.10f;
    out->shadow.mode = TT_SHADOW_BLOB;
    out->shadow.blob_strength = 0.45f;
    out->shadow.blob_softness = 0.35f;
    out->shadow.blob_radius_scale = 1.0f;
    out->shadow.map_resolution = 1024u;
    out->shadow.map_bias = 0.002f;
    out->shadow.map_strength = 0.55f;
}

bool tt_style_resolve_palette(const TtStyle *style, const char *name, float out_rgb[3]) {
    if (style == NULL || name == NULL || name[0] == '\0') {
        return false;
    }
    for (size_t i = 0; i < style->palette_count; ++i) {
        if (strcmp(style->palette[i].name, name) == 0) {
            if (out_rgb != NULL) {
                out_rgb[0] = style->palette[i].color[0];
                out_rgb[1] = style->palette[i].color[1];
                out_rgb[2] = style->palette[i].color[2];
            }
            return true;
        }
    }
    return false;
}

const char *tt_ramp_filter_name(TtRampFilter filter) {
    return filter == TT_RAMP_NEAREST ? "nearest" : "linear";
}

const char *tt_shadow_mode_name(TtShadowMode mode) {
    switch (mode) {
    case TT_SHADOW_NONE:
        return "none";
    case TT_SHADOW_BLOB:
        return "blob";
    case TT_SHADOW_MAP:
        return "map";
    case TT_SHADOW_BOTH:
        return "both";
    }
    return "none";
}

static void unknown_key(StyleParser *p, const TtJsoncMember *member, const char *where,
                        const char *const *keys, size_t key_count) {
    p->ok = false;
    tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, member->key_line, member->key_col,
                "unknown %s key '%.*s'", where, (int)member->key_len, member->key);
    const char *suggestion = tt_closest_name(member->key, member->key_len, keys, key_count);
    if (suggestion != NULL) {
        tt_diag_hint(p->diags, "did you mean '%s'?", suggestion);
        return;
    }
    char joined[256];
    tt_join_names(joined, sizeof joined, keys, key_count);
    tt_diag_hint(p->diags, "valid %s keys: %s", where, joined);
}

static bool read_float_range(StyleParser *p, const TtJsoncValue *value, const char *label,
                             double min_val, double max_val, float *out) {
    if (value->kind != TT_JSONC_NUMBER) {
        p->ok = false;
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, value->line, value->col,
                    "expected '%s' to be a number, got %s", label,
                    tt_jsonc_kind_name(value->kind));
        return false;
    }
    double num = value->as.number.value;
    if (!isfinite(num) || num < min_val || num > max_val) {
        char low[TT_NUMBER_TEXT_CAPACITY];
        char high[TT_NUMBER_TEXT_CAPACITY];
        char got[TT_NUMBER_TEXT_CAPACITY];
        tt_format_double(low, sizeof low, min_val);
        tt_format_double(high, sizeof high, max_val);
        tt_format_double(got, sizeof got, num);
        p->ok = false;
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, value->line, value->col,
                    "'%s' is %s; it must be from %s to %s", label, got, low, high);
        tt_diag_hint(p->diags, "use a value from %s to %s", low, high);
        return false;
    }
    *out = (float)num;
    return true;
}

static bool read_rgb_array(StyleParser *p, const TtJsoncValue *value, const char *label,
                           bool allow_rgba, float out[3]) {
    size_t count = value->as.array.count;
    bool valid_count = count == 3u || (allow_rgba && count == 4u);
    if (!valid_count) {
        p->ok = false;
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, value->line, value->col,
                    allow_rgba ? "expected '%s' to have 3 (RGB) or 4 (RGBA) numbers, got %zu"
                               : "expected '%s' to have 3 numbers [r, g, b], got %zu",
                    label, count);
        tt_diag_hint(p->diags, "write colors with channels from 0 to 1, e.g. [0.9, 0.4, 0.2]");
        return false;
    }
    float channels[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    bool ok = true;
    for (size_t i = 0; i < count; ++i) {
        const TtJsoncValue *item = &value->as.array.items[i];
        if (!read_float_range(p, item, label, 0.0, 1.0, &channels[i])) {
            ok = false;
        }
    }
    if (!ok) {
        return false;
    }
    out[0] = channels[0];
    out[1] = channels[1];
    out[2] = channels[2];
    return true;
}

static bool read_color(StyleParser *p, const TtJsoncValue *value, const char *label,
                       const TtStyle *style, bool allow_palette, bool allow_rgba, float out[3]) {
    if (allow_palette && value->kind == TT_JSONC_STRING) {
        size_t len = value->as.string.len;
        if (len == 0u || memchr(value->as.string.data, '\0', len) != NULL) {
            p->ok = false;
            tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, value->line, value->col,
                        "'%s' palette color name must not be empty", label);
            return false;
        }
        char key[TT_STYLE_NAME_CAPACITY];
        if (len < sizeof key) {
            memcpy(key, value->as.string.data, len);
            key[len] = '\0';
            if (tt_style_resolve_palette(style, key, out)) {
                return true;
            }
        }
        p->ok = false;
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, value->line, value->col,
                    "unknown palette color '%.*s' for '%s'", (int)len, value->as.string.data,
                    label);
        if (style->palette_count > 0u) {
            const char *names[TT_STYLE_MAX_PALETTE];
            for (size_t i = 0; i < style->palette_count; ++i) {
                names[i] = style->palette[i].name;
            }
            const char *suggestion =
                tt_closest_name(value->as.string.data, len, names, style->palette_count);
            if (suggestion != NULL) {
                tt_diag_hint(p->diags, "did you mean '%s'?", suggestion);
            } else {
                char joined[512];
                tt_join_names(joined, sizeof joined, names, style->palette_count);
                tt_diag_hint(p->diags, "defined palette colors: %s", joined);
            }
        } else {
            tt_diag_hint(p->diags, "define it under \"palette\" or write an [r, g, b] color");
        }
        return false;
    }
    if (value->kind == TT_JSONC_ARRAY) {
        return read_rgb_array(p, value, label, allow_rgba, out);
    }
    p->ok = false;
    tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, value->line, value->col,
                allow_palette ? "expected '%s' to be an [r, g, b] color or palette name, got %s"
                              : "expected '%s' to be an [r, g, b] color, got %s",
                label, tt_jsonc_kind_name(value->kind));
    tt_diag_hint(p->diags, allow_palette ? "write [r, g, b] (0..1) or a palette color name"
                                         : "write [r, g, b] with channels from 0 to 1");
    return false;
}

static void parse_version(StyleParser *p, const TtJsoncValue *root, const TtJsoncValue *value) {
    if (value == NULL) {
        p->ok = false;
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, root->line, root->col,
                    "missing required key 'version'");
        tt_diag_hint(p->diags, "add \"version\": %d at the top of the style file",
                     TT_STYLE_VERSION);
        return;
    }
    if (value->kind != TT_JSONC_NUMBER || !value->as.number.is_integer ||
        value->as.number.integer != TT_STYLE_VERSION) {
        p->ok = false;
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, value->line, value->col,
                    "unsupported style version");
        tt_diag_hint(p->diags, "the only supported version is %d", TT_STYLE_VERSION);
    }
}

static void parse_name(StyleParser *p, const TtJsoncValue *value, TtStyle *style) {
    if (value->kind != TT_JSONC_STRING) {
        p->ok = false;
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, value->line, value->col,
                    "expected 'name' to be a string, got %s", tt_jsonc_kind_name(value->kind));
        return;
    }
    size_t len = value->as.string.len;
    if (len == 0u || memchr(value->as.string.data, '\0', len) != NULL) {
        p->ok = false;
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, value->line, value->col,
                    "style 'name' must not be empty");
        return;
    }
    if (len >= TT_STYLE_NAME_CAPACITY) {
        p->ok = false;
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, value->line, value->col,
                    "style 'name' is %zu bytes long; the limit is %u", len,
                    (unsigned int)(TT_STYLE_NAME_CAPACITY - 1u));
        return;
    }
    copy_name(style->name, value->as.string.data, len);
}

static void parse_palette(StyleParser *p, const TtJsoncValue *value, TtStyle *style) {
    if (value->kind != TT_JSONC_OBJECT) {
        p->ok = false;
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, value->line, value->col,
                    "expected 'palette' to be an object mapping color names to [r, g, b], got %s",
                    tt_jsonc_kind_name(value->kind));
        tt_diag_hint(p->diags, "write it as \"palette\": { \"sky\": [0.66, 0.8, 0.93] }");
        return;
    }
    style->palette_count = 0u;
    for (size_t i = 0; i < value->as.object.count; ++i) {
        const TtJsoncMember *member = &value->as.object.members[i];
        if (member->key_len == 0u || memchr(member->key, '\0', member->key_len) != NULL) {
            p->ok = false;
            tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, member->key_line, member->key_col,
                        "palette color name must not be empty");
            continue;
        }
        if (member->key_len >= TT_STYLE_NAME_CAPACITY) {
            p->ok = false;
            tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, member->key_line, member->key_col,
                        "palette color name '%.*s' exceeds %u bytes", (int)member->key_len,
                        member->key, (unsigned int)(TT_STYLE_NAME_CAPACITY - 1u));
            continue;
        }
        if (style->palette_count >= TT_STYLE_MAX_PALETTE) {
            p->ok = false;
            tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, member->key_line, member->key_col,
                        "palette has more than %u colors", (unsigned int)TT_STYLE_MAX_PALETTE);
            break;
        }
        float rgb[3];
        if (!read_color(p, &member->value, member->key, style, false, false, rgb)) {
            continue;
        }
        bool duplicate = false;
        for (size_t j = 0; j < style->palette_count; ++j) {
            if (text_equals(style->palette[j].name, member->key, member->key_len)) {
                p->ok = false;
                tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, member->key_line,
                            member->key_col, "duplicate palette color '%.*s'",
                            (int)member->key_len, member->key);
                duplicate = true;
                break;
            }
        }
        if (!duplicate) {
            TtPaletteEntry *entry = &style->palette[style->palette_count++];
            copy_name(entry->name, member->key, member->key_len);
            entry->color[0] = rgb[0];
            entry->color[1] = rgb[1];
            entry->color[2] = rgb[2];
        }
    }
}

static void parse_light(StyleParser *p, const TtJsoncValue *value, TtStyle *style) {
    if (value->kind != TT_JSONC_OBJECT) {
        p->ok = false;
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, value->line, value->col,
                    "expected 'light' to be an object, got %s", tt_jsonc_kind_name(value->kind));
        return;
    }
    for (size_t i = 0; i < value->as.object.count; ++i) {
        const TtJsoncMember *member = &value->as.object.members[i];
        const TtJsoncValue *v = &member->value;
        if (key_is(member, "direction")) {
            if (v->kind != TT_JSONC_ARRAY || v->as.array.count != 3u) {
                p->ok = false;
                tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, v->line, v->col,
                            "expected 'light.direction' to be an array of 3 numbers [x, y, z]");
                tt_diag_hint(p->diags, "write it as \"direction\": [-0.45, 0.8, 0.4]");
                continue;
            }
            float dir[3];
            bool ok = true;
            for (size_t c = 0; c < 3u; ++c) {
                if (!read_float_range(p, &v->as.array.items[c], "light.direction",
                                      -(double)FLT_MAX, (double)FLT_MAX, &dir[c])) {
                    ok = false;
                }
            }
            if (ok) {
                float len = sqrtf(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
                if (!(len > 1e-6f) || !isfinite(len)) {
                    p->ok = false;
                    tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, v->line, v->col,
                                "'light.direction' must not be a zero vector");
                    tt_diag_hint(p->diags, "use a non-zero direction toward the light, e.g. "
                                           "[-0.45, 0.8, 0.4]");
                } else {
                    style->light.direction[0] = dir[0] / len;
                    style->light.direction[1] = dir[1] / len;
                    style->light.direction[2] = dir[2] / len;
                }
            }
        } else if (key_is(member, "color")) {
            (void)read_color(p, v, "light.color", style, true, false, style->light.color);
        } else if (key_is(member, "ambient")) {
            (void)read_color(p, v, "light.ambient", style, true, false, style->light.ambient);
        } else if (key_is(member, "shadow_tint")) {
            (void)read_color(p, v, "light.shadow_tint", style, true, false,
                             style->light.shadow_tint);
        } else {
            unknown_key(p, member, "light", light_keys, sizeof light_keys / sizeof light_keys[0]);
        }
    }
}

static void parse_ramp(StyleParser *p, const TtJsoncValue *value, TtStyle *style) {
    if (value->kind != TT_JSONC_OBJECT) {
        p->ok = false;
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, value->line, value->col,
                    "expected 'ramp' to be an object, got %s", tt_jsonc_kind_name(value->kind));
        tt_diag_hint(p->diags,
                     "write it as \"ramp\": { \"filter\": \"nearest\", \"stops\": [ ... ] }");
        return;
    }
    for (size_t i = 0; i < value->as.object.count; ++i) {
        const TtJsoncMember *member = &value->as.object.members[i];
        const TtJsoncValue *v = &member->value;
        if (key_is(member, "stops")) {
            if (v->kind != TT_JSONC_ARRAY) {
                p->ok = false;
                tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, v->line, v->col,
                            "expected 'ramp.stops' to be an array of colors, got %s",
                            tt_jsonc_kind_name(v->kind));
                continue;
            }
            size_t count = v->as.array.count;
            if (count < 2u || count > TT_STYLE_MAX_RAMP_STOPS) {
                p->ok = false;
                tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, v->line, v->col,
                            "'ramp.stops' must have between 2 and %u colors, got %zu",
                            (unsigned int)TT_STYLE_MAX_RAMP_STOPS, count);
                tt_diag_hint(p->diags, "list stops from dark to light, e.g. [[0.3, 0.3, 0.4], "
                                       "[1, 1, 1]]");
                continue;
            }
            bool ok = true;
            float parsed[TT_STYLE_MAX_RAMP_STOPS][3];
            for (size_t s = 0; s < count; ++s) {
                if (!read_color(p, &v->as.array.items[s], "ramp.stops", style, true, true,
                                parsed[s])) {
                    ok = false;
                }
            }
            if (ok) {
                style->ramp.stop_count = count;
                for (size_t s = 0; s < count; ++s) {
                    style->ramp.stops[s][0] = parsed[s][0];
                    style->ramp.stops[s][1] = parsed[s][1];
                    style->ramp.stops[s][2] = parsed[s][2];
                }
            }
        } else if (key_is(member, "filter")) {
            if (v->kind != TT_JSONC_STRING) {
                p->ok = false;
                tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, v->line, v->col,
                            "expected 'ramp.filter' to be \"nearest\" or \"linear\", got %s",
                            tt_jsonc_kind_name(v->kind));
                continue;
            }
            if (text_equals("nearest", v->as.string.data, v->as.string.len)) {
                style->ramp.filter = TT_RAMP_NEAREST;
            } else if (text_equals("linear", v->as.string.data, v->as.string.len)) {
                style->ramp.filter = TT_RAMP_LINEAR;
            } else {
                p->ok = false;
                tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, v->line, v->col,
                            "unknown ramp filter '%.*s'", (int)v->as.string.len,
                            v->as.string.data);
                const char *suggestion =
                    tt_closest_name(v->as.string.data, v->as.string.len, filter_names, 2u);
                if (suggestion != NULL) {
                    tt_diag_hint(p->diags, "did you mean '%s'? valid values: \"nearest\", \"linear\"",
                                 suggestion);
                } else {
                    tt_diag_hint(p->diags, "valid values for 'ramp.filter': \"nearest\", \"linear\"");
                }
            }
        } else {
            unknown_key(p, member, "ramp", ramp_keys, sizeof ramp_keys / sizeof ramp_keys[0]);
        }
    }
}

static void parse_rim(StyleParser *p, const TtJsoncValue *value, TtStyle *style) {
    if (value->kind != TT_JSONC_OBJECT) {
        p->ok = false;
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, value->line, value->col,
                    "expected 'rim' to be an object, got %s", tt_jsonc_kind_name(value->kind));
        return;
    }
    for (size_t i = 0; i < value->as.object.count; ++i) {
        const TtJsoncMember *member = &value->as.object.members[i];
        const TtJsoncValue *v = &member->value;
        if (key_is(member, "color")) {
            (void)read_color(p, v, "rim.color", style, true, false, style->rim.color);
        } else if (key_is(member, "power")) {
            (void)read_float_range(p, v, "rim.power", 0.1, 64.0, &style->rim.power);
        } else if (key_is(member, "strength")) {
            (void)read_float_range(p, v, "rim.strength", 0.0, 4.0, &style->rim.strength);
        } else {
            unknown_key(p, member, "rim", rim_keys, sizeof rim_keys / sizeof rim_keys[0]);
        }
    }
}

static void parse_outline(StyleParser *p, const TtJsoncValue *value, TtStyle *style) {
    if (value->kind != TT_JSONC_OBJECT) {
        p->ok = false;
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, value->line, value->col,
                    "expected 'outline' to be an object, got %s",
                    tt_jsonc_kind_name(value->kind));
        return;
    }
    for (size_t i = 0; i < value->as.object.count; ++i) {
        const TtJsoncMember *member = &value->as.object.members[i];
        const TtJsoncValue *v = &member->value;
        if (key_is(member, "enabled")) {
            if (v->kind != TT_JSONC_BOOL) {
                p->ok = false;
                tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, v->line, v->col,
                            "expected 'outline.enabled' to be true or false, got %s",
                            tt_jsonc_kind_name(v->kind));
            } else {
                style->outline.enabled = v->as.boolean;
            }
        } else if (key_is(member, "width")) {
            (void)read_float_range(p, v, "outline.width", 0.0, 1.0, &style->outline.width);
        } else if (key_is(member, "color")) {
            (void)read_color(p, v, "outline.color", style, true, false, style->outline.color);
        } else {
            unknown_key(p, member, "outline", outline_keys,
                        sizeof outline_keys / sizeof outline_keys[0]);
        }
    }
}

static void parse_shadow(StyleParser *p, const TtJsoncValue *value, TtStyle *style) {
    if (value->kind != TT_JSONC_OBJECT) {
        p->ok = false;
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, value->line, value->col,
                    "expected 'shadow' to be an object, got %s", tt_jsonc_kind_name(value->kind));
        return;
    }
    for (size_t i = 0; i < value->as.object.count; ++i) {
        const TtJsoncMember *member = &value->as.object.members[i];
        const TtJsoncValue *v = &member->value;
        if (key_is(member, "mode")) {
            if (v->kind != TT_JSONC_STRING) {
                p->ok = false;
                tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, v->line, v->col,
                            "expected 'shadow.mode' to be a string, got %s",
                            tt_jsonc_kind_name(v->kind));
                tt_diag_hint(p->diags,
                             "valid values for 'shadow.mode': \"none\", \"blob\", \"map\", \"both\"");
                continue;
            }
            if (text_equals("none", v->as.string.data, v->as.string.len)) {
                style->shadow.mode = TT_SHADOW_NONE;
            } else if (text_equals("blob", v->as.string.data, v->as.string.len)) {
                style->shadow.mode = TT_SHADOW_BLOB;
            } else if (text_equals("map", v->as.string.data, v->as.string.len)) {
                style->shadow.mode = TT_SHADOW_MAP;
            } else if (text_equals("both", v->as.string.data, v->as.string.len)) {
                style->shadow.mode = TT_SHADOW_BOTH;
            } else {
                p->ok = false;
                tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, v->line, v->col,
                            "unknown shadow mode '%.*s'", (int)v->as.string.len,
                            v->as.string.data);
                const char *suggestion =
                    tt_closest_name(v->as.string.data, v->as.string.len, shadow_mode_names, 4u);
                if (suggestion != NULL) {
                    tt_diag_hint(p->diags,
                                 "did you mean '%s'? valid values: \"none\", \"blob\", \"map\", \"both\"",
                                 suggestion);
                } else {
                    tt_diag_hint(p->diags,
                                 "valid values for 'shadow.mode': \"none\", \"blob\", \"map\", \"both\"");
                }
            }
        } else if (key_is(member, "blob_strength")) {
            (void)read_float_range(p, v, "shadow.blob_strength", 0.0, 1.0,
                                   &style->shadow.blob_strength);
        } else if (key_is(member, "blob_softness")) {
            (void)read_float_range(p, v, "shadow.blob_softness", 0.0, 1.0,
                                   &style->shadow.blob_softness);
        } else if (key_is(member, "blob_radius_scale")) {
            (void)read_float_range(p, v, "shadow.blob_radius_scale", 0.1, 4.0,
                                   &style->shadow.blob_radius_scale);
        } else if (key_is(member, "map_resolution")) {
            if (v->kind != TT_JSONC_NUMBER || !v->as.number.is_integer ||
                v->as.number.integer < 64 || v->as.number.integer > 4096) {
                p->ok = false;
                tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, v->line, v->col,
                            "'shadow.map_resolution' must be an integer from 64 to 4096");
                tt_diag_hint(p->diags, "write it as \"map_resolution\": 1024");
            } else {
                style->shadow.map_resolution = (uint32_t)v->as.number.integer;
            }
        } else if (key_is(member, "map_bias")) {
            (void)read_float_range(p, v, "shadow.map_bias", 0.0, 0.1, &style->shadow.map_bias);
        } else if (key_is(member, "map_strength")) {
            (void)read_float_range(p, v, "shadow.map_strength", 0.0, 1.0,
                                   &style->shadow.map_strength);
        } else {
            unknown_key(p, member, "shadow", shadow_keys,
                        sizeof shadow_keys / sizeof shadow_keys[0]);
        }
    }
}

static void hint_parse_error(TtDiagnostics *diags, const char *message) {
    if (strncmp(message, "expected ',' or ']'", 19) == 0) {
        tt_diag_hint(diags, "is a ',' missing after the previous array element?");
    } else if (strncmp(message, "expected ',' or '}'", 19) == 0) {
        tt_diag_hint(diags, "is a ',' missing after the previous key/value pair?");
    } else if (strncmp(message, "object keys must be double-quoted", 33) == 0) {
        tt_diag_hint(diags, "wrap the key in double quotes, e.g. \"version\": 1");
    }
}

bool tt_style_load_buffer(const char *file, const char *src, size_t len, TtStyle *out,
                          TtDiagnostics *diags) {
    TtStyle style;
    tt_style_default(&style);
    TtJsoncError err;
    TtJsoncDoc *doc = tt_jsonc_parse(src, len, &err);
    if (doc == NULL) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, err.line, err.col, "%s", err.message);
        hint_parse_error(diags, err.message);
        return false;
    }
    const TtJsoncValue *root = tt_jsonc_root(doc);
    if (root->kind != TT_JSONC_OBJECT) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, root->line, root->col,
                    "expected the style to be an object, got %s",
                    tt_jsonc_kind_name(root->kind));
        tt_diag_hint(diags, "a style looks like { \"version\": 1, \"name\": \"street\", ... }");
        tt_jsonc_free(doc);
        return false;
    }

    StyleParser parser = {.file = file, .diags = diags, .ok = true};
    const TtJsoncValue *version = NULL;
    const TtJsoncValue *name = NULL;
    const TtJsoncValue *background = NULL;
    const TtJsoncValue *palette = NULL;
    const TtJsoncValue *light = NULL;
    const TtJsoncValue *ramp = NULL;
    const TtJsoncValue *rim = NULL;
    const TtJsoncValue *outline = NULL;
    const TtJsoncValue *shadow = NULL;

    for (size_t i = 0; i < root->as.object.count; ++i) {
        const TtJsoncMember *member = &root->as.object.members[i];
        if (key_is(member, "version")) {
            version = &member->value;
        } else if (key_is(member, "name")) {
            name = &member->value;
        } else if (key_is(member, "background")) {
            background = &member->value;
        } else if (key_is(member, "palette")) {
            palette = &member->value;
        } else if (key_is(member, "light")) {
            light = &member->value;
        } else if (key_is(member, "ramp")) {
            ramp = &member->value;
        } else if (key_is(member, "rim")) {
            rim = &member->value;
        } else if (key_is(member, "outline")) {
            outline = &member->value;
        } else if (key_is(member, "shadow")) {
            shadow = &member->value;
        } else {
            unknown_key(&parser, member, "top-level", top_level_keys,
                        sizeof top_level_keys / sizeof top_level_keys[0]);
        }
    }

    parse_version(&parser, root, version);
    if (name != NULL) {
        parse_name(&parser, name, &style);
    }
    if (palette != NULL) {
        parse_palette(&parser, palette, &style);
    }
    if (background != NULL) {
        (void)read_color(&parser, background, "background", &style, true, false, style.background);
    }
    if (light != NULL) {
        parse_light(&parser, light, &style);
    }
    if (ramp != NULL) {
        parse_ramp(&parser, ramp, &style);
    }
    if (rim != NULL) {
        parse_rim(&parser, rim, &style);
    }
    if (outline != NULL) {
        parse_outline(&parser, outline, &style);
    }
    if (shadow != NULL) {
        parse_shadow(&parser, shadow, &style);
    }

    tt_jsonc_free(doc);
    bool ok = parser.ok && !diags->out_of_memory;
    if (ok && out != NULL) {
        *out = style;
    }
    return ok;
}

bool tt_style_load_file(const char *path, TtStyle *out, TtDiagnostics *diags) {
    if (out != NULL) {
        tt_style_default(out);
    }
    char *data = NULL;
    size_t len = 0u;
    char reason[256];
    if (!tt_fs_read_file(path, &data, &len, reason, sizeof reason)) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, path, 0u, 0u, "cannot read file: %s", reason);
        return false;
    }
    bool ok = tt_style_load_buffer(path, data, len, out, diags);
    free(data);
    return ok;
}
