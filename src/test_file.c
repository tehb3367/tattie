#include "test_file.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "components.h"
#include "fs.h"
#include "render_scene.h"
#include "scene.h"
#include "sim.h"
#include "style.h"

#define MAX_FRAMES UINT64_C(4294967295)
#define MAX_ENTITY_COUNT UINT64_C(4294967295)
#define CANNOT_READ_PREFIX "cannot read file: "

typedef struct Defaults {
    bool has_seed;
    uint64_t seed;
    bool has_hz;
    uint64_t hz;
    bool has_frames;
    uint64_t frames;
    bool has_tolerance;
    double tolerance;
} Defaults;

typedef struct Parser {
    const char *file;
    TtDiagnostics *diags;
} Parser;

static const char *const top_level_keys[] = {"version", "scene", "style",     "seed",
                                             "hz",      "frames", "tolerance", "cases"};
static const char *const case_keys[] = {"name", "seed", "hz", "frames", "tolerance", "expect"};
static const char *const expectation_keys[] = {"entity", "alive", "entity_count", "hash",
                                               "tolerance", "shot"};
static const char *const shot_keys[] = {"shot",      "camera",         "style",
                                        "size",      "threshold",      "max_diff_ratio"};

static bool key_is(const TtJsoncMember *member, const char *key) {
    return strlen(key) == member->key_len && memcmp(member->key, key, member->key_len) == 0;
}

static void unknown_key(Parser *p, const TtJsoncMember *member, const char *where,
                        const char *const *keys, size_t key_count) {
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

static bool read_whole(Parser *p, const TtJsoncValue *value, const char *label, uint64_t min,
                       uint64_t max, uint64_t example, uint64_t *out) {
    bool whole = value->kind == TT_JSONC_NUMBER && value->as.number.is_integer &&
                 value->as.number.integer >= 0;
    if (whole && (uint64_t)value->as.number.integer >= min &&
        (uint64_t)value->as.number.integer <= max) {
        *out = (uint64_t)value->as.number.integer;
        return true;
    }
    if (value->kind != TT_JSONC_NUMBER) {
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, value->line, value->col,
                    "expected '%s' to be a whole number, got %s", label,
                    tt_jsonc_kind_name(value->kind));
    } else {
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, value->line, value->col,
                    "'%s' must be a whole number from %llu to %llu", label,
                    (unsigned long long)min, (unsigned long long)max);
    }
    tt_diag_hint(p->diags, "write it as \"%s\": %llu", label, (unsigned long long)example);
    return false;
}

static bool read_tolerance(Parser *p, const TtJsoncValue *value, double *out) {
    if (value->kind == TT_JSONC_NUMBER && value->as.number.value >= 0.0 &&
        isfinite(value->as.number.value)) {
        *out = value->as.number.value;
        return true;
    }
    if (value->kind != TT_JSONC_NUMBER) {
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, value->line, value->col,
                    "expected 'tolerance' to be a number, got %s", tt_jsonc_kind_name(value->kind));
    } else {
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, value->line, value->col,
                    "'tolerance' must not be negative");
    }
    tt_diag_hint(p->diags,
                 "tolerance is the largest allowed absolute difference in the field's file units, "
                 "e.g. \"tolerance\": 0.001");
    return false;
}

static bool read_default(Parser *p, const TtJsoncMember *member, Defaults *defaults) {
    const TtJsoncValue *value = &member->value;
    if (key_is(member, "seed")) {
        defaults->has_seed = read_whole(p, value, "seed", 0u, (uint64_t)INT64_MAX, 1u, &defaults->seed);
        return true;
    }
    if (key_is(member, "hz")) {
        defaults->has_hz =
            read_whole(p, value, "hz", 1u, TT_SIM_MAX_TICKS_PER_SECOND, 60u, &defaults->hz);
        return true;
    }
    if (key_is(member, "frames")) {
        defaults->has_frames = read_whole(p, value, "frames", 0u, MAX_FRAMES, 60u, &defaults->frames);
        return true;
    }
    if (key_is(member, "tolerance")) {
        defaults->has_tolerance = read_tolerance(p, value, &defaults->tolerance);
        return true;
    }
    return false;
}

static TtExpectation *push_expectation(TtTestCase *test_case) {
    if (test_case->expectation_count == test_case->expectation_capacity) {
        size_t next = test_case->expectation_capacity == 0u ? 8u
                                                            : test_case->expectation_capacity * 2u;
        TtExpectation *grown = realloc(test_case->expectations, next * sizeof *grown);
        if (grown == NULL) {
            return NULL;
        }
        test_case->expectations = grown;
        test_case->expectation_capacity = next;
    }
    TtExpectation *expectation = &test_case->expectations[test_case->expectation_count++];
    memset(expectation, 0, sizeof *expectation);
    return expectation;
}

static void hint_field_names(Parser *p, const TtComponentSchema *schema) {
    const char *names[TT_SCHEMA_MAX_FIELDS];
    size_t count = tt_schema_field_names(schema, names, TT_SCHEMA_MAX_FIELDS);
    char joined[512];
    tt_join_names(joined, sizeof joined, names, count);
    tt_diag_hint(p->diags, "fields of '%s': %s", schema->name, joined);
}

static bool resolve_field_key(Parser *p, const TtJsoncMember *member,
                              const TtComponentSchema **out_schema, const TtFieldDesc **out_field) {
    const char *dot = memchr(member->key, '.', member->key_len);
    size_t component_len = (size_t)(dot - member->key);
    const TtComponentSchema *schema = tt_schema_find(member->key, component_len);
    if (schema == NULL) {
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, member->key_line, member->key_col,
                    "unknown component '%.*s' in '%.*s'", (int)component_len, member->key,
                    (int)member->key_len, member->key);
        const char *names[TT_SCHEMA_MAX_COMPONENTS];
        size_t count = tt_schema_names(names, TT_SCHEMA_MAX_COMPONENTS);
        const char *suggestion = tt_closest_name(member->key, component_len, names, count);
        if (suggestion != NULL) {
            tt_diag_hint(p->diags, "did you mean '%s.%.*s'?", suggestion,
                         (int)(member->key_len - component_len - 1u), dot + 1);
        } else {
            char joined[512];
            tt_join_names(joined, sizeof joined, names, count);
            tt_diag_hint(p->diags, "known components: %s", joined);
        }
        return false;
    }
    const char *field_name = dot + 1;
    size_t field_len = member->key_len - component_len - 1u;
    const TtFieldDesc *field = tt_schema_field_find(schema, field_name, field_len);
    if (field == NULL) {
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, member->key_line, member->key_col,
                    "unknown field '%.*s' in component '%s'", (int)field_len, field_name,
                    schema->name);
        const char *names[TT_SCHEMA_MAX_FIELDS];
        size_t count = tt_schema_field_names(schema, names, TT_SCHEMA_MAX_FIELDS);
        const char *suggestion = tt_closest_name(field_name, field_len, names, count);
        if (suggestion != NULL) {
            tt_diag_hint(p->diags, "did you mean '%s.%s'?", schema->name, suggestion);
        } else {
            hint_field_names(p, schema);
        }
        return false;
    }
    *out_schema = schema;
    *out_field = field;
    return true;
}

static bool validate_expected_value(Parser *p, const TtJsoncMember *member,
                                    const TtComponentSchema *schema, const TtFieldDesc *field) {
    void *scratch = malloc(schema->size);
    if (scratch == NULL) {
        p->diags->out_of_memory = true;
        return false;
    }
    tt_schema_init_defaults(schema, scratch);
    bool ok = tt_schema_decode_field_as(field, member->key, &member->value, scratch, p->file,
                                        p->diags);
    free(scratch);
    return ok;
}

static bool read_hash(Parser *p, const TtJsoncValue *value, char *out) {
    bool ok = value->kind == TT_JSONC_STRING && value->as.string.len == TT_TEST_HASH_DIGITS;
    for (size_t i = 0; ok && i < TT_TEST_HASH_DIGITS; ++i) {
        unsigned char c = (unsigned char)value->as.string.data[i];
        ok = isxdigit(c) != 0;
        out[i] = (char)tolower(c);
    }
    out[TT_TEST_HASH_DIGITS] = '\0';
    if (ok) {
        return true;
    }
    if (value->kind != TT_JSONC_STRING) {
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, value->line, value->col,
                    "expected 'hash' to be a string of %u hex digits, got %s",
                    TT_TEST_HASH_DIGITS, tt_jsonc_kind_name(value->kind));
    } else {
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, value->line, value->col,
                    "expected 'hash' to be %u hex digits, got \"%.*s\"", TT_TEST_HASH_DIGITS,
                    (int)value->as.string.len, value->as.string.data);
    }
    tt_diag_hint(p->diags, "copy the \"hash\" printed by 'tattie run <scene> --frames <n> --json'");
    return false;
}

static bool read_fraction(Parser *p, const TtJsoncValue *value, const char *label,
                          const char *hint, double *out) {
    if (value->kind == TT_JSONC_NUMBER && value->as.number.value >= 0.0 &&
        value->as.number.value <= 1.0) {
        *out = value->as.number.value;
        return true;
    }
    if (value->kind != TT_JSONC_NUMBER) {
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, value->line, value->col,
                    "expected '%s' to be a number from 0 to 1, got %s", label,
                    tt_jsonc_kind_name(value->kind));
    } else {
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, value->line, value->col,
                    "'%s' must be from 0 to 1", label);
    }
    tt_diag_hint(p->diags, "%s", hint);
    return false;
}

static bool read_shot_size(Parser *p, const TtJsoncValue *value, uint32_t *width,
                           uint32_t *height) {
    bool ok = value->kind == TT_JSONC_ARRAY && value->as.array.count == 2u;
    uint64_t sides[2] = {0u, 0u};
    for (size_t i = 0; ok && i < 2u; ++i) {
        const TtJsoncValue *side = &value->as.array.items[i];
        ok = side->kind == TT_JSONC_NUMBER && side->as.number.is_integer &&
             side->as.number.integer >= 1 &&
             side->as.number.integer <= (int64_t)TT_TEST_SHOT_MAX_SIZE;
        if (!ok) {
            tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, side->line, side->col,
                        "the %s in 'size' must be a whole number of pixels from 1 to %u",
                        i == 0u ? "width" : "height", (unsigned int)TT_TEST_SHOT_MAX_SIZE);
            tt_diag_hint(p->diags, "write it as \"size\": [%u, %u] (width, height)",
                         (unsigned int)TT_TEST_SHOT_DEFAULT_WIDTH,
                         (unsigned int)TT_TEST_SHOT_DEFAULT_HEIGHT);
            return false;
        }
        sides[i] = (uint64_t)side->as.number.integer;
    }
    if (!ok) {
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, value->line, value->col,
                    "expected 'size' to be [width, height], got %s",
                    value->kind == TT_JSONC_ARRAY ? "an array of another length"
                                                  : tt_jsonc_kind_name(value->kind));
        tt_diag_hint(p->diags, "write it as \"size\": [%u, %u] (width, height in pixels)",
                     (unsigned int)TT_TEST_SHOT_DEFAULT_WIDTH,
                     (unsigned int)TT_TEST_SHOT_DEFAULT_HEIGHT);
        return false;
    }
    *width = (uint32_t)sides[0];
    *height = (uint32_t)sides[1];
    return true;
}

static bool read_golden(Parser *p, const TtJsoncValue *value) {
    if (value->kind == TT_JSONC_STRING && value->as.string.len > 0u &&
        memchr(value->as.string.data, '\0', value->as.string.len) == NULL &&
        tt_path_has_extension(value->as.string.data, ".png")) {
        return true;
    }
    tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, value->line, value->col,
                "expected 'shot' to be the path of a golden .png image");
    tt_diag_hint(p->diags, "write it as \"shot\": \"golden/demo-start.png\" (relative to this "
                           "test file); 'tattie test --visual --update' records it");
    return false;
}

static void parse_shot_expectation(Parser *p, const TtJsoncValue *value, TtTestCase *test_case) {
    TtExpectation expectation;
    memset(&expectation, 0, sizeof expectation);
    expectation.kind = TT_EXPECT_SHOT;
    expectation.width = TT_TEST_SHOT_DEFAULT_WIDTH;
    expectation.height = TT_TEST_SHOT_DEFAULT_HEIGHT;
    expectation.threshold = TT_TEST_SHOT_DEFAULT_THRESHOLD;
    expectation.max_diff_ratio = TT_TEST_SHOT_DEFAULT_MAX_DIFF_RATIO;
    expectation.label = "shot";
    bool ok = true;
    const TtJsoncValue *golden = NULL;
    const TtJsoncValue *style = NULL;
    for (size_t i = 0; i < value->as.object.count; ++i) {
        const TtJsoncMember *member = &value->as.object.members[i];
        const TtJsoncValue *v = &member->value;
        if (key_is(member, "shot")) {
            expectation.line = member->key_line;
            expectation.col = member->key_col;
            golden = v;
            ok = read_golden(p, v) && ok;
        } else if (key_is(member, "style")) {
            if (v->kind == TT_JSONC_STRING && v->as.string.len > 0u &&
                memchr(v->as.string.data, '\0', v->as.string.len) == NULL) {
                style = v;
                expectation.style_line = v->line;
                expectation.style_col = v->col;
            } else {
                tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, v->line, v->col,
                            "expected 'style' to be a path to a style file");
                tt_diag_hint(p->diags,
                             "write it as \"style\": \"../styles/street.style.jsonc\"");
                ok = false;
            }
        } else if (key_is(member, "camera")) {
            if (v->kind == TT_JSONC_STRING && v->as.string.len > 0u &&
                memchr(v->as.string.data, '\0', v->as.string.len) == NULL) {
                expectation.camera = v->as.string.data;
                expectation.camera_line = v->line;
                expectation.camera_col = v->col;
            } else {
                tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, v->line, v->col,
                            "expected 'camera' to be the name of a camera entity");
                tt_diag_hint(p->diags, "write it as \"camera\": \"camera\", or leave it out "
                                       "to shoot from the scene's first camera");
                ok = false;
            }
        } else if (key_is(member, "size")) {
            ok = read_shot_size(p, v, &expectation.width, &expectation.height) && ok;
        } else if (key_is(member, "threshold")) {
            ok = read_fraction(p, v, "threshold",
                               "threshold is how different one pixel's colour may be before it "
                               "counts as changed (perceptual YIQ distance: 0 = exact, 1 = black "
                               "vs white); the default 0.03 ignores faint shading noise",
                               &expectation.threshold) &&
                 ok;
        } else if (key_is(member, "max_diff_ratio")) {
            ok = read_fraction(p, v, "max_diff_ratio",
                               "max_diff_ratio is the fraction of changed pixels the shot may "
                               "have, e.g. 0.001 allows 0.1% of the image",
                               &expectation.max_diff_ratio) &&
                 ok;
        } else if (memchr(member->key, '.', member->key_len) != NULL ||
                   key_is(member, "entity") || key_is(member, "alive") ||
                   key_is(member, "entity_count") || key_is(member, "hash") ||
                   key_is(member, "tolerance")) {
            tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, member->key_line, member->key_col,
                        "'%.*s' cannot be combined with \"shot\"", (int)member->key_len,
                        member->key);
            tt_diag_hint(p->diags, key_is(member, "tolerance")
                                       ? "shots use \"threshold\" (per pixel) and "
                                         "\"max_diff_ratio\" (whole image) instead"
                                       : "put the shot in its own expectation object in the "
                                         "same \"expect\" list");
            ok = false;
        } else {
            unknown_key(p, member, "shot expectation", shot_keys,
                        sizeof shot_keys / sizeof shot_keys[0]);
            ok = false;
        }
    }
    test_case->shot_count += 1u;
    if (!ok || golden == NULL) {
        return;
    }
    expectation.golden_path = tt_path_resolve(p->file, golden->as.string.data);
    if (style != NULL) {
        expectation.style_path = tt_path_resolve(p->file, style->as.string.data);
        if (expectation.style_path == NULL) {
            free(expectation.golden_path);
            p->diags->out_of_memory = true;
            return;
        }
    }
    TtExpectation *slot = expectation.golden_path != NULL ? push_expectation(test_case) : NULL;
    if (slot == NULL) {
        free(expectation.golden_path);
        free(expectation.style_path);
        p->diags->out_of_memory = true;
        return;
    }
    *slot = expectation;
}

static void parse_expectation(Parser *p, const TtJsoncValue *value, double tolerance,
                              TtTestCase *test_case) {
    if (value->kind != TT_JSONC_OBJECT) {
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, value->line, value->col,
                    "expected an expectation object, got %s", tt_jsonc_kind_name(value->kind));
        tt_diag_hint(p->diags, "write it as { \"entity\": \"name\", \"transform.position\": "
                               "[x, y, z] } or { \"entity_count\": 3 }");
        return;
    }
    if (tt_jsonc_get(value, "shot") != NULL) {
        parse_shot_expectation(p, value, test_case);
        return;
    }
    const TtJsoncValue *entity = tt_jsonc_get(value, "entity");
    bool entity_ok = entity != NULL && entity->kind == TT_JSONC_STRING && entity->as.string.len > 0u;
    if (entity != NULL && !entity_ok) {
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, entity->line, entity->col,
                    entity->kind == TT_JSONC_STRING ? "'entity' must not be empty"
                                                    : "expected 'entity' to be an entity name");
        tt_diag_hint(p->diags, "write it as \"entity\": \"spinner\"");
    }
    const TtJsoncValue *tolerance_value = tt_jsonc_get(value, "tolerance");
    if (tolerance_value != NULL) {
        (void)read_tolerance(p, tolerance_value, &tolerance);
    }
    size_t checks = 0u;
    size_t unknown = 0u;
    size_t field_checks = 0u;
    const TtJsoncMember *alive_false = NULL;
    for (size_t i = 0; i < value->as.object.count; ++i) {
        const TtJsoncMember *member = &value->as.object.members[i];
        if (key_is(member, "entity") || key_is(member, "tolerance")) {
            continue;
        }
        bool is_field = memchr(member->key, '.', member->key_len) != NULL;
        bool world_check = key_is(member, "entity_count") || key_is(member, "hash");
        bool entity_check = is_field || key_is(member, "alive");
        if (!world_check && !entity_check) {
            unknown_key(p, member, "expectation", expectation_keys,
                        sizeof expectation_keys / sizeof expectation_keys[0]);
            ++unknown;
            continue;
        }
        ++checks;
        if (entity_check && entity == NULL) {
            tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, member->key_line, member->key_col,
                        "'%.*s' needs an \"entity\" to check", (int)member->key_len, member->key);
            tt_diag_hint(p->diags, "add \"entity\": \"<name>\" to this expectation");
            continue;
        }
        if (world_check && entity != NULL) {
            tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, member->key_line, member->key_col,
                        "'%.*s' checks the whole world, not one entity", (int)member->key_len,
                        member->key);
            tt_diag_hint(p->diags, "move it to its own expectation, e.g. { \"%.*s\": ... }",
                         (int)member->key_len, member->key);
            continue;
        }
        TtExpectation expectation;
        memset(&expectation, 0, sizeof expectation);
        expectation.line = member->key_line;
        expectation.col = member->key_col;
        expectation.label = member->key;
        expectation.expected = &member->value;
        expectation.tolerance = tolerance;
        if (entity_ok) {
            expectation.entity = entity->as.string.data;
            expectation.entity_len = entity->as.string.len;
        }
        bool ok = false;
        if (is_field) {
            ++field_checks;
            expectation.kind = TT_EXPECT_FIELD;
            ok = resolve_field_key(p, member, &expectation.schema, &expectation.field) &&
                 validate_expected_value(p, member, expectation.schema, expectation.field);
        } else if (key_is(member, "alive")) {
            expectation.kind = TT_EXPECT_ALIVE;
            ok = member->value.kind == TT_JSONC_BOOL;
            if (!ok) {
                tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, member->value.line,
                            member->value.col, "expected 'alive' to be true or false, got %s",
                            tt_jsonc_kind_name(member->value.kind));
                tt_diag_hint(p->diags, "write \"alive\": false to check that the entity is gone");
            } else {
                expectation.alive = member->value.as.boolean;
                alive_false = expectation.alive ? alive_false : member;
            }
        } else if (key_is(member, "entity_count")) {
            expectation.kind = TT_EXPECT_ENTITY_COUNT;
            ok = read_whole(p, &member->value, "entity_count", 0u, MAX_ENTITY_COUNT, 4u,
                            &expectation.entity_count);
        } else {
            expectation.kind = TT_EXPECT_HASH;
            ok = read_hash(p, &member->value, expectation.hash);
        }
        if (ok && entity_ok == (entity != NULL)) {
            TtExpectation *slot = push_expectation(test_case);
            if (slot == NULL) {
                p->diags->out_of_memory = true;
                return;
            }
            *slot = expectation;
        }
    }
    if (checks == 0u && unknown == 0u) {
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, value->line, value->col,
                    "expectation has nothing to check");
        tt_diag_hint(p->diags, "add \"alive\", \"entity_count\", \"hash\", \"shot\" or a "
                               "\"<component>.<field>\" key such as \"transform.position\"");
    }
    if (alive_false != NULL && field_checks > 0u) {
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, alive_false->key_line,
                    alive_false->key_col,
                    "an entity expected to be gone has no fields to check");
        tt_diag_hint(p->diags, "split the field checks and \"alive\": false into separate "
                               "expectations");
    }
}

static void parse_case(Parser *p, const TtJsoncValue *value, const Defaults *file_defaults,
                       TtTestCase *test_case) {
    memset(test_case, 0, sizeof *test_case);
    test_case->line = value->line;
    test_case->col = value->col;
    if (value->kind != TT_JSONC_OBJECT) {
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, value->line, value->col,
                    "expected a test case object, got %s", tt_jsonc_kind_name(value->kind));
        tt_diag_hint(p->diags, "write it as { \"name\": \"...\", \"frames\": 60, \"expect\": "
                               "[ ... ] }");
        return;
    }
    Defaults defaults = *file_defaults;
    const TtJsoncValue *name = NULL;
    const TtJsoncValue *expect = NULL;
    for (size_t i = 0; i < value->as.object.count; ++i) {
        const TtJsoncMember *member = &value->as.object.members[i];
        if (key_is(member, "name")) {
            name = &member->value;
        } else if (key_is(member, "expect")) {
            expect = &member->value;
        } else if (!read_default(p, member, &defaults)) {
            unknown_key(p, member, "test case", case_keys, sizeof case_keys / sizeof case_keys[0]);
        }
    }
    if (name == NULL) {
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, value->line, value->col,
                    "test case is missing required 'name'");
        tt_diag_hint(p->diags, "add \"name\": \"what this case checks\"");
    } else if (name->kind != TT_JSONC_STRING || name->as.string.len == 0u) {
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, name->line, name->col,
                    "expected 'name' to be a non-empty string");
        tt_diag_hint(p->diags, "write it as \"name\": \"spinner turns\"");
    } else {
        test_case->name = name->as.string.data;
    }
    if (!defaults.has_frames && tt_jsonc_get(value, "frames") == NULL) {
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, value->line, value->col,
                    "test case is missing 'frames'");
        tt_diag_hint(p->diags, "add \"frames\": 60 to the case, or at the top level for every "
                               "case");
    }
    test_case->seed = defaults.has_seed ? defaults.seed : 1u;
    test_case->hz = defaults.has_hz ? (uint32_t)defaults.hz : TT_SIM_DEFAULT_TICKS_PER_SECOND;
    test_case->frames = defaults.has_frames ? defaults.frames : 0u;
    double tolerance = defaults.has_tolerance ? defaults.tolerance : TT_TEST_DEFAULT_TOLERANCE;
    if (expect == NULL) {
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, value->line, value->col,
                    "test case is missing 'expect'");
        tt_diag_hint(p->diags, "add \"expect\": [ { \"entity\": \"name\", \"transform.position\": "
                               "[x, y, z] } ]");
        return;
    }
    if (expect->kind != TT_JSONC_ARRAY || expect->as.array.count == 0u) {
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, expect->line, expect->col,
                    expect->kind == TT_JSONC_ARRAY ? "'expect' is empty"
                                                   : "expected 'expect' to be an array");
        tt_diag_hint(p->diags, "list what must hold after the frames run, e.g. [ { "
                               "\"entity_count\": 3 } ]");
        return;
    }
    for (size_t i = 0; i < expect->as.array.count; ++i) {
        parse_expectation(p, &expect->as.array.items[i], tolerance, test_case);
    }
}

static void check_duplicate_names(Parser *p, const TtJsoncValue *cases, const TtTestFile *out) {
    for (size_t i = 0; i < out->case_count; ++i) {
        for (size_t j = 0; j < i && out->cases[i].name != NULL; ++j) {
            if (out->cases[j].name != NULL && strcmp(out->cases[i].name, out->cases[j].name) == 0) {
                const TtJsoncValue *name = tt_jsonc_get(&cases->as.array.items[i], "name");
                tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, name->line, name->col,
                            "duplicate test case name '%s'", out->cases[i].name);
                tt_diag_hint(p->diags, "'%s' is already used by the case at line %u:%u",
                             out->cases[i].name, (unsigned int)out->cases[j].line,
                             (unsigned int)out->cases[j].col);
                break;
            }
        }
    }
}

static void parse_cases(Parser *p, const TtJsoncValue *cases, const Defaults *defaults,
                        TtTestFile *out) {
    if (cases->kind != TT_JSONC_ARRAY || cases->as.array.count == 0u) {
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, cases->line, cases->col,
                    cases->kind == TT_JSONC_ARRAY ? "'cases' is empty"
                                                  : "expected 'cases' to be an array");
        tt_diag_hint(p->diags, "write it as \"cases\": [ { \"name\": \"...\", \"frames\": 60, "
                               "\"expect\": [ ... ] } ]");
        return;
    }
    out->cases = calloc(cases->as.array.count, sizeof *out->cases);
    if (out->cases == NULL) {
        p->diags->out_of_memory = true;
        return;
    }
    out->case_count = cases->as.array.count;
    for (size_t i = 0; i < out->case_count; ++i) {
        parse_case(p, &cases->as.array.items[i], defaults, &out->cases[i]);
    }
    check_duplicate_names(p, cases, out);
}

static void check_version(Parser *p, const TtJsoncValue *root, const TtJsoncValue *version) {
    if (version == NULL) {
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, root->line, root->col,
                    "missing required key 'version'");
        tt_diag_hint(p->diags, "add \"version\": %d at the top of the test file",
                     TT_TEST_FILE_VERSION);
    } else if (version->kind != TT_JSONC_NUMBER || !version->as.number.is_integer ||
               version->as.number.integer != TT_TEST_FILE_VERSION) {
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, version->line, version->col,
                    "unsupported test file version");
        tt_diag_hint(p->diags, "the only supported version is %d", TT_TEST_FILE_VERSION);
    }
}

static void read_scene(Parser *p, const TtJsoncValue *root, const TtJsoncValue *scene,
                       TtTestFile *out) {
    if (scene == NULL) {
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, root->line, root->col,
                    "missing required key 'scene'");
        tt_diag_hint(p->diags, "add \"scene\": \"../scenes/demo.jsonc\" (relative to this file)");
        return;
    }
    if (scene->kind != TT_JSONC_STRING || scene->as.string.len == 0u ||
        memchr(scene->as.string.data, '\0', scene->as.string.len) != NULL) {
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, scene->line, scene->col,
                    "expected 'scene' to be a path to a scene file");
        tt_diag_hint(p->diags, "write it as \"scene\": \"../scenes/demo.jsonc\" (relative to "
                               "this file)");
        return;
    }
    out->scene_line = scene->line;
    out->scene_col = scene->col;
    out->scene_path = tt_path_resolve(p->file, scene->as.string.data);
    if (out->scene_path == NULL) {
        p->diags->out_of_memory = true;
    }
}

static void read_top_style(Parser *p, const TtJsoncValue *style, TtTestFile *out) {
    if (style == NULL) {
        return;
    }
    if (style->kind != TT_JSONC_STRING || style->as.string.len == 0u ||
        memchr(style->as.string.data, '\0', style->as.string.len) != NULL) {
        tt_diag_add(p->diags, TT_SEVERITY_ERROR, p->file, style->line, style->col,
                    "expected 'style' to be a path to a style file");
        tt_diag_hint(p->diags,
                     "write it as \"style\": \"../styles/street.style.jsonc\" (relative to this "
                     "file)");
        return;
    }
    out->style_line = style->line;
    out->style_col = style->col;
    out->style_path = tt_path_resolve(p->file, style->as.string.data);
    if (out->style_path == NULL) {
        p->diags->out_of_memory = true;
    }
}

static void hint_parse_error(TtDiagnostics *diags, const char *message) {
    if (strncmp(message, "expected ',' or ']'", 19) == 0) {
        tt_diag_hint(diags, "is a ',' missing after the previous array element?");
    } else if (strncmp(message, "expected ',' or '}'", 19) == 0) {
        tt_diag_hint(diags, "is a ',' missing after the previous key/value pair?");
    } else if (strncmp(message, "object keys must be double-quoted", 33) == 0) {
        tt_diag_hint(diags, "wrap the key in double quotes, e.g. \"frames\": 60");
    }
}

bool tt_test_file_load(const char *path, TtTestFile *out, TtDiagnostics *diags) {
    memset(out, 0, sizeof *out);
    size_t errors_before = diags->error_count;
    size_t len = 0u;
    char reason[256];
    if (!tt_fs_read_file(path, &out->source, &len, reason, sizeof reason)) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, path, 0u, 0u, "cannot read file: %s", reason);
        return false;
    }
    TtJsoncError err;
    out->doc = tt_jsonc_parse(out->source, len, &err);
    if (out->doc == NULL) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, path, err.line, err.col, "%s", err.message);
        hint_parse_error(diags, err.message);
        return false;
    }
    Parser p = {.file = path, .diags = diags};
    const TtJsoncValue *root = tt_jsonc_root(out->doc);
    if (root->kind != TT_JSONC_OBJECT) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, path, root->line, root->col,
                    "expected the test file to be an object, got %s",
                    tt_jsonc_kind_name(root->kind));
        tt_diag_hint(diags, "a test file looks like { \"version\": 1, \"scene\": \"...\", "
                            "\"cases\": [ ... ] }");
        return false;
    }
    check_version(&p, root, tt_jsonc_get(root, "version"));
    read_scene(&p, root, tt_jsonc_get(root, "scene"), out);
    read_top_style(&p, tt_jsonc_get(root, "style"), out);
    Defaults defaults;
    memset(&defaults, 0, sizeof defaults);
    const TtJsoncValue *cases = NULL;
    for (size_t i = 0; i < root->as.object.count; ++i) {
        const TtJsoncMember *member = &root->as.object.members[i];
        if (key_is(member, "version") || key_is(member, "scene") || key_is(member, "style")) {
            continue;
        }
        if (key_is(member, "cases")) {
            cases = &member->value;
        } else if (!read_default(&p, member, &defaults)) {
            unknown_key(&p, member, "top-level", top_level_keys,
                        sizeof top_level_keys / sizeof top_level_keys[0]);
        }
    }
    if (cases == NULL) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, path, root->line, root->col,
                    "missing required key 'cases'");
        tt_diag_hint(diags, "add \"cases\": [ { \"name\": \"...\", \"frames\": 60, \"expect\": "
                            "[ ... ] } ]");
    } else {
        parse_cases(&p, cases, &defaults, out);
    }
    return diags->error_count == errors_before && !diags->out_of_memory;
}

static void report_camera(const char *path, const TtExpectation *e, TtCameraLookup lookup,
                          const char *scene_path, const char *names, TtDiagnostics *diags) {
    if (lookup == TT_CAMERA_NONE_IN_SCENE) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, path, e->line, e->col,
                    "scene '%s' has no camera to shoot from", scene_path);
        tt_diag_hint(diags, "add \"camera\": { \"fov\": 60 } to an entity in the scene");
        return;
    }
    if (lookup == TT_CAMERA_UNKNOWN_NAME) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, path, e->camera_line, e->camera_col,
                    "scene '%s' has no entity named '%s'", scene_path, e->camera);
    } else {
        tt_diag_add(diags, TT_SEVERITY_ERROR, path, e->camera_line, e->camera_col,
                    "entity '%s' in scene '%s' has no camera component", e->camera, scene_path);
    }
    if (names[0] != '\0') {
        tt_diag_hint(diags, "camera entities in the scene: %s", names);
    } else {
        tt_diag_hint(diags, "the scene has no camera entities; add \"camera\": { } to one");
    }
}

static bool check_style_ref(const char *test_path, uint32_t line, uint32_t col,
                            const char *style_path, TtDiagnostics *diags) {
    if (style_path == NULL) {
        return true;
    }
    TtStyle style;
    TtDiagnostics style_diags;
    tt_diag_init(&style_diags);
    bool ok = tt_style_load_file(style_path, &style, &style_diags);
    if (!ok) {
        const TtDiagnostic *first = style_diags.count > 0u ? &style_diags.items[0] : NULL;
        tt_diag_add(diags, TT_SEVERITY_ERROR, test_path, line, col, "style '%s' has %zu %s",
                    style_path, style_diags.error_count,
                    style_diags.error_count == 1u ? "error" : "errors");
        if (first != NULL) {
            tt_diag_hint(diags, "first: %s:%u:%u: %s", first->file, (unsigned int)first->line,
                         (unsigned int)first->col, first->message);
        }
    }
    tt_diag_free(&style_diags);
    return ok;
}

static bool check_shots(const char *path, const TtTestFile *file, TtDiagnostics *diags) {
    bool styles_ok = check_style_ref(path, file->style_line, file->style_col, file->style_path,
                                     diags);
    size_t shots = 0u;
    for (size_t i = 0; i < file->case_count; ++i) {
        shots += file->cases[i].shot_count;
    }
    if (shots == 0u) {
        return styles_ok;
    }
    TtWorld *world = tt_world_create();
    TtScene scene;
    tt_scene_init(&scene);
    TtDiagnostics ignored;
    tt_diag_init(&ignored);
    bool loaded = world != NULL && tt_builtin_components_register(world, NULL) &&
                  tt_scene_load_file(world, file->scene_path, &scene, &ignored);
    tt_diag_free(&ignored);
    if (!loaded) {
        diags->out_of_memory = true;
    }
    bool ok = loaded && styles_ok;
    for (size_t i = 0; loaded && i < file->case_count; ++i) {
        const TtTestCase *test_case = &file->cases[i];
        for (size_t j = 0; j < test_case->expectation_count; ++j) {
            const TtExpectation *e = &test_case->expectations[j];
            if (e->kind != TT_EXPECT_SHOT) {
                continue;
            }
            if (!check_style_ref(path, e->style_line, e->style_col, e->style_path, diags)) {
                ok = false;
            }
            TtEntity camera = TT_ENTITY_NULL;
            TtCameraLookup lookup = tt_scene_camera_lookup(world, &scene, e->camera, &camera);
            if (lookup != TT_CAMERA_FOUND) {
                char names[512];
                tt_scene_camera_names(world, &scene, names, sizeof names);
                report_camera(path, e, lookup, file->scene_path, names, diags);
                ok = false;
                continue;
            }
            if (tt_fs_path_kind(e->golden_path) != TT_PATH_FILE) {
                tt_diag_add(diags, TT_SEVERITY_WARNING, path, e->line, e->col,
                            "golden image '%s' does not exist yet", e->golden_path);
                tt_diag_hint(diags, "record it with 'tattie test --visual --update %s', then "
                                    "Read the PNG to confirm it looks right",
                             path);
            }
        }
    }
    tt_scene_free(&scene);
    tt_world_destroy(world);
    return ok;
}

bool tt_test_file_check_scene(const char *path, const TtTestFile *file, TtDiagnostics *diags) {
    if (file->scene_path == NULL) {
        return false;
    }
    TtDiagnostics scene_diags;
    tt_diag_init(&scene_diags);
    bool ok = tt_scene_load_file(NULL, file->scene_path, NULL, &scene_diags);
    if (!ok) {
        const TtDiagnostic *first = scene_diags.count > 0u ? &scene_diags.items[0] : NULL;
        if (first != NULL && first->line == 0u) {
            const char *reason = first->message;
            if (strncmp(reason, CANNOT_READ_PREFIX, strlen(CANNOT_READ_PREFIX)) == 0) {
                reason += strlen(CANNOT_READ_PREFIX);
            }
            tt_diag_add(diags, TT_SEVERITY_ERROR, path, file->scene_line, file->scene_col,
                        "cannot read scene '%s': %s", file->scene_path, reason);
            tt_diag_hint(diags, "scene paths are relative to the test file");
        } else {
            tt_diag_add(diags, TT_SEVERITY_ERROR, path, file->scene_line, file->scene_col,
                        "scene '%s' has %zu %s", file->scene_path, scene_diags.error_count,
                        scene_diags.error_count == 1u ? "error" : "errors");
            if (first != NULL) {
                tt_diag_hint(diags, "first: %s:%u:%u: %s; run 'tattie check %s'", first->file,
                             (unsigned int)first->line, (unsigned int)first->col, first->message,
                             file->scene_path);
            }
        }
    }
    tt_diag_free(&scene_diags);
    if (ok) {
        ok = check_shots(path, file, diags);
    }
    return ok;
}

void tt_test_file_free(TtTestFile *file) {
    for (size_t i = 0; i < file->case_count; ++i) {
        for (size_t e = 0; e < file->cases[i].expectation_count; ++e) {
            free(file->cases[i].expectations[e].golden_path);
            free(file->cases[i].expectations[e].style_path);
        }
        free(file->cases[i].expectations);
    }
    free(file->cases);
    free(file->scene_path);
    free(file->style_path);
    tt_jsonc_free(file->doc);
    free(file->source);
    memset(file, 0, sizeof *file);
}
