#include "viewer.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <process.h>
#elif !defined(TATTIE_PLATFORM_WEB)
#include <unistd.h>
#endif

#include "fs.h"
#include "jsonc.h"
#include "json_out.h"
#include "scene.h"

#define CTL_IDLE_SECONDS 30.0
#define CTL_SEND_TIMEOUT_MS 2000
#define CTL_MAX_ACCEPTS_PER_FRAME 8
#define CTL_MAX_PATH 4096u
#define CTL_MAX_COORDINATE 1.0e7

#if defined(TATTIE_PLATFORM_WEB)

void tt_viewer_ctl_poll(TtViewer *viewer, double seconds) {
    (void)viewer;
    (void)seconds;
}

void tt_viewer_ctl_close(TtViewer *viewer) {
    viewer->listening = false;
}

#else

typedef struct CtlRequest {
    const TtJsoncValue *root;
    const char *cmd;
    TtStrBuf *out;
    bool quit;
} CtlRequest;

static long current_pid(void) {
#if defined(_WIN32)
    return (long)_getpid();
#else
    return (long)getpid();
#endif
}

static void begin_ok(CtlRequest *req) {
    tt_sb_append(req->out, "{\"ok\":true,\"command\":");
    tt_sb_append_json_string(req->out, req->cmd);
}

static bool fail(CtlRequest *req, const char *fmt, ...) TT_PRINTF(2, 3);

static bool fail(CtlRequest *req, const char *fmt, ...) {
    char message[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(message, sizeof message, fmt, ap);
    va_end(ap);
    tt_sb_clear(req->out);
    tt_sb_append(req->out, "{\"ok\":false,\"command\":");
    if (req->cmd != NULL) {
        tt_sb_append_json_string(req->out, req->cmd);
    } else {
        tt_sb_append(req->out, "null");
    }
    tt_sb_append(req->out, ",\"error\":");
    tt_sb_append_json_string(req->out, message);
    tt_sb_append(req->out, "}");
    return false;
}

static bool fail_diags(CtlRequest *req, const TtDiagnostics *diags, const char *fmt, ...)
    TT_PRINTF(3, 4);

static bool fail_diags(CtlRequest *req, const TtDiagnostics *diags, const char *fmt, ...) {
    char message[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(message, sizeof message, fmt, ap);
    va_end(ap);
    tt_sb_clear(req->out);
    tt_sb_append(req->out, "{\"ok\":false,\"command\":");
    tt_sb_append_json_string(req->out, req->cmd);
    tt_sb_append(req->out, ",\"error\":");
    tt_sb_append_json_string(req->out, message);
    tt_sb_append(req->out, ",\"diagnostics\":");
    tt_view_append_diags(req->out, diags);
    tt_sb_append(req->out, "}");
    return false;
}

static bool key_is(const TtJsoncMember *member, const char *key) {
    return strlen(key) == member->key_len && memcmp(member->key, key, member->key_len) == 0;
}

static bool check_keys(CtlRequest *req, const char *const *allowed, size_t count) {
    for (size_t i = 0; i < req->root->as.object.count; ++i) {
        const TtJsoncMember *member = &req->root->as.object.members[i];
        if (key_is(member, "cmd")) {
            continue;
        }
        bool known = false;
        for (size_t k = 0; k < count && !known; ++k) {
            known = key_is(member, allowed[k]);
        }
        if (!known) {
            return fail(req, "unknown key '%.*s' for command '%s'", (int)member->key_len,
                        member->key, req->cmd);
        }
    }
    return true;
}

static bool get_string(CtlRequest *req, const char *key, size_t max_len, const char **out) {
    const TtJsoncValue *value = tt_jsonc_get(req->root, key);
    *out = NULL;
    if (value == NULL) {
        return true;
    }
    if (value->kind != TT_JSONC_STRING) {
        return fail(req, "'%s' must be a string, got %s", key, tt_jsonc_kind_name(value->kind));
    }
    if (value->as.string.len == 0u || value->as.string.len > max_len ||
        strlen(value->as.string.data) != value->as.string.len) {
        return fail(req, "'%s' must be a non-empty string of at most %zu bytes without NUL", key,
                    max_len);
    }
    *out = value->as.string.data;
    return true;
}

static bool get_vec3(CtlRequest *req, const char *key, float out[3], bool *present) {
    const TtJsoncValue *value = tt_jsonc_get(req->root, key);
    *present = value != NULL;
    if (value == NULL) {
        return true;
    }
    if (value->kind != TT_JSONC_ARRAY || value->as.array.count != 3u) {
        return fail(req, "'%s' must be an array of 3 numbers", key);
    }
    for (size_t i = 0; i < 3u; ++i) {
        const TtJsoncValue *item = &value->as.array.items[i];
        if (item->kind != TT_JSONC_NUMBER || !isfinite(item->as.number.value) ||
            fabs(item->as.number.value) > CTL_MAX_COORDINATE) {
            return fail(req, "'%s' must be an array of 3 finite numbers within +-1e7", key);
        }
        out[i] = (float)item->as.number.value;
    }
    return true;
}

static void append_camera(TtViewer *viewer, TtStrBuf *out) {
    TtTransform eye;
    TtCamera lens;
    tt_viewer_eye(viewer, &eye, &lens);
    const float minus_z[3] = {0.0f, 0.0f, -1.0f};
    float q[4];
    float len = sqrtf(eye.rotation_xyzw[0] * eye.rotation_xyzw[0] +
                      eye.rotation_xyzw[1] * eye.rotation_xyzw[1] +
                      eye.rotation_xyzw[2] * eye.rotation_xyzw[2] +
                      eye.rotation_xyzw[3] * eye.rotation_xyzw[3]);
    for (int i = 0; i < 4; ++i) {
        q[i] = len > 0.0f ? eye.rotation_xyzw[i] / len : (i == 3 ? 1.0f : 0.0f);
    }
    float tx = 2.0f * (q[1] * minus_z[2] - q[2] * minus_z[1]);
    float ty = 2.0f * (q[2] * minus_z[0] - q[0] * minus_z[2]);
    float tz = 2.0f * (q[0] * minus_z[1] - q[1] * minus_z[0]);
    float forward[3] = {minus_z[0] + q[3] * tx + (q[1] * tz - q[2] * ty),
                        minus_z[1] + q[3] * ty + (q[2] * tx - q[0] * tz),
                        minus_z[2] + q[3] * tz + (q[0] * ty - q[1] * tx)};
    tt_sb_append(out, "{\"mode\":");
    tt_sb_append_json_string(out, viewer->camera_mode == TT_VIEW_CAMERA_ENTITY ? "entity"
                                                                                : "orbit");
    tt_sb_append(out, ",\"entity\":");
    if (viewer->camera_mode == TT_VIEW_CAMERA_ENTITY) {
        tt_sb_append_json_string(out, viewer->camera_name);
    } else {
        tt_sb_append(out, "null");
    }
    tt_sb_append(out, ",\"position\":");
    tt_view_append_vec3(out, eye.position);
    tt_sb_append(out, ",\"forward\":");
    tt_view_append_vec3(out, forward);
    if (viewer->camera_mode == TT_VIEW_CAMERA_ORBIT) {
        tt_sb_append(out, ",\"look_at\":");
        tt_view_append_vec3(out, viewer->orbit_pivot);
    }
    tt_sb_append(out, ",\"fov\":");
    tt_view_append_rounded(out, (double)lens.fov_radians * (180.0 / 3.14159265358979323846));
    tt_sb_append(out, "}");
}

static const char *trigger_name(TtViewReloadTrigger trigger) {
    switch (trigger) {
    case TT_VIEW_RELOAD_FILE:
        return "file-change";
    case TT_VIEW_RELOAD_CTL:
        return "ctl";
    case TT_VIEW_RELOAD_INITIAL:
        break;
    }
    return "initial";
}

static unsigned long long sim_frame(const TtViewer *viewer) {
    return (unsigned long long)tt_sim_frame(&viewer->run->sim);
}

static void append_frame(TtViewer *viewer, TtStrBuf *out) {
    tt_sb_appendf(out, ",\"frame\":%llu,\"time\":", sim_frame(viewer));
    tt_view_append_rounded(out, tt_sim_time(&viewer->run->sim));
    tt_sb_appendf(out, ",\"paused\":%s", viewer->paused ? "true" : "false");
}

static bool cmd_status(TtViewer *viewer, CtlRequest *req) {
    if (!check_keys(req, NULL, 0u)) {
        return false;
    }
    begin_ok(req);
    TtStrBuf *out = req->out;
    tt_sb_append(out, ",\"scene\":");
    tt_sb_append_json_string(out, viewer->options.scene_path);
    tt_sb_append(out, ",\"style\":");
    if (viewer->active_style_path != NULL) {
        tt_sb_append_json_string(out, viewer->active_style_path);
    } else {
        tt_sb_append(out, "null");
    }
    tt_sb_appendf(out, ",\"pid\":%ld", current_pid());
    append_frame(viewer, out);
    tt_sb_appendf(out, ",\"rendered_frames\":%llu,\"fps\":%.1f,\"seed\":%llu,\"hz\":%u",
                  (unsigned long long)viewer->rendered, viewer->fps,
                  (unsigned long long)viewer->options.seed, (unsigned int)viewer->options.hz);
    tt_sb_appendf(out, ",\"window\":{\"width\":%u,\"height\":%u}",
                  (unsigned int)viewer->app.surface.surface.width,
                  (unsigned int)viewer->app.surface.surface.height);
    tt_sb_appendf(out, ",\"entities\":%u", (unsigned int)tt_world_entity_count(viewer->run->world));
    tt_sb_append(out, ",\"camera\":");
    append_camera(viewer, out);
    tt_sb_append(out, ",\"socket\":");
    tt_sb_append_json_string(out, viewer->socket_path);
    tt_sb_append(out, ",\"reload\":{\"ok\":");
    tt_sb_append(out, viewer->reload.ok ? "true" : "false");
    tt_sb_append(out, ",\"trigger\":");
    tt_sb_append_json_string(out, trigger_name(viewer->reload.trigger));
    tt_sb_appendf(out, ",\"loads\":%llu,\"failures\":%llu,\"diagnostics\":",
                  (unsigned long long)viewer->reload.loads,
                  (unsigned long long)viewer->reload.failures);
    tt_view_append_diags(out, &viewer->reload.diags);
    tt_sb_append(out, "}}");
    return true;
}

static bool cmd_reload(TtViewer *viewer, CtlRequest *req) {
    if (!check_keys(req, NULL, 0u)) {
        return false;
    }
    bool ok = tt_viewer_reload(viewer, TT_VIEW_RELOAD_CTL);
    tt_viewer_update_title(viewer);
    if (!ok) {
        size_t errors = viewer->reload.diags.error_count;
        return fail_diags(req, &viewer->reload.diags,
                          "%s has %zu %s; still showing the last good scene",
                          viewer->options.scene_path, errors, errors == 1u ? "error" : "errors");
    }
    begin_ok(req);
    tt_sb_append(req->out, ",\"scene\":");
    tt_sb_append_json_string(req->out, viewer->options.scene_path);
    tt_sb_appendf(req->out, ",\"entities\":%u",
                  (unsigned int)tt_world_entity_count(viewer->run->world));
    append_frame(viewer, req->out);
    tt_sb_append(req->out, "}");
    return true;
}

static bool cmd_screenshot(TtViewer *viewer, CtlRequest *req) {
    static const char *const keys[] = {"output"};
    const char *output = NULL;
    if (!check_keys(req, keys, 1u) || !get_string(req, "output", CTL_MAX_PATH, &output)) {
        return false;
    }
    if (output != NULL && !tt_path_has_extension(output, ".png")) {
        return fail(req, "'output' must end in .png, got '%s'", output);
    }
    char *owned = NULL;
    if (output == NULL) {
        owned = tt_viewer_default_shot_path(viewer);
        if (owned == NULL) {
            return fail(req, "out of memory");
        }
        output = owned;
    }
    uint32_t width = 0u;
    uint32_t height = 0u;
    char err[1024];
    err[0] = '\0';
    bool ok = tt_viewer_screenshot(viewer, output, &width, &height, err, sizeof err);
    if (!ok) {
        fail(req, "%s", err[0] != '\0' ? err : "screenshot failed");
    } else {
        begin_ok(req);
        tt_sb_append(req->out, ",\"path\":");
        tt_sb_append_json_string(req->out, output);
        tt_sb_appendf(req->out, ",\"width\":%u,\"height\":%u", (unsigned int)width,
                      (unsigned int)height);
        append_frame(viewer, req->out);
        tt_sb_append(req->out, ",\"camera\":");
        append_camera(viewer, req->out);
        tt_sb_append(req->out, "}");
    }
    free(owned);
    return ok;
}

static bool cmd_camera(TtViewer *viewer, CtlRequest *req) {
    static const char *const keys[] = {"entity", "position", "look_at", "reset"};
    const char *entity = NULL;
    float position[3];
    float target[3];
    bool has_position = false;
    bool has_target = false;
    if (!check_keys(req, keys, 4u) || !get_string(req, "entity", TT_NAME_CAPACITY - 1u, &entity) ||
        !get_vec3(req, "position", position, &has_position) ||
        !get_vec3(req, "look_at", target, &has_target)) {
        return false;
    }
    const TtJsoncValue *reset = tt_jsonc_get(req->root, "reset");
    if (reset != NULL && (reset->kind != TT_JSONC_BOOL || !reset->as.boolean)) {
        return fail(req, "'reset' must be true when given");
    }
    int forms = (entity != NULL) + (has_position || has_target) + (reset != NULL);
    if (forms > 1) {
        return fail(req, "give only one of 'entity', 'position'+'look_at' or 'reset'");
    }
    if (has_position != has_target) {
        return fail(req, "'position' and 'look_at' must be given together");
    }
    if (entity != NULL) {
        char err[768];
        if (!tt_viewer_use_entity_camera(viewer, entity, err, sizeof err)) {
            return fail(req, "%s", err);
        }
    } else if (has_position) {
        float d2 = 0.0f;
        for (int i = 0; i < 3; ++i) {
            d2 += (position[i] - target[i]) * (position[i] - target[i]);
        }
        if (!(d2 > 1e-8f)) {
            return fail(req, "'position' and 'look_at' must be different points");
        }
        tt_viewer_use_look_at(viewer, position, target);
    } else if (reset != NULL) {
        tt_viewer_reset_camera(viewer);
    }
    tt_viewer_update_title(viewer);
    begin_ok(req);
    tt_sb_append(req->out, ",\"camera\":");
    append_camera(viewer, req->out);
    tt_sb_append(req->out, "}");
    return true;
}

static bool cmd_spawn(TtViewer *viewer, CtlRequest *req) {
    static const char *const keys[] = {"json"};
    const char *json = NULL;
    if (!check_keys(req, keys, 1u) ||
        !get_string(req, "json", TT_VIEW_REQUEST_CAPACITY, &json)) {
        return false;
    }
    if (json == NULL) {
        return fail(req, "missing 'json': the entity as JSONC text");
    }
    TtDiagnostics diags;
    tt_diag_init(&diags);
    TtEntity entity = TT_ENTITY_NULL;
    bool ok = tt_scene_spawn_buffer(viewer->run->world, &viewer->run->scene, TT_VIEW_SPAWN_FILE,
                                    json, strlen(json), &entity, &diags);
    if (!ok) {
        if (diags.count == 0u) {
            tt_diag_add(&diags, TT_SEVERITY_ERROR, TT_VIEW_SPAWN_FILE, 1u, 1u,
                        "could not add the entity");
        }
        fail_diags(req, &diags, "the entity has %zu %s; nothing was spawned", diags.error_count,
                   diags.error_count == 1u ? "error" : "errors");
        tt_diag_free(&diags);
        return false;
    }
    tt_diag_free(&diags);
    begin_ok(req);
    tt_sb_append(req->out, ",\"entity\":");
    tt_sb_append_json_string(req->out, tt_scene_entity_name(viewer->run->world, entity));
    tt_sb_appendf(req->out, ",\"entities\":%u",
                  (unsigned int)tt_world_entity_count(viewer->run->world));
    append_frame(viewer, req->out);
    tt_sb_append(req->out, "}");
    return true;
}

static bool cmd_pause(TtViewer *viewer, CtlRequest *req, bool paused) {
    if (!check_keys(req, NULL, 0u)) {
        return false;
    }
    viewer->paused = paused;
    tt_viewer_update_title(viewer);
    begin_ok(req);
    append_frame(viewer, req->out);
    tt_sb_append(req->out, "}");
    return true;
}

static bool cmd_step(TtViewer *viewer, CtlRequest *req) {
    static const char *const keys[] = {"count"};
    if (!check_keys(req, keys, 1u)) {
        return false;
    }
    uint32_t count = 1u;
    const TtJsoncValue *value = tt_jsonc_get(req->root, "count");
    if (value != NULL) {
        if (value->kind != TT_JSONC_NUMBER || !value->as.number.is_integer ||
            value->as.number.integer < 1 || value->as.number.integer > (int64_t)TT_VIEW_MAX_STEP) {
            return fail(req, "'count' must be a whole number from 1 to %u",
                        (unsigned int)TT_VIEW_MAX_STEP);
        }
        count = (uint32_t)value->as.number.integer;
    }
    viewer->paused = true;
    tt_sim_step_n(&viewer->run->sim, count);
    viewer->stepped += count;
    tt_viewer_update_title(viewer);
    begin_ok(req);
    tt_sb_appendf(req->out, ",\"stepped\":%u", (unsigned int)count);
    append_frame(viewer, req->out);
    tt_sb_append(req->out, "}");
    return true;
}

static bool cmd_style(TtViewer *viewer, CtlRequest *req) {
    static const char *const keys[] = {"path", "clear"};
    const char *path = NULL;
    if (!check_keys(req, keys, 2u) || !get_string(req, "path", CTL_MAX_PATH, &path)) {
        return false;
    }
    const TtJsoncValue *clear_val = tt_jsonc_get(req->root, "clear");
    if (clear_val != NULL && (clear_val->kind != TT_JSONC_BOOL || !clear_val->as.boolean)) {
        return fail(req, "'clear' must be true when given");
    }
    if (path != NULL && clear_val != NULL) {
        return fail(req, "give only one of 'path' or 'clear'");
    }
    if (path != NULL || clear_val != NULL) {
        TtDiagnostics diags;
        tt_diag_init(&diags);
        bool ok = tt_viewer_set_style(viewer, clear_val != NULL ? NULL : path, &diags);
        if (!ok) {
            fail_diags(req, &diags, "style '%s' has %zu %s; keeping last good style",
                       path != NULL ? path : "", diags.error_count,
                       diags.error_count == 1u ? "error" : "errors");
            tt_diag_free(&diags);
            return false;
        }
        tt_diag_free(&diags);
    }
    begin_ok(req);
    tt_sb_append(req->out, ",\"style\":");
    if (viewer->active_style_path != NULL) {
        tt_sb_append_json_string(req->out, viewer->active_style_path);
    } else {
        tt_sb_append(req->out, "null");
    }
    tt_sb_append(req->out, "}");
    return true;
}

static bool cmd_quit(TtViewer *viewer, CtlRequest *req) {
    (void)viewer;
    if (!check_keys(req, NULL, 0u)) {
        return false;
    }
    req->quit = true;
    begin_ok(req);
    tt_sb_append(req->out, "}");
    return true;
}

static void handle_request(TtViewer *viewer, const char *line, size_t len, CtlRequest *req) {
    TtJsoncError err;
    TtJsoncDoc *doc = tt_jsonc_parse(line, len, &err);
    if (doc == NULL) {
        fail(req, "invalid request at column %u: %s", (unsigned int)err.col, err.message);
        return;
    }
    req->root = tt_jsonc_root(doc);
    const TtJsoncValue *cmd = req->root->kind == TT_JSONC_OBJECT ? tt_jsonc_get(req->root, "cmd")
                                                                  : NULL;
    if (req->root->kind != TT_JSONC_OBJECT) {
        fail(req, "a request must be a JSON object like {\"cmd\":\"status\"}");
    } else if (cmd == NULL || cmd->kind != TT_JSONC_STRING || cmd->as.string.len == 0u ||
               cmd->as.string.len > 32u || strlen(cmd->as.string.data) != cmd->as.string.len) {
        fail(req, "a request needs a \"cmd\" string");
    } else {
        static const char *const names[] = {"status", "reload", "screenshot", "camera", "style",
                                            "spawn",  "pause",  "resume",     "step",   "quit"};
        const char *name = cmd->as.string.data;
        req->cmd = NULL;
        for (size_t i = 0; i < sizeof names / sizeof names[0]; ++i) {
            if (strcmp(name, names[i]) == 0) {
                req->cmd = names[i];
            }
        }
        if (req->cmd == NULL) {
            fail(req, "unknown command '%s'; commands: status, reload, screenshot, camera, style, "
                      "spawn, pause, resume, step, quit",
                 name);
        } else if (strcmp(req->cmd, "status") == 0) {
            cmd_status(viewer, req);
        } else if (strcmp(req->cmd, "reload") == 0) {
            cmd_reload(viewer, req);
        } else if (strcmp(req->cmd, "screenshot") == 0) {
            cmd_screenshot(viewer, req);
        } else if (strcmp(req->cmd, "camera") == 0) {
            cmd_camera(viewer, req);
        } else if (strcmp(req->cmd, "style") == 0) {
            cmd_style(viewer, req);
        } else if (strcmp(req->cmd, "spawn") == 0) {
            cmd_spawn(viewer, req);
        } else if (strcmp(req->cmd, "pause") == 0) {
            cmd_pause(viewer, req, true);
        } else if (strcmp(req->cmd, "resume") == 0) {
            cmd_pause(viewer, req, false);
        } else if (strcmp(req->cmd, "step") == 0) {
            cmd_step(viewer, req);
        } else {
            cmd_quit(viewer, req);
        }
    }
    tt_jsonc_free(doc);
}

static void close_client(TtViewClient *client) {
    tt_ipc_close(client->sock);
    client->sock = TT_IPC_INVALID;
    free(client->buffer);
    client->buffer = NULL;
    client->len = 0u;
    client->idle_seconds = 0.0;
}

static bool reply(TtViewClient *client, TtStrBuf *out) {
    tt_sb_append(out, "\n");
    if (out->failed) {
        static const char oom[] = "{\"ok\":false,\"command\":null,\"error\":\"out of memory\"}\n";
        return tt_ipc_send_all(client->sock, oom, sizeof oom - 1u, CTL_SEND_TIMEOUT_MS);
    }
    return tt_ipc_send_all(client->sock, out->data, out->len, CTL_SEND_TIMEOUT_MS);
}

static bool process_lines(TtViewer *viewer, TtViewClient *client) {
    size_t start = 0u;
    for (size_t i = 0; i < client->len; ++i) {
        if (client->buffer[i] != '\n') {
            continue;
        }
        size_t end = i;
        if (end > start && client->buffer[end - 1u] == '\r') {
            end -= 1u;
        }
        bool blank = true;
        for (size_t k = start; k < end && blank; ++k) {
            char c = client->buffer[k];
            blank = c == ' ' || c == '\t';
        }
        if (!blank) {
            TtStrBuf out;
            tt_sb_init(&out);
            CtlRequest req = {NULL, NULL, &out, false};
            handle_request(viewer, client->buffer + start, end - start, &req);
            bool sent = reply(client, &out);
            tt_sb_free(&out);
            if (req.quit) {
                tt_app_request_quit(&viewer->app);
            }
            if (!sent) {
                return false;
            }
            client->idle_seconds = 0.0;
        }
        start = i + 1u;
    }
    if (start > 0u) {
        memmove(client->buffer, client->buffer + start, client->len - start);
        client->len -= start;
    }
    return true;
}

static void service_client(TtViewer *viewer, TtViewClient *client, double seconds) {
    client->idle_seconds += seconds;
    for (;;) {
        size_t room = TT_VIEW_REQUEST_CAPACITY - client->len;
        if (room == 0u) {
            TtStrBuf out;
            tt_sb_init(&out);
            CtlRequest req = {NULL, NULL, &out, false};
            fail(&req, "request line is longer than %u bytes", (unsigned int)TT_VIEW_REQUEST_CAPACITY);
            (void)reply(client, &out);
            tt_sb_free(&out);
            close_client(client);
            return;
        }
        size_t received = 0u;
        TtIpcIo io = tt_ipc_recv(client->sock, client->buffer + client->len, room, &received);
        if (io == TT_IPC_IO_WOULD_BLOCK) {
            break;
        }
        if (io != TT_IPC_IO_DATA) {
            close_client(client);
            return;
        }
        client->len += received;
        if (!process_lines(viewer, client)) {
            close_client(client);
            return;
        }
        if (viewer->app.quit) {
            return;
        }
    }
    if (client->idle_seconds > CTL_IDLE_SECONDS) {
        close_client(client);
    }
}

void tt_viewer_ctl_poll(TtViewer *viewer, double seconds) {
    for (int i = 0; i < CTL_MAX_ACCEPTS_PER_FRAME; ++i) {
        TtIpcSocket sock = tt_ipc_accept(&viewer->server);
        if (sock == TT_IPC_INVALID) {
            break;
        }
        TtViewClient *slot = NULL;
        for (size_t c = 0; c < TT_VIEW_MAX_CLIENTS && slot == NULL; ++c) {
            if (viewer->clients[c].sock == TT_IPC_INVALID) {
                slot = &viewer->clients[c];
            }
        }
        char *buffer = slot != NULL ? malloc(TT_VIEW_REQUEST_CAPACITY) : NULL;
        if (buffer == NULL) {
            static const char busy[] =
                "{\"ok\":false,\"command\":null,\"error\":\"the viewer is busy with other ctl "
                "clients\"}\n";
            (void)tt_ipc_send_all(sock, busy, sizeof busy - 1u, CTL_SEND_TIMEOUT_MS);
            tt_ipc_close(sock);
            continue;
        }
        slot->sock = sock;
        slot->buffer = buffer;
        slot->len = 0u;
        slot->idle_seconds = 0.0;
    }
    for (size_t c = 0; c < TT_VIEW_MAX_CLIENTS; ++c) {
        if (viewer->clients[c].sock != TT_IPC_INVALID) {
            service_client(viewer, &viewer->clients[c], seconds);
        }
        if (viewer->app.quit) {
            break;
        }
    }
}

void tt_viewer_ctl_close(TtViewer *viewer) {
    if (viewer->listening) {
        tt_ipc_server_close(&viewer->server);
        viewer->listening = false;
    }
    for (size_t c = 0; c < TT_VIEW_MAX_CLIENTS; ++c) {
        if (viewer->clients[c].sock != TT_IPC_INVALID) {
            close_client(&viewer->clients[c]);
        }
    }
}

#endif
