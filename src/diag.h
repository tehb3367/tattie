#ifndef TATTIE_DIAG_H
#define TATTIE_DIAG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#if defined(__GNUC__) || defined(__clang__)
#define TT_PRINTF(fmt_index, args_index) __attribute__((format(printf, fmt_index, args_index)))
#else
#define TT_PRINTF(fmt_index, args_index)
#endif

typedef enum TtSeverity {
    TT_SEVERITY_ERROR,
    TT_SEVERITY_WARNING
} TtSeverity;

typedef struct TtDiagnostic {
    char *file;
    uint32_t line;
    uint32_t col;
    TtSeverity severity;
    char *message;
    char *hint;
} TtDiagnostic;

typedef struct TtDiagnostics {
    TtDiagnostic *items;
    size_t count;
    size_t capacity;
    size_t error_count;
    bool out_of_memory;
} TtDiagnostics;

void tt_diag_init(TtDiagnostics *diags);
void tt_diag_free(TtDiagnostics *diags);

bool tt_diag_add(TtDiagnostics *diags, TtSeverity severity, const char *file, uint32_t line,
                 uint32_t col, const char *fmt, ...) TT_PRINTF(6, 7);
bool tt_diag_add_n(TtDiagnostics *diags, TtSeverity severity, const char *file, size_t file_len,
                   uint32_t line, uint32_t col, const char *message, size_t message_len);
void tt_diag_hint(TtDiagnostics *diags, const char *fmt, ...) TT_PRINTF(2, 3);
void tt_diag_hint_parse_error(TtDiagnostics *diags, const char *message);

const char *tt_severity_name(TtSeverity severity);
void tt_diag_print_text(FILE *out, const TtDiagnostic *diag);
void tt_diag_print_all_text(FILE *out, const TtDiagnostics *diags);
void tt_diag_write_json(FILE *out, const TtDiagnostic *diag);
void tt_diag_write_json_array(FILE *out, const TtDiagnostics *diags);

const char *tt_closest_name(const char *word, size_t word_len, const char *const *candidates,
                            size_t count);
void tt_join_names(char *buf, size_t size, const char *const *names, size_t count);

#endif
