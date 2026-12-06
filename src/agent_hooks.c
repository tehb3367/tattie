#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "agent.h"
#include "cli_util.h"
#include "diag.h"
#include "fs.h"
#include "json_tree.h"
#include "jsonc.h"
#include "platform.h"
#include "scene.h"
#include "strbuf.h"
#include "test_file.h"

#define TT_HOOK_EXIT_FEEDBACK 2
#define TT_HOOK_ERR_CAPACITY 256u
#define TT_HOOK_MAX_DIAG_LINES 20u
#define TT_HOOK_MAX_TAIL_LINES 30u
#define TT_HOOK_MAX_REASON 6000u
#define TT_HOOK_MAX_STOP_BLOCKS 3
#define TT_HOOK_PHASE_HEADING "## Current Phase"
#define TT_HOOK_STATE_FILE TT_AGENT_STATE_DIR "/stop-hook.json"
#define TT_HOOK_BUILD_LOG TT_AGENT_STATE_DIR "/build.log"
#define TT_HOOK_TEST_LOG TT_AGENT_STATE_DIR "/test.log"
#define TT_HOOK_SCENE_EXTENSION ".jsonc"

typedef struct HookInput {
    char *text;
    TtJsoncDoc *doc;
    const TtJsoncValue *root;
} HookInput;

static bool read_hook_input(HookInput *input, const char *hook) {
    input->text = NULL;
    input->doc = NULL;
    input->root = NULL;
    size_t len = 0;
    if (!tt_platform_read_stdin(&input->text, &len)) {
        fprintf(stderr, "tattie agent hook %s: cannot read hook input from stdin\n", hook);
        return false;
    }
    size_t start = 0;
    while (start < len && (input->text[start] == ' ' || input->text[start] == '\n' ||
                           input->text[start] == '\r' || input->text[start] == '\t')) {
        ++start;
    }
    if (start == len) {
        return true;
    }
    TtJsoncError err;
    input->doc = tt_jsonc_parse(input->text, len, &err);
    if (input->doc == NULL) {
        fprintf(stderr, "<stdin>:%u:%u: error: invalid hook input for 'tattie agent hook %s': %s\n",
                (unsigned int)err.line, (unsigned int)err.col, hook, err.message);
        return false;
    }
    input->root = tt_jsonc_root(input->doc);
    if (input->root->kind != TT_JSONC_OBJECT) {
        fprintf(stderr, "<stdin>:%u:%u: error: hook input for 'tattie agent hook %s' must be a "
                        "JSON object\n",
                (unsigned int)input->root->line, (unsigned int)input->root->col, hook);
        return false;
    }
    return true;
}

static void free_hook_input(HookInput *input) {
    tt_jsonc_free(input->doc);
    free(input->text);
}

static const char *input_string(const HookInput *input, const char *key) {
    if (input->root == NULL) {
        return NULL;
    }
    return tt_jsonc_string(tt_jsonc_get(input->root, key), NULL);
}

static void write_json_line(const TtStrBuf *json) {
    fputs(tt_sb_cstr(json), stdout);
    fputc('\n', stdout);
}

static void emit_object_with_string(const char *key, const char *value) {
    TtStrBuf json;
    tt_sb_init(&json);
    tt_sb_append(&json, "{");
    tt_sb_append_json_string(&json, key);
    tt_sb_append(&json, ":");
    tt_sb_append_json_string(&json, value);
    tt_sb_append(&json, "}");
    write_json_line(&json);
    tt_sb_free(&json);
}

static void emit_hook_context(const char *event, const char *context) {
    TtStrBuf json;
    tt_sb_init(&json);
    tt_sb_append(&json, "{\"hookSpecificOutput\":{\"hookEventName\":");
    tt_sb_append_json_string(&json, event);
    tt_sb_append(&json, ",\"additionalContext\":");
    tt_sb_append_json_string(&json, context);
    tt_sb_append(&json, "}}");
    write_json_line(&json);
    tt_sb_free(&json);
}

static void emit_block(const char *reason) {
    TtStrBuf json;
    tt_sb_init(&json);
    tt_sb_append(&json, "{\"decision\":\"block\",\"reason\":");
    tt_sb_append_json_string(&json, reason);
    tt_sb_append(&json, "}");
    write_json_line(&json);
    tt_sb_free(&json);
}

static bool path_is_project_content(const char *relative) {
    if (strncmp(relative, "build/", 6u) == 0) {
        return false;
    }
    const char *segment = relative;
    while (segment != NULL && *segment != '\0') {
        if (segment[0] == '.') {
            return false;
        }
        const char *slash = strchr(segment, '/');
        segment = slash != NULL ? slash + 1 : NULL;
    }
    return true;
}

static char *resolve_edited_path(const char *file_path, const char *cwd) {
    bool absolute = file_path[0] == '/' || file_path[0] == '\\' ||
                    (file_path[0] != '\0' && file_path[1] == ':');
    if (absolute || cwd == NULL) {
        return tt_platform_absolute_path(file_path);
    }
    char *joined = tt_agent_join(cwd, file_path);
    if (joined == NULL) {
        return NULL;
    }
    char *resolved = tt_platform_absolute_path(joined);
    free(joined);
    return resolved;
}

static char *parent_dir(const char *path) {
    size_t len = strlen(path);
    char *dir = malloc(len + 1u);
    if (dir == NULL) {
        return NULL;
    }
    memcpy(dir, path, len + 1u);
    char *slash = strrchr(dir, '/');
    if (slash != NULL && slash != dir) {
        *slash = '\0';
    }
    return dir;
}

static void append_diags_text(TtStrBuf *out, const TtDiagnostics *diags, TtSeverity severity) {
    for (size_t i = 0; i < diags->count; ++i) {
        const TtDiagnostic *diag = &diags->items[i];
        if (diag->severity != severity) {
            continue;
        }
        tt_sb_append(out, diag->file);
        if (diag->line > 0u) {
            tt_sb_appendf(out, ":%u", (unsigned int)diag->line);
            if (diag->col > 0u) {
                tt_sb_appendf(out, ":%u", (unsigned int)diag->col);
            }
        }
        tt_sb_appendf(out, ": %s: %s\n", tt_severity_name(diag->severity), diag->message);
        if (diag->hint != NULL) {
            tt_sb_appendf(out, "  hint: %s\n", diag->hint);
        }
    }
}

static int check_edited_file(const char *root, const char *relative, bool json_mode) {
    if (!tt_platform_chdir(root)) {
        fprintf(stderr, "tattie agent hook post-tool-use: cannot change directory to '%s'\n", root);
        return TT_EXIT_FAILURE;
    }
    TtDiagnostics diags;
    tt_diag_init(&diags);
    if (tt_path_has_extension(relative, TT_TEST_EXTENSION)) {
        TtTestFile test_file;
        (void)tt_test_file_load(relative, &test_file, &diags);
        (void)tt_test_file_check_scene(relative, &test_file, &diags);
        tt_test_file_free(&test_file);
    } else {
        (void)tt_scene_load_file(NULL, relative, NULL, &diags);
    }
    if (diags.out_of_memory) {
        tt_diag_free(&diags);
        fputs("tattie agent hook post-tool-use: out of memory\n", stderr);
        return TT_EXIT_FAILURE;
    }
    size_t warnings = diags.count - diags.error_count;
    TtStrBuf text;
    tt_sb_init(&text);
    int rc = TT_EXIT_OK;
    if (diags.error_count > 0u) {
        append_diags_text(&text, &diags, TT_SEVERITY_ERROR);
        append_diags_text(&text, &diags, TT_SEVERITY_WARNING);
        tt_sb_appendf(&text,
                      "tattie check: %zu %s in %s. Fix %s now; `tattie check %s` re-runs this "
                      "validation.\n",
                      diags.error_count, diags.error_count == 1u ? "error" : "errors", relative,
                      diags.error_count == 1u ? "it" : "them", relative);
        if (json_mode) {
            emit_block(tt_sb_cstr(&text));
        } else {
            fputs(tt_sb_cstr(&text), stderr);
            rc = TT_HOOK_EXIT_FEEDBACK;
        }
    } else if (warnings > 0u) {
        append_diags_text(&text, &diags, TT_SEVERITY_WARNING);
        emit_hook_context("PostToolUse", tt_sb_cstr(&text));
    }
    tt_sb_free(&text);
    tt_diag_free(&diags);
    return rc;
}

int tt_agent_hook_post_tool_use(bool json_mode) {
    HookInput input;
    if (!read_hook_input(&input, "post-tool-use")) {
        free_hook_input(&input);
        return TT_EXIT_FAILURE;
    }
    const TtJsoncValue *tool_input =
        input.root != NULL ? tt_jsonc_get(input.root, "tool_input") : NULL;
    const char *file_path = tt_jsonc_string(tt_jsonc_get(tool_input, "file_path"), NULL);
    int rc = TT_EXIT_OK;
    if (file_path != NULL && tt_path_has_extension(file_path, TT_HOOK_SCENE_EXTENSION)) {
        char *absolute = resolve_edited_path(file_path, input_string(&input, "cwd"));
        char *dir = absolute != NULL ? parent_dir(absolute) : NULL;
        char *root = dir != NULL ? tt_agent_find_root(dir) : NULL;
        if (root != NULL && tt_fs_path_kind(absolute) == TT_PATH_FILE) {
            const char *relative = tt_agent_relative(root, absolute);
            if (relative != absolute && path_is_project_content(relative)) {
                rc = check_edited_file(root, relative, json_mode);
            }
        }
        free(root);
        free(dir);
        free(absolute);
    }
    free_hook_input(&input);
    return rc;
}

static void append_tail_lines(TtStrBuf *out, const char *text, size_t len, size_t max_lines) {
    while (len > 0u && (text[len - 1u] == '\n' || text[len - 1u] == '\r')) {
        --len;
    }
    size_t start = len;
    size_t lines = 0;
    while (start > 0u) {
        if (text[start - 1u] == '\n') {
            if (++lines == max_lines) {
                break;
            }
        }
        --start;
    }
    if (start > 0u) {
        tt_sb_append(out, "...\n");
    }
    tt_sb_append_n(out, text + start, len - start);
    tt_sb_append(out, "\n");
}

static void append_file_tail(TtStrBuf *out, const char *path, size_t max_lines) {
    char *data = NULL;
    size_t len = 0;
    if (tt_fs_read_file(path, &data, &len, NULL, 0u)) {
        append_tail_lines(out, data, len, max_lines);
        free(data);
    }
}

static bool append_diag_value(TtStrBuf *out, const char *root, const TtJsoncValue *diag) {
    const char *file = tt_jsonc_string(tt_jsonc_get(diag, "file"), "");
    const char *message = tt_jsonc_string(tt_jsonc_get(diag, "message"), "");
    const char *hint = tt_jsonc_string(tt_jsonc_get(diag, "hint"), NULL);
    const char *severity = tt_jsonc_string(tt_jsonc_get(diag, "severity"), "error");
    int64_t line = tt_jsonc_int(tt_jsonc_get(diag, "line"), 0);
    int64_t col = tt_jsonc_int(tt_jsonc_get(diag, "col"), 0);
    tt_sb_append(out, tt_agent_relative(root, file));
    if (line > 0) {
        tt_sb_appendf(out, ":%" PRId64, line);
        if (col > 0) {
            tt_sb_appendf(out, ":%" PRId64, col);
        }
    }
    tt_sb_appendf(out, ": %s: %s\n", severity, message);
    if (hint != NULL) {
        tt_sb_appendf(out, "  hint: %s\n", hint);
    }
    return true;
}

static size_t append_error_diags(TtStrBuf *out, const char *root, const TtJsoncValue *diags,
                                 size_t budget) {
    size_t written = 0;
    size_t total = 0;
    for (size_t i = 0; i < tt_jsonc_len(diags); ++i) {
        const TtJsoncValue *diag = tt_jsonc_at(diags, i);
        const char *severity = tt_jsonc_string(tt_jsonc_get(diag, "severity"), "error");
        if (strcmp(severity, "error") != 0) {
            continue;
        }
        total += 1u;
        if (written < budget) {
            append_diag_value(out, root, diag);
            written += 1u;
        }
    }
    if (total > written) {
        tt_sb_appendf(out, "... and %zu more\n", total - written);
    }
    return total;
}

typedef struct ChildRun {
    TtProcResult result;
    TtJsoncDoc *doc;
    const TtJsoncValue *json;
} ChildRun;

static bool run_child(const char *root, const char *binary, const char *command,
                      const char *log_relative, ChildRun *run) {
    run->doc = NULL;
    run->json = NULL;
    char *log_path = tt_agent_join(root, log_relative);
    const char *argv[4];
    argv[0] = binary;
    argv[1] = command;
    argv[2] = "--json";
    argv[3] = NULL;
    bool ok = tt_platform_run(argv, root, log_path, &run->result);
    free(log_path);
    if (!ok) {
        return false;
    }
    TtJsoncError err;
    run->doc = tt_jsonc_parse(run->result.out, run->result.out_len, &err);
    if (run->doc != NULL && tt_jsonc_root(run->doc)->kind == TT_JSONC_OBJECT) {
        run->json = tt_jsonc_root(run->doc);
    }
    return true;
}

static void free_child(ChildRun *run) {
    tt_jsonc_free(run->doc);
    tt_proc_result_free(&run->result);
}

static bool command_missing(const ChildRun *run) {
    if (run->result.exit_code != TT_EXIT_USAGE || run->json == NULL) {
        return false;
    }
    const char *error = tt_jsonc_string(tt_jsonc_get(run->json, "error"), "");
    return strncmp(error, "unknown command", 15u) == 0;
}

static void describe_build_failure(TtStrBuf *out, const char *root, const ChildRun *run) {
    tt_sb_append(out, "The debug build failed (`tattie build`). Fix these errors, then finish "
                      "again; the Stop hook re-runs the build and the tests.\n");
    size_t errors = 0;
    if (run->json != NULL) {
        errors = append_error_diags(out, root, tt_jsonc_get(run->json, "diagnostics"),
                                    TT_HOOK_MAX_DIAG_LINES);
    }
    if (errors > 0u) {
        return;
    }
    const char *error = run->json != NULL
                            ? tt_jsonc_string(tt_jsonc_get(run->json, "error"), NULL)
                            : NULL;
    if (error != NULL) {
        tt_sb_appendf(out, "%s\n", error);
    }
    const char *output =
        run->json != NULL ? tt_jsonc_string(tt_jsonc_get(run->json, "output"), NULL) : NULL;
    if (output != NULL) {
        append_tail_lines(out, output, strlen(output), TT_HOOK_MAX_TAIL_LINES);
    } else {
        char *log = tt_agent_join(root, TT_HOOK_BUILD_LOG);
        if (log != NULL) {
            append_file_tail(out, log, TT_HOOK_MAX_TAIL_LINES);
            free(log);
        }
    }
}

static bool test_failed(const TtJsoncValue *test) {
    const TtJsoncValue *ok = tt_jsonc_get(test, "ok");
    return ok != NULL && ok->kind == TT_JSONC_BOOL && !ok->as.boolean;
}

static void append_json_value(TtStrBuf *out, const char *label, const TtJsoncValue *value) {
    if (value == NULL || value->kind == TT_JSONC_NULL) {
        return;
    }
    TtJsonNode *node = tt_json_node_from_jsonc(value);
    if (node != NULL) {
        tt_sb_appendf(out, "    %s ", label);
        tt_json_node_write_compact(node, out);
        tt_sb_append(out, "\n");
        tt_json_node_free(node);
    }
}

static void append_test_failure(TtStrBuf *out, const char *file, const TtJsoncValue *test) {
    const char *name = tt_jsonc_string(tt_jsonc_get(test, "name"), "invalid test file");
    tt_sb_appendf(out, "FAIL %s: %s\n", file, name);
    const TtJsoncValue *failures = tt_jsonc_get(test, "failures");
    for (size_t i = 0; i < tt_jsonc_len(failures) && i < TT_HOOK_MAX_DIAG_LINES; ++i) {
        const TtJsoncValue *failure = tt_jsonc_at(failures, i);
        int64_t line = tt_jsonc_int(tt_jsonc_get(failure, "line"), 0);
        int64_t col = tt_jsonc_int(tt_jsonc_get(failure, "col"), 0);
        tt_sb_appendf(out, "  %s", file);
        if (line > 0) {
            tt_sb_appendf(out, ":%" PRId64 ":%" PRId64, line, col);
        }
        tt_sb_appendf(out, ": %s\n", tt_jsonc_string(tt_jsonc_get(failure, "message"), ""));
        append_json_value(out, "expected", tt_jsonc_get(failure, "expected"));
        append_json_value(out, "actual  ", tt_jsonc_get(failure, "actual"));
        const char *hint = tt_jsonc_string(tt_jsonc_get(failure, "hint"), NULL);
        if (hint != NULL) {
            tt_sb_appendf(out, "    hint: %s\n", hint);
        }
    }
}

typedef struct TestSummary {
    size_t total;
    size_t failed;
} TestSummary;

static TestSummary summarize_tests(const char *root, const TtJsoncValue *json, TtStrBuf *details) {
    TestSummary summary = {0u, 0u};
    const TtJsoncValue *tests = tt_jsonc_get(json, "tests");
    summary.total = tt_jsonc_len(tests);
    for (size_t i = 0; i < summary.total; ++i) {
        const TtJsoncValue *test = tt_jsonc_at(tests, i);
        if (!test_failed(test)) {
            continue;
        }
        summary.failed += 1u;
        if (details != NULL) {
            const char *file = tt_jsonc_string(tt_jsonc_get(test, "file"), "");
            append_test_failure(details, tt_agent_relative(root, file), test);
        }
    }
    return summary;
}

static void describe_test_failure(TtStrBuf *out, const char *root, const ChildRun *run) {
    tt_sb_append(out, "The headless tests failed (`tattie test`). Fix the failures (or the code "
                      "they exercise), then finish again; the Stop hook re-runs the build and "
                      "the tests.\n");
    size_t before = out->len;
    if (run->json != NULL) {
        TestSummary summary = summarize_tests(root, run->json, out);
        if (summary.total > 0u) {
            tt_sb_appendf(out, "%zu of %zu tests failing\n", summary.failed, summary.total);
        }
        const char *error = tt_jsonc_string(tt_jsonc_get(run->json, "error"), NULL);
        if (error != NULL) {
            tt_sb_appendf(out, "%s\n", error);
        }
    }
    if (out->len == before) {
        tt_sb_appendf(out, "tattie test exited with code %d\n", run->result.exit_code);
        if (run->result.out_len > 0u) {
            append_tail_lines(out, run->result.out, run->result.out_len, TT_HOOK_MAX_TAIL_LINES);
        }
        char *log = tt_agent_join(root, TT_HOOK_TEST_LOG);
        if (log != NULL) {
            append_file_tail(out, log, TT_HOOK_MAX_TAIL_LINES);
            free(log);
        }
    }
}

static void truncate_reason(TtStrBuf *reason) {
    if (reason->len <= TT_HOOK_MAX_REASON) {
        return;
    }
    size_t cut = TT_HOOK_MAX_REASON;
    while (cut > 0u && reason->data[cut - 1u] != '\n') {
        --cut;
    }
    reason->len = cut;
    reason->data[cut] = '\0';
    tt_sb_append(reason, "... (truncated; run the command yourself for the full output)\n");
}

static char *binary_path(const char *root) {
    return tt_agent_join(root, TT_AGENT_BINARY_PATH TT_EXE_SUFFIX);
}

typedef struct StopState {
    char session[128];
    char fingerprint[24];
    int blocks;
} StopState;

static bool load_stop_state(const char *path, StopState *state) {
    memset(state, 0, sizeof *state);
    char *data = NULL;
    size_t len = 0;
    if (tt_fs_path_kind(path) != TT_PATH_FILE || !tt_fs_read_file(path, &data, &len, NULL, 0u)) {
        return false;
    }
    TtJsoncError err;
    TtJsoncDoc *doc = tt_jsonc_parse(data, len, &err);
    free(data);
    if (doc == NULL) {
        return false;
    }
    const TtJsoncValue *root = tt_jsonc_root(doc);
    snprintf(state->session, sizeof state->session, "%s",
             tt_jsonc_string(tt_jsonc_get(root, "session_id"), ""));
    snprintf(state->fingerprint, sizeof state->fingerprint, "%s",
             tt_jsonc_string(tt_jsonc_get(root, "fingerprint"), ""));
    int64_t blocks = tt_jsonc_int(tt_jsonc_get(root, "blocks"), 0);
    state->blocks = blocks > 0 && blocks < 1000 ? (int)blocks : 0;
    tt_jsonc_free(doc);
    return true;
}

static void save_stop_state(const char *root, const char *path, const StopState *state) {
    char *dir = tt_agent_join(root, TT_AGENT_STATE_DIR);
    if (dir == NULL || !tt_platform_make_dirs(dir, NULL, 0u)) {
        free(dir);
        return;
    }
    free(dir);
    TtStrBuf json;
    tt_sb_init(&json);
    tt_sb_append(&json, "{\n  \"session_id\": ");
    tt_sb_append_json_string(&json, state->session);
    tt_sb_appendf(&json, ",\n  \"blocks\": %d,\n  \"fingerprint\": ", state->blocks);
    tt_sb_append_json_string(&json, state->fingerprint);
    tt_sb_append(&json, "\n}\n");
    if (!json.failed) {
        (void)tt_platform_write_file(path, json.data, json.len, NULL, 0u);
    }
    tt_sb_free(&json);
}

static void clear_stop_state(const char *path) {
    if (tt_fs_path_kind(path) == TT_PATH_FILE) {
        (void)remove(path);
    }
}

static bool input_flag(const HookInput *input, const char *key) {
    return input->root != NULL && tt_jsonc_bool(tt_jsonc_get(input->root, key), false);
}

static void decide_stop(const HookInput *input, const char *root, const char *state_path,
                        TtStrBuf *reason) {
    truncate_reason(reason);
    char fingerprint[24];
    snprintf(fingerprint, sizeof fingerprint, "%016" PRIx64,
             tt_agent_hash(reason->data, reason->len));
    const char *session = input_string(input, "session_id");
    bool active = input_flag(input, "stop_hook_active");
    StopState previous;
    bool have_previous = load_stop_state(state_path, &previous) &&
                         strcmp(previous.session, session != NULL ? session : "") == 0;
    int blocks = active && have_previous ? previous.blocks : 0;
    bool same_failure = active && have_previous && strcmp(previous.fingerprint, fingerprint) == 0;
    if (same_failure || blocks >= TT_HOOK_MAX_STOP_BLOCKS) {
        clear_stop_state(state_path);
        TtStrBuf message;
        tt_sb_init(&message);
        tt_sb_appendf(&message,
                      "tattie Stop hook: build or tests still failing after sending Claude back "
                      "%d %s (%s); letting it stop. Run `tattie build` and `tattie test` to see "
                      "the errors.",
                      blocks, blocks == 1 ? "time" : "times",
                      same_failure ? "the last retry changed nothing" : "retry limit reached");
        emit_object_with_string("systemMessage", tt_sb_cstr(&message));
        tt_sb_free(&message);
        return;
    }
    StopState next;
    memset(&next, 0, sizeof next);
    snprintf(next.session, sizeof next.session, "%s", session != NULL ? session : "");
    snprintf(next.fingerprint, sizeof next.fingerprint, "%s", fingerprint);
    next.blocks = blocks + 1;
    save_stop_state(root, state_path, &next);
    emit_block(tt_sb_cstr(reason));
}

static void stop_infrastructure_problem(const char *message) {
    emit_object_with_string("systemMessage", message);
}

int tt_agent_hook_stop(bool json_mode) {
    (void)json_mode;
    HookInput input;
    if (!read_hook_input(&input, "stop")) {
        free_hook_input(&input);
        return TT_EXIT_FAILURE;
    }
    char *root = tt_agent_hook_root(input.root);
    if (root == NULL) {
        free_hook_input(&input);
        return TT_EXIT_OK;
    }
    char *binary = binary_path(root);
    char *state_path = tt_agent_join(root, TT_HOOK_STATE_FILE);
    char *state_dir = tt_agent_join(root, TT_AGENT_STATE_DIR);
    if (binary == NULL || state_path == NULL || state_dir == NULL) {
        free(binary);
        free(state_path);
        free(state_dir);
        free(root);
        free_hook_input(&input);
        return TT_EXIT_FAILURE;
    }
    (void)tt_platform_make_dirs(state_dir, NULL, 0u);
    free(state_dir);

    TtStrBuf reason;
    tt_sb_init(&reason);
    ChildRun build;
    if (!run_child(root, binary, "build", TT_HOOK_BUILD_LOG, &build)) {
        stop_infrastructure_problem("tattie Stop hook: could not start " TT_AGENT_BINARY_PATH
                                    " to build; skipped the build and test check. Build it "
                                    "with `cmake --preset debug && cmake --build --preset "
                                    "debug`.");
    } else if (build.result.exit_code != TT_EXIT_OK) {
        describe_build_failure(&reason, root, &build);
    } else {
        ChildRun test;
        if (!run_child(root, binary, "test", TT_HOOK_TEST_LOG, &test)) {
            stop_infrastructure_problem("tattie Stop hook: could not start the freshly built "
                                        TT_AGENT_BINARY_PATH " to run tests.");
        } else if (test.result.exit_code != TT_EXIT_OK && !command_missing(&test)) {
            describe_test_failure(&reason, root, &test);
        }
        free_child(&test);
    }
    free_child(&build);

    if (reason.len > 0u) {
        decide_stop(&input, root, state_path, &reason);
    } else {
        clear_stop_state(state_path);
    }
    tt_sb_free(&reason);
    free(state_path);
    free(binary);
    free(root);
    free_hook_input(&input);
    return TT_EXIT_OK;
}

static bool append_phase(TtStrBuf *out, const char *root) {
    char *path = tt_agent_join(root, "AGENTS.md");
    char *data = NULL;
    size_t len = 0;
    bool read = path != NULL && tt_fs_read_file(path, &data, &len, NULL, 0u);
    free(path);
    if (!read) {
        return false;
    }
    const char *heading = strstr(data, TT_HOOK_PHASE_HEADING "\n");
    if (heading == NULL) {
        heading = strstr(data, TT_HOOK_PHASE_HEADING "\r\n");
    }
    bool found = false;
    if (heading != NULL) {
        const char *line = strchr(heading, '\n');
        while (line != NULL && !found) {
            line += 1;
            const char *end = strchr(line, '\n');
            size_t line_len = end != NULL ? (size_t)(end - line) : strlen(line);
            while (line_len > 0u && line[line_len - 1u] == '\r') {
                --line_len;
            }
            if (line_len >= 2u && line[0] == '#' && line[1] == '#') {
                break;
            }
            if (line_len > 0u) {
                tt_sb_append(out, "- Current phase: ");
                for (size_t i = 0; i < line_len; ++i) {
                    if (line[i] == '*' && i + 1u < line_len && line[i + 1u] == '*') {
                        ++i;
                        continue;
                    }
                    tt_sb_append_n(out, &line[i], 1u);
                }
                tt_sb_append(out, "\n");
                found = true;
            }
            line = end;
        }
    }
    free(data);
    return found;
}

static void append_test_status(TtStrBuf *out, const char *root) {
    char *binary = binary_path(root);
    if (binary == NULL) {
        return;
    }
    ChildRun test;
    bool started = run_child(root, binary, "test", TT_HOOK_TEST_LOG, &test);
    free(binary);
    if (!started) {
        tt_sb_append(out, "- Tests: not run (" TT_AGENT_BINARY_PATH " could not be started)\n");
        return;
    }
    if (command_missing(&test)) {
        tt_sb_append(out, "- Tests: `tattie test` is not available in this build\n");
    } else if (test.json == NULL) {
        tt_sb_appendf(out, "- Tests: `tattie test` exited with code %d without JSON output\n",
                      test.result.exit_code);
    } else {
        TtStrBuf details;
        tt_sb_init(&details);
        TestSummary summary = summarize_tests(root, test.json, &details);
        const TtJsoncValue *shots = tt_jsonc_get(test.json, "shots");
        int64_t skipped = tt_jsonc_int(tt_jsonc_get(shots, "skipped"), 0);
        if (test.result.exit_code == TT_EXIT_OK && skipped > 0) {
            tt_sb_appendf(out,
                          "- Tests: none failing out of %zu (`tattie test`, current debug build); "
                          "%" PRId64 " visual %s skipped, run `tattie test --visual` after "
                          "touching rendering, shaders or scenes\n",
                          summary.total, skipped, skipped == 1 ? "check" : "checks");
        } else if (test.result.exit_code == TT_EXIT_OK) {
            tt_sb_appendf(out, "- Tests: all %zu passing (`tattie test`, current debug build)\n",
                          summary.total);
        } else {
            tt_sb_appendf(out, "- Tests: %zu of %zu failing (`tattie test`, current debug build)\n",
                          summary.failed, summary.total);
            const char *cursor = tt_sb_cstr(&details);
            size_t lines = 0;
            while (*cursor != '\0' && lines < TT_HOOK_MAX_DIAG_LINES) {
                const char *end = strchr(cursor, '\n');
                size_t line_len = end != NULL ? (size_t)(end - cursor) : strlen(cursor);
                tt_sb_append(out, "  ");
                tt_sb_append_n(out, cursor, line_len);
                tt_sb_append(out, "\n");
                lines += 1u;
                cursor = end != NULL ? end + 1 : cursor + line_len;
            }
        }
        tt_sb_free(&details);
    }
    free_child(&test);
}

static void append_screenshot(TtStrBuf *out, const char *root) {
    char *dir = tt_agent_join(root, TT_AGENT_SHOTS_DIR);
    char *newest = dir != NULL ? tt_platform_newest_file(dir, ".png") : NULL;
    if (newest != NULL) {
        tt_sb_appendf(out, "- Latest screenshot: %s\n", tt_agent_relative(root, newest));
    } else {
        tt_sb_append(out, "- Latest screenshot: none (" TT_AGENT_SHOTS_DIR "/ has no PNGs; "
                          "run `tattie shot <scene>` to make one)\n");
    }
    free(newest);
    free(dir);
}

static void append_skill_status(TtStrBuf *out, const char *root) {
    char *path = tt_agent_join(root, TT_AGENT_SKILL_PATH);
    TtStrBuf rendered;
    tt_sb_init(&rendered);
    char *data = NULL;
    size_t len = 0;
    if (path != NULL && tt_agent_skill_render(&rendered)) {
        if (tt_fs_path_kind(path) != TT_PATH_FILE) {
            tt_sb_append(out, "- Skill: " TT_AGENT_SKILL_PATH " is missing; run `tattie agent "
                              "install`\n");
        } else if (tt_fs_read_file(path, &data, &len, NULL, 0u) &&
                   tt_agent_skill_classify(data, len, rendered.data, rendered.len) ==
                       TT_SKILL_GENERATED) {
            tt_sb_append(out, "- Skill: " TT_AGENT_SKILL_PATH " is older than this binary; run "
                              "`tattie agent install`\n");
        }
    }
    free(data);
    tt_sb_free(&rendered);
    free(path);
}

int tt_agent_hook_session_start(bool json_mode) {
    HookInput input;
    if (!read_hook_input(&input, "session-start")) {
        free_hook_input(&input);
        return TT_EXIT_FAILURE;
    }
    char *root = tt_agent_hook_root(input.root);
    if (root == NULL) {
        free_hook_input(&input);
        return TT_EXIT_OK;
    }
    TtStrBuf context;
    tt_sb_init(&context);
    tt_sb_append(&context, "Tattie engine context (from `tattie agent hook session-start`):\n");
    if (!append_phase(&context, root)) {
        tt_sb_append(&context, "- Current phase: unknown (no '" TT_HOOK_PHASE_HEADING
                               "' section in AGENTS.md)\n");
    }
    append_test_status(&context, root);
    append_screenshot(&context, root);
    append_skill_status(&context, root);
    tt_sb_append(&context, "- Use the `tattie` skill for the CLI. Hooks check edited .jsonc files "
                           "and run `tattie build` + `tattie test` when you stop.\n");
    if (json_mode) {
        emit_hook_context("SessionStart", tt_sb_cstr(&context));
    } else {
        fputs(tt_sb_cstr(&context), stdout);
    }
    tt_sb_free(&context);
    free(root);
    free_hook_input(&input);
    return TT_EXIT_OK;
}
