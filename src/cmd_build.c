#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include "cli_util.h"

#include <ctype.h>
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "diag.h"
#include "fs.h"
#include "json_out.h"

#if !defined(TATTIE_PLATFORM_WEB)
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
#endif

#ifndef TATTIE_SOURCE_DIR
#define TATTIE_SOURCE_DIR "."
#endif

#if !defined(TATTIE_PLATFORM_WEB)
typedef struct {
    char *data;
    size_t len;
    size_t capacity;
} StringBuf;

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

typedef struct {
    const char *prefix;
    TtSeverity severity;
} SeverityPrefix;

static const SeverityPrefix severity_prefixes[] = {
    {"fatal error", TT_SEVERITY_ERROR},
    {"error", TT_SEVERITY_ERROR},
    {"warning", TT_SEVERITY_WARNING},
};

static bool match_severity(const char *s, const char **rest, TtSeverity *severity) {
    for (size_t i = 0; i < sizeof(severity_prefixes) / sizeof(severity_prefixes[0]); ++i) {
        size_t n = strlen(severity_prefixes[i].prefix);
        if (strncmp(s, severity_prefixes[i].prefix, n) == 0) {
            *rest = s + n;
            *severity = severity_prefixes[i].severity;
            return true;
        }
    }
    return false;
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

static bool parse_number_until(const char *start, char terminator, uint32_t *out,
                               const char **end) {
    if (!isdigit((unsigned char)*start)) {
        return false;
    }
    char *stop = NULL;
    long value = strtol(start, &stop, 10);
    if (stop == start || value <= 0 || value > INT_MAX || *stop != terminator) {
        return false;
    }
    *out = (uint32_t)value;
    *end = stop;
    return true;
}

static bool parse_posix_diag(const char *line, TtDiagnostics *out) {
    const char *p = line;
    if (isalpha((unsigned char)p[0]) && p[1] == ':' && (p[2] == '\\' || p[2] == '/')) {
        p += 2;
    }
    const char *colon1 = strchr(p, ':');
    if (colon1 == NULL || colon1 == line) {
        return false;
    }
    uint32_t line_no = 0;
    uint32_t col_no = 0;
    const char *end = NULL;
    if (!parse_number_until(colon1 + 1, ':', &line_no, &end)) {
        return false;
    }
    const char *after = end + 1;
    if (parse_number_until(after, ':', &col_no, &end)) {
        after = end + 1;
    }
    const char *rest = NULL;
    TtSeverity severity = TT_SEVERITY_ERROR;
    if (!match_severity(skip_spaces(after), &rest, &severity) || *rest != ':') {
        return false;
    }
    const char *msg = skip_spaces(rest + 1);
    size_t msg_len = trimmed_len(msg);
    if (msg_len == 0) {
        return false;
    }
    return tt_diag_add_n(out, severity, line, (size_t)(colon1 - line), line_no, col_no, msg,
                         msg_len);
}

static bool parse_msvc_diag_at(const char *line, const char *open, TtDiagnostics *out) {
    const char *num_start = open + 1;
    if (!isdigit((unsigned char)*num_start)) {
        return false;
    }
    char *end_line = NULL;
    long line_no = strtol(num_start, &end_line, 10);
    if (end_line == num_start || line_no <= 0 || line_no > INT_MAX) {
        return false;
    }
    long col_no = 0;
    const char *close = end_line;
    if (*close == ',') {
        char *end_col = NULL;
        col_no = strtol(close + 1, &end_col, 10);
        if (end_col == close + 1 || col_no < 0 || col_no > INT_MAX) {
            return false;
        }
        close = end_col;
    }
    if (close[0] != ')' || close[1] != ':') {
        return false;
    }
    const char *rest = NULL;
    TtSeverity severity = TT_SEVERITY_ERROR;
    if (!match_severity(skip_spaces(close + 2), &rest, &severity) || *rest != ' ') {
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
    return tt_diag_add_n(out, severity, line, (size_t)(open - line), (uint32_t)line_no,
                         (uint32_t)col_no, code, msg_len);
}

static bool parse_msvc_diag(const char *line, TtDiagnostics *out) {
    for (const char *open = strchr(line, '('); open != NULL; open = strchr(open + 1, '(')) {
        if (open != line && parse_msvc_diag_at(line, open, out)) {
            return true;
        }
    }
    return false;
}

static void parse_diagnostics_line(const char *line, TtDiagnostics *out) {
    if (!parse_posix_diag(line, out)) {
        (void)parse_msvc_diag(line, out);
    }
}

static void print_build_failure_json(const char *preset, const char *error_msg,
                                     const TtDiagnostics *diags, const StringBuf *raw_output) {
    fputs("{\"ok\":false,\"command\":\"build\",\"preset\":", stdout);
    tt_json_write_string(stdout, preset);
    fputs(",\"error\":", stdout);
    tt_json_write_string(stdout, error_msg);
    fputs(",\"diagnostics\":", stdout);
    tt_diag_write_json_array(stdout, diags);
    if (diags->count == 0 && raw_output->data != NULL && raw_output->len > 0) {
        fputs(",\"output\":", stdout);
        tt_json_write_string(stdout, raw_output->data);
    }
    fputs("}\n", stdout);
}

static int run_captured_command(const char *cmd, TtDiagnostics *diags, StringBuf *raw_output) {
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
#define EMSDK_PATH_SEPARATOR ';'
#define EMSDK_DIR_SEPARATOR "\\"
#define EMSDK_EMCMAKE "emcmake.bat"
#define EMSDK_ENV_SCRIPT "emsdk_env.bat"
#define EMSDK_HOME_VAR "USERPROFILE"
#else
#define EMSDK_PATH_SEPARATOR ':'
#define EMSDK_DIR_SEPARATOR "/"
#define EMSDK_EMCMAKE "emcmake"
#define EMSDK_ENV_SCRIPT "emsdk_env.sh"
#define EMSDK_HOME_VAR "HOME"
#endif

#define EMSDK_PATH_CAPACITY 1024u
#define EMSDK_COMMAND_CAPACITY 2048u

static bool emcmake_on_path(void) {
    const char *path = getenv("PATH");
    if (path == NULL) {
        return false;
    }
    while (*path != '\0') {
        const char *end = strchr(path, EMSDK_PATH_SEPARATOR);
        size_t len = end != NULL ? (size_t)(end - path) : strlen(path);
        if (len > 0u) {
            char candidate[EMSDK_PATH_CAPACITY];
            int n = snprintf(candidate, sizeof candidate, "%.*s" EMSDK_DIR_SEPARATOR "%s", (int)len,
                             path, EMSDK_EMCMAKE);
            if (n > 0 && (size_t)n < sizeof candidate &&
                tt_fs_path_kind(candidate) == TT_PATH_FILE) {
                return true;
            }
        }
        if (end == NULL) {
            break;
        }
        path = end + 1;
    }
    return false;
}

static bool emsdk_env_in(const char *dir, char *out, size_t out_size) {
    if (dir == NULL || dir[0] == '\0' || strchr(dir, '"') != NULL || strchr(dir, '\'') != NULL) {
        return false;
    }
    int n = snprintf(out, out_size, "%s" EMSDK_DIR_SEPARATOR "%s", dir, EMSDK_ENV_SCRIPT);
    return n > 0 && (size_t)n < out_size && tt_fs_path_kind(out) == TT_PATH_FILE;
}

static bool find_emsdk_env(char *out, size_t out_size) {
    if (emsdk_env_in(getenv("EMSDK"), out, out_size)) {
        return true;
    }
    const char *home = getenv(EMSDK_HOME_VAR);
    if (home == NULL || home[0] == '\0') {
        return false;
    }
    char dir[EMSDK_PATH_CAPACITY];
    int n = snprintf(dir, sizeof dir, "%s" EMSDK_DIR_SEPARATOR "emsdk", home);
    return n > 0 && (size_t)n < sizeof dir && emsdk_env_in(dir, out, out_size);
}

static bool web_command(const char *env_script, const char *command, char *out, size_t out_size) {
    int n = 0;
    if (env_script == NULL) {
        n = snprintf(out, out_size, "%s 2>&1", command);
    } else {
#if defined(_WIN32)
        n = snprintf(out, out_size, "call \"%s\" >nul 2>&1 && %s 2>&1", env_script, command);
#else
        n = snprintf(out, out_size, ". '%s' >/dev/null 2>&1 && %s 2>&1", env_script, command);
#endif
    }
    return n > 0 && (size_t)n < out_size;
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

static bool stage_running_exe_if_target(const char *preset, char exe_path[MAX_PATH]) {
    DWORD len = GetModuleFileNameA(NULL, exe_path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        return false;
    }
    char target_suffix[128];
    snprintf(target_suffix, sizeof(target_suffix), "\\build\\%s\\tattie.exe", preset);
    if (!path_ends_with_ci(exe_path, target_suffix)) {
        return false;
    }
    char old_path[MAX_PATH + 8];
    snprintf(old_path, sizeof(old_path), "%s.old", exe_path);
    return MoveFileExA(exe_path, old_path, MOVEFILE_REPLACE_EXISTING) != 0;
}

static void restore_staged_exe_if_missing(const char *exe_path) {
    if (GetFileAttributesA(exe_path) != INVALID_FILE_ATTRIBUTES) {
        return;
    }
    char old_path[MAX_PATH + 8];
    snprintf(old_path, sizeof(old_path), "%s.old", exe_path);
    (void)CopyFileA(old_path, exe_path, TRUE);
}
#endif
#endif

int tt_cmd_build(int argc, char **argv, bool json_mode) {
    bool web = false;
    bool release = false;

    for (int i = 0; i < argc; ++i) {
        if (tt_cli_is_json_flag(argv[i])) {
            continue;
        }
        if (strcmp(argv[i], "--web") == 0) {
            web = true;
        } else if (strcmp(argv[i], "--release") == 0) {
            release = true;
        } else {
            return tt_cli_usage_error(json_mode, "build",
                                      "unknown option for build: '%s' (expected --web, --release, "
                                      "--json)",
                                      argv[i]);
        }
    }

    if (web && release) {
        return tt_cli_usage_error(
            json_mode, "build",
            "options --web and --release cannot be combined (web preset is always Release)");
    }

#ifdef TATTIE_PLATFORM_WEB
    (void)web;
    (void)release;
    tt_cli_error(json_mode, "build", "tattie build is only available on native desktop builds");
    return TT_EXIT_FAILURE;
#else
    if (tattie_chdir(TATTIE_SOURCE_DIR) != 0) {
        tt_cli_error(json_mode, "build", "failed to change directory to source root: '%s'",
                     TATTIE_SOURCE_DIR);
        return TT_EXIT_FAILURE;
    }

    const char *preset = web ? "web" : (release ? "release" : "debug");
    const char *configure_cmd =
        release ? "cmake --preset release 2>&1" : "cmake --preset debug 2>&1";
    const char *build_cmd =
        release ? "cmake --build --preset release 2>&1" : "cmake --build --preset debug 2>&1";
    char web_configure[EMSDK_COMMAND_CAPACITY];
    char web_build[EMSDK_COMMAND_CAPACITY];
    if (web) {
        char env_script[EMSDK_PATH_CAPACITY] = "";
        const char *script = NULL;
        if (!emcmake_on_path()) {
            if (!find_emsdk_env(env_script, sizeof env_script)) {
                tt_cli_error(json_mode, "build",
                             "Emscripten not found: put emcmake on PATH, set EMSDK to an "
                             "activated emsdk, or install emsdk at ~/emsdk");
                return TT_EXIT_FAILURE;
            }
            script = env_script;
        }
        if (!web_command(script, "emcmake cmake --preset web", web_configure,
                         sizeof web_configure) ||
            !web_command(script, "cmake --build --preset web", web_build, sizeof web_build)) {
            tt_cli_error(json_mode, "build", "emsdk path is too long: '%s'", env_script);
            return TT_EXIT_FAILURE;
        }
        configure_cmd = web_configure;
        build_cmd = web_build;
    }

    TtDiagnostics diags;
    tt_diag_init(&diags);
    StringBuf raw_output = {0};

    int rc = run_captured_command(configure_cmd, &diags, &raw_output);
    if (rc != 0) {
        if (json_mode) {
            print_build_failure_json(preset, "cmake configure failed", &diags, &raw_output);
        } else {
            tt_cli_error(false, "build", "cmake configure failed");
        }
        tt_diag_free(&diags);
        buf_free(&raw_output);
        return TT_EXIT_FAILURE;
    }

#if defined(_WIN32)
    char staged_exe[MAX_PATH] = {0};
    bool staged = !web && stage_running_exe_if_target(preset, staged_exe);
#endif

    tt_diag_free(&diags);
    buf_free(&raw_output);

    rc = run_captured_command(build_cmd, &diags, &raw_output);
#if defined(_WIN32)
    if (rc != 0 && staged) {
        restore_staged_exe_if_missing(staged_exe);
    }
#endif
    if (rc != 0) {
        if (json_mode) {
            print_build_failure_json(preset, "cmake build failed", &diags, &raw_output);
        } else {
            tt_cli_error(false, "build", "cmake build failed");
        }
        tt_diag_free(&diags);
        buf_free(&raw_output);
        return TT_EXIT_FAILURE;
    }

    tt_diag_free(&diags);
    buf_free(&raw_output);

    if (json_mode) {
        fputs("{\"ok\":true,\"command\":\"build\",\"preset\":", stdout);
        tt_json_write_string(stdout, preset);
        if (web) {
            fputs(",\"page\":\"build/web/tattie.html\"", stdout);
        }
        fputs("}\n", stdout);
    } else if (web) {
        printf("tattie: build succeeded (preset: web); run 'tattie serve' to open "
               "build/web/tattie.html in a browser\n");
    } else {
        printf("tattie: build succeeded (preset: %s)\n", preset);
    }
    return TT_EXIT_OK;
#endif
}
