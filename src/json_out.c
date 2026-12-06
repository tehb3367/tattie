#include "json_out.h"

#include <math.h>
#include <stdlib.h>

void tt_json_write_string_n(FILE *out, const char *s, size_t len) {
    fputc('"', out);
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
        case '"':
            fputs("\\\"", out);
            break;
        case '\\':
            fputs("\\\\", out);
            break;
        case '\b':
            fputs("\\b", out);
            break;
        case '\f':
            fputs("\\f", out);
            break;
        case '\n':
            fputs("\\n", out);
            break;
        case '\r':
            fputs("\\r", out);
            break;
        case '\t':
            fputs("\\t", out);
            break;
        default:
            if (c < 0x20u || c == 0x7Fu) {
                fprintf(out, "\\u%04x", (unsigned int)c);
            } else {
                fputc((int)c, out);
            }
            break;
        }
    }
    fputc('"', out);
}

void tt_json_write_string(FILE *out, const char *s) {
    if (s == NULL) {
        fputs("null", out);
        return;
    }
    size_t len = 0;
    while (s[len] != '\0') {
        ++len;
    }
    tt_json_write_string_n(out, s, len);
}

void tt_format_float(char *buf, size_t size, float value) {
    if (isnan(value)) {
        snprintf(buf, size, "nan");
        return;
    }
    if (isinf(value)) {
        snprintf(buf, size, value < 0.0f ? "-inf" : "inf");
        return;
    }
    if (value == 0.0f) {
        snprintf(buf, size, "0");
        return;
    }
    for (int precision = 6; precision <= 9; ++precision) {
        snprintf(buf, size, "%.*g", precision, (double)value);
        if (strtof(buf, NULL) == value) {
            return;
        }
    }
}

void tt_format_double(char *buf, size_t size, double value) {
    if (isnan(value)) {
        snprintf(buf, size, "nan");
        return;
    }
    if (isinf(value)) {
        snprintf(buf, size, value < 0.0 ? "-inf" : "inf");
        return;
    }
    if (value == 0.0) {
        snprintf(buf, size, "0");
        return;
    }
    for (int precision = 15; precision <= 17; ++precision) {
        snprintf(buf, size, "%.*g", precision, value);
        if (strtod(buf, NULL) == value) {
            return;
        }
    }
}

void tt_json_write_double(FILE *out, double value) {
    if (!isfinite(value)) {
        fputs("null", out);
        return;
    }
    char text[TT_NUMBER_TEXT_CAPACITY];
    tt_format_double(text, sizeof text, value);
    fputs(text, out);
}

void tt_format_rounded(char *buf, size_t size, double value, double step) {
    double rounded = round(value / step) * step;
    if (rounded == 0.0) {
        snprintf(buf, size, "0");
        return;
    }
    snprintf(buf, size, "%.6g", rounded);
}

void tt_json_write_float(FILE *out, float value) {
    if (!isfinite(value)) {
        fputs("null", out);
        return;
    }
    char text[TT_NUMBER_TEXT_CAPACITY];
    tt_format_float(text, sizeof text, value);
    fputs(text, out);
}

void tt_json_write_floats(FILE *out, const float *values, size_t count) {
    fputc('[', out);
    for (size_t i = 0; i < count; ++i) {
        if (i > 0) {
            fputc(',', out);
        }
        tt_json_write_float(out, values[i]);
    }
    fputc(']', out);
}
