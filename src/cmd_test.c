#include "cli_util.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "detmath.h"
#include "diag.h"
#include "fs.h"
#include "gpu.h"
#include "headless.h"
#include "image_diff.h"
#include "json_out.h"
#include "offscreen.h"
#include "platform.h"
#include "png.h"
#include "render_scene.h"
#include "schema.h"
#include "style.h"
#include "test_file.h"
#include "world_state.h"

#define DEFAULT_TEST_DIR "tests"
#define DIFF_DIR "build/test-diffs"
#define SLUG_CAPACITY 64u
#define SHOT_ERROR_CAPACITY 1024u
#define RADIANS_TO_DEGREES (180.0 / 3.14159265358979323846)
#define EULER_DISPLAY_STEP 1e-6
#define FLOAT_DIGITS 9

typedef struct Text {
    char *data;
    size_t len;
    size_t cap;
    bool out_of_memory;
} Text;

typedef struct Failure {
    uint32_t line;
    uint32_t col;
    char *message;
    char *hint;
    char *expected;
    char *actual;
} Failure;

typedef enum ShotStatus {
    SHOT_SKIPPED,
    SHOT_PASSED,
    SHOT_FAILED,
    SHOT_WRITTEN
} ShotStatus;

typedef struct ShotReport {
    uint32_t line;
    uint32_t col;
    char *golden;
    char *camera;
    uint32_t width;
    uint32_t height;
    double threshold;
    double max_diff_ratio;
    ShotStatus status;
    bool compared;
    TtImageDiffStats stats;
    char *actual;
    char *diff;
    bool actual_written;
    bool diff_written;
} ShotReport;

typedef struct TestResult {
    char *file;
    char *name;
    Failure *failures;
    size_t failure_count;
    size_t failure_capacity;
    ShotReport *shots;
    size_t shot_count;
    size_t shot_capacity;
    size_t checks;
} TestResult;

typedef struct TestOptions {
    bool visual;
    bool update;
    const char *style;
} TestOptions;

typedef struct VisualContext {
    bool tried;
    bool ready;
    char error[SHOT_ERROR_CAPACITY];
#if !defined(TATTIE_PLATFORM_WEB)
    TtGpu gpu;
    TtSceneRenderer renderer;
#endif
} VisualContext;

typedef struct ShotCounts {
    size_t total;
    size_t passed;
    size_t failed;
    size_t skipped;
    size_t written;
} ShotCounts;

typedef struct Results {
    TestResult *items;
    size_t count;
    size_t capacity;
    bool out_of_memory;
} Results;

static void text_putn(Text *text, const char *s, size_t n) {
    if (text->out_of_memory) {
        return;
    }
    if (text->len + n + 1u > text->cap) {
        size_t next = text->cap == 0u ? 64u : text->cap;
        while (next < text->len + n + 1u) {
            next *= 2u;
        }
        char *grown = realloc(text->data, next);
        if (grown == NULL) {
            text->out_of_memory = true;
            return;
        }
        text->data = grown;
        text->cap = next;
    }
    memcpy(text->data + text->len, s, n);
    text->len += n;
    text->data[text->len] = '\0';
}

static void text_puts(Text *text, const char *s) {
    text_putn(text, s, strlen(s));
}

static void text_printf(Text *text, const char *fmt, ...) TT_PRINTF(2, 3);

static void text_printf(Text *text, const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int written = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (written < 0) {
        text->out_of_memory = true;
        return;
    }
    text_putn(text, buf, (size_t)written < sizeof buf ? (size_t)written : sizeof buf - 1u);
}

static char *text_take(Text *text) {
    if (text->out_of_memory) {
        free(text->data);
        return NULL;
    }
    if (text->data == NULL) {
        text_putn(text, "", 0u);
    }
    return text->data;
}

static void text_json_string(Text *text, const char *s, size_t len) {
    text_putn(text, "\"", 1u);
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\') {
            char escaped[2] = {'\\', (char)c};
            text_putn(text, escaped, 2u);
        } else if (c < 0x20u || c == 0x7fu) {
            text_printf(text, "\\u%04x", (unsigned int)c);
        } else {
            text_putn(text, (const char *)&s[i], 1u);
        }
    }
    text_putn(text, "\"", 1u);
}

static void text_double(Text *text, double value) {
    char buf[TT_NUMBER_TEXT_CAPACITY];
    tt_format_double(buf, sizeof buf, value);
    text_puts(text, isfinite(value) ? buf : "null");
}

static void text_float(Text *text, float value) {
    char buf[TT_NUMBER_TEXT_CAPACITY];
    tt_format_float(buf, sizeof buf, value);
    text_puts(text, isfinite(value) ? buf : "null");
}

static void text_jsonc_value(Text *text, const TtJsoncValue *value) {
    switch (value->kind) {
    case TT_JSONC_NULL:
        text_puts(text, "null");
        break;
    case TT_JSONC_BOOL:
        text_puts(text, value->as.boolean ? "true" : "false");
        break;
    case TT_JSONC_NUMBER:
        text_double(text, value->as.number.value);
        break;
    case TT_JSONC_STRING:
        text_json_string(text, value->as.string.data, value->as.string.len);
        break;
    case TT_JSONC_ARRAY:
        text_puts(text, "[");
        for (size_t i = 0; i < value->as.array.count; ++i) {
            text_puts(text, i > 0u ? "," : "");
            text_jsonc_value(text, &value->as.array.items[i]);
        }
        text_puts(text, "]");
        break;
    case TT_JSONC_OBJECT:
        text_puts(text, "{");
        for (size_t i = 0; i < value->as.object.count; ++i) {
            const TtJsoncMember *member = &value->as.object.members[i];
            text_puts(text, i > 0u ? "," : "");
            text_json_string(text, member->key, member->key_len);
            text_puts(text, ":");
            text_jsonc_value(text, &member->value);
        }
        text_puts(text, "}");
        break;
    }
}

static char *jsonc_value_json(const TtJsoncValue *value) {
    Text text = {0};
    text_jsonc_value(&text, value);
    return text_take(&text);
}

static char *copy_text(const char *s) {
    if (s == NULL) {
        return NULL;
    }
    Text text = {0};
    text_puts(&text, s);
    return text_take(&text);
}

static char *format_text(const char *fmt, ...) TT_PRINTF(1, 2);

static char *format_text(const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    return copy_text(buf);
}

static TestResult *push_result(Results *results, const char *file, const char *name) {
    if (results->count == results->capacity) {
        size_t next = results->capacity == 0u ? 16u : results->capacity * 2u;
        TestResult *grown = realloc(results->items, next * sizeof *grown);
        if (grown == NULL) {
            results->out_of_memory = true;
            return NULL;
        }
        results->items = grown;
        results->capacity = next;
    }
    TestResult *result = &results->items[results->count++];
    memset(result, 0, sizeof *result);
    result->file = copy_text(file);
    result->name = copy_text(name);
    if (result->file == NULL || (name != NULL && result->name == NULL)) {
        results->out_of_memory = true;
    }
    return result;
}

static void add_failure(Results *results, TestResult *result, uint32_t line, uint32_t col,
                        char *message, char *hint, char *expected, char *actual) {
    if (result->failure_count == result->failure_capacity) {
        size_t next = result->failure_capacity == 0u ? 4u : result->failure_capacity * 2u;
        Failure *grown = realloc(result->failures, next * sizeof *grown);
        if (grown == NULL) {
            results->out_of_memory = true;
            free(message);
            free(hint);
            free(expected);
            free(actual);
            return;
        }
        result->failures = grown;
        result->failure_capacity = next;
    }
    if (message == NULL) {
        results->out_of_memory = true;
    }
    Failure *failure = &result->failures[result->failure_count++];
    failure->line = line;
    failure->col = col;
    failure->message = message;
    failure->hint = hint;
    failure->expected = expected;
    failure->actual = actual;
}

static void add_diagnostics(Results *results, TestResult *result, const TtDiagnostics *diags) {
    for (size_t i = 0; i < diags->count; ++i) {
        const TtDiagnostic *diag = &diags->items[i];
        if (diag->severity != TT_SEVERITY_ERROR) {
            continue;
        }
        add_failure(results, result, diag->line, diag->col, copy_text(diag->message),
                    copy_text(diag->hint), NULL, NULL);
    }
}

static void free_results(Results *results) {
    for (size_t i = 0; i < results->count; ++i) {
        TestResult *result = &results->items[i];
        for (size_t f = 0; f < result->failure_count; ++f) {
            free(result->failures[f].message);
            free(result->failures[f].hint);
            free(result->failures[f].expected);
            free(result->failures[f].actual);
        }
        free(result->failures);
        for (size_t k = 0; k < result->shot_count; ++k) {
            free(result->shots[k].golden);
            free(result->shots[k].camera);
            free(result->shots[k].actual);
            free(result->shots[k].diff);
        }
        free(result->shots);
        free(result->file);
        free(result->name);
    }
    free(results->items);
}

static const char *unit_suffix(TtFieldUnit unit) {
    switch (unit) {
    case TT_UNIT_DEGREES:
        return " degrees";
    case TT_UNIT_DEGREES_PER_SECOND:
        return " deg/s";
    case TT_UNIT_NONE:
        return "";
    }
    return "";
}

static void quat_multiply(const double a[4], const double b[4], double out[4]) {
    out[0] = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    out[1] = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    out[2] = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
    out[3] = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
}

static bool rotation_within(const float expected[4], const float actual[4], double tolerance,
                            double *out_degrees) {
    double inverse[4] = {-(double)expected[0], -(double)expected[1], -(double)expected[2],
                         (double)expected[3]};
    double current[4] = {(double)actual[0], (double)actual[1], (double)actual[2],
                         (double)actual[3]};
    double delta[4];
    quat_multiply(inverse, current, delta);
    double axis = sqrt(delta[0] * delta[0] + delta[1] * delta[1] + delta[2] * delta[2]);
    double scalar = fabs(delta[3]);
    *out_degrees = 2.0 * atan2(axis, scalar) * RADIANS_TO_DEGREES;
    if (isnan(axis) || isnan(scalar)) {
        return false;
    }
    if (tolerance >= 180.0) {
        return true;
    }
    double sine;
    double cosine;
    tt_sincos_degrees(tolerance * 0.5, &sine, &cosine);
    return axis * cosine <= scalar * sine;
}

static char *euler_json(const float rotation[4]) {
    double euler[3];
    tt_quat_to_euler_degrees(rotation, euler);
    Text text = {0};
    text_puts(&text, "[");
    for (size_t i = 0; i < 3u; ++i) {
        double rounded = round(euler[i] / EULER_DISPLAY_STEP) * EULER_DISPLAY_STEP;
        text_puts(&text, i > 0u ? "," : "");
        text_printf(&text, "%.*g", FLOAT_DIGITS, rounded == 0.0 ? 0.0 : rounded);
    }
    text_puts(&text, "]");
    return text_take(&text);
}

static char *field_json(const TtFieldDesc *field, const void *data) {
    Text text = {0};
    if (field->type == TT_FIELD_STRING) {
        size_t len = 0u;
        const char *s = tt_schema_field_string(field, data, &len);
        text_json_string(&text, s, len);
        return text_take(&text);
    }
    if (field->type == TT_FIELD_BOOL) {
        text_puts(&text, tt_schema_field_bool(field, data) ? "true" : "false");
        return text_take(&text);
    }
    size_t count = tt_schema_field_float_count(field);
    text_puts(&text, count > 1u ? "[" : "");
    for (size_t i = 0; i < count; ++i) {
        text_puts(&text, i > 0u ? "," : "");
        text_float(&text, (float)tt_schema_field_file_value(field, data, i));
    }
    text_puts(&text, count > 1u ? "]" : "");
    return text_take(&text);
}

static void fail_expectation(Results *results, TestResult *result, const TtExpectation *e,
                             char *message, char *hint, char *actual) {
    add_failure(results, result, e->line, e->col, message, hint, jsonc_value_json(e->expected),
                actual);
}

static void check_field_value(Results *results, TestResult *result, const TtExpectation *e,
                              const void *data) {
    const TtFieldDesc *field = e->field;
    void *expected = malloc(e->schema->size);
    if (expected == NULL) {
        results->out_of_memory = true;
        return;
    }
    tt_schema_init_defaults(e->schema, expected);
    TtDiagnostics ignored;
    tt_diag_init(&ignored);
    bool decoded = tt_schema_decode_field_as(field, e->label, e->expected, expected, "", &ignored);
    tt_diag_free(&ignored);
    char tolerance[TT_NUMBER_TEXT_CAPACITY];
    tt_format_double(tolerance, sizeof tolerance, e->tolerance);
    if (!decoded) {
        fail_expectation(results, result, e, format_text("invalid expected value for '%s'", e->label),
                         NULL, NULL);
    } else if (field->type == TT_FIELD_STRING) {
        size_t want_len = 0u;
        size_t have_len = 0u;
        const char *want = tt_schema_field_string(field, expected, &want_len);
        const char *have = tt_schema_field_string(field, data, &have_len);
        if (want_len != have_len || memcmp(want, have, want_len) != 0) {
            fail_expectation(results, result, e,
                             format_text("'%.*s' %s differs", (int)e->entity_len, e->entity,
                                         e->label),
                             NULL, field_json(field, data));
        }
    } else if (field->type == TT_FIELD_BOOL) {
        bool want = tt_schema_field_bool(field, expected);
        bool have = tt_schema_field_bool(field, data);
        if (want != have) {
            fail_expectation(results, result, e,
                             format_text("'%.*s' %s differs", (int)e->entity_len, e->entity,
                                         e->label),
                             NULL, field_json(field, data));
        }
    } else if (field->type == TT_FIELD_QUAT) {
        double degrees = 0.0;
        const float *want = tt_schema_field_floats(field, expected);
        const float *have = tt_schema_field_floats(field, data);
        if (!rotation_within(want, have, e->tolerance, &degrees)) {
            bool euler = e->expected->as.array.count == 3u;
            fail_expectation(results, result, e,
                             format_text("'%.*s' %s is off by %.3g degrees (tolerance %s degrees)",
                                         (int)e->entity_len, e->entity, e->label, degrees,
                                         tolerance),
                             NULL, euler ? euler_json(have) : field_json(field, data));
        }
    } else {
        size_t count = tt_schema_field_float_count(field);
        double worst = 0.0;
        bool within = true;
        for (size_t i = 0; i < count; ++i) {
            double diff = fabs(tt_schema_field_file_value(field, data, i) -
                               tt_schema_field_file_value(field, expected, i));
            within = within && diff <= e->tolerance;
            worst = diff > worst || isnan(diff) ? diff : worst;
        }
        if (!within) {
            const char *unit = unit_suffix(field->unit);
            fail_expectation(results, result, e,
                             format_text("'%.*s' %s is off by %.3g%s (tolerance %s%s)",
                                         (int)e->entity_len, e->entity, e->label, worst, unit,
                                         tolerance, unit),
                             NULL, field_json(field, data));
        }
    }
    free(expected);
}

static void check_entity(Results *results, TestResult *result, TtWorld *world,
                         const TtExpectation *e) {
    size_t matches = 0u;
    TtEntity entity = tt_world_find_named(world, e->entity, e->entity_len, &matches);
    if (e->kind == TT_EXPECT_ALIVE) {
        if (e->alive && matches == 0u) {
            fail_expectation(results, result, e,
                             format_text("no live entity is named '%.*s'", (int)e->entity_len,
                                         e->entity),
                             NULL, copy_text("false"));
        } else if (!e->alive && matches > 0u) {
            fail_expectation(results, result, e,
                             format_text("'%.*s' is still alive", (int)e->entity_len, e->entity),
                             NULL, copy_text("true"));
        }
        return;
    }
    if (matches == 0u) {
        fail_expectation(results, result, e,
                         format_text("no live entity is named '%.*s'", (int)e->entity_len,
                                     e->entity),
                         copy_text("check the name; expect \"alive\": false if it should be gone"),
                         copy_text("null"));
        return;
    }
    if (matches > 1u) {
        fail_expectation(results, result, e,
                         format_text("%zu live entities are named '%.*s'", matches,
                                     (int)e->entity_len, e->entity),
                         copy_text("field checks need exactly one entity with the name"),
                         copy_text("null"));
        return;
    }
    TtComponentId id = tt_component_find(world, e->schema->name);
    const void *data = id != TT_COMPONENT_INVALID ? tt_component_get(world, entity, id) : NULL;
    if (data == NULL) {
        fail_expectation(results, result, e,
                         format_text("'%.*s' has no '%s' component", (int)e->entity_len,
                                     e->entity, e->schema->name),
                         NULL, copy_text("null"));
        return;
    }
    check_field_value(results, result, e, data);
}

static void check_world(Results *results, TestResult *result, TtHeadless *run,
                        const TtExpectation *e) {
    if (e->kind == TT_EXPECT_ENTITY_COUNT) {
        uint32_t count = tt_world_entity_count(run->world);
        if ((uint64_t)count != e->entity_count) {
            fail_expectation(results, result, e,
                             format_text("expected %llu live entities, found %u",
                                         (unsigned long long)e->entity_count, (unsigned int)count),
                             NULL, format_text("%u", (unsigned int)count));
        }
        return;
    }
    char hash[TT_HASH_TEXT_CAPACITY];
    tt_format_hash(hash, sizeof hash, tt_world_state_hash(run->world, &run->sim));
    if (strcmp(hash, e->hash) != 0) {
        fail_expectation(results, result, e, copy_text("world hash differs"),
                         copy_text("if the change in behaviour is intended, update \"hash\" to the "
                                   "actual value"),
                         format_text("\"%s\"", hash));
    }
}

static ShotReport *push_shot(Results *results, TestResult *result, const TtExpectation *e) {
    if (result->shot_count == result->shot_capacity) {
        size_t next = result->shot_capacity == 0u ? 2u : result->shot_capacity * 2u;
        ShotReport *grown = realloc(result->shots, next * sizeof *grown);
        if (grown == NULL) {
            results->out_of_memory = true;
            return NULL;
        }
        result->shots = grown;
        result->shot_capacity = next;
    }
    ShotReport *shot = &result->shots[result->shot_count++];
    memset(shot, 0, sizeof *shot);
    shot->line = e->line;
    shot->col = e->col;
    shot->golden = copy_text(e->golden_path);
    shot->camera = copy_text(e->camera);
    shot->width = e->width;
    shot->height = e->height;
    shot->threshold = e->threshold;
    shot->max_diff_ratio = e->max_diff_ratio;
    shot->status = SHOT_SKIPPED;
    if (shot->golden == NULL || (e->camera != NULL && shot->camera == NULL)) {
        results->out_of_memory = true;
    }
    return shot;
}

static bool resolve_shot_camera(Results *results, TestResult *result, ShotReport *shot,
                                TtHeadless *run, const TtTestCase *test_case,
                                const TtExpectation *e, TtEntity *camera) {
    TtCameraLookup lookup = tt_scene_camera_lookup(run->world, &run->scene, e->camera, camera);
    if (lookup == TT_CAMERA_FOUND) {
        return true;
    }
    char names[512];
    tt_scene_camera_names(run->world, &run->scene, names, sizeof names);
    unsigned long long frames = (unsigned long long)test_case->frames;
    char *message = NULL;
    if (lookup == TT_CAMERA_NONE_IN_SCENE) {
        message = format_text("no live camera to shoot from after %llu frames", frames);
    } else if (lookup == TT_CAMERA_UNKNOWN_NAME) {
        message = format_text("no entity named '%s' to shoot from", e->camera);
    } else {
        message = format_text("'%s' is not a live camera after %llu frames", e->camera, frames);
    }
    shot->status = SHOT_FAILED;
    add_failure(results, result, e->camera != NULL ? e->camera_line : e->line,
                e->camera != NULL ? e->camera_col : e->col, message,
                names[0] != '\0' ? format_text("camera entities: %s", names)
                                 : copy_text("add \"camera\": { \"fov\": 60 } to an entity"),
                NULL, NULL);
    return false;
}

#if !defined(TATTIE_PLATFORM_WEB)

static char *json_string_text(const char *s) {
    Text text = {0};
    text_json_string(&text, s, strlen(s));
    return text_take(&text);
}

static void fail_shot(Results *results, TestResult *result, ShotReport *shot, char *message,
                      char *hint) {
    shot->status = SHOT_FAILED;
    add_failure(results, result, shot->line, shot->col, message, hint,
                json_string_text(shot->golden),
                shot->actual_written ? json_string_text(shot->actual) : NULL);
}

static void slug_append(char *out, size_t *len, const char *text, size_t text_len) {
    bool dash = *len > 0u;
    for (size_t i = 0; i < text_len && *len + 1u < SLUG_CAPACITY; ++i) {
        unsigned char c = (unsigned char)text[i];
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
            if (dash && *len > 0u && *len + 2u < SLUG_CAPACITY) {
                out[(*len)++] = '-';
            }
            dash = false;
            out[(*len)++] = (char)c;
        } else if (c >= 'A' && c <= 'Z') {
            if (dash && *len > 0u && *len + 2u < SLUG_CAPACITY) {
                out[(*len)++] = '-';
            }
            dash = false;
            out[(*len)++] = (char)(c - 'A' + 'a');
        } else {
            dash = true;
        }
    }
    out[*len] = '\0';
}

static void file_stem(const char *path, char *out) {
    const char *base = path;
    for (const char *p = path; *p != '\0'; ++p) {
        if (*p == '/' || *p == '\\') {
            base = p + 1;
        }
    }
    size_t len = strlen(base);
    size_t ext = sizeof TT_TEST_EXTENSION - 1u;
    if (len > ext && strcmp(base + len - ext, TT_TEST_EXTENSION) == 0) {
        len -= ext;
    }
    size_t used = 0u;
    slug_append(out, &used, base, len);
    if (used == 0u) {
        snprintf(out, SLUG_CAPACITY, "test");
    }
}

static char *diff_output_path(const char *test_path, const TtTestCase *test_case,
                              size_t shot_index, const char *suffix) {
    char stem[SLUG_CAPACITY];
    char slug[SLUG_CAPACITY];
    file_stem(test_path, stem);
    size_t used = 0u;
    slug_append(slug, &used, test_case->name, strlen(test_case->name));
    if (used == 0u) {
        snprintf(slug, sizeof slug, "case");
    }
    if (test_case->shot_count > 1u) {
        return format_text("%s/%s/%s-%zu-%s.png", DIFF_DIR, stem, slug, shot_index + 1u, suffix);
    }
    return format_text("%s/%s/%s-%s.png", DIFF_DIR, stem, slug, suffix);
}

static bool make_parent_dirs(const char *path, char *err, size_t err_size) {
    const char *slash = NULL;
    for (const char *p = path; *p != '\0'; ++p) {
        if (*p == '/' || *p == '\\') {
            slash = p;
        }
    }
    if (slash == NULL || slash == path) {
        return true;
    }
    char *dir = format_text("%.*s", (int)(slash - path), path);
    if (dir == NULL) {
        snprintf(err, err_size, "out of memory");
        return false;
    }
    bool ok = tt_platform_make_dirs(dir, err, err_size);
    free(dir);
    return ok;
}

static bool write_png(const char *path, const unsigned char *rgba, uint32_t width,
                      uint32_t height, char *err, size_t err_size) {
    char reason[512];
    if (!make_parent_dirs(path, reason, sizeof reason) ||
        !tt_png_write_rgb(path, rgba, width, height, reason, sizeof reason)) {
        snprintf(err, err_size, "cannot write '%s': %s", path, reason);
        return false;
    }
    return true;
}

static bool visual_ready(VisualContext *ctx) {
    if (ctx->tried) {
        return ctx->ready;
    }
    ctx->tried = true;
    if (!tt_gpu_create_instance(&ctx->gpu) || !tt_gpu_init_blocking(&ctx->gpu, NULL)) {
        snprintf(ctx->error, sizeof ctx->error, "%s", ctx->gpu.error);
        tt_gpu_shutdown(&ctx->gpu);
        return false;
    }
    if (!tt_scene_renderer_init(&ctx->renderer, ctx->gpu.device, ctx->gpu.queue,
                                TT_OFFSCREEN_FORMAT, ctx->error, sizeof ctx->error)) {
        tt_gpu_shutdown(&ctx->gpu);
        return false;
    }
    ctx->ready = true;
    return true;
}

static void visual_release(VisualContext *ctx) {
    if (ctx->ready) {
        tt_scene_renderer_release(&ctx->renderer);
        tt_gpu_shutdown(&ctx->gpu);
        ctx->ready = false;
    }
}

static void remove_stale(ShotReport *shot) {
    (void)remove(shot->actual);
    (void)remove(shot->diff);
}

static void write_golden(Results *results, TestResult *result, ShotReport *shot,
                         const TtImage *image) {
    char err[SHOT_ERROR_CAPACITY];
    if (!write_png(shot->golden, image->rgba, image->width, image->height, err, sizeof err)) {
        fail_shot(results, result, shot, copy_text(err), NULL);
        return;
    }
    shot->status = SHOT_WRITTEN;
    remove_stale(shot);
}

static void write_actual(Results *results, TestResult *result, ShotReport *shot,
                         const TtImage *image) {
    char err[SHOT_ERROR_CAPACITY];
    if (!write_png(shot->actual, image->rgba, image->width, image->height, err, sizeof err)) {
        add_failure(results, result, shot->line, shot->col, copy_text(err), NULL, NULL, NULL);
        return;
    }
    shot->actual_written = true;
}

static void compare_shot(Results *results, TestResult *result, ShotReport *shot,
                         const char *test_path, const TtImage *image, const TestOptions *options) {
    unsigned char *golden = NULL;
    uint32_t width = 0u;
    uint32_t height = 0u;
    char reason[512];
    if (tt_fs_path_kind(shot->golden) != TT_PATH_FILE) {
        if (options->update) {
            write_golden(results, result, shot, image);
            return;
        }
        write_actual(results, result, shot, image);
        fail_shot(results, result, shot,
                  format_text("golden image '%s' does not exist", shot->golden),
                  format_text("Read %s; if it looks right, record it with 'tattie test --visual "
                              "--update %s'",
                              shot->actual, test_path));
        return;
    }
    if (!tt_png_read_rgba(shot->golden, &golden, &width, &height, reason, sizeof reason)) {
        if (options->update) {
            write_golden(results, result, shot, image);
            return;
        }
        write_actual(results, result, shot, image);
        fail_shot(results, result, shot,
                  format_text("cannot read golden image '%s': %s", shot->golden, reason),
                  format_text("re-record it with 'tattie test --visual --update %s'", test_path));
        return;
    }
    if (width != image->width || height != image->height) {
        free(golden);
        if (options->update) {
            write_golden(results, result, shot, image);
            return;
        }
        write_actual(results, result, shot, image);
        fail_shot(results, result, shot,
                  format_text("golden image '%s' is %ux%u but the shot is %ux%u", shot->golden,
                              (unsigned int)width, (unsigned int)height,
                              (unsigned int)image->width, (unsigned int)image->height),
                  format_text("set \"size\": [%u, %u] to match the golden, or re-record it with "
                              "'tattie test --visual --update %s'",
                              (unsigned int)width, (unsigned int)height, test_path));
        return;
    }
    size_t bytes = (size_t)width * height * 4u;
    unsigned char *diff = malloc(bytes);
    if (diff == NULL) {
        free(golden);
        results->out_of_memory = true;
        return;
    }
    tt_image_diff(golden, image->rgba, width, height, shot->threshold, diff, &shot->stats);
    shot->compared = true;
    free(golden);
    if (shot->stats.ratio <= shot->max_diff_ratio) {
        shot->status = SHOT_PASSED;
        remove_stale(shot);
    } else if (options->update) {
        write_golden(results, result, shot, image);
    } else {
        char err[SHOT_ERROR_CAPACITY];
        write_actual(results, result, shot, image);
        if (!write_png(shot->diff, diff, width, height, err, sizeof err)) {
            add_failure(results, result, shot->line, shot->col, copy_text(err), NULL, NULL, NULL);
        } else {
            shot->diff_written = true;
        }
        char ratio[TT_NUMBER_TEXT_CAPACITY];
        char limit[TT_NUMBER_TEXT_CAPACITY];
        char delta[TT_NUMBER_TEXT_CAPACITY];
        char threshold[TT_NUMBER_TEXT_CAPACITY];
        tt_format_rounded(ratio, sizeof ratio, shot->stats.ratio * 100.0, 1e-3);
        tt_format_rounded(limit, sizeof limit, shot->max_diff_ratio * 100.0, 1e-4);
        tt_format_rounded(delta, sizeof delta, shot->stats.max_delta, 1e-3);
        tt_format_double(threshold, sizeof threshold, shot->threshold);
        fail_shot(results, result, shot,
                  format_text("shot differs from golden '%s': %llu of %llu pixels changed (%s%%, "
                              "max_diff_ratio allows %s%%), largest change %s (threshold %s)",
                              shot->golden, (unsigned long long)shot->stats.differing,
                              (unsigned long long)shot->stats.pixels, ratio, limit, delta,
                              threshold),
                  format_text("Read %s (red = changed pixels, yellow = excused 1px edge shifts, "
                              "grey = golden) and %s; if the new look is intended, re-record "
                              "with 'tattie test --visual --update %s'",
                              shot->diff, shot->actual, test_path));
    }
    free(diff);
}

static void run_shot(Results *results, TestResult *result, ShotReport *shot,
                     const char *test_path, const TtTestFile *file, const TtTestCase *test_case,
                     size_t shot_index, const TtExpectation *e, TtHeadless *run, VisualContext *ctx,
                     const TestOptions *options) {
    shot->actual = diff_output_path(test_path, test_case, shot_index, "actual");
    shot->diff = diff_output_path(test_path, test_case, shot_index, "diff");
    if (shot->actual == NULL || shot->diff == NULL) {
        results->out_of_memory = true;
        return;
    }
    TtEntity camera = TT_ENTITY_NULL;
    if (!resolve_shot_camera(results, result, shot, run, test_case, e, &camera)) {
        return;
    }
    if (!visual_ready(ctx)) {
        fail_shot(results, result, shot, format_text("cannot render the shot: %s", ctx->error),
                  copy_text("visual tests need a GPU adapter; 'tattie gpu-info' shows what "
                            "Dawn can see"));
        return;
    }
    char err[SHOT_ERROR_CAPACITY];
    tt_scene_renderer_set_base_path(&ctx->renderer, file->scene_path);
    if (!tt_scene_renderer_sync_scene(&ctx->renderer, &run->scene, err, sizeof err)) {
        fail_shot(results, result, shot, format_text("cannot upload procedural meshes: %s", err),
                  NULL);
        return;
    }
    const char *style_path = options->style != NULL
                                 ? options->style
                                 : (e->style_path != NULL
                                        ? e->style_path
                                        : (file->style_path != NULL ? file->style_path
                                                                    : run->scene.style_path));
    if (style_path != NULL) {
        TtStyle style;
        TtDiagnostics style_diags;
        tt_diag_init(&style_diags);
        if (!tt_style_load_file(style_path, &style, &style_diags)) {
            const char *msg = style_diags.count > 0u ? style_diags.items[0].message : "invalid style";
            fail_shot(results, result, shot,
                      format_text("cannot load style '%s': %s", style_path, msg), NULL);
            tt_diag_free(&style_diags);
            return;
        }
        tt_diag_free(&style_diags);
        if (!tt_scene_renderer_set_style(&ctx->renderer, &style, err, sizeof err)) {
            fail_shot(results, result, shot, format_text("cannot apply style: %s", err), NULL);
            return;
        }
    } else {
        tt_scene_renderer_clear_style(&ctx->renderer);
    }
    TtImage image;
    if (!tt_offscreen_render(&ctx->gpu, &ctx->renderer, run->world, camera, e->width, e->height,
                             &image, err, sizeof err)) {
        fail_shot(results, result, shot, format_text("cannot render the shot: %s", err), NULL);
        return;
    }
    compare_shot(results, result, shot, test_path, &image, options);
    tt_image_free(&image);
}

#endif

static void check_shot(Results *results, TestResult *result, const char *test_path,
                       const TtTestFile *file, const TtTestCase *test_case, size_t shot_index,
                       const TtExpectation *e, TtHeadless *run, VisualContext *ctx,
                       const TestOptions *options) {
    ShotReport *shot = push_shot(results, result, e);
    if (shot == NULL || results->out_of_memory) {
        return;
    }
    if (!options->visual) {
        TtEntity camera = TT_ENTITY_NULL;
        (void)resolve_shot_camera(results, result, shot, run, test_case, e, &camera);
        return;
    }
#if !defined(TATTIE_PLATFORM_WEB)
    run_shot(results, result, shot, test_path, file, test_case, shot_index, e, run, ctx, options);
#else
    (void)test_path;
    (void)file;
    (void)shot_index;
    (void)ctx;
#endif
}

static void run_case(Results *results, const char *path, const TtTestFile *file,
                     const TtTestCase *test_case, VisualContext *ctx, const TestOptions *options) {
    TestResult *result = push_result(results, path, test_case->name);
    if (result == NULL) {
        return;
    }
    TtDiagnostics diags;
    tt_diag_init(&diags);
    TtHeadless run;
    TtHeadlessStatus status =
        tt_headless_start(&run, file->scene_path, test_case->seed, test_case->hz, &diags);
    if (status == TT_HEADLESS_SCENE_ERROR) {
        TtDiagnostics scene_diags;
        tt_diag_init(&scene_diags);
        (void)tt_test_file_check_scene(path, file, &scene_diags);
        add_diagnostics(results, result, &scene_diags);
        tt_diag_free(&scene_diags);
    } else if (status != TT_HEADLESS_OK) {
        add_failure(results, result, test_case->line, test_case->col,
                    copy_text("failed to set up the simulation"), NULL, NULL, NULL);
    } else {
        tt_headless_step(&run, test_case->frames);
        size_t shot_index = 0u;
        for (size_t i = 0; i < test_case->expectation_count; ++i) {
            const TtExpectation *e = &test_case->expectations[i];
            if (e->kind == TT_EXPECT_SHOT) {
                check_shot(results, result, path, file, test_case, shot_index++, e, &run, ctx,
                           options);
                continue;
            }
            result->checks += 1u;
            if (e->kind == TT_EXPECT_FIELD || e->kind == TT_EXPECT_ALIVE) {
                check_entity(results, result, run.world, e);
            } else {
                check_world(results, result, &run, e);
            }
        }
    }
    tt_headless_free(&run);
    tt_diag_free(&diags);
}

static void run_file(Results *results, const char *path, VisualContext *ctx,
                     const TestOptions *options) {
    TtDiagnostics diags;
    tt_diag_init(&diags);
    TtTestFile file;
    if (!tt_test_file_load(path, &file, &diags)) {
        TestResult *result = push_result(results, path, NULL);
        if (result != NULL) {
            add_diagnostics(results, result, &diags);
        }
    } else {
        for (size_t i = 0; i < file.case_count; ++i) {
            run_case(results, path, &file, &file.cases[i], ctx, options);
        }
    }
    if (diags.out_of_memory) {
        results->out_of_memory = true;
    }
    tt_test_file_free(&file);
    tt_diag_free(&diags);
}

static void print_spaced(FILE *out, const char *json) {
    bool in_string = false;
    for (const char *p = json; *p != '\0'; ++p) {
        fputc(*p, out);
        if (in_string) {
            if (*p == '\\' && p[1] != '\0') {
                fputc(*++p, out);
            } else if (*p == '"') {
                in_string = false;
            }
        } else if (*p == '"') {
            in_string = true;
        } else if (*p == ',') {
            fputc(' ', out);
        }
    }
}

static void write_optional_json(FILE *out, const char *json) {
    fputs(json != NULL ? json : "null", out);
}

static bool result_skipped(const TestResult *result) {
    if (result->failure_count > 0u || result->checks > 0u || result->shot_count == 0u) {
        return false;
    }
    for (size_t i = 0; i < result->shot_count; ++i) {
        if (result->shots[i].status != SHOT_SKIPPED) {
            return false;
        }
    }
    return true;
}

static ShotCounts count_shots(const Results *results) {
    ShotCounts counts;
    memset(&counts, 0, sizeof counts);
    for (size_t i = 0; i < results->count; ++i) {
        const TestResult *result = &results->items[i];
        for (size_t k = 0; k < result->shot_count; ++k) {
            counts.total += 1u;
            switch (result->shots[k].status) {
            case SHOT_SKIPPED:
                counts.skipped += 1u;
                break;
            case SHOT_PASSED:
                counts.passed += 1u;
                break;
            case SHOT_FAILED:
                counts.failed += 1u;
                break;
            case SHOT_WRITTEN:
                counts.written += 1u;
                break;
            }
        }
    }
    return counts;
}

static const char *shot_status_name(ShotStatus status) {
    switch (status) {
    case SHOT_SKIPPED:
        return "skipped";
    case SHOT_PASSED:
        return "passed";
    case SHOT_FAILED:
        return "failed";
    case SHOT_WRITTEN:
        return "written";
    }
    return "skipped";
}

static void write_rounded(FILE *out, double value, double step) {
    char buf[TT_NUMBER_TEXT_CAPACITY];
    tt_format_rounded(buf, sizeof buf, value, step);
    fputs(buf, out);
}

static void write_shot_json(FILE *out, const ShotReport *shot) {
    fprintf(out, "{\"line\":%u,\"col\":%u,\"golden\":", (unsigned int)shot->line,
            (unsigned int)shot->col);
    tt_json_write_string(out, shot->golden);
    fputs(",\"camera\":", out);
    tt_json_write_string(out, shot->camera);
    fprintf(out, ",\"width\":%u,\"height\":%u,\"threshold\":", (unsigned int)shot->width,
            (unsigned int)shot->height);
    tt_json_write_double(out, shot->threshold);
    fputs(",\"max_diff_ratio\":", out);
    tt_json_write_double(out, shot->max_diff_ratio);
    fprintf(out, ",\"status\":\"%s\"", shot_status_name(shot->status));
    if (shot->compared) {
        fprintf(out, ",\"pixels\":%llu,\"diff_pixels\":%llu,\"edge_pixels\":%llu,\"diff_ratio\":",
                (unsigned long long)shot->stats.pixels,
                (unsigned long long)shot->stats.differing,
                (unsigned long long)shot->stats.edge_shifted);
        write_rounded(out, shot->stats.ratio, 1e-7);
        fputs(",\"max_delta\":", out);
        write_rounded(out, shot->stats.max_delta, 1e-4);
    } else {
        fputs(",\"pixels\":null,\"diff_pixels\":null,\"edge_pixels\":null,\"diff_ratio\":null,"
              "\"max_delta\":null",
              out);
    }
    fputs(",\"actual\":", out);
    tt_json_write_string(out, shot->actual_written ? shot->actual : NULL);
    fputs(",\"diff\":", out);
    tt_json_write_string(out, shot->diff_written ? shot->diff : NULL);
    fputc('}', out);
}

static void print_json(const Results *results, const TestOptions *options, size_t passed,
                       size_t failed, size_t skipped, const ShotCounts *shots) {
    printf("{\"ok\":%s,\"command\":\"test\",\"visual\":%s,\"update\":%s,\"passed\":%zu,"
           "\"failed\":%zu,\"skipped\":%zu,\"shots\":{\"total\":%zu,\"passed\":%zu,"
           "\"failed\":%zu,\"skipped\":%zu,\"written\":%zu},\"tests\":[",
           failed == 0u ? "true" : "false", options->visual ? "true" : "false",
           options->update ? "true" : "false", passed, failed, skipped, shots->total,
           shots->passed, shots->failed, shots->skipped, shots->written);
    for (size_t i = 0; i < results->count; ++i) {
        const TestResult *result = &results->items[i];
        fputs(i > 0u ? ",{\"file\":" : "{\"file\":", stdout);
        tt_json_write_string(stdout, result->file);
        fputs(",\"name\":", stdout);
        tt_json_write_string(stdout, result->name);
        printf(",\"ok\":%s,\"skipped\":%s,\"failures\":[",
               result->failure_count == 0u ? "true" : "false",
               result_skipped(result) ? "true" : "false");
        for (size_t f = 0; f < result->failure_count; ++f) {
            const Failure *failure = &result->failures[f];
            printf("%s{\"line\":%u,\"col\":%u,\"message\":", f > 0u ? "," : "",
                   (unsigned int)failure->line, (unsigned int)failure->col);
            tt_json_write_string(stdout, failure->message);
            fputs(",\"hint\":", stdout);
            tt_json_write_string(stdout, failure->hint);
            fputs(",\"expected\":", stdout);
            write_optional_json(stdout, failure->expected);
            fputs(",\"actual\":", stdout);
            write_optional_json(stdout, failure->actual);
            fputc('}', stdout);
        }
        fputs("],\"shots\":[", stdout);
        for (size_t k = 0; k < result->shot_count; ++k) {
            fputs(k > 0u ? "," : "", stdout);
            write_shot_json(stdout, &result->shots[k]);
        }
        fputs("]}", stdout);
    }
    fputs("]}\n", stdout);
}

static size_t skipped_shots(const TestResult *result) {
    size_t count = 0u;
    for (size_t k = 0; k < result->shot_count; ++k) {
        count += result->shots[k].status == SHOT_SKIPPED ? 1u : 0u;
    }
    return count;
}

static void print_result_line(const TestResult *result) {
    const char *name = result->name != NULL ? result->name : "invalid test file";
    if (result_skipped(result)) {
        printf("SKIP %s: %s (visual only)\n", result->file, name);
        return;
    }
    printf("%s %s: %s", result->failure_count == 0u ? "PASS" : "FAIL", result->file, name);
    size_t skipped = skipped_shots(result);
    if (skipped > 0u) {
        printf(" (%zu %s skipped)", skipped, skipped == 1u ? "shot" : "shots");
    }
    fputc('\n', stdout);
    for (size_t k = 0; k < result->shot_count; ++k) {
        const ShotReport *shot = &result->shots[k];
        if (shot->status == SHOT_WRITTEN) {
            printf("  wrote %s (%ux%u)\n", shot->golden, (unsigned int)shot->width,
                   (unsigned int)shot->height);
        }
    }
}

static void print_text(const Results *results, const TestOptions *options, size_t passed,
                       size_t failed, size_t skipped, const ShotCounts *shots) {
    for (size_t i = 0; i < results->count; ++i) {
        const TestResult *result = &results->items[i];
        print_result_line(result);
        for (size_t f = 0; f < result->failure_count; ++f) {
            const Failure *failure = &result->failures[f];
            printf("  %s", result->file);
            if (failure->line > 0u) {
                printf(":%u:%u", (unsigned int)failure->line, (unsigned int)failure->col);
            }
            printf(": %s\n", failure->message);
            if (failure->expected != NULL) {
                fputs("    expected ", stdout);
                print_spaced(stdout, failure->expected);
                fputc('\n', stdout);
            }
            if (failure->actual != NULL) {
                fputs("    actual   ", stdout);
                print_spaced(stdout, failure->actual);
                fputc('\n', stdout);
            }
            if (failure->hint != NULL) {
                printf("    hint: %s\n", failure->hint);
            }
        }
    }
    if (results->count == 0u) {
        puts("no tests found (test files are named *" TT_TEST_EXTENSION ")");
        return;
    }
    printf("\n%zu %s: %zu passed, %zu failed", results->count,
           results->count == 1u ? "test" : "tests", passed, failed);
    if (skipped > 0u) {
        printf(", %zu skipped", skipped);
    }
    fputc('\n', stdout);
    if (shots->total == 0u) {
        return;
    }
    if (!options->visual) {
        if (shots->skipped > 0u) {
            printf("%zu visual %s skipped; run 'tattie test --visual' to compare screenshots\n",
                   shots->skipped, shots->skipped == 1u ? "check" : "checks");
        }
        return;
    }
    printf("%zu visual %s: %zu passed, %zu failed", shots->total,
           shots->total == 1u ? "check" : "checks", shots->passed, shots->failed);
    if (options->update) {
        printf(", %zu golden %s written", shots->written, shots->written == 1u ? "image" : "images");
    }
    fputc('\n', stdout);
}

static bool collect_target(const char *path, bool explicit_path, TtPathList *files,
                           TtDiagnostics *diags) {
    TtPathKind kind = tt_fs_path_kind(path);
    if (kind == TT_PATH_DIRECTORY) {
        TtPathList found;
        tt_path_list_init(&found);
        bool ok = tt_fs_collect_files(path, TT_TEST_EXTENSION, &found, diags);
        for (size_t i = 0; ok && i < found.count; ++i) {
            if (!tt_path_list_contains(files, found.items[i])) {
                ok = tt_path_list_push(files, found.items[i]);
            }
        }
        tt_path_list_free(&found);
        return ok;
    }
    if (!explicit_path || tt_path_list_contains(files, path)) {
        return true;
    }
    return tt_path_list_push(files, path);
}

static void add_directory_errors(Results *results, const TtDiagnostics *diags) {
    for (size_t i = 0; i < diags->count; ++i) {
        TestResult *result = push_result(results, diags->items[i].file, NULL);
        if (result != NULL) {
            add_failure(results, result, diags->items[i].line, diags->items[i].col,
                        copy_text(diags->items[i].message), copy_text(diags->items[i].hint), NULL,
                        NULL);
        }
    }
}

int tt_cmd_test(int argc, char **argv, bool json_mode) {
    TestOptions options = {false, false, NULL};
    TtPathList targets;
    tt_path_list_init(&targets);
    bool paths_only = false;
    bool ok = true;
    for (int i = 0; i < argc && ok; ++i) {
        const char *arg = argv[i];
        if (!paths_only && tt_cli_is_json_flag(arg)) {
            continue;
        }
        if (!paths_only && strcmp(arg, "--") == 0) {
            paths_only = true;
            continue;
        }
        if (!paths_only && strcmp(arg, "--visual") == 0) {
            options.visual = true;
            continue;
        }
        if (!paths_only && strcmp(arg, "--update") == 0) {
            options.update = true;
            continue;
        }
        if (!paths_only && strcmp(arg, "--style") == 0) {
            if (options.style != NULL) {
                tt_path_list_free(&targets);
                return tt_cli_usage_error(json_mode, "test", "option --style given more than once");
            }
            if (i + 1 >= argc || argv[i + 1][0] == '\0') {
                tt_path_list_free(&targets);
                return tt_cli_usage_error(json_mode, "test", "--style expects a style file path");
            }
            options.style = argv[++i];
            continue;
        }
        if (!paths_only && arg[0] == '-' && arg[1] != '\0') {
            tt_path_list_free(&targets);
            return tt_cli_usage_error(json_mode, "test",
                                      "unknown option for test: '%s' (expected paths, --visual, "
                                      "--update, --style <path>, --json)",
                                      arg);
        }
        if (tt_fs_path_kind(arg) != TT_PATH_DIRECTORY &&
            !tt_path_has_extension(arg, TT_TEST_EXTENSION)) {
            tt_path_list_free(&targets);
            return tt_cli_usage_error(json_mode, "test",
                                      "'%s' is not a test file or directory (test files are named "
                                      "*" TT_TEST_EXTENSION ")",
                                      arg);
        }
        ok = tt_path_list_push(&targets, arg);
    }
    if (options.update && !options.visual) {
        tt_path_list_free(&targets);
        return tt_cli_usage_error(json_mode, "test",
                                  "--update only works with --visual: it re-records golden "
                                  "screenshots (run 'tattie test --visual --update')");
    }
#if defined(TATTIE_PLATFORM_WEB)
    if (options.visual) {
        tt_path_list_free(&targets);
        tt_cli_error(json_mode, "test", "--visual is only available in native builds");
        return TT_EXIT_FAILURE;
    }
#endif
    bool explicit_paths = targets.count > 0u;
    if (ok && !explicit_paths) {
        ok = tt_path_list_push(&targets, DEFAULT_TEST_DIR);
    }

    TtDiagnostics dir_diags;
    tt_diag_init(&dir_diags);
    TtPathList files;
    tt_path_list_init(&files);
    for (size_t i = 0; ok && i < targets.count; ++i) {
        ok = collect_target(targets.items[i], explicit_paths, &files, &dir_diags);
    }
    Results results;
    memset(&results, 0, sizeof results);
    VisualContext ctx;
    memset(&ctx, 0, sizeof ctx);
    if (ok) {
        add_directory_errors(&results, &dir_diags);
        for (size_t i = 0; i < files.count; ++i) {
            run_file(&results, files.items[i], &ctx, &options);
        }
    }
#if !defined(TATTIE_PLATFORM_WEB)
    visual_release(&ctx);
#endif
    int rc = TT_EXIT_OK;
    if (!ok || results.out_of_memory || dir_diags.out_of_memory) {
        tt_cli_error(json_mode, "test", "out of memory");
        rc = TT_EXIT_FAILURE;
    } else {
        size_t failed = 0u;
        size_t skipped = 0u;
        for (size_t i = 0; i < results.count; ++i) {
            failed += results.items[i].failure_count > 0u ? 1u : 0u;
            skipped += result_skipped(&results.items[i]) ? 1u : 0u;
        }
        size_t passed = results.count - failed - skipped;
        ShotCounts shots = count_shots(&results);
        if (json_mode) {
            print_json(&results, &options, passed, failed, skipped, &shots);
        } else {
            print_text(&results, &options, passed, failed, skipped, &shots);
        }
        rc = failed == 0u ? TT_EXIT_OK : TT_EXIT_FAILURE;
    }
    free_results(&results);
    tt_diag_free(&dir_diags);
    tt_path_list_free(&files);
    tt_path_list_free(&targets);
    return rc;
}
