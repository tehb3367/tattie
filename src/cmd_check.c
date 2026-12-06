#include "cli_util.h"

#include <stdio.h>
#include <string.h>

#include "diag.h"
#include "fs.h"
#include "json_out.h"
#include "scene.h"
#include "style.h"
#include "test_file.h"

#define TT_SCENE_EXTENSION ".jsonc"

static bool add_target(const char *path, TtPathList *files, TtDiagnostics *diags) {
    TtPathKind kind = tt_fs_path_kind(path);
    if (kind == TT_PATH_DIRECTORY) {
        TtPathList found;
        tt_path_list_init(&found);
        bool ok = tt_fs_collect_files(path, TT_SCENE_EXTENSION, &found, diags);
        for (size_t i = 0; ok && i < found.count; ++i) {
            if (!tt_path_list_contains(files, found.items[i])) {
                ok = tt_path_list_push(files, found.items[i]);
            }
        }
        tt_path_list_free(&found);
        return ok;
    }
    if (!tt_path_has_extension(path, TT_SCENE_EXTENSION)) {
        return true;
    }
    if (tt_path_list_contains(files, path)) {
        return true;
    }
    return tt_path_list_push(files, path);
}

static void check_file(const char *path, TtDiagnostics *diags) {
    if (tt_path_has_extension(path, TT_STYLE_EXTENSION)) {
        (void)tt_style_load_file(path, NULL, diags);
        return;
    }
    if (!tt_path_has_extension(path, TT_TEST_EXTENSION)) {
        (void)tt_scene_check_file(path, diags);
        return;
    }
    TtTestFile test_file;
    (void)tt_test_file_load(path, &test_file, diags);
    (void)tt_test_file_check_scene(path, &test_file, diags);
    tt_test_file_free(&test_file);
}

static void print_summary(size_t files, const TtDiagnostics *diags) {
    size_t warnings = diags->count - diags->error_count;
    printf("%zu %s checked", files, files == 1u ? "file" : "files");
    if (diags->error_count == 0u) {
        fputs(", no errors", stdout);
    } else {
        printf(", %zu %s", diags->error_count, diags->error_count == 1u ? "error" : "errors");
    }
    if (warnings > 0u) {
        printf(", %zu %s", warnings, warnings == 1u ? "warning" : "warnings");
    }
    fputc('\n', stdout);
}

int tt_cmd_check(int argc, char **argv, bool json_mode) {
    TtPathList targets;
    tt_path_list_init(&targets);
    bool paths_only = false;
    bool ok = true;
    for (int i = 0; i < argc && ok; ++i) {
        const char *arg = argv[i];
        if (!paths_only && tt_cli_is_json_flag(arg)) {
            continue;
        }
        if (!paths_only && strcmp(arg, "--") == 0) {
            paths_only = true;
            continue;
        }
        if (!paths_only && arg[0] == '-' && arg[1] != '\0') {
            tt_path_list_free(&targets);
            return tt_cli_usage_error(json_mode, "check",
                                      "unknown option for check: '%s' (expected paths, --json)",
                                      arg);
        }
        ok = tt_path_list_push(&targets, arg);
    }
    if (ok && targets.count == 0u) {
        ok = tt_path_list_push(&targets, ".");
    }

    TtDiagnostics diags;
    tt_diag_init(&diags);
    TtPathList files;
    tt_path_list_init(&files);
    for (size_t i = 0; ok && i < targets.count; ++i) {
        ok = add_target(targets.items[i], &files, &diags);
    }
    for (size_t i = 0; ok && i < files.count; ++i) {
        check_file(files.items[i], &diags);
    }
    if (!ok || diags.out_of_memory) {
        tt_cli_error(json_mode, "check", "out of memory");
        tt_diag_free(&diags);
        tt_path_list_free(&files);
        tt_path_list_free(&targets);
        return TT_EXIT_FAILURE;
    }

    bool clean = diags.error_count == 0u;
    if (json_mode) {
        printf("{\"ok\":%s,\"command\":\"check\",\"files\":%zu,\"diagnostics\":",
               clean ? "true" : "false", files.count);
        tt_diag_write_json_array(stdout, &diags);
        fputs("}\n", stdout);
    } else {
        tt_diag_print_all_text(stdout, &diags);
        print_summary(files.count, &diags);
    }
    tt_diag_free(&diags);
    tt_path_list_free(&files);
    tt_path_list_free(&targets);
    return clean ? TT_EXIT_OK : TT_EXIT_FAILURE;
}
