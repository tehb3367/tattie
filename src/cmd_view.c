#include "cli_util.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "headless.h"
#include "sim.h"
#include "viewer.h"

#define VIEW_USAGE                                                                                 \
    "usage: tattie view <scene> [--cam <name>] [--style <path>] [--size <W>x<H>] [--frames <n>] " \
    "[--seed <u64>] [--hz <ticks/sec>] [--socket <path> | --no-ctl] [--json]"
#define VIEW_DEFAULT_WIDTH 960
#define VIEW_DEFAULT_HEIGHT 540
#define VIEW_MAX_WINDOW 16384u

static TtViewer view_state;

static bool parse_u64(const char *text, uint64_t *out) {
    unsigned int base = 10u;
    const char *digits = text;
    if (text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
        base = 16u;
        digits = text + 2;
    }
    if (*digits == '\0') {
        return false;
    }
    uint64_t value = 0u;
    for (const char *p = digits; *p != '\0'; ++p) {
        unsigned int digit;
        char c = *p;
        if (c >= '0' && c <= '9') {
            digit = (unsigned int)(c - '0');
        } else if (base == 16u && c >= 'a' && c <= 'f') {
            digit = (unsigned int)(c - 'a') + 10u;
        } else if (base == 16u && c >= 'A' && c <= 'F') {
            digit = (unsigned int)(c - 'A') + 10u;
        } else {
            return false;
        }
        if (value > (UINT64_MAX - digit) / base) {
            return false;
        }
        value = value * base + digit;
    }
    *out = value;
    return true;
}

static bool parse_side(const char *text, size_t len, int *out) {
    if (len == 0u || len > 5u) {
        return false;
    }
    unsigned int value = 0u;
    for (size_t i = 0; i < len; ++i) {
        if (text[i] < '0' || text[i] > '9') {
            return false;
        }
        value = value * 10u + (unsigned int)(text[i] - '0');
    }
    if (value < 16u || value > VIEW_MAX_WINDOW) {
        return false;
    }
    *out = (int)value;
    return true;
}

static bool parse_size(const char *text, int *width, int *height) {
    const char *x = strchr(text, 'x');
    if (x == NULL) {
        x = strchr(text, 'X');
    }
    return x != NULL && parse_side(text, (size_t)(x - text), width) &&
           parse_side(x + 1, strlen(x + 1), height);
}

static int need_value(int argc, char **argv, int *index, bool json_mode, bool *seen,
                      const char **out) {
    const char *name = argv[*index];
    if (*seen) {
        return tt_cli_usage_error(json_mode, "view", "option %s given more than once", name);
    }
    *seen = true;
    if (*index + 1 >= argc) {
        return tt_cli_usage_error(json_mode, "view", "option %s needs a value (%s)", name,
                                  VIEW_USAGE);
    }
    *index += 1;
    *out = argv[*index];
    return TT_EXIT_OK;
}

int tt_cmd_view(int argc, char **argv, bool json_mode) {
    TtViewOptions options = {
        .scene_path = NULL,
        .camera = NULL,
        .style_path = NULL,
        .seed = TT_HEADLESS_DEFAULT_SEED,
        .hz = TT_SIM_DEFAULT_TICKS_PER_SECOND,
        .width = VIEW_DEFAULT_WIDTH,
        .height = VIEW_DEFAULT_HEIGHT,
        .max_frames = 0u,
        .socket_path = NULL,
        .watch = true,
        .json_mode = json_mode,
    };
    bool seen[7] = {false, false, false, false, false, false, false};
    bool no_ctl = false;
    bool paths_only = false;
    const char *socket_arg = NULL;
    for (int i = 0; i < argc; ++i) {
        const char *arg = argv[i];
        const char *value = NULL;
        int rc = TT_EXIT_OK;
        if (!paths_only && tt_cli_is_json_flag(arg)) {
            continue;
        }
        if (!paths_only && strcmp(arg, "--") == 0) {
            paths_only = true;
            continue;
        }
        if (!paths_only && strcmp(arg, "--cam") == 0) {
            if ((rc = need_value(argc, argv, &i, json_mode, &seen[0], &value)) != TT_EXIT_OK) {
                return rc;
            }
            if (value[0] == '\0') {
                return tt_cli_usage_error(json_mode, "view", "--cam expects an entity name");
            }
            options.camera = value;
            continue;
        }
        if (!paths_only && strcmp(arg, "--style") == 0) {
            if ((rc = need_value(argc, argv, &i, json_mode, &seen[6], &value)) != TT_EXIT_OK) {
                return rc;
            }
            if (value[0] == '\0') {
                return tt_cli_usage_error(json_mode, "view", "--style expects a style file path");
            }
            options.style_path = value;
            continue;
        }
        if (!paths_only && strcmp(arg, "--size") == 0) {
            if ((rc = need_value(argc, argv, &i, json_mode, &seen[1], &value)) != TT_EXIT_OK) {
                return rc;
            }
            if (!parse_size(value, &options.width, &options.height)) {
                return tt_cli_usage_error(json_mode, "view",
                                          "--size expects <W>x<H> with each side from 16 to %u, "
                                          "e.g. 960x540, got '%s'",
                                          VIEW_MAX_WINDOW, value);
            }
            continue;
        }
        if (!paths_only && strcmp(arg, "--frames") == 0) {
            if ((rc = need_value(argc, argv, &i, json_mode, &seen[2], &value)) != TT_EXIT_OK) {
                return rc;
            }
            if (!parse_u64(value, &options.max_frames) || options.max_frames == 0u ||
                options.max_frames > UINT32_MAX) {
                return tt_cli_usage_error(json_mode, "view",
                                          "--frames expects a whole number from 1 to %u, got '%s'",
                                          (unsigned int)UINT32_MAX, value);
            }
            continue;
        }
        if (!paths_only && strcmp(arg, "--seed") == 0) {
            if ((rc = need_value(argc, argv, &i, json_mode, &seen[3], &value)) != TT_EXIT_OK) {
                return rc;
            }
            if (!parse_u64(value, &options.seed)) {
                return tt_cli_usage_error(json_mode, "view",
                                          "--seed expects an unsigned 64-bit integer (decimal or "
                                          "0x hex), got '%s'",
                                          value);
            }
            continue;
        }
        if (!paths_only && strcmp(arg, "--hz") == 0) {
            if ((rc = need_value(argc, argv, &i, json_mode, &seen[4], &value)) != TT_EXIT_OK) {
                return rc;
            }
            uint64_t hz = 0u;
            if (!parse_u64(value, &hz) || hz == 0u || hz > TT_SIM_MAX_TICKS_PER_SECOND) {
                return tt_cli_usage_error(json_mode, "view",
                                          "--hz expects ticks per second from 1 to %u, got '%s'",
                                          (unsigned int)TT_SIM_MAX_TICKS_PER_SECOND, value);
            }
            options.hz = (uint32_t)hz;
            continue;
        }
        if (!paths_only && strcmp(arg, "--socket") == 0) {
            if ((rc = need_value(argc, argv, &i, json_mode, &seen[5], &value)) != TT_EXIT_OK) {
                return rc;
            }
            if (value[0] == '\0') {
                return tt_cli_usage_error(json_mode, "view", "--socket expects a path");
            }
            socket_arg = value;
            continue;
        }
        if (!paths_only && strcmp(arg, "--no-ctl") == 0) {
            no_ctl = true;
            continue;
        }
        if (!paths_only && arg[0] == '-' && arg[1] != '\0') {
            return tt_cli_usage_error(json_mode, "view", "unknown option for view: '%s' (%s)", arg,
                                      VIEW_USAGE);
        }
        if (options.scene_path != NULL) {
            return tt_cli_usage_error(json_mode, "view", "view takes one scene, got '%s' and '%s'",
                                      options.scene_path, arg);
        }
        options.scene_path = arg;
    }
    if (options.scene_path == NULL) {
        return tt_cli_usage_error(json_mode, "view", "missing scene path (%s)", VIEW_USAGE);
    }
    if (no_ctl && socket_arg != NULL) {
        return tt_cli_usage_error(json_mode, "view", "--no-ctl and --socket cannot be combined");
    }

#if defined(TATTIE_PLATFORM_WEB)
    (void)socket_arg;
    options.watch = false;
    return tt_viewer_run(&view_state, &options);
#else
    char *owned_socket = NULL;
    if (!no_ctl) {
        if (socket_arg != NULL) {
            options.socket_path = socket_arg;
        } else {
            char err[1024];
            owned_socket = tt_view_default_socket(err, sizeof err);
            if (owned_socket == NULL) {
                tt_cli_error(json_mode, "view", "%s", err);
                return TT_EXIT_FAILURE;
            }
            options.socket_path = owned_socket;
        }
    }
    int rc = tt_viewer_run(&view_state, &options);
    free(owned_socket);
    return rc;
#endif
}
