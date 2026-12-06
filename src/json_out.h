#ifndef TATTIE_JSON_OUT_H
#define TATTIE_JSON_OUT_H

#include <stddef.h>
#include <stdio.h>

#define TT_NUMBER_TEXT_CAPACITY 40u

void tt_json_write_string(FILE *out, const char *s);
void tt_json_write_string_n(FILE *out, const char *s, size_t len);
void tt_json_write_float(FILE *out, float value);
void tt_json_write_floats(FILE *out, const float *values, size_t count);

void tt_format_float(char *buf, size_t size, float value);
void tt_format_double(char *buf, size_t size, double value);
void tt_json_write_double(FILE *out, double value);
void tt_format_rounded(char *buf, size_t size, double value, double step);

#endif
