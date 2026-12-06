#include "schema.h"

#include <float.h>
#include <math.h>
#include <string.h>

#include "components.h"
#include "detmath.h"
#include "json_out.h"

#define TT_PI 3.14159265358979323846
#define TT_DEG_TO_RAD (TT_PI / 180.0)
#define TT_RAD_TO_DEG (180.0 / TT_PI)
#define TT_EULER_DISPLAY_STEP 0.001
#define TT_QUAT_NOISE 1e-12
#define TT_SCHEMA_TEMPLATE_MAX_SIZE 512u

typedef struct SchemaCache {
    bool initialized;
    const TtComponentSchema *schemas;
    size_t count;
    size_t schema_name_lens[TT_SCHEMA_MAX_COMPONENTS];
    size_t field_name_lens[TT_SCHEMA_MAX_COMPONENTS][TT_SCHEMA_MAX_FIELDS];
    bool has_template[TT_SCHEMA_MAX_COMPONENTS];
    unsigned char templates[TT_SCHEMA_MAX_COMPONENTS][TT_SCHEMA_TEMPLATE_MAX_SIZE];
} SchemaCache;

static SchemaCache g_schema_cache;

static void init_defaults_slow(const TtComponentSchema *schema, void *data);

static void ensure_schema_cache(void) {
    if (g_schema_cache.initialized) {
        return;
    }
    size_t count = 0;
    const TtComponentSchema *schemas = tt_builtin_component_schemas(&count);
    g_schema_cache.schemas = schemas;
    g_schema_cache.count = count;
    size_t limit = count < TT_SCHEMA_MAX_COMPONENTS ? count : TT_SCHEMA_MAX_COMPONENTS;
    for (size_t i = 0; i < limit; ++i) {
        g_schema_cache.schema_name_lens[i] = strlen(schemas[i].name);
        size_t flimit = schemas[i].field_count < TT_SCHEMA_MAX_FIELDS ? schemas[i].field_count
                                                                      : TT_SCHEMA_MAX_FIELDS;
        for (size_t f = 0; f < flimit; ++f) {
            g_schema_cache.field_name_lens[i][f] = strlen(schemas[i].fields[f].name);
        }
        if (schemas[i].size <= TT_SCHEMA_TEMPLATE_MAX_SIZE) {
            init_defaults_slow(&schemas[i], g_schema_cache.templates[i]);
            g_schema_cache.has_template[i] = true;
        }
    }
    g_schema_cache.initialized = true;
}

size_t tt_schema_count(void) {
    ensure_schema_cache();
    return g_schema_cache.count;
}

const TtComponentSchema *tt_schema_at(size_t index) {
    ensure_schema_cache();
    return index < g_schema_cache.count ? &g_schema_cache.schemas[index] : NULL;
}

static bool name_equals(const char *name, const char *text, size_t len) {
    return strlen(name) == len && memcmp(name, text, len) == 0;
}

const TtComponentSchema *tt_schema_find(const char *name, size_t len) {
    ensure_schema_cache();
    const TtComponentSchema *schemas = g_schema_cache.schemas;
    size_t count = g_schema_cache.count;
    size_t limit = count < TT_SCHEMA_MAX_COMPONENTS ? count : TT_SCHEMA_MAX_COMPONENTS;
    for (size_t i = 0; i < limit; ++i) {
        if (g_schema_cache.schema_name_lens[i] == len &&
            (len == 0u || (schemas[i].name[0] == name[0] && memcmp(schemas[i].name, name, len) == 0))) {
            return &schemas[i];
        }
    }
    for (size_t i = limit; i < count; ++i) {
        if (name_equals(schemas[i].name, name, len)) {
            return &schemas[i];
        }
    }
    return NULL;
}

const TtFieldDesc *tt_schema_field_find(const TtComponentSchema *schema, const char *name,
                                        size_t len) {
    ensure_schema_cache();
    if (schema >= g_schema_cache.schemas &&
        schema < g_schema_cache.schemas + g_schema_cache.count) {
        size_t sidx = (size_t)(schema - g_schema_cache.schemas);
        if (sidx < TT_SCHEMA_MAX_COMPONENTS) {
            const TtFieldDesc *fields = schema->fields;
            size_t fcount = schema->field_count;
            size_t flimit = fcount < TT_SCHEMA_MAX_FIELDS ? fcount : TT_SCHEMA_MAX_FIELDS;
            const size_t *lens = g_schema_cache.field_name_lens[sidx];
            for (size_t i = 0; i < flimit; ++i) {
                if (lens[i] == len &&
                    (len == 0u || (fields[i].name[0] == name[0] &&
                                   memcmp(fields[i].name, name, len) == 0))) {
                    return &fields[i];
                }
            }
            for (size_t i = flimit; i < fcount; ++i) {
                if (name_equals(fields[i].name, name, len)) {
                    return &fields[i];
                }
            }
            return NULL;
        }
    }
    for (size_t i = 0; i < schema->field_count; ++i) {
        if (name_equals(schema->fields[i].name, name, len)) {
            return &schema->fields[i];
        }
    }
    return NULL;
}

size_t tt_schema_names(const char **out, size_t capacity) {
    size_t count = tt_schema_count();
    size_t written = 0;
    for (size_t i = 0; i < count && written < capacity; ++i) {
        out[written++] = tt_schema_at(i)->name;
    }
    return written;
}

size_t tt_schema_field_names(const TtComponentSchema *schema, const char **out, size_t capacity) {
    size_t written = 0;
    for (size_t i = 0; i < schema->field_count && written < capacity; ++i) {
        out[written++] = schema->fields[i].name;
    }
    return written;
}

static size_t field_float_count(TtFieldType type) {
    switch (type) {
    case TT_FIELD_FLOAT:
        return 1u;
    case TT_FIELD_VEC3:
        return 3u;
    case TT_FIELD_VEC4:
    case TT_FIELD_QUAT:
        return 4u;
    case TT_FIELD_STRING:
    case TT_FIELD_BOOL:
        return 0u;
    }
    return 0u;
}

static bool *field_bool(const TtFieldDesc *field, void *data) {
    return (bool *)(void *)((unsigned char *)data + field->offset);
}

static const bool *field_bool_const(const TtFieldDesc *field, const void *data) {
    return (const bool *)(const void *)((const unsigned char *)data + field->offset);
}

static float *field_floats(const TtFieldDesc *field, void *data) {
    return (float *)(void *)((unsigned char *)data + field->offset);
}

static const float *field_floats_const(const TtFieldDesc *field, const void *data) {
    return (const float *)(const void *)((const unsigned char *)data + field->offset);
}

static char *field_chars(const TtFieldDesc *field, void *data) {
    return (char *)data + field->offset;
}

static const char *field_chars_const(const TtFieldDesc *field, const void *data) {
    return (const char *)data + field->offset;
}

static void init_defaults_slow(const TtComponentSchema *schema, void *data) {
    memset(data, 0, schema->size);
    for (size_t i = 0; i < schema->field_count; ++i) {
        const TtFieldDesc *field = &schema->fields[i];
        size_t count = field_float_count(field->type);
        if (count > 0u) {
            memcpy(field_floats(field, data), field->default_value, count * sizeof(float));
        } else if (field->type == TT_FIELD_STRING && field->default_text != NULL) {
            size_t len = strlen(field->default_text);
            if (len < field->capacity) {
                memcpy(field_chars(field, data), field->default_text, len);
            }
        } else if (field->type == TT_FIELD_BOOL) {
            *field_bool(field, data) = field->default_bool;
        }
    }
}

void tt_schema_init_defaults(const TtComponentSchema *schema, void *data) {
    ensure_schema_cache();
    if (schema >= g_schema_cache.schemas &&
        schema < g_schema_cache.schemas + g_schema_cache.count) {
        size_t sidx = (size_t)(schema - g_schema_cache.schemas);
        if (sidx < TT_SCHEMA_MAX_COMPONENTS && g_schema_cache.has_template[sidx]) {
            memcpy(data, g_schema_cache.templates[sidx], schema->size);
            return;
        }
    }
    init_defaults_slow(schema, data);
}

TtComponentId tt_schema_ensure_registered(TtWorld *world, const TtComponentSchema *schema) {
    TtComponentId id = tt_component_find(world, schema->name);
    if (id != TT_COMPONENT_INVALID) {
        return tt_component_size(world, id) == schema->size ? id : TT_COMPONENT_INVALID;
    }
    return tt_component_register(world, schema->name, schema->size, schema->alignment);
}

static void join_choices(char *buf, size_t size, const TtFieldDesc *field) {
    size_t used = 0u;
    buf[0] = '\0';
    for (size_t i = 0; i < field->choice_count && used < size; ++i) {
        int n = snprintf(buf + used, size - used, "%s\"%s\"", i > 0u ? ", " : "",
                         field->choices[i]);
        if (n < 0) {
            break;
        }
        used += (size_t)n;
    }
}

static bool is_angle_unit(TtFieldUnit unit) {
    return unit == TT_UNIT_DEGREES || unit == TT_UNIT_DEGREES_PER_SECOND;
}

static const char *unit_suffix(TtFieldUnit unit) {
    switch (unit) {
    case TT_UNIT_DEGREES:
        return " in degrees";
    case TT_UNIT_DEGREES_PER_SECOND:
        return " in degrees per second";
    case TT_UNIT_NONE:
        return "";
    }
    return "";
}

static const char *type_description(TtFieldType type) {
    switch (type) {
    case TT_FIELD_FLOAT:
        return "a number";
    case TT_FIELD_VEC3:
        return "an array of 3 numbers";
    case TT_FIELD_VEC4:
        return "an array of 4 numbers";
    case TT_FIELD_QUAT:
        return "an array of 3 numbers (Euler XYZ degrees) or 4 numbers (quaternion x, y, z, w)";
    case TT_FIELD_STRING:
        return "a string";
    case TT_FIELD_BOOL:
        return "true or false";
    }
    return "a value";
}

static void hint_field_form(TtDiagnostics *diags, const TtFieldDesc *field, const char *label) {
    switch (field->type) {
    case TT_FIELD_FLOAT:
        tt_diag_hint(diags, "write it as \"%s\": 0%s", label, unit_suffix(field->unit));
        break;
    case TT_FIELD_VEC3:
        tt_diag_hint(diags, "write it as \"%s\": [x, y, z]%s", label, unit_suffix(field->unit));
        break;
    case TT_FIELD_VEC4:
        tt_diag_hint(diags, "write it as \"%s\": [x, y, z, w]", label);
        break;
    case TT_FIELD_QUAT:
        tt_diag_hint(diags,
                     "write it as \"%s\": [x, y, z] (Euler angles in degrees) or [x, y, z, w] "
                     "(quaternion)",
                     label);
        break;
    case TT_FIELD_STRING:
        if (field->choices != NULL && field->choice_count > 0u) {
            char joined[256];
            join_choices(joined, sizeof joined, field);
            tt_diag_hint(diags, "write it as \"%s\": \"%s\" (one of %s)", label,
                         field->choices[0], joined);
        } else {
            tt_diag_hint(diags, "write it as \"%s\": \"text\"", label);
        }
        break;
    case TT_FIELD_BOOL:
        tt_diag_hint(diags, "write it as \"%s\": true or false", label);
        break;
    }
}

static bool check_range(const TtFieldDesc *field, const char *label, const TtJsoncValue *where,
                        size_t index, bool indexed, double value, const char *file,
                        TtDiagnostics *diags) {
    if (!field->has_range || (value >= field->min_value && value <= field->max_value)) {
        return true;
    }
    char low[TT_NUMBER_TEXT_CAPACITY];
    char high[TT_NUMBER_TEXT_CAPACITY];
    char got[TT_NUMBER_TEXT_CAPACITY];
    tt_format_double(low, sizeof low, field->min_value);
    tt_format_double(high, sizeof high, field->max_value);
    tt_format_double(got, sizeof got, value);
    const char *unit = unit_suffix(field->unit);
    if (indexed) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, where->line, where->col,
                    "'%s'[%zu] is %s; it must be from %s to %s%s%s%s", label, index, got, low,
                    high, unit[0] != '\0' ? " (" : "", unit[0] != '\0' ? unit + 1 : "",
                    unit[0] != '\0' ? ")" : "");
    } else {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, where->line, where->col,
                    "'%s' is %s; it must be from %s to %s%s%s%s", label, got, low, high,
                    unit[0] != '\0' ? " (" : "", unit[0] != '\0' ? unit + 1 : "",
                    unit[0] != '\0' ? ")" : "");
    }
    tt_diag_hint(diags, "use a value from %s to %s", low, high);
    return false;
}

static bool read_number(const TtJsoncValue *item, const char *label, size_t index,
                        const char *file, TtDiagnostics *diags, double *out) {
    if (item->kind != TT_JSONC_NUMBER) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, item->line, item->col,
                    "expected a number for '%s'[%zu], got %s", label, index,
                    tt_jsonc_kind_name(item->kind));
        return false;
    }
    double value = item->as.number.value;
    if (value > (double)FLT_MAX || value < -(double)FLT_MAX) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, item->line, item->col,
                    "'%s'[%zu] is out of range for a 32-bit float", label, index);
        tt_diag_hint(diags, "use a value between -3.4e38 and 3.4e38");
        return false;
    }
    *out = value;
    return true;
}

static float to_memory_unit(TtFieldUnit unit, double value) {
    return (float)(is_angle_unit(unit) ? value * TT_DEG_TO_RAD : value);
}

static double to_file_unit(TtFieldUnit unit, float value) {
    return is_angle_unit(unit) ? (double)value * TT_RAD_TO_DEG : (double)value;
}

static bool decode_float(const TtFieldDesc *field, const char *label, const TtJsoncValue *value,
                         void *data, const char *file, TtDiagnostics *diags) {
    if (value->kind != TT_JSONC_NUMBER) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, value->line, value->col,
                    "expected '%s' to be %s, got %s", label, type_description(field->type),
                    tt_jsonc_kind_name(value->kind));
        hint_field_form(diags, field, label);
        return false;
    }
    double number = value->as.number.value;
    if (number > (double)FLT_MAX || number < -(double)FLT_MAX) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, value->line, value->col,
                    "'%s' is out of range for a 32-bit float", label);
        return false;
    }
    if (!check_range(field, label, value, 0u, false, number, file, diags)) {
        return false;
    }
    field_floats(field, data)[0] = to_memory_unit(field->unit, number);
    return true;
}

static bool decode_array(const TtFieldDesc *field, const char *label, const TtJsoncValue *value,
                         void *data, const char *file, TtDiagnostics *diags) {
    size_t expected = field->type == TT_FIELD_VEC3 ? 3u : 4u;
    if (value->kind != TT_JSONC_ARRAY) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, value->line, value->col,
                    "expected '%s' to be %s, got %s", label, type_description(field->type),
                    tt_jsonc_kind_name(value->kind));
        hint_field_form(diags, field, label);
        return false;
    }
    size_t count = value->as.array.count;
    bool euler = field->type == TT_FIELD_QUAT && count == 3u;
    if (count != expected && !euler) {
        if (field->type == TT_FIELD_QUAT) {
            tt_diag_add(diags, TT_SEVERITY_ERROR, file, value->line, value->col,
                        "expected '%s' to have 3 numbers (Euler XYZ degrees) or 4 (quaternion "
                        "x, y, z, w), got %zu",
                        label, count);
        } else {
            tt_diag_add(diags, TT_SEVERITY_ERROR, file, value->line, value->col,
                        "expected '%s' to have %zu numbers, got %zu", label, expected, count);
        }
        hint_field_form(diags, field, label);
        return false;
    }
    double numbers[4] = {0.0, 0.0, 0.0, 0.0};
    bool ok = true;
    for (size_t i = 0; i < count; ++i) {
        const TtJsoncValue *item = &value->as.array.items[i];
        if (!read_number(item, label, i, file, diags, &numbers[i]) ||
            !check_range(field, label, item, i, true, numbers[i], file, diags)) {
            ok = false;
        }
    }
    if (!ok) {
        return false;
    }
    float *out = field_floats(field, data);
    if (field->type != TT_FIELD_QUAT) {
        for (size_t i = 0; i < count; ++i) {
            out[i] = to_memory_unit(field->unit, numbers[i]);
        }
        return true;
    }
    if (euler) {
        tt_euler_degrees_to_quat(numbers, out);
        return true;
    }
    double length =
        sqrt(numbers[0] * numbers[0] + numbers[1] * numbers[1] + numbers[2] * numbers[2] +
             numbers[3] * numbers[3]);
    if (!(length > 1e-12) || !isfinite(length)) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, value->line, value->col,
                    "quaternion '%s' has zero length", label);
        tt_diag_hint(diags, "use [0, 0, 0, 1] for no rotation");
        return false;
    }
    for (size_t i = 0; i < 4u; ++i) {
        out[i] = (float)(numbers[i] / length);
    }
    return true;
}

static bool decode_string(const TtFieldDesc *field, const char *label, const TtJsoncValue *value,
                          void *data, const char *file, TtDiagnostics *diags) {
    if (value->kind != TT_JSONC_STRING) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, value->line, value->col,
                    "expected '%s' to be %s, got %s", label, type_description(field->type),
                    tt_jsonc_kind_name(value->kind));
        hint_field_form(diags, field, label);
        return false;
    }
    size_t len = value->as.string.len;
    if (memchr(value->as.string.data, '\0', len) != NULL) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, value->line, value->col,
                    "'%s' must not contain a NUL character", label);
        return false;
    }
    if (field->choices != NULL && field->choice_count > 0u) {
        bool known = false;
        for (size_t i = 0; i < field->choice_count && !known; ++i) {
            known = name_equals(field->choices[i], value->as.string.data, len);
        }
        if (!known) {
            char joined[256];
            join_choices(joined, sizeof joined, field);
            tt_diag_add(diags, TT_SEVERITY_ERROR, file, value->line, value->col,
                        "unknown %s '%.*s'", label, (int)len, value->as.string.data);
            const char *suggestion =
                tt_closest_name(value->as.string.data, len, field->choices, field->choice_count);
            if (suggestion != NULL) {
                tt_diag_hint(diags, "did you mean '%s'? valid values: %s", suggestion, joined);
            } else {
                tt_diag_hint(diags, "valid values for '%s': %s", label, joined);
            }
            return false;
        }
    }
    if (len >= field->capacity) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, value->line, value->col,
                    "'%s' is %zu bytes long; the limit is %zu", label, len, field->capacity - 1u);
        tt_diag_hint(diags, "use a shorter string");
        return false;
    }
    char *out = field_chars(field, data);
    memset(out, 0, field->capacity);
    memcpy(out, value->as.string.data, len);
    return true;
}

static bool decode_bool(const TtFieldDesc *field, const char *label, const TtJsoncValue *value,
                        void *data, const char *file, TtDiagnostics *diags) {
    if (value->kind != TT_JSONC_BOOL) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, value->line, value->col,
                    "expected '%s' to be %s, got %s", label, type_description(field->type),
                    tt_jsonc_kind_name(value->kind));
        hint_field_form(diags, field, label);
        return false;
    }
    *field_bool(field, data) = value->as.boolean;
    return true;
}

static bool decode_labeled(const TtFieldDesc *field, const char *label, const TtJsoncValue *value,
                           void *data, const char *file, TtDiagnostics *diags) {
    switch (field->type) {
    case TT_FIELD_FLOAT:
        return decode_float(field, label, value, data, file, diags);
    case TT_FIELD_VEC3:
    case TT_FIELD_VEC4:
    case TT_FIELD_QUAT:
        return decode_array(field, label, value, data, file, diags);
    case TT_FIELD_STRING:
        return decode_string(field, label, value, data, file, diags);
    case TT_FIELD_BOOL:
        return decode_bool(field, label, value, data, file, diags);
    }
    return false;
}

bool tt_schema_decode_field(const TtFieldDesc *field, const TtJsoncValue *value, void *data,
                            const char *file, TtDiagnostics *diags) {
    return decode_labeled(field, field->name, value, data, file, diags);
}

bool tt_schema_decode_field_as(const TtFieldDesc *field, const char *label,
                               const TtJsoncValue *value, void *data, const char *file,
                               TtDiagnostics *diags) {
    return decode_labeled(field, label, value, data, file, diags);
}

bool tt_schema_decode_component(const TtComponentSchema *schema, const TtJsoncValue *value,
                                void *data, const char *file, TtDiagnostics *diags) {
    if (schema->shorthand && schema->field_count == 1u && value->kind != TT_JSONC_OBJECT) {
        return decode_labeled(&schema->fields[0], schema->name, value, data, file, diags);
    }
    if (value->kind != TT_JSONC_OBJECT) {
        const char *names[TT_SCHEMA_MAX_FIELDS];
        size_t name_count = tt_schema_field_names(schema, names, TT_SCHEMA_MAX_FIELDS);
        char joined[512];
        tt_join_names(joined, sizeof joined, names, name_count);
        tt_diag_add(diags, TT_SEVERITY_ERROR, file, value->line, value->col,
                    "expected component '%s' to be an object, got %s", schema->name,
                    tt_jsonc_kind_name(value->kind));
        tt_diag_hint(diags, "write it as \"%s\": { ... } with fields %s", schema->name, joined);
        return false;
    }
    bool ok = true;
    const TtJsoncMember *members = value->as.object.members;
    size_t member_count = value->as.object.count;
    for (size_t i = 0; i < member_count; ++i) {
        const TtJsoncMember *member = &members[i];
        const TtFieldDesc *field = tt_schema_field_find(schema, member->key, member->key_len);
        if (field == NULL) {
            ok = false;
            const char *names[TT_SCHEMA_MAX_FIELDS];
            size_t name_count = tt_schema_field_names(schema, names, TT_SCHEMA_MAX_FIELDS);
            tt_diag_add(diags, TT_SEVERITY_ERROR, file, member->key_line, member->key_col,
                        "unknown field '%.*s' in component '%s'", (int)member->key_len,
                        member->key, schema->name);
            const char *suggestion =
                tt_closest_name(member->key, member->key_len, names, name_count);
            if (suggestion != NULL) {
                tt_diag_hint(diags, "did you mean '%s'?", suggestion);
            } else {
                char joined[512];
                tt_join_names(joined, sizeof joined, names, name_count);
                tt_diag_hint(diags, "valid fields for '%s': %s", schema->name, joined);
            }
            continue;
        }
        if (!decode_labeled(field, field->name, &member->value, data, file, diags)) {
            ok = false;
        }
    }
    if (ok && schema->validate != NULL) {
        ok = schema->validate(data, value, file, diags);
    }
    return ok;
}

void tt_euler_degrees_to_quat_double(const double degrees[3], double out_xyzw[4]) {
    double sx;
    double cx;
    double sy;
    double cy;
    double sz;
    double cz;
    tt_sincos_degrees(degrees[0] * 0.5, &sx, &cx);
    tt_sincos_degrees(degrees[1] * 0.5, &sy, &cy);
    tt_sincos_degrees(degrees[2] * 0.5, &sz, &cz);
    out_xyzw[0] = sx * cy * cz - cx * sy * sz;
    out_xyzw[1] = cx * sy * cz + sx * cy * sz;
    out_xyzw[2] = cx * cy * sz - sx * sy * cz;
    out_xyzw[3] = cx * cy * cz + sx * sy * sz;
}

void tt_euler_degrees_to_quat(const double degrees[3], float out_xyzw[4]) {
    double q[4];
    tt_euler_degrees_to_quat_double(degrees, q);
    for (size_t i = 0; i < 4u; ++i) {
        out_xyzw[i] = fabs(q[i]) < TT_QUAT_NOISE ? 0.0f : (float)q[i];
    }
}

void tt_quat_to_euler_degrees(const float xyzw[4], double out_degrees[3]) {
    double x = (double)xyzw[0];
    double y = (double)xyzw[1];
    double z = (double)xyzw[2];
    double w = (double)xyzw[3];
    double n2 = x * x + y * y + z * z + w * w;
    if (!(n2 > 0.0)) {
        out_degrees[0] = 0.0;
        out_degrees[1] = 0.0;
        out_degrees[2] = 0.0;
        return;
    }
    double sin_pitch = 2.0 * (w * y - z * x) / n2;
    if (sin_pitch > 1.0) {
        sin_pitch = 1.0;
    } else if (sin_pitch < -1.0) {
        sin_pitch = -1.0;
    }
    double a = atan2(2.0 * (w * x + y * z), n2 - 2.0 * (x * x + y * y)) * TT_RAD_TO_DEG;
    double b = asin(sin_pitch) * TT_RAD_TO_DEG;
    double c = atan2(2.0 * (w * z + x * y), n2 - 2.0 * (y * y + z * z)) * TT_RAD_TO_DEG;
    double alt_a = a > 0.0 ? a - 180.0 : a + 180.0;
    double alt_b = b >= 0.0 ? 180.0 - b : -180.0 - b;
    double alt_c = c > 0.0 ? c - 180.0 : c + 180.0;
    bool use_alt = fabs(alt_a) + fabs(alt_b) + fabs(alt_c) < fabs(a) + fabs(b) + fabs(c) - 1e-6;
    out_degrees[0] = use_alt ? alt_a : a;
    out_degrees[1] = use_alt ? alt_b : b;
    out_degrees[2] = use_alt ? alt_c : c;
}

static size_t string_length(const TtFieldDesc *field, const void *data) {
    const char *text = field_chars_const(field, data);
    size_t len = 0;
    while (len < field->capacity && text[len] != '\0') {
        ++len;
    }
    return len;
}

static float file_value(const TtFieldDesc *field, const float *values, size_t index) {
    return (float)to_file_unit(field->unit, values[index]);
}

size_t tt_schema_field_float_count(const TtFieldDesc *field) {
    return field_float_count(field->type);
}

const float *tt_schema_field_floats(const TtFieldDesc *field, const void *data) {
    return field_floats_const(field, data);
}

const char *tt_schema_field_string(const TtFieldDesc *field, const void *data, size_t *out_len) {
    *out_len = string_length(field, data);
    return field_chars_const(field, data);
}

bool tt_schema_field_bool(const TtFieldDesc *field, const void *data) {
    return *field_bool_const(field, data);
}

double tt_schema_field_file_value(const TtFieldDesc *field, const void *data, size_t index) {
    return to_file_unit(field->unit, field_floats_const(field, data)[index]);
}

void tt_schema_write_field_json(FILE *out, const TtFieldDesc *field, const void *data) {
    if (field->type == TT_FIELD_STRING) {
        tt_json_write_string_n(out, field_chars_const(field, data), string_length(field, data));
        return;
    }
    if (field->type == TT_FIELD_BOOL) {
        fputs(*field_bool_const(field, data) ? "true" : "false", out);
        return;
    }
    const float *values = field_floats_const(field, data);
    size_t count = field_float_count(field->type);
    if (field->type == TT_FIELD_FLOAT) {
        tt_json_write_float(out, file_value(field, values, 0u));
        return;
    }
    fputc('[', out);
    for (size_t i = 0; i < count; ++i) {
        if (i > 0u) {
            fputc(',', out);
        }
        tt_json_write_float(out, file_value(field, values, i));
    }
    fputc(']', out);
}

void tt_schema_write_component_json(FILE *out, const TtComponentSchema *schema, const void *data) {
    if (schema->shorthand && schema->field_count == 1u) {
        tt_schema_write_field_json(out, &schema->fields[0], data);
        return;
    }
    fputc('{', out);
    for (size_t i = 0; i < schema->field_count; ++i) {
        if (i > 0u) {
            fputc(',', out);
        }
        tt_json_write_string(out, schema->fields[i].name);
        fputc(':', out);
        tt_schema_write_field_json(out, &schema->fields[i], data);
    }
    fputc('}', out);
}

void tt_schema_print_field_text(FILE *out, const TtFieldDesc *field, const void *data) {
    if (field->type == TT_FIELD_STRING) {
        tt_json_write_string_n(out, field_chars_const(field, data), string_length(field, data));
        return;
    }
    if (field->type == TT_FIELD_BOOL) {
        fputs(*field_bool_const(field, data) ? "true" : "false", out);
        return;
    }
    const float *values = field_floats_const(field, data);
    size_t count = field_float_count(field->type);
    char text[TT_NUMBER_TEXT_CAPACITY];
    if (count > 1u) {
        fputc('[', out);
    }
    for (size_t i = 0; i < count; ++i) {
        tt_format_float(text, sizeof text, file_value(field, values, i));
        fprintf(out, "%s%s", i > 0u ? ", " : "", text);
    }
    if (count > 1u) {
        fputc(']', out);
    }
    if (field->unit == TT_UNIT_DEGREES) {
        fputs(" deg", out);
    } else if (field->unit == TT_UNIT_DEGREES_PER_SECOND) {
        fputs(" deg/s", out);
    }
    if (field->type == TT_FIELD_QUAT) {
        double euler[3];
        tt_quat_to_euler_degrees(values, euler);
        fputs("  (euler xyz ", out);
        for (size_t i = 0; i < 3u; ++i) {
            tt_format_rounded(text, sizeof text, euler[i], TT_EULER_DISPLAY_STEP);
            fprintf(out, "%s%s", i > 0u ? ", " : "", text);
        }
        fputs(" deg)", out);
    }
}
