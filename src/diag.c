#include "diag.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "json_out.h"

#define TT_SUGGEST_MAX_LEN 64u

static char *copy_range(const char *s, size_t len) {
    char *copy = malloc(len + 1u);
    if (copy == NULL) {
        return NULL;
    }
    if (len > 0u) {
        memcpy(copy, s, len);
    }
    copy[len] = '\0';
    return copy;
}

static char *format_va(const char *fmt, va_list ap) {
    va_list measure;
    va_copy(measure, ap);
    int needed = vsnprintf(NULL, 0, fmt, measure);
    va_end(measure);
    if (needed < 0) {
        return NULL;
    }
    size_t size = (size_t)needed + 1u;
    char *text = malloc(size);
    if (text == NULL) {
        return NULL;
    }
    vsnprintf(text, size, fmt, ap);
    return text;
}

void tt_diag_init(TtDiagnostics *diags) {
    memset(diags, 0, sizeof *diags);
}

void tt_diag_free(TtDiagnostics *diags) {
    for (size_t i = 0; i < diags->count; ++i) {
        free(diags->items[i].file);
        free(diags->items[i].message);
        free(diags->items[i].hint);
    }
    free(diags->items);
    tt_diag_init(diags);
}

static bool push(TtDiagnostics *diags, TtSeverity severity, char *file, uint32_t line, uint32_t col,
                 char *message) {
    if (file == NULL || message == NULL) {
        free(file);
        free(message);
        diags->out_of_memory = true;
        return false;
    }
    if (diags->count == diags->capacity) {
        size_t next_capacity = diags->capacity == 0u ? 8u : diags->capacity * 2u;
        TtDiagnostic *next = realloc(diags->items, next_capacity * sizeof *next);
        if (next == NULL) {
            free(file);
            free(message);
            diags->out_of_memory = true;
            return false;
        }
        diags->items = next;
        diags->capacity = next_capacity;
    }
    TtDiagnostic *diag = &diags->items[diags->count++];
    diag->file = file;
    diag->line = line;
    diag->col = col;
    diag->severity = severity;
    diag->message = message;
    diag->hint = NULL;
    if (severity == TT_SEVERITY_ERROR) {
        diags->error_count += 1u;
    }
    return true;
}

bool tt_diag_add(TtDiagnostics *diags, TtSeverity severity, const char *file, uint32_t line,
                 uint32_t col, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char *message = format_va(fmt, ap);
    va_end(ap);
    const char *path = file != NULL ? file : "";
    return push(diags, severity, copy_range(path, strlen(path)), line, col, message);
}

bool tt_diag_add_n(TtDiagnostics *diags, TtSeverity severity, const char *file, size_t file_len,
                   uint32_t line, uint32_t col, const char *message, size_t message_len) {
    return push(diags, severity, copy_range(file, file_len), line, col,
                copy_range(message, message_len));
}

void tt_diag_hint(TtDiagnostics *diags, const char *fmt, ...) {
    if (diags->count == 0u) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    char *hint = format_va(fmt, ap);
    va_end(ap);
    if (hint == NULL) {
        diags->out_of_memory = true;
        return;
    }
    TtDiagnostic *diag = &diags->items[diags->count - 1u];
    free(diag->hint);
    diag->hint = hint;
}

const char *tt_severity_name(TtSeverity severity) {
    return severity == TT_SEVERITY_WARNING ? "warning" : "error";
}

void tt_diag_print_text(FILE *out, const TtDiagnostic *diag) {
    fputs(diag->file, out);
    if (diag->line > 0u) {
        fprintf(out, ":%u", (unsigned int)diag->line);
        if (diag->col > 0u) {
            fprintf(out, ":%u", (unsigned int)diag->col);
        }
    }
    fprintf(out, ": %s: %s\n", tt_severity_name(diag->severity), diag->message);
    if (diag->hint != NULL) {
        fprintf(out, "  hint: %s\n", diag->hint);
    }
}

void tt_diag_print_all_text(FILE *out, const TtDiagnostics *diags) {
    for (size_t i = 0; i < diags->count; ++i) {
        tt_diag_print_text(out, &diags->items[i]);
    }
}

void tt_diag_write_json(FILE *out, const TtDiagnostic *diag) {
    fputs("{\"file\":", out);
    tt_json_write_string(out, diag->file);
    fprintf(out, ",\"line\":%u,\"col\":%u,\"severity\":", (unsigned int)diag->line,
            (unsigned int)diag->col);
    tt_json_write_string(out, tt_severity_name(diag->severity));
    fputs(",\"message\":", out);
    tt_json_write_string(out, diag->message);
    fputs(",\"hint\":", out);
    tt_json_write_string(out, diag->hint);
    fputc('}', out);
}

void tt_diag_write_json_array(FILE *out, const TtDiagnostics *diags) {
    fputc('[', out);
    for (size_t i = 0; i < diags->count; ++i) {
        if (i > 0u) {
            fputc(',', out);
        }
        tt_diag_write_json(out, &diags->items[i]);
    }
    fputc(']', out);
}

static size_t min3(size_t a, size_t b, size_t c) {
    size_t m = a < b ? a : b;
    return m < c ? m : c;
}

static size_t edit_distance(const char *a, size_t a_len, const char *b, size_t b_len) {
    size_t rows[3][TT_SUGGEST_MAX_LEN + 1u];
    size_t *prev2 = rows[0];
    size_t *prev = rows[1];
    size_t *cur = rows[2];
    for (size_t j = 0; j <= b_len; ++j) {
        prev[j] = j;
        prev2[j] = j;
    }
    for (size_t i = 1; i <= a_len; ++i) {
        cur[0] = i;
        for (size_t j = 1; j <= b_len; ++j) {
            int ca = tolower((unsigned char)a[i - 1u]);
            int cb = tolower((unsigned char)b[j - 1u]);
            size_t cost = ca == cb ? 0u : 1u;
            size_t best = min3(prev[j] + 1u, cur[j - 1u] + 1u, prev[j - 1u] + cost);
            if (i > 1u && j > 1u && ca == tolower((unsigned char)b[j - 2u]) &&
                tolower((unsigned char)a[i - 2u]) == cb && prev2[j - 2u] + 1u < best) {
                best = prev2[j - 2u] + 1u;
            }
            cur[j] = best;
        }
        size_t *spare = prev2;
        prev2 = prev;
        prev = cur;
        cur = spare;
    }
    return prev[b_len];
}

const char *tt_closest_name(const char *word, size_t word_len, const char *const *candidates,
                            size_t count) {
    if (word_len == 0u || word_len > TT_SUGGEST_MAX_LEN) {
        return NULL;
    }
    const char *best = NULL;
    size_t best_distance = (size_t)-1;
    for (size_t i = 0; i < count; ++i) {
        size_t len = strlen(candidates[i]);
        if (len > TT_SUGGEST_MAX_LEN) {
            continue;
        }
        size_t distance = edit_distance(word, word_len, candidates[i], len);
        if (distance < best_distance) {
            best_distance = distance;
            best = candidates[i];
        }
    }
    size_t longer = word_len;
    if (best != NULL && strlen(best) > longer) {
        longer = strlen(best);
    }
    size_t limit = longer <= 4u ? 1u : (longer <= 8u ? 2u : 3u);
    return best != NULL && best_distance <= limit ? best : NULL;
}

void tt_join_names(char *buf, size_t size, const char *const *names, size_t count) {
    if (size == 0u) {
        return;
    }
    buf[0] = '\0';
    size_t used = 0;
    for (size_t i = 0; i < count; ++i) {
        int written = snprintf(buf + used, size - used, "%s'%s'", i > 0u ? ", " : "", names[i]);
        if (written < 0 || (size_t)written >= size - used) {
            if (size >= 4u) {
                memcpy(buf + size - 4u, "...", 4u);
            }
            return;
        }
        used += (size_t)written;
    }
}

void tt_diag_hint_parse_error(TtDiagnostics *diags, const char *message) {
    if (strncmp(message, "expected ',' or ']'", 19) == 0) {
        tt_diag_hint(diags, "is a ',' missing after the previous array element?");
    } else if (strncmp(message, "expected ',' or '}'", 19) == 0) {
        tt_diag_hint(diags, "is a ',' missing after the previous key/value pair?");
    } else if (strncmp(message, "object keys must be double-quoted", 33) == 0) {
        tt_diag_hint(diags, "wrap the key in double quotes, e.g. \"version\": 1");
    }
}
