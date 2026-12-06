#include "world_gen.h"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fs.h"
#include "json_out.h"
#include "jsonc.h"
#include "mesh.h"
#include "style.h"

#define CANNOT_READ_PREFIX "cannot read file: "

static bool key_is(const TtJsoncMember *m, const char *key) {
    return strlen(key) == m->key_len && memcmp(m->key, key, m->key_len) == 0;
}

static char *dup_str(const char *s) {
    if (s == NULL) {
        return NULL;
    }
    size_t len = strlen(s);
    char *copy = malloc(len + 1u);
    if (copy != NULL) {
        memcpy(copy, s, len + 1u);
    }
    return copy;
}

static void report_unknown_key(const char *file, const TtJsoncMember *m, const char *context,
                               const char *const *valid, size_t valid_count,
                               TtDiagnostics *diags) {
    tt_diag_add(diags, TT_SEVERITY_ERROR, file, m->key_line, m->key_col, "unknown %s key '%.*s'",
                context, (int)m->key_len, m->key);
    const char *suggestion = tt_closest_name(m->key, m->key_len, valid, valid_count);
    if (suggestion != NULL) {
        tt_diag_hint(diags, "did you mean '%s'?", suggestion);
    } else {
        char joined[512];
        tt_join_names(joined, sizeof joined, valid, valid_count);
        tt_diag_hint(diags, "valid %s keys: %s", context, joined);
    }
}

static bool read_float_range(const char *file, const TtJsoncValue *v, const char *label,
                             double lo, double hi, float *out, TtDiagnostics *diags) {
    if (v->kind != TT_JSONC_NUMBER) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, v->line, v->col,
                    "expected '%s' to be a number, got %s", label, tt_jsonc_kind_name(v->kind));
        return false;
    }
    double val = v->as.number.value;
    if (!isfinite(val) || val < lo || val > hi) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, v->line, v->col,
                    "'%s' must be between %g and %g", label, lo, hi);
        return false;
    }
    *out = (float)val;
    return true;
}

static bool read_u32_range(const char *file, const TtJsoncValue *v, const char *label,
                           uint32_t lo, uint32_t hi, uint32_t *out, TtDiagnostics *diags) {
    if (v->kind != TT_JSONC_NUMBER || !v->as.number.is_integer || v->as.number.integer < 0) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, v->line, v->col,
                    "expected '%s' to be a whole number", label);
        return false;
    }
    int64_t val = v->as.number.integer;
    if (val < (int64_t)lo || val > (int64_t)hi) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, v->line, v->col,
                    "'%s' must be between %u and %u", label, (unsigned int)lo, (unsigned int)hi);
        return false;
    }
    *out = (uint32_t)val;
    return true;
}

static bool read_u64(const char *file, const TtJsoncValue *v, const char *label, uint64_t *out,
                     TtDiagnostics *diags) {
    if (v->kind != TT_JSONC_NUMBER || !v->as.number.is_integer || v->as.number.integer < 0) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, v->line, v->col,
                    "expected '%s' to be a non-negative integer", label);
        return false;
    }
    *out = (uint64_t)v->as.number.integer;
    return true;
}

static bool read_bool(const char *file, const TtJsoncValue *v, const char *label, bool *out,
                      TtDiagnostics *diags) {
    if (v->kind != TT_JSONC_BOOL) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, v->line, v->col,
                    "expected '%s' to be a boolean, got %s", label, tt_jsonc_kind_name(v->kind));
        return false;
    }
    *out = v->as.boolean;
    return true;
}

static bool read_string_buf(const char *file, const TtJsoncValue *v, const char *label, char *dst,
                            size_t cap, bool allow_empty, TtDiagnostics *diags) {
    if (v->kind != TT_JSONC_STRING || memchr(v->as.string.data, '\0', v->as.string.len) != NULL) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, v->line, v->col,
                    "expected '%s' to be a string, got %s", label, tt_jsonc_kind_name(v->kind));
        return false;
    }
    if (!allow_empty && v->as.string.len == 0u) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, v->line, v->col, "'%s' must not be empty",
                    label);
        return false;
    }
    if (v->as.string.len >= cap) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, v->line, v->col,
                    "'%s' is too long (max %zu characters)", label, cap - 1u);
        return false;
    }
    memcpy(dst, v->as.string.data, v->as.string.len);
    dst[v->as.string.len] = '\0';
    return true;
}

static bool read_vec3(const char *file, const TtJsoncValue *v, const char *label, float out[3],
                      double lo, double hi, TtDiagnostics *diags) {
    if (v->kind != TT_JSONC_ARRAY || v->as.array.count != 3u) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, v->line, v->col,
                    "expected '%s' to be [x, y, z]", label);
        return false;
    }
    bool ok = true;
    for (size_t i = 0; i < 3u; ++i) {
        const TtJsoncValue *item = &v->as.array.items[i];
        if (!read_float_range(file, item, label, lo, hi, &out[i], diags)) {
            ok = false;
        }
    }
    return ok;
}

static bool read_scale(const char *file, const TtJsoncValue *v, const char *label, float out[3],
                       TtDiagnostics *diags) {
    if (v->kind == TT_JSONC_NUMBER) {
        float s = 1.0f;
        if (!read_float_range(file, v, label, 0.01, 100.0, &s, diags)) {
            return false;
        }
        out[0] = s;
        out[1] = s;
        out[2] = s;
        return true;
    }
    return read_vec3(file, v, label, out, 0.01, 100.0, diags);
}

static bool parse_prop_kind(const char *file, const TtJsoncValue *v, TtPropKind *out,
                            TtDiagnostics *diags) {
    static const char *const kinds[] = {"tree", "rock", "flower", "mesh"};
    if (v->kind != TT_JSONC_STRING) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, v->line, v->col,
                    "expected 'kind' to be a string");
        tt_diag_hint(diags, "valid prop kinds: tree, rock, flower, mesh");
        return false;
    }
    if (v->as.string.len == 4u && memcmp(v->as.string.data, "tree", 4u) == 0) {
        *out = TT_PROP_TREE;
        return true;
    }
    if (v->as.string.len == 4u && memcmp(v->as.string.data, "rock", 4u) == 0) {
        *out = TT_PROP_ROCK;
        return true;
    }
    if (v->as.string.len == 6u && memcmp(v->as.string.data, "flower", 6u) == 0) {
        *out = TT_PROP_FLOWER;
        return true;
    }
    if (v->as.string.len == 4u && memcmp(v->as.string.data, "mesh", 4u) == 0) {
        *out = TT_PROP_MESH;
        return true;
    }
    tt_diag_add(diags, TT_SEVERITY_ERROR, file, v->line, v->col, "unknown prop kind '%.*s'",
                (int)v->as.string.len, v->as.string.data);
    const char *suggestion =
        tt_closest_name(v->as.string.data, v->as.string.len, kinds, sizeof kinds / sizeof kinds[0]);
    if (suggestion != NULL) {
        tt_diag_hint(diags, "did you mean '%s'?", suggestion);
    } else {
        tt_diag_hint(diags, "valid prop kinds: tree, rock, flower, mesh");
    }
    return false;
}

static bool parse_falloff(const char *file, const TtJsoncValue *v, TtHeightTweakFalloff *out,
                          TtDiagnostics *diags) {
    static const char *const names[] = {"smooth", "linear", "flat"};
    if (v->kind != TT_JSONC_STRING) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, v->line, v->col,
                    "expected 'falloff' to be a string");
        tt_diag_hint(diags, "valid falloff values: smooth, linear, flat");
        return false;
    }
    if (v->as.string.len == 6u && memcmp(v->as.string.data, "smooth", 6u) == 0) {
        *out = TT_TWEAK_SMOOTH;
        return true;
    }
    if (v->as.string.len == 6u && memcmp(v->as.string.data, "linear", 6u) == 0) {
        *out = TT_TWEAK_LINEAR;
        return true;
    }
    if (v->as.string.len == 4u && memcmp(v->as.string.data, "flat", 4u) == 0) {
        *out = TT_TWEAK_FLAT;
        return true;
    }
    tt_diag_add(diags, TT_SEVERITY_ERROR, file, v->line, v->col, "unknown falloff '%.*s'",
                (int)v->as.string.len, v->as.string.data);
    const char *suggestion =
        tt_closest_name(v->as.string.data, v->as.string.len, names, sizeof names / sizeof names[0]);
    if (suggestion != NULL) {
        tt_diag_hint(diags, "did you mean '%s'?", suggestion);
    } else {
        tt_diag_hint(diags, "valid falloff values: smooth, linear, flat");
    }
    return false;
}

static void init_prop_kind_defaults(TtPropKind kind, float color[3], float trunk[3],
                                    bool *cast_shadow, bool *outline) {
    if (kind == TT_PROP_TREE) {
        color[0] = 0.28f;
        color[1] = 0.62f;
        color[2] = 0.32f;
        trunk[0] = 0.46f;
        trunk[1] = 0.30f;
        trunk[2] = 0.20f;
        *cast_shadow = true;
        *outline = true;
    } else if (kind == TT_PROP_ROCK) {
        color[0] = 0.56f;
        color[1] = 0.55f;
        color[2] = 0.53f;
        trunk[0] = 0.56f;
        trunk[1] = 0.55f;
        trunk[2] = 0.53f;
        *cast_shadow = true;
        *outline = true;
    } else if (kind == TT_PROP_FLOWER) {
        color[0] = 0.96f;
        color[1] = 0.64f;
        color[2] = 0.72f;
        trunk[0] = 0.32f;
        trunk[1] = 0.64f;
        trunk[2] = 0.30f;
        *cast_shadow = false;
        *outline = false;
    } else {
        color[0] = 1.0f;
        color[1] = 1.0f;
        color[2] = 1.0f;
        trunk[0] = 1.0f;
        trunk[1] = 1.0f;
        trunk[2] = 1.0f;
        *cast_shadow = true;
        *outline = true;
    }
}

static bool parse_height_tweaks(const char *file, const TtJsoncValue *arr, TtWorldOverrides *out,
                                TtDiagnostics *diags) {
    static const char *const keys[] = {"x", "z", "radius", "delta", "falloff"};
    if (arr->kind != TT_JSONC_ARRAY) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, arr->line, arr->col,
                    "expected 'height_tweaks' to be an array");
        return false;
    }
    size_t count = arr->as.array.count;
    if (count == 0u) {
        return true;
    }
    TtHeightTweak *items = calloc(count, sizeof *items);
    if (items == NULL) {
        diags->out_of_memory = true;
        return false;
    }
    bool ok = true;
    for (size_t i = 0; i < count; ++i) {
        const TtJsoncValue *v = &arr->as.array.items[i];
        TtHeightTweak *tw = &items[i];
        tw->radius = 4.0f;
        tw->falloff = TT_TWEAK_SMOOTH;
        if (v->kind != TT_JSONC_OBJECT) {
            tt_diag_add(diags, TT_SEVERITY_ERROR, file, v->line, v->col,
                        "expected height_tweaks[%zu] to be an object", i);
            ok = false;
            continue;
        }
        bool has_x = false;
        bool has_z = false;
        bool has_delta = false;
        for (size_t k = 0; k < v->as.object.count; ++k) {
            const TtJsoncMember *m = &v->as.object.members[k];
            if (key_is(m, "x")) {
                has_x = read_float_range(file, &m->value, "x", -10000.0, 10000.0, &tw->x, diags);
                ok = ok && has_x;
            } else if (key_is(m, "z")) {
                has_z = read_float_range(file, &m->value, "z", -10000.0, 10000.0, &tw->z, diags);
                ok = ok && has_z;
            } else if (key_is(m, "radius")) {
                ok = read_float_range(file, &m->value, "radius", 0.1, 1000.0, &tw->radius, diags) &&
                     ok;
            } else if (key_is(m, "delta")) {
                has_delta = read_float_range(file, &m->value, "delta", -256.0, 256.0, &tw->delta,
                                             diags);
                ok = ok && has_delta;
            } else if (key_is(m, "falloff")) {
                ok = parse_falloff(file, &m->value, &tw->falloff, diags) && ok;
            } else {
                report_unknown_key(file, m, "height_tweak", keys, sizeof keys / sizeof keys[0],
                                   diags);
                ok = false;
            }
        }
        if (!has_x || !has_z || !has_delta) {
            tt_diag_add(diags, TT_SEVERITY_ERROR, file, v->line, v->col,
                        "height tweak requires 'x', 'z' and 'delta'");
            ok = false;
        }
    }
    if (!ok) {
        free(items);
        return false;
    }
    out->height_tweaks = items;
    out->height_tweak_count = count;
    return true;
}

static bool parse_move_props(const char *file, const TtJsoncValue *arr, TtWorldOverrides *out,
                             TtDiagnostics *diags) {
    static const char *const keys[] = {"id", "position", "snap_to_terrain", "yaw", "scale",
                                       "color"};
    if (arr->kind != TT_JSONC_ARRAY) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, arr->line, arr->col,
                    "expected 'move_props' to be an array");
        return false;
    }
    size_t count = arr->as.array.count;
    if (count == 0u) {
        return true;
    }
    TtPropMoveOverride *items = calloc(count, sizeof *items);
    if (items == NULL) {
        diags->out_of_memory = true;
        return false;
    }
    bool ok = true;
    for (size_t i = 0; i < count; ++i) {
        const TtJsoncValue *v = &arr->as.array.items[i];
        TtPropMoveOverride *mv = &items[i];
        mv->snap_to_terrain = true;
        mv->scale[0] = 1.0f;
        mv->scale[1] = 1.0f;
        mv->scale[2] = 1.0f;
        if (v->kind != TT_JSONC_OBJECT) {
            tt_diag_add(diags, TT_SEVERITY_ERROR, file, v->line, v->col,
                        "expected move_props[%zu] to be an object", i);
            ok = false;
            continue;
        }
        bool has_id = false;
        for (size_t k = 0; k < v->as.object.count; ++k) {
            const TtJsoncMember *m = &v->as.object.members[k];
            if (key_is(m, "id")) {
                has_id = read_string_buf(file, &m->value, "id", mv->id, sizeof mv->id, false,
                                         diags);
                ok = ok && has_id;
            } else if (key_is(m, "position")) {
                mv->has_position = true;
                ok = read_vec3(file, &m->value, "position", mv->position, -10000.0, 10000.0,
                               diags) &&
                     ok;
            } else if (key_is(m, "snap_to_terrain")) {
                ok = read_bool(file, &m->value, "snap_to_terrain", &mv->snap_to_terrain, diags) &&
                     ok;
            } else if (key_is(m, "yaw")) {
                mv->has_yaw = true;
                ok = read_float_range(file, &m->value, "yaw", -3600.0, 3600.0, &mv->yaw_deg,
                                      diags) &&
                     ok;
            } else if (key_is(m, "scale")) {
                mv->has_scale = true;
                ok = read_scale(file, &m->value, "scale", mv->scale, diags) && ok;
            } else if (key_is(m, "color")) {
                mv->has_color = true;
                ok = read_vec3(file, &m->value, "color", mv->color, 0.0, 1.0, diags) && ok;
            } else {
                report_unknown_key(file, m, "move_props", keys, sizeof keys / sizeof keys[0],
                                   diags);
                ok = false;
            }
        }
        if (!has_id) {
            tt_diag_add(diags, TT_SEVERITY_ERROR, file, v->line, v->col,
                        "move_props entry is missing required 'id'");
            ok = false;
        }
    }
    if (!ok) {
        free(items);
        return false;
    }
    out->move_props = items;
    out->move_prop_count = count;
    return true;
}

static bool parse_remove_props(const char *file, const TtJsoncValue *arr, TtWorldOverrides *out,
                               TtDiagnostics *diags) {
    if (arr->kind != TT_JSONC_ARRAY) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, arr->line, arr->col,
                    "expected 'remove_props' to be an array of prop id strings");
        return false;
    }
    size_t count = arr->as.array.count;
    if (count == 0u) {
        return true;
    }
    TtPropRemoveOverride *items = calloc(count, sizeof *items);
    if (items == NULL) {
        diags->out_of_memory = true;
        return false;
    }
    bool ok = true;
    for (size_t i = 0; i < count; ++i) {
        const TtJsoncValue *v = &arr->as.array.items[i];
        ok = read_string_buf(file, v, "remove_props", items[i].id, sizeof items[i].id, false,
                             diags) &&
             ok;
    }
    if (!ok) {
        free(items);
        return false;
    }
    out->remove_props = items;
    out->remove_prop_count = count;
    return true;
}

static bool parse_add_props(const char *file, const TtJsoncValue *arr, TtWorldOverrides *out,
                            TtDiagnostics *diags) {
    static const char *const keys[] = {"name",          "kind",        "mesh",
                                       "position",      "snap_to_terrain", "yaw",
                                       "scale",         "color",       "trunk_color",
                                       "palette_color", "cast_shadow", "outline"};
    if (arr->kind != TT_JSONC_ARRAY) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, arr->line, arr->col,
                    "expected 'add_props' to be an array");
        return false;
    }
    size_t count = arr->as.array.count;
    if (count == 0u) {
        return true;
    }
    TtPropAddOverride *items = calloc(count, sizeof *items);
    if (items == NULL) {
        diags->out_of_memory = true;
        return false;
    }
    bool ok = true;
    for (size_t i = 0; i < count; ++i) {
        const TtJsoncValue *v = &arr->as.array.items[i];
        TtPropAddOverride *ap = &items[i];
        ap->kind = TT_PROP_TREE;
        ap->snap_to_terrain = true;
        ap->scale[0] = 1.0f;
        ap->scale[1] = 1.0f;
        ap->scale[2] = 1.0f;
        init_prop_kind_defaults(ap->kind, ap->color, ap->trunk_color, &ap->cast_shadow,
                                &ap->outline);
        if (v->kind != TT_JSONC_OBJECT) {
            tt_diag_add(diags, TT_SEVERITY_ERROR, file, v->line, v->col,
                        "expected add_props[%zu] to be an object", i);
            ok = false;
            continue;
        }
        const TtJsoncValue *kind_v = tt_jsonc_get(v, "kind");
        if (kind_v != NULL) {
            if (parse_prop_kind(file, kind_v, &ap->kind, diags)) {
                init_prop_kind_defaults(ap->kind, ap->color, ap->trunk_color, &ap->cast_shadow,
                                        &ap->outline);
            } else {
                ok = false;
            }
        }
        bool has_name = false;
        bool has_pos = false;
        for (size_t k = 0; k < v->as.object.count; ++k) {
            const TtJsoncMember *m = &v->as.object.members[k];
            if (key_is(m, "name")) {
                has_name = read_string_buf(file, &m->value, "name", ap->name, sizeof ap->name,
                                           false, diags);
                ok = ok && has_name;
            } else if (key_is(m, "kind")) {
                continue;
            } else if (key_is(m, "mesh")) {
                ok = read_string_buf(file, &m->value, "mesh", ap->mesh_path, sizeof ap->mesh_path,
                                     false, diags) &&
                     ok;
            } else if (key_is(m, "position")) {
                has_pos = read_vec3(file, &m->value, "position", ap->position, -10000.0, 10000.0,
                                    diags);
                ok = ok && has_pos;
            } else if (key_is(m, "snap_to_terrain")) {
                ok = read_bool(file, &m->value, "snap_to_terrain", &ap->snap_to_terrain, diags) &&
                     ok;
            } else if (key_is(m, "yaw")) {
                ok = read_float_range(file, &m->value, "yaw", -3600.0, 3600.0, &ap->yaw_deg,
                                      diags) &&
                     ok;
            } else if (key_is(m, "scale")) {
                ok = read_scale(file, &m->value, "scale", ap->scale, diags) && ok;
            } else if (key_is(m, "color")) {
                ok = read_vec3(file, &m->value, "color", ap->color, 0.0, 1.0, diags) && ok;
            } else if (key_is(m, "trunk_color")) {
                ok = read_vec3(file, &m->value, "trunk_color", ap->trunk_color, 0.0, 1.0, diags) &&
                     ok;
            } else if (key_is(m, "palette_color")) {
                ok = read_string_buf(file, &m->value, "palette_color", ap->palette_color,
                                     sizeof ap->palette_color, true, diags) &&
                     ok;
            } else if (key_is(m, "cast_shadow")) {
                ok = read_bool(file, &m->value, "cast_shadow", &ap->cast_shadow, diags) && ok;
            } else if (key_is(m, "outline")) {
                ok = read_bool(file, &m->value, "outline", &ap->outline, diags) && ok;
            } else {
                report_unknown_key(file, m, "add_props", keys, sizeof keys / sizeof keys[0], diags);
                ok = false;
            }
        }
        if (!has_name) {
            tt_diag_add(diags, TT_SEVERITY_ERROR, file, v->line, v->col,
                        "add_props entry is missing required 'name'");
            ok = false;
        }
        if (!has_pos) {
            tt_diag_add(diags, TT_SEVERITY_ERROR, file, v->line, v->col,
                        "add_props entry is missing required 'position'");
            ok = false;
        }
        if (ap->kind == TT_PROP_MESH && ap->mesh_path[0] == '\0') {
            tt_diag_add(diags, TT_SEVERITY_ERROR, file, v->line, v->col,
                        "add_props entry with kind 'mesh' requires 'mesh' path");
            ok = false;
        }
        for (size_t j = 0; j < i && has_name; ++j) {
            if (strcmp(items[j].name, ap->name) == 0) {
                tt_diag_add(diags, TT_SEVERITY_ERROR, file, v->line, v->col,
                            "duplicate add_props name '%s'", ap->name);
                ok = false;
                break;
            }
        }
    }
    if (!ok) {
        free(items);
        return false;
    }
    out->add_props = items;
    out->add_prop_count = count;
    return true;
}

static bool parse_overrides_object(const char *file, const TtJsoncValue *obj, bool allow_version,
                                   TtWorldOverrides *out, TtDiagnostics *diags) {
    static const char *const keys_with_ver[] = {"version", "height_tweaks", "move_props",
                                                "remove_props", "add_props"};
    static const char *const keys_no_ver[] = {"height_tweaks", "move_props", "remove_props",
                                              "add_props"};
    tt_world_overrides_init(out);
    if (obj->kind != TT_JSONC_OBJECT) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, obj->line, obj->col,
                    "expected overrides to be an object");
        return false;
    }
    bool ok = true;
    bool has_version = false;
    for (size_t i = 0; i < obj->as.object.count; ++i) {
        const TtJsoncMember *m = &obj->as.object.members[i];
        if (allow_version && key_is(m, "version")) {
            has_version = true;
            uint32_t ver = 0u;
            if (!read_u32_range(file, &m->value, "version", TT_WORLD_VERSION, TT_WORLD_VERSION,
                                &ver, diags)) {
                ok = false;
            }
        } else if (key_is(m, "height_tweaks")) {
            ok = parse_height_tweaks(file, &m->value, out, diags) && ok;
        } else if (key_is(m, "move_props")) {
            ok = parse_move_props(file, &m->value, out, diags) && ok;
        } else if (key_is(m, "remove_props")) {
            ok = parse_remove_props(file, &m->value, out, diags) && ok;
        } else if (key_is(m, "add_props")) {
            ok = parse_add_props(file, &m->value, out, diags) && ok;
        } else {
            if (allow_version) {
                report_unknown_key(file, m, "overrides", keys_with_ver,
                                   sizeof keys_with_ver / sizeof keys_with_ver[0], diags);
            } else {
                report_unknown_key(file, m, "overrides", keys_no_ver,
                                   sizeof keys_no_ver / sizeof keys_no_ver[0], diags);
            }
            ok = false;
        }
    }
    if (allow_version && !has_version) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, obj->line, obj->col,
                    "missing required key 'version' in overrides file");
        tt_diag_hint(diags, "add \"version\": %d at the top of the overrides file",
                     TT_WORLD_VERSION);
        ok = false;
    }
    if (!ok) {
        tt_world_overrides_free(out);
    }
    return ok && !diags->out_of_memory;
}

bool tt_world_overrides_load_file(const char *path, TtWorldOverrides *out, TtDiagnostics *diags) {
    tt_world_overrides_init(out);
    char *data = NULL;
    size_t len = 0u;
    char reason[256];
    if (!tt_fs_read_file(path, &data, &len, reason, sizeof reason)) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, path, 0u, 0u, "cannot read file: %s", reason);
        return false;
    }
    TtJsoncError err;
    TtJsoncDoc *doc = tt_jsonc_parse(data, len, &err);
    free(data);
    if (doc == NULL) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, path, err.line, err.col, "%s", err.message);
        tt_diag_hint_parse_error(diags, err.message);
        return false;
    }
    bool ok = parse_overrides_object(path, tt_jsonc_root(doc), true, out, diags);
    tt_jsonc_free(doc);
    return ok;
}

static bool parse_terrain(const char *file, const TtJsoncValue *obj, TtTerrainConfig *cfg,
                          TtDiagnostics *diags) {
    static const char *const keys[] = {"size",           "resolution",    "height_scale",
                                       "sea_level",      "sea_floor",     "octaves",
                                       "frequency",      "lacunarity",    "persistence",
                                       "island_radius",  "island_falloff","beach_height",
                                       "cliff_slope",    "sand_color",    "grass_color",
                                       "rock_color",     "peak_color"};
    if (obj->kind != TT_JSONC_OBJECT) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, obj->line, obj->col,
                    "expected 'terrain' to be an object");
        return false;
    }
    bool ok = true;
    for (size_t i = 0; i < obj->as.object.count; ++i) {
        const TtJsoncMember *m = &obj->as.object.members[i];
        if (key_is(m, "size")) {
            ok = read_float_range(file, &m->value, "terrain.size", 8.0, 512.0, &cfg->size, diags) &&
                 ok;
        } else if (key_is(m, "resolution")) {
            ok = read_u32_range(file, &m->value, "terrain.resolution", 8u, 256u, &cfg->resolution,
                                diags) &&
                 ok;
        } else if (key_is(m, "height_scale")) {
            ok = read_float_range(file, &m->value, "terrain.height_scale", 0.5, 128.0,
                                  &cfg->height_scale, diags) &&
                 ok;
        } else if (key_is(m, "sea_level")) {
            ok = read_float_range(file, &m->value, "terrain.sea_level", -64.0, 64.0,
                                  &cfg->sea_level, diags) &&
                 ok;
        } else if (key_is(m, "sea_floor")) {
            ok = read_float_range(file, &m->value, "terrain.sea_floor", -128.0, 64.0,
                                  &cfg->sea_floor, diags) &&
                 ok;
        } else if (key_is(m, "octaves")) {
            ok = read_u32_range(file, &m->value, "terrain.octaves", 1u, 10u, &cfg->octaves,
                                diags) &&
                 ok;
        } else if (key_is(m, "frequency")) {
            ok = read_float_range(file, &m->value, "terrain.frequency", 0.001, 1.0, &cfg->frequency,
                                  diags) &&
                 ok;
        } else if (key_is(m, "lacunarity")) {
            ok = read_float_range(file, &m->value, "terrain.lacunarity", 1.0, 4.0, &cfg->lacunarity,
                                  diags) &&
                 ok;
        } else if (key_is(m, "persistence")) {
            ok = read_float_range(file, &m->value, "terrain.persistence", 0.05, 0.95,
                                  &cfg->persistence, diags) &&
                 ok;
        } else if (key_is(m, "island_radius")) {
            ok = read_float_range(file, &m->value, "terrain.island_radius", 0.2, 1.0,
                                  &cfg->island_radius, diags) &&
                 ok;
        } else if (key_is(m, "island_falloff")) {
            ok = read_float_range(file, &m->value, "terrain.island_falloff", 0.5, 8.0,
                                  &cfg->island_falloff, diags) &&
                 ok;
        } else if (key_is(m, "beach_height")) {
            ok = read_float_range(file, &m->value, "terrain.beach_height", 0.0, 32.0,
                                  &cfg->beach_height, diags) &&
                 ok;
        } else if (key_is(m, "cliff_slope")) {
            ok = read_float_range(file, &m->value, "terrain.cliff_slope", 0.05, 1.0,
                                  &cfg->cliff_slope, diags) &&
                 ok;
        } else if (key_is(m, "sand_color")) {
            ok = read_vec3(file, &m->value, "terrain.sand_color", cfg->sand_color, 0.0, 1.0,
                           diags) &&
                 ok;
        } else if (key_is(m, "grass_color")) {
            ok = read_vec3(file, &m->value, "terrain.grass_color", cfg->grass_color, 0.0, 1.0,
                           diags) &&
                 ok;
        } else if (key_is(m, "rock_color")) {
            ok = read_vec3(file, &m->value, "terrain.rock_color", cfg->rock_color, 0.0, 1.0,
                           diags) &&
                 ok;
        } else if (key_is(m, "peak_color")) {
            ok = read_vec3(file, &m->value, "terrain.peak_color", cfg->peak_color, 0.0, 1.0,
                           diags) &&
                 ok;
        } else {
            report_unknown_key(file, m, "terrain", keys, sizeof keys / sizeof keys[0], diags);
            ok = false;
        }
    }
    if (ok && cfg->sea_floor >= cfg->sea_level) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, obj->line, obj->col,
                    "terrain 'sea_floor' (%g) must be below 'sea_level' (%g)",
                    (double)cfg->sea_floor, (double)cfg->sea_level);
        ok = false;
    }
    return ok;
}

static bool parse_water(const char *file, const TtJsoncValue *obj, TtWaterConfig *cfg,
                        TtDiagnostics *diags) {
    static const char *const keys[] = {"enabled", "level", "size", "color", "foam_color",
                                       "foam_width"};
    if (obj->kind != TT_JSONC_OBJECT) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, obj->line, obj->col,
                    "expected 'water' to be an object");
        return false;
    }
    bool ok = true;
    for (size_t i = 0; i < obj->as.object.count; ++i) {
        const TtJsoncMember *m = &obj->as.object.members[i];
        if (key_is(m, "enabled")) {
            ok = read_bool(file, &m->value, "water.enabled", &cfg->enabled, diags) && ok;
        } else if (key_is(m, "level")) {
            ok = read_float_range(file, &m->value, "water.level", -64.0, 64.0, &cfg->level,
                                  diags) &&
                 ok;
        } else if (key_is(m, "size")) {
            ok = read_float_range(file, &m->value, "water.size", 8.0, 2000.0, &cfg->size, diags) &&
                 ok;
        } else if (key_is(m, "color")) {
            ok = read_vec3(file, &m->value, "water.color", cfg->color, 0.0, 1.0, diags) && ok;
        } else if (key_is(m, "foam_color")) {
            ok = read_vec3(file, &m->value, "water.foam_color", cfg->foam_color, 0.0, 1.0, diags) &&
                 ok;
        } else if (key_is(m, "foam_width")) {
            ok = read_float_range(file, &m->value, "water.foam_width", 0.05, 8.0, &cfg->foam_width,
                                  diags) &&
                 ok;
        } else {
            report_unknown_key(file, m, "water", keys, sizeof keys / sizeof keys[0], diags);
            ok = false;
        }
    }
    return ok;
}

static bool parse_scatter(const char *file, const TtJsoncValue *arr, TtWorldSpec *spec,
                          TtDiagnostics *diags) {
    static const char *const keys[] = {"name",       "kind",          "mesh",
                                       "density",    "min_spacing",   "min_height",
                                       "max_height", "max_slope",     "scale_min",
                                       "scale_max",  "color",         "trunk_color",
                                       "palette_color", "cast_shadow", "outline"};
    if (arr->kind != TT_JSONC_ARRAY) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, arr->line, arr->col,
                    "expected 'scatter' to be an array");
        return false;
    }
    if (arr->as.array.count > TT_WORLD_MAX_SCATTER) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, arr->line, arr->col,
                    "too many scatter rules (max %u)", (unsigned int)TT_WORLD_MAX_SCATTER);
        return false;
    }
    spec->scatter_count = 0u;
    bool ok = true;
    for (size_t i = 0; i < arr->as.array.count; ++i) {
        const TtJsoncValue *v = &arr->as.array.items[i];
        TtScatterRule *r = &spec->scatter[i];
        memset(r, 0, sizeof *r);
        r->kind = TT_PROP_TREE;
        r->density = 0.015f;
        r->min_spacing = 2.5f;
        r->min_height = 0.8f;
        r->max_height = 100.0f;
        r->max_slope = 0.45f;
        r->scale_min = 0.85f;
        r->scale_max = 1.25f;
        init_prop_kind_defaults(r->kind, r->color, r->trunk_color, &r->cast_shadow, &r->outline);
        if (v->kind != TT_JSONC_OBJECT) {
            tt_diag_add(diags, TT_SEVERITY_ERROR, file, v->line, v->col,
                        "expected scatter[%zu] to be an object", i);
            ok = false;
            continue;
        }
        const TtJsoncValue *kind_v = tt_jsonc_get(v, "kind");
        if (kind_v != NULL) {
            if (parse_prop_kind(file, kind_v, &r->kind, diags)) {
                init_prop_kind_defaults(r->kind, r->color, r->trunk_color, &r->cast_shadow,
                                        &r->outline);
            } else {
                ok = false;
            }
        }
        bool has_name = false;
        for (size_t k = 0; k < v->as.object.count; ++k) {
            const TtJsoncMember *m = &v->as.object.members[k];
            if (key_is(m, "name")) {
                has_name = read_string_buf(file, &m->value, "scatter.name", r->name, sizeof r->name,
                                           false, diags);
                ok = ok && has_name;
            } else if (key_is(m, "kind")) {
                continue;
            } else if (key_is(m, "mesh")) {
                ok = read_string_buf(file, &m->value, "scatter.mesh", r->mesh_path,
                                     sizeof r->mesh_path, false, diags) &&
                     ok;
            } else if (key_is(m, "density")) {
                ok = read_float_range(file, &m->value, "scatter.density", 0.0, 1.0, &r->density,
                                      diags) &&
                     ok;
            } else if (key_is(m, "min_spacing")) {
                ok = read_float_range(file, &m->value, "scatter.min_spacing", 0.1, 100.0,
                                      &r->min_spacing, diags) &&
                     ok;
            } else if (key_is(m, "min_height")) {
                ok = read_float_range(file, &m->value, "scatter.min_height", -128.0, 256.0,
                                      &r->min_height, diags) &&
                     ok;
            } else if (key_is(m, "max_height")) {
                ok = read_float_range(file, &m->value, "scatter.max_height", -128.0, 256.0,
                                      &r->max_height, diags) &&
                     ok;
            } else if (key_is(m, "max_slope")) {
                ok = read_float_range(file, &m->value, "scatter.max_slope", 0.0, 1.0, &r->max_slope,
                                      diags) &&
                     ok;
            } else if (key_is(m, "scale_min")) {
                ok = read_float_range(file, &m->value, "scatter.scale_min", 0.05, 50.0,
                                      &r->scale_min, diags) &&
                     ok;
            } else if (key_is(m, "scale_max")) {
                ok = read_float_range(file, &m->value, "scatter.scale_max", 0.05, 50.0,
                                      &r->scale_max, diags) &&
                     ok;
            } else if (key_is(m, "color")) {
                ok = read_vec3(file, &m->value, "scatter.color", r->color, 0.0, 1.0, diags) && ok;
            } else if (key_is(m, "trunk_color")) {
                ok = read_vec3(file, &m->value, "scatter.trunk_color", r->trunk_color, 0.0, 1.0,
                               diags) &&
                     ok;
            } else if (key_is(m, "palette_color")) {
                ok = read_string_buf(file, &m->value, "scatter.palette_color", r->palette_color,
                                     sizeof r->palette_color, true, diags) &&
                     ok;
            } else if (key_is(m, "cast_shadow")) {
                ok = read_bool(file, &m->value, "scatter.cast_shadow", &r->cast_shadow, diags) &&
                     ok;
            } else if (key_is(m, "outline")) {
                ok = read_bool(file, &m->value, "scatter.outline", &r->outline, diags) && ok;
            } else {
                report_unknown_key(file, m, "scatter", keys, sizeof keys / sizeof keys[0], diags);
                ok = false;
            }
        }
        if (!has_name) {
            tt_diag_add(diags, TT_SEVERITY_ERROR, file, v->line, v->col,
                        "scatter rule %zu is missing required 'name'", i);
            ok = false;
        }
        if (r->min_height > r->max_height) {
            tt_diag_add(diags, TT_SEVERITY_ERROR, file, v->line, v->col,
                        "scatter '%s' min_height (%g) exceeds max_height (%g)", r->name,
                        (double)r->min_height, (double)r->max_height);
            ok = false;
        }
        if (r->scale_min > r->scale_max) {
            tt_diag_add(diags, TT_SEVERITY_ERROR, file, v->line, v->col,
                        "scatter '%s' scale_min (%g) exceeds scale_max (%g)", r->name,
                        (double)r->scale_min, (double)r->scale_max);
            ok = false;
        }
        if (r->kind == TT_PROP_MESH && r->mesh_path[0] == '\0') {
            tt_diag_add(diags, TT_SEVERITY_ERROR, file, v->line, v->col,
                        "scatter '%s' with kind 'mesh' requires 'mesh' path", r->name);
            ok = false;
        }
        for (size_t j = 0; j < i && has_name; ++j) {
            if (strcmp(spec->scatter[j].name, r->name) == 0) {
                tt_diag_add(diags, TT_SEVERITY_ERROR, file, v->line, v->col,
                            "duplicate scatter rule name '%s'", r->name);
                ok = false;
                break;
            }
        }
    }
    spec->scatter_count = arr->as.array.count;
    return ok;
}

static bool parse_camera_spec(const char *file, const TtJsoncValue *obj, const char *ctx,
                              TtWorldCameraSpec *cam, TtDiagnostics *diags) {
    static const char *const keys[] = {"target", "yaw", "pitch", "distance", "fov", "yaw_speed"};
    if (obj->kind != TT_JSONC_OBJECT) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, obj->line, obj->col,
                    "expected '%s' camera to be an object", ctx);
        return false;
    }
    bool ok = true;
    for (size_t i = 0; i < obj->as.object.count; ++i) {
        const TtJsoncMember *m = &obj->as.object.members[i];
        if (key_is(m, "target")) {
            ok = read_vec3(file, &m->value, "camera.target", cam->target, -10000.0, 10000.0,
                           diags) &&
                 ok;
        } else if (key_is(m, "yaw")) {
            ok = read_float_range(file, &m->value, "camera.yaw", -3600.0, 3600.0, &cam->yaw_deg,
                                  diags) &&
                 ok;
        } else if (key_is(m, "pitch")) {
            ok = read_float_range(file, &m->value, "camera.pitch", -85.0, 88.0, &cam->pitch_deg,
                                  diags) &&
                 ok;
        } else if (key_is(m, "distance")) {
            ok = read_float_range(file, &m->value, "camera.distance", 1.0, 1000.0, &cam->distance,
                                  diags) &&
                 ok;
        } else if (key_is(m, "fov")) {
            ok = read_float_range(file, &m->value, "camera.fov", 1.0, 179.0, &cam->fov_deg,
                                  diags) &&
                 ok;
        } else if (key_is(m, "yaw_speed")) {
            ok = read_float_range(file, &m->value, "camera.yaw_speed", -360.0, 360.0,
                                  &cam->yaw_speed_deg, diags) &&
                 ok;
        } else {
            report_unknown_key(file, m, "camera", keys, sizeof keys / sizeof keys[0], diags);
            ok = false;
        }
    }
    return ok;
}

static bool parse_cameras(const char *file, const TtJsoncValue *obj, TtWorldSpec *spec,
                          TtDiagnostics *diags) {
    static const char *const keys[] = {"aerial", "orbit"};
    if (obj->kind != TT_JSONC_OBJECT) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, obj->line, obj->col,
                    "expected 'cameras' to be an object");
        return false;
    }
    bool ok = true;
    for (size_t i = 0; i < obj->as.object.count; ++i) {
        const TtJsoncMember *m = &obj->as.object.members[i];
        if (key_is(m, "aerial")) {
            ok = parse_camera_spec(file, &m->value, "aerial", &spec->aerial_camera, diags) && ok;
        } else if (key_is(m, "orbit")) {
            ok = parse_camera_spec(file, &m->value, "orbit", &spec->orbit_camera, diags) && ok;
        } else {
            report_unknown_key(file, m, "cameras", keys, sizeof keys / sizeof keys[0], diags);
            ok = false;
        }
    }
    return ok;
}

static bool parse_world_doc(const char *file, const TtJsoncDoc *doc, TtWorldSpec *out,
                            bool resolve_overrides_file, const TtJsoncValue **out_style_val,
                            const TtJsoncValue **out_ov_file_val, TtDiagnostics *diags) {
    static const char *const top_keys[] = {"version",   "name",           "seed",
                                           "style",     "terrain",        "water",
                                           "scatter",   "cameras",        "overrides_file",
                                           "overrides"};
    tt_world_spec_default(out, 42u);
    if (out_style_val != NULL) {
        *out_style_val = NULL;
    }
    if (out_ov_file_val != NULL) {
        *out_ov_file_val = NULL;
    }

    const TtJsoncValue *root = tt_jsonc_root(doc);
    if (root->kind != TT_JSONC_OBJECT) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, root->line, root->col,
                    "expected the world file to be an object, got %s",
                    tt_jsonc_kind_name(root->kind));
        tt_diag_hint(diags, "a world file looks like { \"version\": 1, \"seed\": 42, ... }");
        return false;
    }

    bool ok = true;
    bool has_version = false;
    bool has_seed = false;
    const TtJsoncValue *inline_ov_val = NULL;
    const TtJsoncValue *ov_file_val = NULL;

    for (size_t i = 0; i < root->as.object.count; ++i) {
        const TtJsoncMember *m = &root->as.object.members[i];
        if (key_is(m, "version")) {
            has_version = true;
            uint32_t ver = 0u;
            ok = read_u32_range(file, &m->value, "version", TT_WORLD_VERSION, TT_WORLD_VERSION,
                                &ver, diags) &&
                 ok;
        } else if (key_is(m, "name")) {
            ok = read_string_buf(file, &m->value, "name", out->name, sizeof out->name, false,
                                 diags) &&
                 ok;
        } else if (key_is(m, "seed")) {
            has_seed = read_u64(file, &m->value, "seed", &out->seed, diags);
            ok = ok && has_seed;
        } else if (key_is(m, "style")) {
            if (out_style_val != NULL) {
                *out_style_val = &m->value;
            }
            if (m->value.kind == TT_JSONC_NULL) {
                free(out->style_path);
                out->style_path = NULL;
            } else {
                char buf[512];
                if (read_string_buf(file, &m->value, "style", buf, sizeof buf, false, diags)) {
                    free(out->style_path);
                    out->style_path = dup_str(buf);
                    if (out->style_path == NULL) {
                        diags->out_of_memory = true;
                        ok = false;
                    }
                } else {
                    ok = false;
                }
            }
        } else if (key_is(m, "terrain")) {
            ok = parse_terrain(file, &m->value, &out->terrain, diags) && ok;
        } else if (key_is(m, "water")) {
            ok = parse_water(file, &m->value, &out->water, diags) && ok;
        } else if (key_is(m, "scatter")) {
            ok = parse_scatter(file, &m->value, out, diags) && ok;
        } else if (key_is(m, "cameras")) {
            ok = parse_cameras(file, &m->value, out, diags) && ok;
        } else if (key_is(m, "overrides_file")) {
            ov_file_val = &m->value;
            if (out_ov_file_val != NULL) {
                *out_ov_file_val = &m->value;
            }
            if (m->value.kind == TT_JSONC_NULL) {
                free(out->overrides_file);
                out->overrides_file = NULL;
            } else {
                char buf[512];
                if (read_string_buf(file, &m->value, "overrides_file", buf, sizeof buf, false,
                                    diags)) {
                    free(out->overrides_file);
                    out->overrides_file = dup_str(buf);
                    if (out->overrides_file == NULL) {
                        diags->out_of_memory = true;
                        ok = false;
                    }
                } else {
                    ok = false;
                }
            }
        } else if (key_is(m, "overrides")) {
            inline_ov_val = &m->value;
        } else {
            report_unknown_key(file, m, "world", top_keys, sizeof top_keys / sizeof top_keys[0],
                               diags);
            ok = false;
        }
    }

    if (!has_version) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, root->line, root->col,
                    "missing required key 'version'");
        tt_diag_hint(diags, "add \"version\": %d at the top of the world file", TT_WORLD_VERSION);
        ok = false;
    }
    if (!has_seed) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, root->line, root->col,
                    "missing required key 'seed'");
        tt_diag_hint(diags, "add \"seed\": 42 to make world generation deterministic");
        ok = false;
    }

    TtWorldOverrides file_ov;
    tt_world_overrides_init(&file_ov);
    if (resolve_overrides_file && out->overrides_file != NULL && out->overrides_file[0] != '\0') {
        char *resolved_ov = tt_path_resolve_asset(file, out->overrides_file);
        if (resolved_ov == NULL) {
            diags->out_of_memory = true;
            ok = false;
        } else {
            TtDiagnostics ov_diags;
            tt_diag_init(&ov_diags);
            if (!tt_world_overrides_load_file(resolved_ov, &file_ov, &ov_diags)) {
                ok = false;
                if (ov_diags.count > 0u && ov_diags.items[0].line == 0u && ov_file_val != NULL) {
                    const char *reason = ov_diags.items[0].message;
                    if (strncmp(reason, CANNOT_READ_PREFIX, strlen(CANNOT_READ_PREFIX)) == 0) {
                        reason += strlen(CANNOT_READ_PREFIX);
                    }
                    tt_diag_add(diags, TT_SEVERITY_ERROR, file, ov_file_val->line,
                                ov_file_val->col, "cannot read overrides file '%s': %s",
                                resolved_ov, reason);
                    tt_diag_hint(diags, "overrides_file paths are relative to the world file");
                } else {
                    for (size_t d = 0; d < ov_diags.count; ++d) {
                        const TtDiagnostic *item = &ov_diags.items[d];
                        tt_diag_add(diags, item->severity, item->file, item->line, item->col, "%s",
                                    item->message);
                        if (item->hint != NULL) {
                            tt_diag_hint(diags, "%s", item->hint);
                        }
                    }
                }
            }
            tt_diag_free(&ov_diags);
            free(resolved_ov);
        }
    }

    TtWorldOverrides inline_ov;
    tt_world_overrides_init(&inline_ov);
    if (inline_ov_val != NULL) {
        if (!parse_overrides_object(file, inline_ov_val, false, &inline_ov, diags)) {
            ok = false;
        }
    }

    if (ok) {
        if (!tt_world_overrides_append(&out->overrides, &file_ov) ||
            !tt_world_overrides_append(&out->overrides, &inline_ov)) {
            diags->out_of_memory = true;
            ok = false;
        }
    }
    tt_world_overrides_free(&file_ov);
    tt_world_overrides_free(&inline_ov);

    if (!ok || diags->out_of_memory) {
        tt_world_spec_free(out);
        return false;
    }
    return true;
}

bool tt_world_spec_load_file(const char *path, TtWorldSpec *out, bool resolve_overrides_file,
                             TtDiagnostics *diags) {
    memset(out, 0, sizeof *out);
    char *data = NULL;
    size_t len = 0u;
    char reason[256];
    if (!tt_fs_read_file(path, &data, &len, reason, sizeof reason)) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, path, 0u, 0u, "cannot read file: %s", reason);
        return false;
    }
    TtJsoncError err;
    TtJsoncDoc *doc = tt_jsonc_parse(data, len, &err);
    free(data);
    if (doc == NULL) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, path, err.line, err.col, "%s", err.message);
        tt_diag_hint_parse_error(diags, err.message);
        return false;
    }
    bool ok = parse_world_doc(path, doc, out, resolve_overrides_file, NULL, NULL, diags);
    tt_jsonc_free(doc);
    return ok;
}

static bool validate_mesh_ref(const char *world_path, const char *raw, uint32_t line, uint32_t col,
                              TtDiagnostics *diags) {
    if (raw == NULL || raw[0] == '\0') {
        return true;
    }
    if (!tt_path_has_extension(raw, ".gltf") && !tt_path_has_extension(raw, ".glb")) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, world_path, line, col,
                    "mesh path '%s' must end in .gltf or .glb", raw);
        return false;
    }
    char *resolved = tt_path_resolve_asset(world_path, raw);
    if (resolved == NULL) {
        diags->out_of_memory = true;
        return false;
    }
    bool ok = true;
    if (tt_fs_path_kind(resolved) != TT_PATH_FILE) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, world_path, line, col, "cannot find mesh file '%s'",
                    resolved);
        tt_diag_hint(diags, "mesh paths are relative to the world file");
        ok = false;
    } else {
        char err[512];
        err[0] = '\0';
        if (!tt_mesh_validate(resolved, err, sizeof err)) {
            tt_diag_add(diags, TT_SEVERITY_ERROR, world_path, line, col, "invalid mesh '%s': %s",
                        resolved, err[0] != '\0' ? err : "failed to load glTF");
            ok = false;
        }
    }
    free(resolved);
    return ok;
}

bool tt_world_check_file(const char *path, TtDiagnostics *diags) {
    char *data = NULL;
    size_t len = 0u;
    char reason[256];
    if (!tt_fs_read_file(path, &data, &len, reason, sizeof reason)) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, path, 0u, 0u, "cannot read file: %s", reason);
        return false;
    }
    TtJsoncError err;
    TtJsoncDoc *doc = tt_jsonc_parse(data, len, &err);
    free(data);
    if (doc == NULL) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, path, err.line, err.col, "%s", err.message);
        tt_diag_hint_parse_error(diags, err.message);
        return false;
    }
    TtWorldSpec spec;
    const TtJsoncValue *style_val = NULL;
    const TtJsoncValue *ov_file_val = NULL;
    bool ok = parse_world_doc(path, doc, &spec, true, &style_val, &ov_file_val, diags);
    (void)ov_file_val;
    if (ok && spec.style_path != NULL && spec.style_path[0] != '\0') {
        char *resolved_style = tt_path_resolve_asset(path, spec.style_path);
        if (resolved_style == NULL) {
            diags->out_of_memory = true;
            ok = false;
        } else {
            TtDiagnostics sdiags;
            tt_diag_init(&sdiags);
            if (!tt_style_load_file(resolved_style, NULL, &sdiags)) {
                ok = false;
                uint32_t line = style_val != NULL ? style_val->line : 1u;
                uint32_t col = style_val != NULL ? style_val->col : 1u;
                const TtDiagnostic *first = sdiags.count > 0u ? &sdiags.items[0] : NULL;
                if (first != NULL && first->line == 0u) {
                    const char *msg = first->message;
                    if (strncmp(msg, CANNOT_READ_PREFIX, strlen(CANNOT_READ_PREFIX)) == 0) {
                        msg += strlen(CANNOT_READ_PREFIX);
                    }
                    tt_diag_add(diags, TT_SEVERITY_ERROR, path, line, col,
                                "cannot read style '%s': %s", resolved_style, msg);
                    tt_diag_hint(diags, "style paths are relative to the world file");
                } else {
                    tt_diag_add(diags, TT_SEVERITY_ERROR, path, line, col,
                                "style '%s' has %zu %s", resolved_style, sdiags.error_count,
                                sdiags.error_count == 1u ? "error" : "errors");
                }
            }
            tt_diag_free(&sdiags);
            free(resolved_style);
        }
    }
    if (ok) {
        const TtJsoncValue *root = tt_jsonc_root(doc);
        const TtJsoncValue *scatter = tt_jsonc_get(root, "scatter");
        if (scatter != NULL && scatter->kind == TT_JSONC_ARRAY) {
            for (size_t i = 0; i < spec.scatter_count && i < scatter->as.array.count; ++i) {
                if (spec.scatter[i].kind != TT_PROP_MESH) {
                    continue;
                }
                const TtJsoncValue *entry = &scatter->as.array.items[i];
                const TtJsoncValue *mv = tt_jsonc_get(entry, "mesh");
                uint32_t line = mv != NULL ? mv->line : entry->line;
                uint32_t col = mv != NULL ? mv->col : entry->col;
                ok = validate_mesh_ref(path, spec.scatter[i].mesh_path, line, col, diags) && ok;
            }
        }
        for (size_t i = 0; i < spec.overrides.add_prop_count; ++i) {
            if (spec.overrides.add_props[i].kind != TT_PROP_MESH) {
                continue;
            }
            ok = validate_mesh_ref(path, spec.overrides.add_props[i].mesh_path, 1u, 1u, diags) &&
                 ok;
        }
    }
    tt_world_spec_free(&spec);
    tt_jsonc_free(doc);
    return ok && !diags->out_of_memory;
}

static void sb_append_f32(TtStrBuf *sb, float v) {
    char buf[TT_NUMBER_TEXT_CAPACITY];
    tt_format_float(buf, sizeof buf, v);
    tt_sb_append(sb, buf);
}

static void sb_append_vec3(TtStrBuf *sb, const float v[3]) {
    tt_sb_append(sb, "[");
    sb_append_f32(sb, v[0]);
    tt_sb_append(sb, ", ");
    sb_append_f32(sb, v[1]);
    tt_sb_append(sb, ", ");
    sb_append_f32(sb, v[2]);
    tt_sb_append(sb, "]");
}

static void format_overrides_body(const TtWorldOverrides *ov, const char *indent, TtStrBuf *out) {
    tt_sb_appendf(out, "%s\"height_tweaks\": [", indent);
    for (size_t i = 0; i < ov->height_tweak_count; ++i) {
        const TtHeightTweak *tw = &ov->height_tweaks[i];
        tt_sb_appendf(out, "%s\n%s  { \"x\": ", i > 0u ? "," : "", indent);
        sb_append_f32(out, tw->x);
        tt_sb_append(out, ", \"z\": ");
        sb_append_f32(out, tw->z);
        tt_sb_append(out, ", \"radius\": ");
        sb_append_f32(out, tw->radius);
        tt_sb_append(out, ", \"delta\": ");
        sb_append_f32(out, tw->delta);
        tt_sb_append(out, ", \"falloff\": ");
        tt_sb_append_json_string(out, tt_tweak_falloff_name(tw->falloff));
        tt_sb_append(out, " }");
    }
    if (ov->height_tweak_count > 0u) {
        tt_sb_appendf(out, "\n%s", indent);
    }
    tt_sb_append(out, "],\n");

    tt_sb_appendf(out, "%s\"move_props\": [", indent);
    for (size_t i = 0; i < ov->move_prop_count; ++i) {
        const TtPropMoveOverride *mv = &ov->move_props[i];
        tt_sb_appendf(out, "%s\n%s  { \"id\": ", i > 0u ? "," : "", indent);
        tt_sb_append_json_string(out, mv->id);
        if (mv->has_position) {
            tt_sb_append(out, ", \"position\": ");
            sb_append_vec3(out, mv->position);
            tt_sb_appendf(out, ", \"snap_to_terrain\": %s", mv->snap_to_terrain ? "true" : "false");
        }
        if (mv->has_yaw) {
            tt_sb_append(out, ", \"yaw\": ");
            sb_append_f32(out, mv->yaw_deg);
        }
        if (mv->has_scale) {
            tt_sb_append(out, ", \"scale\": ");
            sb_append_vec3(out, mv->scale);
        }
        if (mv->has_color) {
            tt_sb_append(out, ", \"color\": ");
            sb_append_vec3(out, mv->color);
        }
        tt_sb_append(out, " }");
    }
    if (ov->move_prop_count > 0u) {
        tt_sb_appendf(out, "\n%s", indent);
    }
    tt_sb_append(out, "],\n");

    tt_sb_appendf(out, "%s\"remove_props\": [", indent);
    for (size_t i = 0; i < ov->remove_prop_count; ++i) {
        if (i > 0u) {
            tt_sb_append(out, ", ");
        }
        tt_sb_append_json_string(out, ov->remove_props[i].id);
    }
    tt_sb_append(out, "],\n");

    tt_sb_appendf(out, "%s\"add_props\": [", indent);
    for (size_t i = 0; i < ov->add_prop_count; ++i) {
        const TtPropAddOverride *ap = &ov->add_props[i];
        tt_sb_appendf(out, "%s\n%s  { \"name\": ", i > 0u ? "," : "", indent);
        tt_sb_append_json_string(out, ap->name);
        tt_sb_append(out, ", \"kind\": ");
        tt_sb_append_json_string(out, tt_prop_kind_name(ap->kind));
        if (ap->kind == TT_PROP_MESH && ap->mesh_path[0] != '\0') {
            tt_sb_append(out, ", \"mesh\": ");
            tt_sb_append_json_string(out, ap->mesh_path);
        }
        tt_sb_append(out, ", \"position\": ");
        sb_append_vec3(out, ap->position);
        tt_sb_appendf(out, ", \"snap_to_terrain\": %s, \"yaw\": ",
                      ap->snap_to_terrain ? "true" : "false");
        sb_append_f32(out, ap->yaw_deg);
        tt_sb_append(out, ", \"scale\": ");
        sb_append_vec3(out, ap->scale);
        tt_sb_append(out, ", \"color\": ");
        sb_append_vec3(out, ap->color);
        if (ap->kind == TT_PROP_TREE || ap->kind == TT_PROP_FLOWER) {
            tt_sb_append(out, ", \"trunk_color\": ");
            sb_append_vec3(out, ap->trunk_color);
        }
        if (ap->palette_color[0] != '\0') {
            tt_sb_append(out, ", \"palette_color\": ");
            tt_sb_append_json_string(out, ap->palette_color);
        }
        tt_sb_appendf(out, ", \"cast_shadow\": %s, \"outline\": %s }",
                      ap->cast_shadow ? "true" : "false", ap->outline ? "true" : "false");
    }
    if (ov->add_prop_count > 0u) {
        tt_sb_appendf(out, "\n%s", indent);
    }
    tt_sb_append(out, "]\n");
}

bool tt_world_spec_format_jsonc(const TtWorldSpec *spec, TtStrBuf *out) {
    tt_sb_clear(out);
    tt_sb_appendf(out, "{\n  \"version\": %d,\n  \"name\": ", TT_WORLD_VERSION);
    tt_sb_append_json_string(out, spec->name);
    tt_sb_appendf(out, ",\n  \"seed\": %llu,\n", (unsigned long long)spec->seed);
    if (spec->style_path != NULL && spec->style_path[0] != '\0') {
        tt_sb_append(out, "  \"style\": ");
        tt_sb_append_json_string(out, spec->style_path);
        tt_sb_append(out, ",\n");
    }
    if (spec->overrides_file != NULL && spec->overrides_file[0] != '\0') {
        tt_sb_append(out, "  \"overrides_file\": ");
        tt_sb_append_json_string(out, spec->overrides_file);
        tt_sb_append(out, ",\n");
    }

    tt_sb_append(out, "  \"terrain\": {\n    \"size\": ");
    sb_append_f32(out, spec->terrain.size);
    tt_sb_appendf(out, ",\n    \"resolution\": %u,\n    \"height_scale\": ",
                  (unsigned int)spec->terrain.resolution);
    sb_append_f32(out, spec->terrain.height_scale);
    tt_sb_append(out, ",\n    \"sea_level\": ");
    sb_append_f32(out, spec->terrain.sea_level);
    tt_sb_append(out, ",\n    \"sea_floor\": ");
    sb_append_f32(out, spec->terrain.sea_floor);
    tt_sb_appendf(out, ",\n    \"octaves\": %u,\n    \"frequency\": ",
                  (unsigned int)spec->terrain.octaves);
    sb_append_f32(out, spec->terrain.frequency);
    tt_sb_append(out, ",\n    \"lacunarity\": ");
    sb_append_f32(out, spec->terrain.lacunarity);
    tt_sb_append(out, ",\n    \"persistence\": ");
    sb_append_f32(out, spec->terrain.persistence);
    tt_sb_append(out, ",\n    \"island_radius\": ");
    sb_append_f32(out, spec->terrain.island_radius);
    tt_sb_append(out, ",\n    \"island_falloff\": ");
    sb_append_f32(out, spec->terrain.island_falloff);
    tt_sb_append(out, ",\n    \"beach_height\": ");
    sb_append_f32(out, spec->terrain.beach_height);
    tt_sb_append(out, ",\n    \"cliff_slope\": ");
    sb_append_f32(out, spec->terrain.cliff_slope);
    tt_sb_append(out, ",\n    \"sand_color\": ");
    sb_append_vec3(out, spec->terrain.sand_color);
    tt_sb_append(out, ",\n    \"grass_color\": ");
    sb_append_vec3(out, spec->terrain.grass_color);
    tt_sb_append(out, ",\n    \"rock_color\": ");
    sb_append_vec3(out, spec->terrain.rock_color);
    tt_sb_append(out, ",\n    \"peak_color\": ");
    sb_append_vec3(out, spec->terrain.peak_color);
    tt_sb_append(out, "\n  },\n");

    tt_sb_appendf(out, "  \"water\": {\n    \"enabled\": %s,\n    \"level\": ",
                  spec->water.enabled ? "true" : "false");
    sb_append_f32(out, spec->water.level);
    tt_sb_append(out, ",\n    \"size\": ");
    sb_append_f32(out, spec->water.size);
    tt_sb_append(out, ",\n    \"color\": ");
    sb_append_vec3(out, spec->water.color);
    tt_sb_append(out, ",\n    \"foam_color\": ");
    sb_append_vec3(out, spec->water.foam_color);
    tt_sb_append(out, ",\n    \"foam_width\": ");
    sb_append_f32(out, spec->water.foam_width);
    tt_sb_append(out, "\n  },\n");

    tt_sb_append(out, "  \"scatter\": [");
    for (size_t i = 0; i < spec->scatter_count; ++i) {
        const TtScatterRule *r = &spec->scatter[i];
        tt_sb_appendf(out, "%s\n    {\n      \"name\": ", i > 0u ? "," : "");
        tt_sb_append_json_string(out, r->name);
        tt_sb_append(out, ",\n      \"kind\": ");
        tt_sb_append_json_string(out, tt_prop_kind_name(r->kind));
        if (r->kind == TT_PROP_MESH && r->mesh_path[0] != '\0') {
            tt_sb_append(out, ",\n      \"mesh\": ");
            tt_sb_append_json_string(out, r->mesh_path);
        }
        tt_sb_append(out, ",\n      \"density\": ");
        sb_append_f32(out, r->density);
        tt_sb_append(out, ",\n      \"min_spacing\": ");
        sb_append_f32(out, r->min_spacing);
        tt_sb_append(out, ",\n      \"min_height\": ");
        sb_append_f32(out, r->min_height);
        tt_sb_append(out, ",\n      \"max_height\": ");
        sb_append_f32(out, r->max_height);
        tt_sb_append(out, ",\n      \"max_slope\": ");
        sb_append_f32(out, r->max_slope);
        tt_sb_append(out, ",\n      \"scale_min\": ");
        sb_append_f32(out, r->scale_min);
        tt_sb_append(out, ",\n      \"scale_max\": ");
        sb_append_f32(out, r->scale_max);
        tt_sb_append(out, ",\n      \"color\": ");
        sb_append_vec3(out, r->color);
        if (r->kind == TT_PROP_TREE || r->kind == TT_PROP_FLOWER) {
            tt_sb_append(out, ",\n      \"trunk_color\": ");
            sb_append_vec3(out, r->trunk_color);
        }
        if (r->palette_color[0] != '\0') {
            tt_sb_append(out, ",\n      \"palette_color\": ");
            tt_sb_append_json_string(out, r->palette_color);
        }
        tt_sb_appendf(out, ",\n      \"cast_shadow\": %s,\n      \"outline\": %s\n    }",
                      r->cast_shadow ? "true" : "false", r->outline ? "true" : "false");
    }
    if (spec->scatter_count > 0u) {
        tt_sb_append(out, "\n  ");
    }
    tt_sb_append(out, "],\n");

    tt_sb_append(out, "  \"cameras\": {\n    \"aerial\": {\n      \"target\": ");
    sb_append_vec3(out, spec->aerial_camera.target);
    tt_sb_append(out, ",\n      \"yaw\": ");
    sb_append_f32(out, spec->aerial_camera.yaw_deg);
    tt_sb_append(out, ",\n      \"pitch\": ");
    sb_append_f32(out, spec->aerial_camera.pitch_deg);
    tt_sb_append(out, ",\n      \"distance\": ");
    sb_append_f32(out, spec->aerial_camera.distance);
    tt_sb_append(out, ",\n      \"fov\": ");
    sb_append_f32(out, spec->aerial_camera.fov_deg);
    tt_sb_append(out, "\n    },\n    \"orbit\": {\n      \"target\": ");
    sb_append_vec3(out, spec->orbit_camera.target);
    tt_sb_append(out, ",\n      \"yaw\": ");
    sb_append_f32(out, spec->orbit_camera.yaw_deg);
    tt_sb_append(out, ",\n      \"pitch\": ");
    sb_append_f32(out, spec->orbit_camera.pitch_deg);
    tt_sb_append(out, ",\n      \"distance\": ");
    sb_append_f32(out, spec->orbit_camera.distance);
    tt_sb_append(out, ",\n      \"fov\": ");
    sb_append_f32(out, spec->orbit_camera.fov_deg);
    tt_sb_append(out, "\n    }\n  },\n  \"overrides\": {\n");
    format_overrides_body(&spec->overrides, "    ", out);
    tt_sb_append(out, "  }\n}\n");
    return !out->failed;
}
