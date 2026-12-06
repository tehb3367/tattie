#ifndef TATTIE_SCHEMA_H
#define TATTIE_SCHEMA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

#include "diag.h"
#include "ecs.h"
#include "jsonc.h"

typedef enum TtFieldType {
    TT_FIELD_FLOAT,
    TT_FIELD_VEC3,
    TT_FIELD_VEC4,
    TT_FIELD_QUAT,
    TT_FIELD_STRING,
    TT_FIELD_BOOL
} TtFieldType;

typedef enum TtFieldUnit {
    TT_UNIT_NONE,
    TT_UNIT_DEGREES,
    TT_UNIT_DEGREES_PER_SECOND
} TtFieldUnit;

typedef struct TtFieldDesc {
    const char *name;
    TtFieldType type;
    TtFieldUnit unit;
    size_t offset;
    size_t capacity;
    float default_value[4];
    bool default_bool;
    const char *default_text;
    const char *const *choices;
    size_t choice_count;
    bool has_range;
    double min_value;
    double max_value;
} TtFieldDesc;

typedef bool (*TtComponentValidateFn)(const void *data, const TtJsoncValue *value,
                                      const char *file, TtDiagnostics *diags);

typedef struct TtComponentSchema {
    const char *name;
    size_t size;
    size_t alignment;
    const TtFieldDesc *fields;
    size_t field_count;
    bool shorthand;
    TtComponentValidateFn validate;
} TtComponentSchema;

#define TT_SCHEMA_MAX_COMPONENTS 64u
#define TT_SCHEMA_MAX_FIELDS 32u

size_t tt_schema_count(void);
const TtComponentSchema *tt_schema_at(size_t index);
const TtComponentSchema *tt_schema_find(const char *name, size_t len);
const TtFieldDesc *tt_schema_field_find(const TtComponentSchema *schema, const char *name,
                                        size_t len);
size_t tt_schema_names(const char **out, size_t capacity);
size_t tt_schema_field_names(const TtComponentSchema *schema, const char **out, size_t capacity);

void tt_schema_init_defaults(const TtComponentSchema *schema, void *data);
TtComponentId tt_schema_ensure_registered(TtWorld *world, const TtComponentSchema *schema);

bool tt_schema_decode_field(const TtFieldDesc *field, const TtJsoncValue *value, void *data,
                            const char *file, TtDiagnostics *diags);
bool tt_schema_decode_field_as(const TtFieldDesc *field, const char *label,
                               const TtJsoncValue *value, void *data, const char *file,
                               TtDiagnostics *diags);
bool tt_schema_decode_component(const TtComponentSchema *schema, const TtJsoncValue *value,
                                void *data, const char *file, TtDiagnostics *diags);

void tt_schema_write_field_json(FILE *out, const TtFieldDesc *field, const void *data);
void tt_schema_write_component_json(FILE *out, const TtComponentSchema *schema, const void *data);
void tt_schema_print_field_text(FILE *out, const TtFieldDesc *field, const void *data);

size_t tt_schema_field_float_count(const TtFieldDesc *field);
const float *tt_schema_field_floats(const TtFieldDesc *field, const void *data);
const char *tt_schema_field_string(const TtFieldDesc *field, const void *data, size_t *out_len);
bool tt_schema_field_bool(const TtFieldDesc *field, const void *data);
double tt_schema_field_file_value(const TtFieldDesc *field, const void *data, size_t index);

void tt_euler_degrees_to_quat_double(const double degrees[3], double out_xyzw[4]);
void tt_euler_degrees_to_quat(const double degrees[3], float out_xyzw[4]);
void tt_quat_to_euler_degrees(const float xyzw[4], double out_degrees[3]);

#endif
