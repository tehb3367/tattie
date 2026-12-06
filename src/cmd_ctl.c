#include "cli_util.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "diag.h"
#include "fs.h"
#include "ipc.h"
#include "json_out.h"
#include "jsonc.h"
#include "platform.h"
#include "strbuf.h"
#include "viewer.h"

#define CTL_USAGE                                                                                  \
    "usage: tattie ctl [--socket <path>] <command> [args] [--json]; commands: status, reload, "   \
    "screenshot [-o <out.png>], camera [<entity> | --pos x,y,z --look-at x,y,z | --reset], "      \
    "style [<path> | --clear], spawn '<entity json>' | -, pause, resume, step [n], quit"
#define CTL_RESPONSE_LIMIT (4u * 1024u * 1024u)
#define CTL_TIMEOUT_MS 30000
#define CTL_QUIT_WAIT_MS 5000

#if defined(TATTIE_PLATFORM_WEB)

int tt_cmd_ctl(int argc, char **argv, bool json_mode) {
    (void)argc;
    (void)argv;
    tt_cli_error(json_mode, "ctl", "ctl is only available in native builds");
    return TT_EXIT_FAILURE;
}

#else

typedef struct CtlArgs {
    const char *socket;
    const char *command;
    const char *positional[2];
    int positional_count;
    const char *output;
    const char *pos;
    const char *look_at;
    bool reset;
    bool clear_style;
} CtlArgs;

static bool parse_vec3(const char *text, double out[3]) {
    const char *p = text;
    for (int i = 0; i < 3; ++i) {
        char *end = NULL;
        out[i] = strtod(p, &end);
        if (end == p || !isfinite(out[i]) || fabs(out[i]) > 1.0e7) {
            return false;
        }
        p = end;
        if (i < 2) {
            if (*p != ',') {
                return false;
            }
            p += 1;
        }
    }
    return *p == '\0';
}

static void append_vec3(TtStrBuf *out, const double v[3]) {
    tt_sb_append(out, "[");
    for (int i = 0; i < 3; ++i) {
        char text[TT_NUMBER_TEXT_CAPACITY];
        tt_format_double(text, sizeof text, v[i]);
        tt_sb_appendf(out, "%s%s", i > 0 ? "," : "", text);
    }
    tt_sb_append(out, "]");
}

static int parse_args(int argc, char **argv, bool json_mode, CtlArgs *args) {
    for (int i = 0; i < argc; ++i) {
        const char *arg = argv[i];
        if (tt_cli_is_json_flag(arg)) {
            continue;
        }
        bool has_value = i + 1 < argc;
        if (strcmp(arg, "--socket") == 0 && args->command == NULL) {
            if (!has_value || args->socket != NULL || argv[i + 1][0] == '\0') {
                return tt_cli_usage_error(json_mode, "ctl", "--socket needs one path (%s)",
                                          CTL_USAGE);
            }
            args->socket = argv[++i];
            continue;
        }
        if (args->command == NULL) {
            if (arg[0] == '-') {
                return tt_cli_usage_error(json_mode, "ctl", "unknown option for ctl: '%s' (%s)",
                                          arg, CTL_USAGE);
            }
            args->command = arg;
            continue;
        }
        if ((strcmp(arg, "-o") == 0 || strcmp(arg, "--output") == 0) &&
            strcmp(args->command, "screenshot") == 0) {
            if (!has_value || args->output != NULL) {
                return tt_cli_usage_error(json_mode, "ctl", "-o needs one .png path");
            }
            args->output = argv[++i];
            continue;
        }
        if (strcmp(args->command, "camera") == 0 &&
            (strcmp(arg, "--pos") == 0 || strcmp(arg, "--look-at") == 0)) {
            const char **slot = strcmp(arg, "--pos") == 0 ? &args->pos : &args->look_at;
            if (!has_value || *slot != NULL) {
                return tt_cli_usage_error(json_mode, "ctl", "%s needs one x,y,z value", arg);
            }
            *slot = argv[++i];
            continue;
        }
        if (strcmp(args->command, "camera") == 0 && strcmp(arg, "--reset") == 0) {
            args->reset = true;
            continue;
        }
        if (strcmp(args->command, "style") == 0 && strcmp(arg, "--clear") == 0) {
            args->clear_style = true;
            continue;
        }
        if (arg[0] == '-' && arg[1] != '\0') {
            return tt_cli_usage_error(json_mode, "ctl", "unknown option for ctl %s: '%s' (%s)",
                                      args->command, arg, CTL_USAGE);
        }
        if (args->positional_count >= 1) {
            return tt_cli_usage_error(json_mode, "ctl", "unexpected argument for ctl %s: '%s'",
                                      args->command, arg);
        }
        args->positional[args->positional_count++] = arg;
    }
    if (args->command == NULL) {
        return tt_cli_usage_error(json_mode, "ctl", "missing command (%s)", CTL_USAGE);
    }
    return TT_EXIT_OK;
}

static int no_args(const CtlArgs *args, bool json_mode) {
    if (args->positional_count > 0) {
        return tt_cli_usage_error(json_mode, "ctl", "ctl %s takes no arguments, got '%s'",
                                  args->command, args->positional[0]);
    }
    return TT_EXIT_OK;
}

static int build_request(const CtlArgs *args, bool json_mode, TtStrBuf *req) {
    const char *cmd = args->command;
    tt_sb_append(req, "{\"cmd\":");
    if (strcmp(cmd, "status") == 0 || strcmp(cmd, "reload") == 0 || strcmp(cmd, "pause") == 0 ||
        strcmp(cmd, "resume") == 0 || strcmp(cmd, "quit") == 0) {
        int rc = no_args(args, json_mode);
        if (rc != TT_EXIT_OK) {
            return rc;
        }
        tt_sb_append_json_string(req, cmd);
    } else if (strcmp(cmd, "screenshot") == 0) {
        int rc = no_args(args, json_mode);
        if (rc != TT_EXIT_OK) {
            return rc;
        }
        tt_sb_append(req, "\"screenshot\"");
        if (args->output != NULL) {
            if (!tt_path_has_extension(args->output, ".png")) {
                return tt_cli_usage_error(json_mode, "ctl",
                                          "-o expects a path ending in .png, got '%s'",
                                          args->output);
            }
            char *absolute = tt_platform_absolute_path(args->output);
            if (absolute == NULL) {
                tt_cli_error(json_mode, "ctl", "cannot resolve '%s'", args->output);
                return TT_EXIT_FAILURE;
            }
            tt_sb_append(req, ",\"output\":");
            tt_sb_append_json_string(req, absolute);
            free(absolute);
        }
    } else if (strcmp(cmd, "camera") == 0) {
        tt_sb_append(req, "\"camera\"");
        int forms = (args->positional_count > 0) + (args->pos != NULL || args->look_at != NULL) +
                    (args->reset ? 1 : 0);
        if (forms > 1) {
            return tt_cli_usage_error(json_mode, "ctl",
                                      "ctl camera takes one of <entity>, --pos/--look-at or "
                                      "--reset");
        }
        if ((args->pos == NULL) != (args->look_at == NULL)) {
            return tt_cli_usage_error(json_mode, "ctl",
                                      "ctl camera needs both --pos x,y,z and --look-at x,y,z");
        }
        if (args->positional_count > 0) {
            tt_sb_append(req, ",\"entity\":");
            tt_sb_append_json_string(req, args->positional[0]);
        } else if (args->pos != NULL) {
            double pos[3];
            double target[3];
            if (!parse_vec3(args->pos, pos)) {
                return tt_cli_usage_error(json_mode, "ctl",
                                          "--pos expects x,y,z (three numbers), got '%s'",
                                          args->pos);
            }
            if (!parse_vec3(args->look_at, target)) {
                return tt_cli_usage_error(json_mode, "ctl",
                                          "--look-at expects x,y,z (three numbers), got '%s'",
                                          args->look_at);
            }
            tt_sb_append(req, ",\"position\":");
            append_vec3(req, pos);
            tt_sb_append(req, ",\"look_at\":");
            append_vec3(req, target);
        } else if (args->reset) {
            tt_sb_append(req, ",\"reset\":true");
        }
    } else if (strcmp(cmd, "style") == 0) {
        tt_sb_append(req, "\"style\"");
        if (args->clear_style && args->positional_count > 0) {
            return tt_cli_usage_error(json_mode, "ctl",
                                      "ctl style takes either <path> or --clear, not both");
        }
        if (args->clear_style) {
            tt_sb_append(req, ",\"clear\":true");
        } else if (args->positional_count > 0) {
            char *absolute = tt_platform_absolute_path(args->positional[0]);
            if (absolute == NULL) {
                tt_cli_error(json_mode, "ctl", "cannot resolve '%s'", args->positional[0]);
                return TT_EXIT_FAILURE;
            }
            tt_sb_append(req, ",\"path\":");
            tt_sb_append_json_string(req, absolute);
            free(absolute);
        }
    } else if (strcmp(cmd, "spawn") == 0) {
        if (args->positional_count != 1) {
            return tt_cli_usage_error(json_mode, "ctl",
                                      "ctl spawn needs the entity as one JSON argument, e.g. "
                                      "'{\"name\":\"box\",\"shape\":{}}', or - to read stdin");
        }
        tt_sb_append(req, "\"spawn\",\"json\":");
        if (strcmp(args->positional[0], "-") == 0) {
            char *data = NULL;
            size_t len = 0u;
            if (!tt_platform_read_stdin(&data, &len) || len == 0u) {
                free(data);
                return tt_cli_usage_error(json_mode, "ctl",
                                          "ctl spawn - expects the entity JSON on stdin");
            }
            tt_sb_append_json_string_n(req, data, len);
            free(data);
        } else {
            tt_sb_append_json_string(req, args->positional[0]);
        }
    } else if (strcmp(cmd, "step") == 0) {
        tt_sb_append(req, "\"step\"");
        if (args->positional_count > 0) {
            const char *text = args->positional[0];
            char *end = NULL;
            unsigned long long count = strtoull(text, &end, 10);
            if (text[0] < '0' || text[0] > '9' || end == text || *end != '\0' || count == 0u ||
                count > TT_VIEW_MAX_STEP) {
                return tt_cli_usage_error(json_mode, "ctl",
                                          "ctl step expects a tick count from 1 to %u, got '%s'",
                                          (unsigned int)TT_VIEW_MAX_STEP, text);
            }
            tt_sb_appendf(req, ",\"count\":%llu", count);
        }
    } else {
        static const char *const names[] = {"status", "reload", "screenshot", "camera", "style",
                                            "spawn",  "pause",  "resume",     "step",   "quit"};
        const char *suggestion =
            tt_closest_name(cmd, strlen(cmd), names, sizeof names / sizeof names[0]);
        if (suggestion != NULL) {
            return tt_cli_usage_error(json_mode, "ctl",
                                      "unknown ctl command '%s' (did you mean '%s'? %s)", cmd,
                                      suggestion, CTL_USAGE);
        }
        return tt_cli_usage_error(json_mode, "ctl", "unknown ctl command '%s' (%s)", cmd,
                                  CTL_USAGE);
    }
    tt_sb_append(req, "}\n");
    if (req->failed) {
        tt_cli_error(json_mode, "ctl", "out of memory");
        return TT_EXIT_FAILURE;
    }
    return TT_EXIT_OK;
}

static bool read_line(TtIpcSocket sock, TtStrBuf *out, char *err, size_t err_size) {
    char chunk[4096];
    int waited = 0;
    while (out->len == 0u || out->data[out->len - 1u] != '\n') {
        if (out->len > CTL_RESPONSE_LIMIT) {
            snprintf(err, err_size, "the viewer's response is too large");
            return false;
        }
        if (!tt_ipc_wait_readable(sock, 250)) {
            waited += 250;
            if (waited >= CTL_TIMEOUT_MS) {
                snprintf(err, err_size, "timed out after %d s waiting for the viewer to answer",
                         CTL_TIMEOUT_MS / 1000);
                return false;
            }
            continue;
        }
        size_t received = 0u;
        TtIpcIo io = tt_ipc_recv(sock, chunk, sizeof chunk, &received);
        if (io == TT_IPC_IO_DATA) {
            tt_sb_append_n(out, chunk, received);
        } else if (io != TT_IPC_IO_WOULD_BLOCK) {
            snprintf(err, err_size, "the viewer closed the connection without answering");
            return false;
        }
    }
    if (out->failed) {
        snprintf(err, err_size, "out of memory");
        return false;
    }
    out->data[--out->len] = '\0';
    return true;
}

static void wait_for_close(TtIpcSocket sock) {
    char chunk[256];
    int waited = 0;
    while (waited < CTL_QUIT_WAIT_MS) {
        if (!tt_ipc_wait_readable(sock, 100)) {
            waited += 100;
            continue;
        }
        size_t received = 0u;
        if (tt_ipc_recv(sock, chunk, sizeof chunk, &received) != TT_IPC_IO_DATA) {
            return;
        }
    }
}

static const char *str_field(const TtJsoncValue *obj, const char *key) {
    return tt_jsonc_string(tt_jsonc_get(obj, key), "");
}

static void format_number(const TtJsoncValue *value, char *buf, size_t size) {
    if (value == NULL || value->kind != TT_JSONC_NUMBER) {
        snprintf(buf, size, "?");
        return;
    }
    tt_format_double(buf, size, value->as.number.value);
}

static void format_vec(const TtJsoncValue *value, char *buf, size_t size) {
    if (value == NULL || value->kind != TT_JSONC_ARRAY || value->as.array.count != 3u) {
        snprintf(buf, size, "?");
        return;
    }
    char parts[3][TT_NUMBER_TEXT_CAPACITY];
    for (size_t i = 0; i < 3u; ++i) {
        format_number(&value->as.array.items[i], parts[i], sizeof parts[i]);
    }
    snprintf(buf, size, "[%s, %s, %s]", parts[0], parts[1], parts[2]);
}

static void print_camera(const TtJsoncValue *camera) {
    if (camera == NULL || camera->kind != TT_JSONC_OBJECT) {
        return;
    }
    char position[160];
    char forward[160];
    char fov[TT_NUMBER_TEXT_CAPACITY];
    format_vec(tt_jsonc_get(camera, "position"), position, sizeof position);
    format_vec(tt_jsonc_get(camera, "forward"), forward, sizeof forward);
    format_number(tt_jsonc_get(camera, "fov"), fov, sizeof fov);
    const TtJsoncValue *look_at = tt_jsonc_get(camera, "look_at");
    if (look_at != NULL) {
        char target[160];
        format_vec(look_at, target, sizeof target);
        printf("camera: orbit at %s looking at %s, fov %s\n", position, target, fov);
    } else {
        printf("camera: entity '%s' at %s facing %s, fov %s\n", str_field(camera, "entity"),
               position, forward, fov);
    }
}

static void print_frame(const TtJsoncValue *root, const char *prefix) {
    char frame[TT_NUMBER_TEXT_CAPACITY];
    char time_text[TT_NUMBER_TEXT_CAPACITY];
    format_number(tt_jsonc_get(root, "frame"), frame, sizeof frame);
    format_number(tt_jsonc_get(root, "time"), time_text, sizeof time_text);
    bool paused = tt_jsonc_bool(tt_jsonc_get(root, "paused"), false);
    printf("%sframe %s (%s s), %s\n", prefix, frame, time_text, paused ? "paused" : "running");
}

static void diags_from_json(const TtJsoncValue *array, TtDiagnostics *diags) {
    if (array == NULL || array->kind != TT_JSONC_ARRAY) {
        return;
    }
    for (size_t i = 0; i < array->as.array.count; ++i) {
        const TtJsoncValue *item = &array->as.array.items[i];
        if (item->kind != TT_JSONC_OBJECT) {
            continue;
        }
        const char *severity = str_field(item, "severity");
        tt_diag_add(diags, strcmp(severity, "warning") == 0 ? TT_SEVERITY_WARNING : TT_SEVERITY_ERROR,
                    str_field(item, "file"),
                    (uint32_t)tt_jsonc_int(tt_jsonc_get(item, "line"), 0),
                    (uint32_t)tt_jsonc_int(tt_jsonc_get(item, "col"), 0), "%s",
                    str_field(item, "message"));
        const char *hint = tt_jsonc_string(tt_jsonc_get(item, "hint"), NULL);
        if (hint != NULL) {
            tt_diag_hint(diags, "%s", hint);
        }
    }
}

static void print_diags(FILE *out, const TtJsoncValue *array) {
    TtDiagnostics diags;
    tt_diag_init(&diags);
    diags_from_json(array, &diags);
    tt_diag_print_all_text(out, &diags);
    tt_diag_free(&diags);
}

static void print_status(const TtJsoncValue *root) {
    char pid[TT_NUMBER_TEXT_CAPACITY];
    char fps[TT_NUMBER_TEXT_CAPACITY];
    char entities[TT_NUMBER_TEXT_CAPACITY];
    format_number(tt_jsonc_get(root, "pid"), pid, sizeof pid);
    format_number(tt_jsonc_get(root, "fps"), fps, sizeof fps);
    format_number(tt_jsonc_get(root, "entities"), entities, sizeof entities);
    printf("viewer: %s (pid %s)\n", str_field(root, "scene"), pid);
    print_frame(root, "");
    const TtJsoncValue *window = tt_jsonc_get(root, "window");
    char width[TT_NUMBER_TEXT_CAPACITY];
    char height[TT_NUMBER_TEXT_CAPACITY];
    format_number(tt_jsonc_get(window, "width"), width, sizeof width);
    format_number(tt_jsonc_get(window, "height"), height, sizeof height);
    printf("window: %sx%s px, %s fps\n", width, height, fps);
    print_camera(tt_jsonc_get(root, "camera"));
    printf("entities: %s\n", entities);
    const TtJsoncValue *reload = tt_jsonc_get(root, "reload");
    char loads[TT_NUMBER_TEXT_CAPACITY];
    char failures[TT_NUMBER_TEXT_CAPACITY];
    format_number(tt_jsonc_get(reload, "loads"), loads, sizeof loads);
    format_number(tt_jsonc_get(reload, "failures"), failures, sizeof failures);
    if (tt_jsonc_bool(tt_jsonc_get(reload, "ok"), false)) {
        printf("scene: ok (last load: %s; %s loads, %s failed)\n", str_field(reload, "trigger"),
               loads, failures);
    } else {
        printf("scene: ERROR on the last reload (%s), still showing the last good scene; %s "
               "loads, %s failed:\n",
               str_field(reload, "trigger"), loads, failures);
        print_diags(stdout, tt_jsonc_get(reload, "diagnostics"));
    }
    printf("socket: %s\n", str_field(root, "socket"));
}

static void print_success(const char *cmd, const TtJsoncValue *root) {
    char number[TT_NUMBER_TEXT_CAPACITY];
    if (strcmp(cmd, "status") == 0) {
        print_status(root);
    } else if (strcmp(cmd, "reload") == 0) {
        format_number(tt_jsonc_get(root, "entities"), number, sizeof number);
        printf("reloaded %s: %s entities\n", str_field(root, "scene"), number);
        print_frame(root, "");
    } else if (strcmp(cmd, "screenshot") == 0) {
        char width[TT_NUMBER_TEXT_CAPACITY];
        char height[TT_NUMBER_TEXT_CAPACITY];
        format_number(tt_jsonc_get(root, "width"), width, sizeof width);
        format_number(tt_jsonc_get(root, "height"), height, sizeof height);
        printf("wrote %s (%sx%s)\n", str_field(root, "path"), width, height);
        print_frame(root, "");
        print_camera(tt_jsonc_get(root, "camera"));
    } else if (strcmp(cmd, "camera") == 0) {
        print_camera(tt_jsonc_get(root, "camera"));
    } else if (strcmp(cmd, "style") == 0) {
        const char *style = tt_jsonc_string(tt_jsonc_get(root, "style"), NULL);
        printf("style: %s\n", style != NULL ? style : "(none)");
    } else if (strcmp(cmd, "spawn") == 0) {
        format_number(tt_jsonc_get(root, "entities"), number, sizeof number);
        printf("spawned '%s' (%s entities)\n", str_field(root, "entity"), number);
        print_frame(root, "");
    } else if (strcmp(cmd, "pause") == 0 || strcmp(cmd, "resume") == 0) {
        print_frame(root, "");
    } else if (strcmp(cmd, "step") == 0) {
        format_number(tt_jsonc_get(root, "stepped"), number, sizeof number);
        printf("stepped %s tick%s\n", number, strcmp(number, "1") == 0 ? "" : "s");
        print_frame(root, "");
    } else if (strcmp(cmd, "quit") == 0) {
        printf("viewer closed\n");
    }
}

static int report(const CtlArgs *args, bool json_mode, const char *line, size_t len) {
    TtJsoncError err;
    TtJsoncDoc *doc = tt_jsonc_parse(line, len, &err);
    const TtJsoncValue *root = doc != NULL ? tt_jsonc_root(doc) : NULL;
    const TtJsoncValue *ok_value = root != NULL && root->kind == TT_JSONC_OBJECT
                                       ? tt_jsonc_get(root, "ok")
                                       : NULL;
    if (ok_value == NULL || ok_value->kind != TT_JSONC_BOOL) {
        tt_jsonc_free(doc);
        tt_cli_error(json_mode, "ctl", "the viewer sent an invalid response");
        return TT_EXIT_FAILURE;
    }
    bool ok = ok_value->as.boolean;
    if (json_mode) {
        fwrite(line, 1u, len, stdout);
        fputc('\n', stdout);
    } else if (ok) {
        print_success(args->command, root);
    } else {
        print_diags(stderr, tt_jsonc_get(root, "diagnostics"));
        fprintf(stderr, "tattie: error: %s\n", str_field(root, "error"));
    }
    tt_jsonc_free(doc);
    return ok ? TT_EXIT_OK : TT_EXIT_FAILURE;
}

int tt_cmd_ctl(int argc, char **argv, bool json_mode) {
    CtlArgs args;
    memset(&args, 0, sizeof args);
    int rc = parse_args(argc, argv, json_mode, &args);
    if (rc != TT_EXIT_OK) {
        return rc;
    }
    TtStrBuf request;
    tt_sb_init(&request);
    rc = build_request(&args, json_mode, &request);
    if (rc != TT_EXIT_OK) {
        tt_sb_free(&request);
        return rc;
    }
    char err[1024];
    char *owned_socket = NULL;
    const char *socket_path = args.socket;
    if (socket_path == NULL) {
        owned_socket = tt_view_default_socket(err, sizeof err);
        if (owned_socket == NULL) {
            tt_sb_free(&request);
            tt_cli_error(json_mode, "ctl", "%s", err);
            return TT_EXIT_FAILURE;
        }
        socket_path = owned_socket;
    }
    TtIpcSocket sock = TT_IPC_INVALID;
    TtIpcConnect state = tt_ipc_connect(socket_path, &sock, err, sizeof err);
    if (state == TT_IPC_NO_SERVER) {
        tt_cli_error(json_mode, "ctl",
                     "no viewer is running (nothing listening on %s); start one with 'tattie view "
                     "<scene>'",
                     socket_path);
        rc = TT_EXIT_FAILURE;
    } else if (state != TT_IPC_CONNECTED) {
        tt_cli_error(json_mode, "ctl", "%s", err);
        rc = TT_EXIT_FAILURE;
    } else if (!tt_ipc_send_all(sock, request.data, request.len, CTL_TIMEOUT_MS)) {
        tt_cli_error(json_mode, "ctl", "could not send the request to the viewer on %s",
                     socket_path);
        rc = TT_EXIT_FAILURE;
    } else {
        TtStrBuf response;
        tt_sb_init(&response);
        if (!read_line(sock, &response, err, sizeof err)) {
            tt_cli_error(json_mode, "ctl", "%s", err);
            rc = TT_EXIT_FAILURE;
        } else {
            rc = report(&args, json_mode, response.data, response.len);
            if (rc == TT_EXIT_OK && strcmp(args.command, "quit") == 0) {
                wait_for_close(sock);
            }
        }
        tt_sb_free(&response);
    }
    tt_ipc_close(sock);
    tt_sb_free(&request);
    free(owned_socket);
    return rc;
}

#endif
