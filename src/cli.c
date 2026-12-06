#include "cli.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "cli_util.h"
#include "json_out.h"

#ifndef TATTIE_VERSION
#define TATTIE_VERSION "0.1.0"
#endif

typedef int (*CommandFn)(int argc, char **argv, bool json_mode);

typedef struct Command {
    const char *name;
    CommandFn run;
} Command;

static const Command commands[] = {
    {"build", tt_cmd_build},
    {"check", tt_cmd_check},
    {"inspect", tt_cmd_inspect},
    {"run", tt_cmd_run},
    {"shot", tt_cmd_shot},
    {"test", tt_cmd_test},
    {"agent", tt_cmd_agent},
    {"gpu-info", tt_cmd_gpu_info},
    {"triangle", tt_cmd_triangle},
    {"serve", tt_cmd_serve},
    {"view", tt_cmd_view},
    {"ctl", tt_cmd_ctl},
    {"world", tt_cmd_world},
};

static const char *const command_names[] = {"build", "check",    "inspect",  "run",
                                             "shot",  "test",     "agent",    "gpu-info",
                                             "triangle", "serve", "view",  "ctl", "world",
                                             "version", "help"};

static void print_help(bool json_mode) {
    if (json_mode) {
        fputs("{\"name\":\"tattie\",\"version\":", stdout);
        tt_json_write_string(stdout, TATTIE_VERSION);
        fputs(",\"commands\":[", stdout);
        for (size_t i = 0; i < sizeof command_names / sizeof command_names[0]; ++i) {
            if (i > 0) {
                fputc(',', stdout);
            }
            tt_json_write_string(stdout, command_names[i]);
        }
        fputs("]}\n", stdout);
        return;
    }

    printf("tattie %s - code-first 3D game engine CLI\n"
           "\n"
           "Usage:\n"
           "  tattie [global options] <command> [options]\n"
           "\n"
           "Commands:\n"
           "  build [--web | --release]         Configure and compile native or web build\n"
           "  check [path...]                   Validate scene files (.jsonc) and test files\n"
           "                                    (.test.jsonc); directories are searched\n"
           "                                    recursively, default is '.'\n"
           "  inspect <scene> [--entity <name>] List a scene's entities and components\n"
           "  run <scene> --frames <n>          Step the scene headless for n fixed frames and\n"
           "      [--seed <u64>] [--hz <n>]     print the final state and its hash (seed 1, 60 Hz)\n"
           "  shot <scene> [--cam <name>]       Render one frame headless (no window) to a PNG;\n"
           "      [-o <out.png>] [--size WxH]   default build/shots/<scene>.png at 960x540, first\n"
           "      [--frames <n>] [--seed <u64>] camera in the file; --frames steps the sim first\n"
           "  test [path...] [--visual]         Run deterministic simulation tests (*.test.jsonc,\n"
           "      [--update]                    default 'tests'); --visual also compares shots\n"
           "                                    with golden PNGs, --update records them\n"
           "  agent install [--force]           Write .claude/skills/tattie/SKILL.md and merge\n"
           "                                    the tattie hooks into .claude/settings.json\n"
           "  agent hook <event>                Claude Code hook entry point; reads hook JSON\n"
           "                                    on stdin (post-tool-use, stop, session-start)\n"
           "  gpu-info                          Create a headless WebGPU device (no window) and\n"
           "                                    print the adapter and its limits\n"
           "  triangle [--frames <n>]           Open a window and draw the Phase 0 triangle;\n"
           "                                    Esc or close quits, --frames auto-quits after n\n"
           "  serve [--port <n>] [--dir <path>] Serve the web build (build/web) on\n"
           "                                    http://127.0.0.1:<n>/ (default 8080) until Ctrl-C\n"
           "  view <scene> [--cam <name>]       Open a live viewer window: runs the simulation,\n"
           "      [--size WxH] [--frames <n>]   reloads when the scene file changes (errors keep\n"
           "      [--seed <u64>] [--hz <n>]     the last good scene), drag to orbit, wheel to\n"
           "      [--socket <path> | --no-ctl]  zoom, R resets the camera, Space pauses, Esc\n"
           "                                    quits; listens on build/view.sock for ctl\n"
           "  ctl <command> [args]              Control the running viewer: status, reload,\n"
           "      [--socket <path>]             screenshot [-o out.png], camera <entity> |\n"
           "                                    --pos x,y,z --look-at x,y,z | --reset,\n"
           "                                    spawn '<entity json>', pause, resume,\n"
           "                                    step [n], quit\n"
           "  world gen [--seed <u64>]          Generate or regenerate a procedural island\n"
           "      [-o <out.world.jsonc>]        (.world.jsonc) with terrain, water, scatter\n"
           "      [--size <f>] [--height <f>]   rules, aerial/orbit cameras, and preserved\n"
           "      [--resolution <n>]            override layer\n"
           "  version                           Print engine version\n"
           "  help                              Show this help text\n"
           "\n"
           "Global options:\n"
           "  --json                            Machine-readable JSON output\n"
           "  -h, --help                        Show this help text\n"
           "  -v, --version                     Print engine version\n"
           "\n"
           "Exit codes: 0 success, 1 failure (build or validation errors), 2 usage error\n",
           TATTIE_VERSION);
}

static void print_version(bool json_mode) {
    if (json_mode) {
        fputs("{\"name\":\"tattie\",\"version\":", stdout);
        tt_json_write_string(stdout, TATTIE_VERSION);
        fputs("}\n", stdout);
    } else {
        printf("tattie %s\n", TATTIE_VERSION);
    }
}

int tattie_cli_run(int argc, char **argv) {
    bool json_mode = false;
    for (int i = 1; i < argc; ++i) {
        if (tt_cli_is_json_flag(argv[i])) {
            json_mode = true;
        }
    }

    int cmd_index = -1;
    for (int i = 1; i < argc; ++i) {
        if (tt_cli_is_json_flag(argv[i])) {
            continue;
        }
        cmd_index = i;
        break;
    }

    if (cmd_index == -1) {
        print_help(json_mode);
        return TT_EXIT_OK;
    }

    const char *cmd = argv[cmd_index];
    int sub_argc = argc - (cmd_index + 1);
    char **sub_argv = argv + cmd_index + 1;

    if (strcmp(cmd, "help") == 0 || strcmp(cmd, "--help") == 0 || strcmp(cmd, "-h") == 0) {
        int rc = tt_cli_reject_extra_args(sub_argc, sub_argv, "help", json_mode);
        if (rc != TT_EXIT_OK) {
            return rc;
        }
        print_help(json_mode);
        return TT_EXIT_OK;
    }

    if (strcmp(cmd, "version") == 0 || strcmp(cmd, "--version") == 0 || strcmp(cmd, "-v") == 0) {
        int rc = tt_cli_reject_extra_args(sub_argc, sub_argv, "version", json_mode);
        if (rc != TT_EXIT_OK) {
            return rc;
        }
        print_version(json_mode);
        return TT_EXIT_OK;
    }

    if (cmd[0] == '-') {
        return tt_cli_usage_error(json_mode, NULL,
                                  "unknown global option '%s' (run 'tattie --help' for usage)", cmd);
    }

    for (size_t i = 0; i < sizeof commands / sizeof commands[0]; ++i) {
        if (strcmp(cmd, commands[i].name) == 0) {
            return commands[i].run(sub_argc, sub_argv, json_mode);
        }
    }

    const char *suggestion = tt_closest_name(cmd, strlen(cmd), command_names,
                                             sizeof command_names / sizeof command_names[0]);
    if (suggestion != NULL) {
        return tt_cli_usage_error(json_mode, NULL,
                                  "unknown command '%s' (did you mean '%s'? run 'tattie --help' "
                                  "for usage)",
                                  cmd, suggestion);
    }
    return tt_cli_usage_error(json_mode, NULL,
                              "unknown command '%s' (run 'tattie --help' for usage)", cmd);
}
