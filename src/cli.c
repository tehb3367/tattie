#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include "cli.h"

#include <ctype.h>
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <direct.h>
#include <windows.h>
#define tattie_chdir _chdir
#define tattie_popen _popen
#define tattie_pclose _pclose
#else
#include <unistd.h>
#define tattie_chdir chdir
#define tattie_popen popen
#define tattie_pclose pclose
#endif

#ifndef TATTIE_VERSION
#define TATTIE_VERSION "0.1.0"
#endif

#ifndef TATTIE_SOURCE_DIR
#define TATTIE_SOURCE_DIR "."
#endif

#if !defined(TATTIE_PLATFORM_WEB)
typedef struct {
    char *file;
    int line;
    const char *severity;
    char *message;
} Diagnostic;

typedef struct {
    Diagnostic *items;
    size_t count;
    size_t capacity;
} DiagnosticList;

typedef struct {
    char *data;
    size_t len;
    size_t capacity;
} StringBuf;
#endif

static void write_json_string(FILE *out, const char *s) {
    fputc('"', out);
    for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; ++p) {
        switch (*p) {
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
            if (*p < 0x20) {
                fprintf(out, "\\u%04x", (unsigned int)*p);
            } else {
                fputc((int)*p, out);
            }
            break;
        }
    }
    fputc('"', out);
}

#if !defined(TATTIE_PLATFORM_WEB)
static char *dup_range(const char *start, size_t len) {
    char *copy = malloc(len + 1);
    if (copy == NULL) {
        return NULL;
    }
    memcpy(copy, start, len);
    copy[len] = '\0';
    return copy;
}

static bool buf_append(StringBuf *buf, const char *text, size_t len) {
    if (len == 0) {
        return true;
    }
    size_t needed = buf->len + len + 1;
    if (needed > buf->capacity) {
        size_t next_cap = buf->capacity == 0 ? 1024 : buf->capacity * 2;
        while (next_cap < needed) {
            next_cap *= 2;
        }
        char *next = realloc(buf->data, next_cap);
        if (next == NULL) {
            return false;
        }
        buf->data = next;
        buf->capacity = next_cap;
    }
    memcpy(buf->data + buf->len, text, len);
    buf->len += len;
    buf->data[buf->len] = '\0';
    return true;
}

static void buf_free(StringBuf *buf) {
    free(buf->data);
    buf->data = NULL;
    buf->len = 0;
    buf->capacity = 0;
}

static bool diag_list_push(DiagnosticList *list, const char *file, size_t file_len, int line,
                           const char *severity, const char *msg, size_t msg_len) {
    if (list->count == list->capacity) {
        size_t next_cap = list->capacity == 0 ? 8 : list->capacity * 2;
        Diagnostic *next = realloc(list->items, next_cap * sizeof(Diagnostic));
        if (next == NULL) {
            return false;
        }
        list->items = next;
        list->capacity = next_cap;
    }
    char *file_copy = dup_range(file, file_len);
    char *msg_copy = dup_range(msg, msg_len);
    if (file_copy == NULL || msg_copy == NULL) {
        free(file_copy);
        free(msg_copy);
        return false;
    }
    list->items[list->count].file = file_copy;
    list->items[list->count].line = line;
    list->items[list->count].severity = severity;
    list->items[list->count].message = msg_copy;
    list->count += 1;
    return true;
}

static void diag_list_free(DiagnosticList *list) {
    for (size_t i = 0; i < list->count; ++i) {
        free(list->items[i].file);
        free(list->items[i].message);
    }
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->capacity = 0;
}

typedef struct {
    const char *prefix;
    const char *severity;
} SeverityPrefix;

static const SeverityPrefix severity_prefixes[] = {
    {"fatal error", "error"},
    {"error", "error"},
    {"warning", "warning"},
};

static const char *match_severity(const char *s, const char **rest) {
    for (size_t i = 0; i < sizeof(severity_prefixes) / sizeof(severity_prefixes[0]); ++i) {
        size_t n = strlen(severity_prefixes[i].prefix);
        if (strncmp(s, severity_prefixes[i].prefix, n) == 0) {
            *rest = s + n;
            return severity_prefixes[i].severity;
        }
    }
    return NULL;
}

static const char *skip_spaces(const char *p) {
    while (*p == ' ' || *p == '\t') {
        ++p;
    }
    return p;
}

static size_t trimmed_len(const char *s) {
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' ' || s[n - 1] == '\t')) {
        --n;
    }
    return n;
}

static bool parse_posix_diag(const char *line, DiagnosticList *out) {
    const char *p = line;
    if (isalpha((unsigned char)p[0]) && p[1] == ':' && (p[2] == '\\' || p[2] == '/')) {
        p += 2;
    }
    const char *colon1 = strchr(p, ':');
    if (colon1 == NULL || colon1 == line) {
        return false;
    }
    const char *num_start = colon1 + 1;
    if (!isdigit((unsigned char)*num_start)) {
        return false;
    }
    char *end_line = NULL;
    long line_no = strtol(num_start, &end_line, 10);
    if (end_line == num_start || line_no <= 0 || line_no > INT_MAX || *end_line != ':') {
        return false;
    }
    const char *after = end_line + 1;
    if (isdigit((unsigned char)*after)) {
        char *end_col = NULL;
        (void)strtol(after, &end_col, 10);
        if (end_col != after && *end_col == ':') {
            after = end_col + 1;
        }
    }
    const char *rest = NULL;
    const char *severity = match_severity(skip_spaces(after), &rest);
    if (severity == NULL || *rest != ':') {
        return false;
    }
    const char *msg = skip_spaces(rest + 1);
    size_t msg_len = trimmed_len(msg);
    if (msg_len == 0) {
        return false;
    }
    return diag_list_push(out, line, (size_t)(colon1 - line), (int)line_no, severity, msg, msg_len);
}

static bool parse_msvc_diag_at(const char *line, const char *open, DiagnosticList *out) {
    const char *num_start = open + 1;
    if (!isdigit((unsigned char)*num_start)) {
        return false;
    }
    char *end_line = NULL;
    long line_no = strtol(num_start, &end_line, 10);
    if (end_line == num_start || line_no <= 0 || line_no > INT_MAX) {
        return false;
    }
    const char *close = end_line;
    if (*close == ',') {
        ++close;
        while (isdigit((unsigned char)*close)) {
            ++close;
        }
    }
    if (close[0] != ')' || close[1] != ':') {
        return false;
    }
    const char *rest = NULL;
    const char *severity = match_severity(skip_spaces(close + 2), &rest);
    if (severity == NULL || *rest != ' ') {
        return false;
    }
    const char *code = skip_spaces(rest);
    const char *code_end = code;
    while (isalnum((unsigned char)*code_end)) {
        ++code_end;
    }
    if (code_end == code || *code_end != ':') {
        return false;
    }
    size_t msg_len = trimmed_len(code);
    if (msg_len == 0) {
        return false;
    }
    return diag_list_push(out, line, (size_t)(open - line), (int)line_no, severity, code, msg_len);
}

static bool parse_msvc_diag(const char *line, DiagnosticList *out) {
    for (const char *open = strchr(line, '('); open != NULL; open = strchr(open + 1, '(')) {
        if (open != line && parse_msvc_diag_at(line, open, out)) {
            return true;
        }
    }
    return false;
}

static void parse_diagnostics_line(const char *line, DiagnosticList *out) {
    if (!parse_posix_diag(line, out)) {
        (void)parse_msvc_diag(line, out);
    }
}
#endif

static void print_help(bool json_mode) {
    if (json_mode) {
        fputs("{\"name\":\"tattie\",\"version\":", stdout);
        write_json_string(stdout, TATTIE_VERSION);
        fputs(",\"commands\":[\"build\",\"version\",\"help\"]}\n", stdout);
        return;
    }

    printf("tattie %s - code-first 3D game engine CLI\n"
           "\n"
           "Usage:\n"
           "  tattie [global options] <command> [options]\n"
           "\n"
           "Commands:\n"
           "  build [--web | --release]   Configure and compile native or web build\n"
           "  version                     Print engine version\n"
           "  help                        Show this help text\n"
           "\n"
           "Global options:\n"
           "  --json                      Machine-readable JSON output\n"
           "  -h, --help                  Show this help text\n"
           "  -v, --version               Print engine version\n",
           TATTIE_VERSION);
}

static void print_version(bool json_mode) {
    if (json_mode) {
        fputs("{\"name\":\"tattie\",\"version\":", stdout);
        write_json_string(stdout, TATTIE_VERSION);
        fputs("}\n", stdout);
    } else {
        printf("tattie %s\n", TATTIE_VERSION);
    }
}

static void print_error(bool json_mode, const char *message) {
    if (json_mode) {
        fputs("{\"ok\":false,\"error\":", stdout);
        write_json_string(stdout, message);
        fputs("}\n", stdout);
    } else {
        fprintf(stderr, "tattie: error: %s\n", message);
    }
}

static void print_error_with_arg(bool json_mode, const char *prefix, const char *arg,
                                 const char *suffix) {
    size_t len = strlen(prefix) + strlen(arg) + strlen(suffix) + 1;
    char *msg = malloc(len);
    if (msg == NULL) {
        print_error(json_mode, prefix);
        return;
    }
    snprintf(msg, len, "%s%s%s", prefix, arg, suffix);
    print_error(json_mode, msg);
    free(msg);
}

#if !defined(TATTIE_PLATFORM_WEB)
static void print_build_failure_json(const char *preset, const char *error_msg,
                                     const DiagnosticList *diags, const StringBuf *raw_output) {
    fputs("{\"ok\":false,\"command\":\"build\",\"preset\":", stdout);
    write_json_string(stdout, preset);
    fputs(",\"error\":", stdout);
    write_json_string(stdout, error_msg);
    fputs(",\"diagnostics\":[", stdout);
    for (size_t i = 0; i < diags->count; ++i) {
        if (i > 0) {
            fputc(',', stdout);
        }
        fputs("{\"file\":", stdout);
        write_json_string(stdout, diags->items[i].file);
        fprintf(stdout, ",\"line\":%d,\"severity\":", diags->items[i].line);
        write_json_string(stdout, diags->items[i].severity);
        fputs(",\"message\":", stdout);
        write_json_string(stdout, diags->items[i].message);
        fputc('}', stdout);
    }
    fputc(']', stdout);
    if (diags->count == 0 && raw_output->data != NULL && raw_output->len > 0) {
        fputs(",\"output\":", stdout);
        write_json_string(stdout, raw_output->data);
    }
    fputs("}\n", stdout);
}

static int run_captured_command(const char *cmd, DiagnosticList *diags, StringBuf *raw_output) {
    fflush(stdout);
    fflush(stderr);
    FILE *pipe = tattie_popen(cmd, "r");
    if (pipe == NULL) {
        return -1;
    }

    StringBuf pending = {0};
    char chunk[2048];
    while (fgets(chunk, (int)sizeof(chunk), pipe) != NULL) {
        size_t chunk_len = strlen(chunk);
        fputs(chunk, stderr);
        fflush(stderr);
        (void)buf_append(raw_output, chunk, chunk_len);
        (void)buf_append(&pending, chunk, chunk_len);
        if (chunk_len > 0 && chunk[chunk_len - 1] == '\n' && pending.data != NULL) {
            parse_diagnostics_line(pending.data, diags);
            pending.len = 0;
            pending.data[0] = '\0';
        }
    }
    if (pending.data != NULL && pending.len > 0) {
        parse_diagnostics_line(pending.data, diags);
    }
    buf_free(&pending);

    return tattie_pclose(pipe);
}

#if defined(_WIN32)
static bool path_ends_with_ci(const char *path, const char *suffix) {
    size_t path_len = strlen(path);
    size_t suf_len = strlen(suffix);
    if (suf_len > path_len) {
        return false;
    }
    const char *tail = path + (path_len - suf_len);
    for (size_t i = 0; i < suf_len; ++i) {
        char a = tail[i] == '/' ? '\\' : (char)tolower((unsigned char)tail[i]);
        char b = suffix[i] == '/' ? '\\' : (char)tolower((unsigned char)suffix[i]);
        if (a != b) {
            return false;
        }
    }
    return true;
}

static void stage_running_exe_if_target(const char *preset) {
    char exe_path[MAX_PATH];
    DWORD len = GetModuleFileNameA(NULL, exe_path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        return;
    }
    char target_suffix[128];
    snprintf(target_suffix, sizeof(target_suffix), "\\build\\%s\\tattie.exe", preset);
    if (!path_ends_with_ci(exe_path, target_suffix)) {
        return;
    }
    char old_path[MAX_PATH + 8];
    snprintf(old_path, sizeof(old_path), "%s.old", exe_path);
    (void)MoveFileExA(exe_path, old_path, MOVEFILE_REPLACE_EXISTING);
}
#endif
#endif

static int cmd_build(int argc, char **argv, bool json_mode) {
    bool web = false;
    bool release = false;

    for (int i = 0; i < argc; ++i) {
        if (strcmp(argv[i], "--json") == 0) {
            continue;
        }
        if (strcmp(argv[i], "--web") == 0) {
            web = true;
        } else if (strcmp(argv[i], "--release") == 0) {
            release = true;
        } else {
            print_error_with_arg(json_mode, "unknown option for build: '", argv[i],
                                 "' (expected --web, --release, --json)");
            return EXIT_FAILURE;
        }
    }

    if (web && release) {
        print_error(
            json_mode,
            "options --web and --release cannot be combined (web preset is always Release)");
        return EXIT_FAILURE;
    }

#ifdef TATTIE_PLATFORM_WEB
    (void)web;
    (void)release;
    print_error(json_mode, "tattie build is only available on native desktop builds");
    return EXIT_FAILURE;
#else
    if (tattie_chdir(TATTIE_SOURCE_DIR) != 0) {
        print_error_with_arg(json_mode, "failed to change directory to source root: '",
                             TATTIE_SOURCE_DIR, "'");
        return EXIT_FAILURE;
    }

    const char *preset = web ? "web" : (release ? "release" : "debug");
    const char *configure_cmd =
        web ? "emcmake cmake --preset web 2>&1"
            : (release ? "cmake --preset release 2>&1" : "cmake --preset debug 2>&1");
    const char *build_cmd = web ? "cmake --build --preset web 2>&1"
                                : (release ? "cmake --build --preset release 2>&1"
                                           : "cmake --build --preset debug 2>&1");

    DiagnosticList diags = {0};
    StringBuf raw_output = {0};

    int rc = run_captured_command(configure_cmd, &diags, &raw_output);
    if (rc != 0) {
        if (json_mode) {
            print_build_failure_json(preset, "cmake configure failed", &diags, &raw_output);
        } else {
            print_error(false, "cmake configure failed");
        }
        diag_list_free(&diags);
        buf_free(&raw_output);
        return EXIT_FAILURE;
    }

#if defined(_WIN32)
    if (!web) {
        stage_running_exe_if_target(preset);
    }
#endif

    diag_list_free(&diags);
    buf_free(&raw_output);

    rc = run_captured_command(build_cmd, &diags, &raw_output);
    if (rc != 0) {
        if (json_mode) {
            print_build_failure_json(preset, "cmake build failed", &diags, &raw_output);
        } else {
            print_error(false, "cmake build failed");
        }
        diag_list_free(&diags);
        buf_free(&raw_output);
        return EXIT_FAILURE;
    }

    diag_list_free(&diags);
    buf_free(&raw_output);

    if (json_mode) {
        fputs("{\"ok\":true,\"command\":\"build\",\"preset\":", stdout);
        write_json_string(stdout, preset);
        fputs("}\n", stdout);
    } else {
        printf("tattie: build succeeded (preset: %s)\n", preset);
    }
    return EXIT_SUCCESS;
#endif
}

static int reject_extra_args(int argc, char **argv, const char *cmd_name, bool json_mode) {
    for (int i = 0; i < argc; ++i) {
        if (strcmp(argv[i], "--json") == 0) {
            continue;
        }
        size_t len = strlen("unexpected argument for ") + strlen(cmd_name) + strlen(": '") +
                     strlen(argv[i]) + 2;
        char *msg = malloc(len);
        if (msg == NULL) {
            print_error(json_mode, "unexpected argument");
        } else {
            snprintf(msg, len, "unexpected argument for %s: '%s'", cmd_name, argv[i]);
            print_error(json_mode, msg);
            free(msg);
        }
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}

int tattie_cli_run(int argc, char **argv) {
    bool json_mode = false;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--json") == 0) {
            json_mode = true;
        }
    }

    int cmd_index = -1;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--json") == 0) {
            continue;
        }
        cmd_index = i;
        break;
    }

    if (cmd_index == -1) {
        print_help(json_mode);
        return EXIT_SUCCESS;
    }

    const char *cmd = argv[cmd_index];
    int sub_argc = argc - (cmd_index + 1);
    char **sub_argv = argv + cmd_index + 1;

    if (strcmp(cmd, "help") == 0 || strcmp(cmd, "--help") == 0 || strcmp(cmd, "-h") == 0) {
        if (reject_extra_args(sub_argc, sub_argv, "help", json_mode) != EXIT_SUCCESS) {
            return EXIT_FAILURE;
        }
        print_help(json_mode);
        return EXIT_SUCCESS;
    }

    if (strcmp(cmd, "version") == 0 || strcmp(cmd, "--version") == 0 || strcmp(cmd, "-v") == 0) {
        if (reject_extra_args(sub_argc, sub_argv, "version", json_mode) != EXIT_SUCCESS) {
            return EXIT_FAILURE;
        }
        print_version(json_mode);
        return EXIT_SUCCESS;
    }

    if (cmd[0] == '-') {
        print_error_with_arg(json_mode, "unknown global option '", cmd,
                             "' (run 'tattie --help' for usage)");
        return EXIT_FAILURE;
    }

    if (strcmp(cmd, "build") == 0) {
        return cmd_build(sub_argc, sub_argv, json_mode);
    }

    print_error_with_arg(json_mode, "unknown command '", cmd, "' (run 'tattie --help' for usage)");
    return EXIT_FAILURE;
}
