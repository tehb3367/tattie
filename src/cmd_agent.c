#include "cli_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "agent.h"
#include "diag.h"
#include "fs.h"
#include "json_out.h"
#include "json_tree.h"
#include "jsonc.h"
#include "platform.h"
#include "strbuf.h"

#define TT_AGENT_PROJECT_MARKER "project(tattie"
#define TT_AGENT_ERR_CAPACITY 256u
#define TT_AGENT_COMMAND "${CLAUDE_PROJECT_DIR}/" TT_AGENT_BINARY_PATH
#define TT_AGENT_HOOK_COUNT 3u

typedef struct HookSpec {
    const char *event;
    const char *matcher;
    const char *subcommand;
    int timeout;
    const char *status_message;
} HookSpec;

static const HookSpec hook_specs[TT_AGENT_HOOK_COUNT] = {
    {"PostToolUse", "Edit|Write", "post-tool-use", 60, NULL},
    {"Stop", NULL, "stop", 0, "tattie: building and running tests"},
    {"SessionStart", NULL, "session-start", 120, NULL},
};

typedef enum FileStatus {
    FILE_CREATED,
    FILE_UPDATED,
    FILE_UNCHANGED,
    FILE_KEPT
} FileStatus;

typedef struct PlannedFile {
    const char *relative;
    char *path;
    TtStrBuf content;
    FileStatus status;
    const char *note;
} PlannedFile;

static const char *status_name(FileStatus status) {
    switch (status) {
    case FILE_CREATED:
        return "created";
    case FILE_UPDATED:
        return "updated";
    case FILE_UNCHANGED:
        return "unchanged";
    case FILE_KEPT:
        return "kept";
    }
    return "unchanged";
}

uint64_t tt_agent_hash(const char *data, size_t len) {
    uint64_t hash = 0xcbf29ce484222325u;
    for (size_t i = 0; i < len; ++i) {
        if (data[i] == '\r') {
            continue;
        }
        hash ^= (uint64_t)(unsigned char)data[i];
        hash *= 0x100000001b3u;
    }
    return hash;
}

bool tt_agent_text_equal(const char *a, size_t a_len, const char *b, size_t b_len) {
    size_t i = 0;
    size_t j = 0;
    for (;;) {
        while (i < a_len && a[i] == '\r') {
            ++i;
        }
        while (j < b_len && b[j] == '\r') {
            ++j;
        }
        if (i == a_len || j == b_len) {
            return i == a_len && j == b_len;
        }
        if (a[i] != b[j]) {
            return false;
        }
        ++i;
        ++j;
    }
}

char *tt_agent_join(const char *root, const char *relative) {
    size_t total = strlen(root) + 1u + strlen(relative) + 1u;
    char *path = malloc(total);
    if (path != NULL) {
        snprintf(path, total, "%s/%s", root, relative);
    }
    return path;
}

const char *tt_agent_relative(const char *root, const char *path) {
    size_t root_len = strlen(root);
    if (strncmp(path, root, root_len) == 0 && path[root_len] == '/') {
        return path + root_len + 1u;
    }
    return path;
}

static bool is_project_root(const char *dir) {
    char *cmake = tt_agent_join(dir, "CMakeLists.txt");
    if (cmake == NULL) {
        return false;
    }
    char *data = NULL;
    size_t len = 0;
    bool found = false;
    if (tt_fs_path_kind(cmake) == TT_PATH_FILE && tt_fs_read_file(cmake, &data, &len, NULL, 0u)) {
        found = strstr(data, TT_AGENT_PROJECT_MARKER) != NULL;
        free(data);
    }
    free(cmake);
    return found;
}

char *tt_agent_find_root(const char *start) {
    char *dir = tt_platform_absolute_path(start);
    if (dir == NULL) {
        return NULL;
    }
    for (;;) {
        if (is_project_root(dir)) {
            return dir;
        }
        char *slash = strrchr(dir, '/');
        if (slash == NULL || (slash == dir && dir[1] == '\0')) {
            break;
        }
        if (slash == dir || (slash == dir + 2 && dir[1] == ':')) {
            if (slash[1] == '\0') {
                break;
            }
            slash[1] = '\0';
        } else {
            *slash = '\0';
        }
    }
    free(dir);
    return NULL;
}

char *tt_agent_hook_root(const TtJsoncValue *input) {
    const char *project_dir = getenv("CLAUDE_PROJECT_DIR");
    if (project_dir != NULL && project_dir[0] != '\0') {
        char *root = tt_agent_find_root(project_dir);
        if (root != NULL) {
            return root;
        }
    }
    const char *cwd = input != NULL ? tt_jsonc_string(tt_jsonc_get(input, "cwd"), NULL) : NULL;
    if (cwd != NULL && cwd[0] != '\0') {
        char *root = tt_agent_find_root(cwd);
        if (root != NULL) {
            return root;
        }
    }
    return tt_agent_find_root(".");
}

static bool is_our_handler(const TtJsonNode *handler) {
    if (handler == NULL || handler->kind != TT_JSONC_OBJECT) {
        return false;
    }
    const TtJsonNode *command = tt_json_node_get(handler, "command");
    if (command == NULL || command->kind != TT_JSONC_STRING) {
        return false;
    }
    const TtJsonNode *args = tt_json_node_get(handler, "args");
    if (args != NULL && args->kind == TT_JSONC_ARRAY) {
        const char *base = command->text;
        for (const char *p = command->text; *p != '\0'; ++p) {
            if (*p == '/' || *p == '\\') {
                base = p + 1;
            }
        }
        bool tattie = strcmp(base, "tattie") == 0 || strcmp(base, "tattie.exe") == 0;
        return tattie && args->count >= 2u && tt_json_node_is_string(args->items[0], "agent") &&
               tt_json_node_is_string(args->items[1], "hook");
    }
    return strstr(command->text, "tattie") != NULL && strstr(command->text, " agent hook ") != NULL;
}

static TtJsonNode *build_group(const HookSpec *spec) {
    TtJsonNode *group = tt_json_node_new(TT_JSONC_OBJECT);
    TtJsonNode *handlers = tt_json_node_new(TT_JSONC_ARRAY);
    TtJsonNode *handler = tt_json_node_new(TT_JSONC_OBJECT);
    TtJsonNode *args = tt_json_node_new(TT_JSONC_ARRAY);
    bool ok = group != NULL && handlers != NULL && handler != NULL && args != NULL;
    ok = ok && tt_json_node_push(args, tt_json_node_string("agent"));
    ok = ok && tt_json_node_push(args, tt_json_node_string("hook"));
    ok = ok && tt_json_node_push(args, tt_json_node_string(spec->subcommand));
    ok = ok && tt_json_node_set(handler, "type", tt_json_node_string("command"));
    ok = ok && tt_json_node_set(handler, "command", tt_json_node_string(TT_AGENT_COMMAND));
    if (ok) {
        ok = tt_json_node_set(handler, "args", args);
        args = NULL;
    }
    if (ok && spec->timeout > 0) {
        ok = tt_json_node_set(handler, "timeout", tt_json_node_int(spec->timeout));
    }
    if (ok && spec->status_message != NULL) {
        ok = tt_json_node_set(handler, "statusMessage", tt_json_node_string(spec->status_message));
    }
    if (ok && spec->matcher != NULL) {
        ok = tt_json_node_set(group, "matcher", tt_json_node_string(spec->matcher));
    }
    if (ok) {
        ok = tt_json_node_push(handlers, handler);
        handler = NULL;
    }
    if (ok) {
        ok = tt_json_node_set(group, "hooks", handlers);
        handlers = NULL;
    }
    tt_json_node_free(args);
    tt_json_node_free(handler);
    tt_json_node_free(handlers);
    if (!ok) {
        tt_json_node_free(group);
        return NULL;
    }
    return group;
}

static bool merge_event(TtJsonNode *groups, const HookSpec *spec) {
    size_t insert_at = groups->count;
    bool found = false;
    size_t gi = 0;
    while (gi < groups->count) {
        TtJsonNode *group = groups->items[gi];
        TtJsonNode *handlers = tt_json_node_get(group, "hooks");
        if (handlers == NULL || handlers->kind != TT_JSONC_ARRAY) {
            ++gi;
            continue;
        }
        bool removed = false;
        size_t hi = handlers->count;
        while (hi > 0u) {
            --hi;
            if (is_our_handler(handlers->items[hi])) {
                tt_json_node_remove(handlers, hi);
                removed = true;
            }
        }
        if (removed && !found) {
            insert_at = gi;
            found = true;
        }
        if (removed && handlers->count == 0u) {
            tt_json_node_remove(groups, gi);
            continue;
        }
        ++gi;
    }
    TtJsonNode *group = build_group(spec);
    if (group == NULL) {
        return false;
    }
    return tt_json_node_insert(groups, insert_at, group);
}

static bool add_location_error(TtDiagnostics *diags, const char *file, const TtJsoncValue *value,
                               const char *message, const char *hint) {
    tt_diag_add(diags, TT_SEVERITY_ERROR, file, value->line, value->col, "%s", message);
    tt_diag_hint(diags, "%s", hint);
    return false;
}

static bool validate_settings(const TtJsoncValue *root, const char *file, TtDiagnostics *diags) {
    if (root->kind != TT_JSONC_OBJECT) {
        return add_location_error(diags, file, root, "expected settings to be a JSON object",
                                  "Claude Code settings look like { \"hooks\": { ... } }");
    }
    const TtJsoncValue *hooks = tt_jsonc_get(root, "hooks");
    if (hooks == NULL) {
        return true;
    }
    if (hooks->kind != TT_JSONC_OBJECT) {
        return add_location_error(diags, file, hooks, "expected 'hooks' to be an object",
                                  "write it as \"hooks\": { \"PostToolUse\": [ ... ] }");
    }
    bool ok = true;
    for (size_t i = 0; i < TT_AGENT_HOOK_COUNT; ++i) {
        const TtJsoncValue *groups = tt_jsonc_get(hooks, hook_specs[i].event);
        if (groups != NULL && groups->kind != TT_JSONC_ARRAY) {
            char message[TT_AGENT_ERR_CAPACITY];
            snprintf(message, sizeof message, "expected 'hooks.%s' to be an array",
                     hook_specs[i].event);
            ok = add_location_error(diags, file, groups, message,
                                    "each hook event holds an array of { \"matcher\": ..., "
                                    "\"hooks\": [ ... ] } groups");
        }
    }
    return ok;
}

static bool has_comments(const char *text, size_t len) {
    bool in_string = false;
    for (size_t i = 0; i < len; ++i) {
        char c = text[i];
        if (in_string) {
            if (c == '\\') {
                ++i;
            } else if (c == '"') {
                in_string = false;
            }
        } else if (c == '"') {
            in_string = true;
        } else if (c == '/' && i + 1u < len && (text[i + 1u] == '/' || text[i + 1u] == '*')) {
            return true;
        }
    }
    return false;
}

static bool plan_settings(const char *root, PlannedFile *plan, TtDiagnostics *diags) {
    plan->relative = TT_AGENT_SETTINGS_PATH;
    plan->path = tt_agent_join(root, TT_AGENT_SETTINGS_PATH);
    if (plan->path == NULL) {
        return false;
    }
    TtJsonNode *settings = NULL;
    char *existing = NULL;
    size_t existing_len = 0;
    bool exists = tt_fs_path_kind(plan->path) == TT_PATH_FILE;
    if (exists) {
        char reason[TT_AGENT_ERR_CAPACITY];
        if (!tt_fs_read_file(plan->path, &existing, &existing_len, reason, sizeof reason)) {
            tt_diag_add(diags, TT_SEVERITY_ERROR, TT_AGENT_SETTINGS_PATH, 0u, 0u,
                        "cannot read file: %s", reason);
            return false;
        }
        TtJsoncError err;
        TtJsoncDoc *doc = tt_jsonc_parse(existing, existing_len, &err);
        if (doc == NULL) {
            tt_diag_add(diags, TT_SEVERITY_ERROR, TT_AGENT_SETTINGS_PATH, err.line, err.col, "%s",
                        err.message);
            tt_diag_hint(diags, "fix the syntax error; tattie agent install left the file "
                                "untouched");
            free(existing);
            return false;
        }
        bool valid = validate_settings(tt_jsonc_root(doc), TT_AGENT_SETTINGS_PATH, diags);
        if (valid) {
            settings = tt_json_node_from_jsonc(tt_jsonc_root(doc));
        }
        tt_jsonc_free(doc);
        if (!valid) {
            free(existing);
            return false;
        }
    } else {
        settings = tt_json_node_new(TT_JSONC_OBJECT);
    }
    bool ok = settings != NULL;
    TtJsonNode *hooks = ok ? tt_json_node_get(settings, "hooks") : NULL;
    if (ok && hooks == NULL) {
        ok = tt_json_node_set(settings, "hooks", tt_json_node_new(TT_JSONC_OBJECT));
        hooks = ok ? tt_json_node_get(settings, "hooks") : NULL;
    }
    for (size_t i = 0; ok && i < TT_AGENT_HOOK_COUNT; ++i) {
        TtJsonNode *groups = tt_json_node_get(hooks, hook_specs[i].event);
        if (groups == NULL) {
            ok = tt_json_node_set(hooks, hook_specs[i].event, tt_json_node_new(TT_JSONC_ARRAY));
            groups = ok ? tt_json_node_get(hooks, hook_specs[i].event) : NULL;
        }
        ok = ok && merge_event(groups, &hook_specs[i]);
    }
    ok = ok && tt_json_node_write_pretty(settings, &plan->content);
    tt_json_node_free(settings);
    if (ok) {
        if (!exists) {
            plan->status = FILE_CREATED;
        } else if (tt_agent_text_equal(existing, existing_len, plan->content.data,
                                       plan->content.len)) {
            plan->status = FILE_UNCHANGED;
        } else {
            plan->status = FILE_UPDATED;
            if (has_comments(existing, existing_len)) {
                plan->note = "comments were dropped: it is rewritten as plain JSON";
            }
        }
    }
    free(existing);
    return ok;
}

static bool plan_skill(const char *root, bool force, PlannedFile *plan, TtDiagnostics *diags) {
    plan->relative = TT_AGENT_SKILL_PATH;
    plan->path = tt_agent_join(root, TT_AGENT_SKILL_PATH);
    if (plan->path == NULL || !tt_agent_skill_render(&plan->content)) {
        return false;
    }
    if (tt_fs_path_kind(plan->path) != TT_PATH_FILE) {
        plan->status = FILE_CREATED;
        return true;
    }
    char *existing = NULL;
    size_t existing_len = 0;
    char reason[TT_AGENT_ERR_CAPACITY];
    if (!tt_fs_read_file(plan->path, &existing, &existing_len, reason, sizeof reason)) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, TT_AGENT_SKILL_PATH, 0u, 0u, "cannot read file: %s",
                    reason);
        return false;
    }
    TtSkillState state =
        tt_agent_skill_classify(existing, existing_len, plan->content.data, plan->content.len);
    free(existing);
    if (state == TT_SKILL_CURRENT) {
        plan->status = FILE_UNCHANGED;
    } else if (state == TT_SKILL_GENERATED || force) {
        plan->status = FILE_UPDATED;
        plan->note = state == TT_SKILL_MODIFIED ? "local edits replaced (--force)" : NULL;
    } else {
        plan->status = FILE_KEPT;
        plan->note = "edited locally; rerun with --force to replace it with this binary's version";
    }
    return true;
}

static bool write_planned(const PlannedFile *plan, TtDiagnostics *diags) {
    if (plan->status != FILE_CREATED && plan->status != FILE_UPDATED) {
        return true;
    }
    char reason[TT_AGENT_ERR_CAPACITY];
    char *dir = malloc(strlen(plan->path) + 1u);
    if (dir == NULL) {
        return false;
    }
    memcpy(dir, plan->path, strlen(plan->path) + 1u);
    char *slash = strrchr(dir, '/');
    if (slash != NULL) {
        *slash = '\0';
    }
    bool ok = tt_platform_make_dirs(dir, reason, sizeof reason);
    free(dir);
    if (!ok) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, plan->relative, 0u, 0u,
                    "cannot create directory: %s", reason);
        return false;
    }
    if (!tt_platform_write_file(plan->path, plan->content.data, plan->content.len, reason,
                                sizeof reason)) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, plan->relative, 0u, 0u, "cannot write file: %s",
                    reason);
        return false;
    }
    return true;
}

static void print_install_result(bool json_mode, const char *root, const PlannedFile *plans,
                                 size_t count) {
    if (json_mode) {
        fputs("{\"ok\":true,\"command\":\"agent install\",\"root\":", stdout);
        tt_json_write_string(stdout, root);
        fputs(",\"files\":[", stdout);
        for (size_t i = 0; i < count; ++i) {
            fputs(i > 0u ? ",{\"path\":" : "{\"path\":", stdout);
            tt_json_write_string(stdout, plans[i].relative);
            fputs(",\"status\":", stdout);
            tt_json_write_string(stdout, status_name(plans[i].status));
            fputs(",\"note\":", stdout);
            tt_json_write_string(stdout, plans[i].note);
            fputc('}', stdout);
        }
        fputs("]}\n", stdout);
        return;
    }
    printf("tattie agent install: %s\n", root);
    for (size_t i = 0; i < count; ++i) {
        printf("  %-10s %s", status_name(plans[i].status), plans[i].relative);
        if (plans[i].note != NULL) {
            printf(" (%s)", plans[i].note);
        }
        fputc('\n', stdout);
    }
}

static void report_failure(bool json_mode, const TtDiagnostics *diags) {
    if (json_mode) {
        fputs("{\"ok\":false,\"command\":\"agent install\",\"diagnostics\":", stdout);
        tt_diag_write_json_array(stdout, diags);
        fputs("}\n", stdout);
    } else {
        tt_diag_print_all_text(stderr, diags);
    }
}

static int agent_install(int argc, char **argv, bool json_mode) {
    bool force = false;
    for (int i = 0; i < argc; ++i) {
        if (tt_cli_is_json_flag(argv[i])) {
            continue;
        }
        if (strcmp(argv[i], "--force") == 0) {
            force = true;
            continue;
        }
        return tt_cli_usage_error(json_mode, "agent install",
                                  "unknown option for agent install: '%s' (expected --force, "
                                  "--json)",
                                  argv[i]);
    }
    char *root = tt_agent_find_root(".");
    if (root == NULL) {
        tt_cli_error(json_mode, "agent install",
                     "not inside a tattie project: no CMakeLists.txt containing '%s' in the "
                     "current directory or its parents",
                     TT_AGENT_PROJECT_MARKER);
        return TT_EXIT_FAILURE;
    }
    PlannedFile plans[2];
    memset(plans, 0, sizeof plans);
    tt_sb_init(&plans[0].content);
    tt_sb_init(&plans[1].content);
    TtDiagnostics diags;
    tt_diag_init(&diags);
    bool ok = plan_skill(root, force, &plans[0], &diags);
    ok = plan_settings(root, &plans[1], &diags) && ok;
    for (size_t i = 0; ok && i < 2u; ++i) {
        ok = write_planned(&plans[i], &diags);
    }
    if (!ok && diags.count == 0u) {
        tt_diag_add(&diags, TT_SEVERITY_ERROR, root, 0u, 0u, "out of memory");
    }
    if (ok) {
        print_install_result(json_mode, root, plans, 2u);
    } else {
        report_failure(json_mode, &diags);
    }
    for (size_t i = 0; i < 2u; ++i) {
        free(plans[i].path);
        tt_sb_free(&plans[i].content);
    }
    tt_diag_free(&diags);
    free(root);
    return ok ? TT_EXIT_OK : TT_EXIT_FAILURE;
}

static int agent_hook(int argc, char **argv, bool json_mode) {
    const char *event = NULL;
    for (int i = 0; i < argc; ++i) {
        if (tt_cli_is_json_flag(argv[i])) {
            continue;
        }
        if (event != NULL) {
            return tt_cli_usage_error(json_mode, "agent hook",
                                      "unexpected argument for agent hook: '%s'", argv[i]);
        }
        event = argv[i];
    }
    static const char *const events[] = {"post-tool-use", "stop", "session-start"};
    if (event == NULL) {
        return tt_cli_usage_error(json_mode, "agent hook",
                                  "missing hook event (expected post-tool-use, stop or "
                                  "session-start)");
    }
    if (strcmp(event, events[0]) == 0) {
        return tt_agent_hook_post_tool_use(json_mode);
    }
    if (strcmp(event, events[1]) == 0) {
        return tt_agent_hook_stop(json_mode);
    }
    if (strcmp(event, events[2]) == 0) {
        return tt_agent_hook_session_start(json_mode);
    }
    const char *suggestion =
        tt_closest_name(event, strlen(event), events, sizeof events / sizeof events[0]);
    if (suggestion != NULL) {
        return tt_cli_usage_error(json_mode, "agent hook",
                                  "unknown hook event '%s' (did you mean '%s'?)", event,
                                  suggestion);
    }
    return tt_cli_usage_error(json_mode, "agent hook",
                              "unknown hook event '%s' (expected post-tool-use, stop or "
                              "session-start)",
                              event);
}

int tt_cmd_agent(int argc, char **argv, bool json_mode) {
    int index = 0;
    while (index < argc && tt_cli_is_json_flag(argv[index])) {
        ++index;
    }
    if (index == argc) {
        return tt_cli_usage_error(json_mode, "agent",
                                  "missing agent subcommand (expected 'install' or 'hook')");
    }
    const char *sub = argv[index];
    int rest_argc = argc - index - 1;
    char **rest_argv = argv + index + 1;
    if (strcmp(sub, "install") == 0) {
        return agent_install(rest_argc, rest_argv, json_mode);
    }
    if (strcmp(sub, "hook") == 0) {
        return agent_hook(rest_argc, rest_argv, json_mode);
    }
    return tt_cli_usage_error(json_mode, "agent",
                              "unknown agent subcommand '%s' (expected 'install' or 'hook')", sub);
}
