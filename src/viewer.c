#include "viewer.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "agent.h"
#include "cli_util.h"
#include "fs.h"
#include "json_out.h"
#include "offscreen.h"
#include "platform.h"
#include "png.h"

#if defined(TATTIE_PLATFORM_WEB)
#include <emscripten/emscripten.h>
#endif

#define VIEW_POLL_SECONDS 0.25
#define VIEW_TITLE_SECONDS 0.25
#define VIEW_FPS_SECONDS 0.5
#define VIEW_DEFAULT_FOV_RADIANS 1.04719755f
#define VIEW_DEFAULT_NEAR 0.1f
#define VIEW_DEFAULT_FAR 1000.0f
#define VIEW_PI 3.14159265358979323846f
#define VIEW_MAX_PITCH (89.0f * VIEW_PI / 180.0f)
#define VIEW_ORBIT_SPEED 0.005f
#define VIEW_KEY_ORBIT_STEP 0.08f
#define VIEW_PAN_SPEED 0.0015f
#define VIEW_ZOOM_STEP 0.88f
#define VIEW_MIN_DISTANCE 0.05f
#define VIEW_MAX_DISTANCE 100000.0f
#define VIEW_TITLE_CAPACITY 512u

static float clampf(float value, float lo, float hi) {
    return value < lo ? lo : (value > hi ? hi : value);
}

static void rotate_vector(const float q[4], const float v[3], float out[3]) {
    float tx = 2.0f * (q[1] * v[2] - q[2] * v[1]);
    float ty = 2.0f * (q[2] * v[0] - q[0] * v[2]);
    float tz = 2.0f * (q[0] * v[1] - q[1] * v[0]);
    out[0] = v[0] + q[3] * tx + (q[1] * tz - q[2] * ty);
    out[1] = v[1] + q[3] * ty + (q[2] * tx - q[0] * tz);
    out[2] = v[2] + q[3] * tz + (q[0] * ty - q[1] * tx);
}

static void normalize_quat(const float in[4], float out[4]) {
    float len = sqrtf(in[0] * in[0] + in[1] * in[1] + in[2] * in[2] + in[3] * in[3]);
    if (len <= 0.0f || !isfinite(len)) {
        out[0] = 0.0f;
        out[1] = 0.0f;
        out[2] = 0.0f;
        out[3] = 1.0f;
        return;
    }
    for (int i = 0; i < 4; ++i) {
        out[i] = in[i] / len;
    }
}

static TtCamera default_lens(void) {
    TtCamera lens = {VIEW_DEFAULT_FOV_RADIANS, VIEW_DEFAULT_NEAR, VIEW_DEFAULT_FAR};
    return lens;
}

char *tt_view_default_socket(char *err, size_t err_size) {
    char *root = tt_agent_find_root(".");
    char *path = NULL;
    if (root != NULL) {
        path = tt_agent_join(root, TT_VIEW_SOCKET_RELATIVE);
        free(root);
    } else {
        path = tt_platform_absolute_path(TT_VIEW_SOCKET_RELATIVE);
    }
    if (path == NULL) {
        snprintf(err, err_size, "out of memory");
        return NULL;
    }
    if (tt_ipc_supported() && strlen(path) > tt_ipc_max_path()) {
        snprintf(err, err_size,
                 "the default socket path '%s' is longer than the %zu bytes local sockets allow; "
                 "pass --socket <shorter path>",
                 path, tt_ipc_max_path());
        free(path);
        return NULL;
    }
    return path;
}

static TtWorld *world_of(TtViewer *viewer) {
    return viewer->run != NULL ? viewer->run->world : NULL;
}

static bool scene_centroid(TtViewer *viewer, float out[3]) {
    TtWorld *world = world_of(viewer);
    if (world == NULL) {
        return false;
    }
    TtComponentId shape_id = tt_component_find(world, TT_SHAPE_COMPONENT);
    TtComponentId mesh_id = tt_component_find(world, TT_MESH_COMPONENT);
    TtComponentId transform_id = tt_component_find(world, TT_TRANSFORM_COMPONENT);
    if (transform_id == TT_COMPONENT_INVALID) {
        return false;
    }
    double sum[3] = {0.0, 0.0, 0.0};
    uint32_t count = 0u;
    if (shape_id != TT_COMPONENT_INVALID) {
        TtQuery query = tt_query_begin(world, &shape_id, 1u);
        while (tt_query_next(&query)) {
            const TtTransform *transform = tt_component_get(world, query.entity, transform_id);
            if (transform == NULL) {
                continue;
            }
            for (int i = 0; i < 3; ++i) {
                sum[i] += (double)transform->position[i];
            }
            count += 1u;
        }
    }
    if (mesh_id != TT_COMPONENT_INVALID) {
        TtQuery query = tt_query_begin(world, &mesh_id, 1u);
        while (tt_query_next(&query)) {
            const TtTransform *transform = tt_component_get(world, query.entity, transform_id);
            if (transform == NULL) {
                continue;
            }
            for (int i = 0; i < 3; ++i) {
                sum[i] += (double)transform->position[i];
            }
            count += 1u;
        }
    }
    if (count == 0u) {
        return false;
    }
    for (int i = 0; i < 3; ++i) {
        out[i] = (float)(sum[i] / (double)count);
    }
    return true;
}

static void orbit_eye(const TtViewer *viewer, TtTransform *eye) {
    float cp = cosf(viewer->orbit_pitch);
    float sp = sinf(viewer->orbit_pitch);
    float cyaw = cosf(viewer->orbit_yaw);
    float syaw = sinf(viewer->orbit_yaw);
    float dir[3] = {cp * syaw, sp, cp * cyaw};
    *eye = tt_transform_identity();
    for (int i = 0; i < 3; ++i) {
        eye->position[i] = viewer->orbit_pivot[i] + dir[i] * viewer->orbit_distance;
    }
    float hx = -0.5f * viewer->orbit_pitch;
    float hy = 0.5f * viewer->orbit_yaw;
    float sx = sinf(hx);
    float cx = cosf(hx);
    float sy = sinf(hy);
    float cy = cosf(hy);
    eye->rotation_xyzw[0] = cy * sx;
    eye->rotation_xyzw[1] = cx * sy;
    eye->rotation_xyzw[2] = -sy * sx;
    eye->rotation_xyzw[3] = cy * cx;
}

static void set_orbit_direction(TtViewer *viewer, const float dir[3]) {
    float len = sqrtf(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
    if (len <= 0.0f) {
        viewer->orbit_yaw = 0.0f;
        viewer->orbit_pitch = 0.0f;
        return;
    }
    viewer->orbit_yaw = atan2f(dir[0] / len, dir[2] / len);
    viewer->orbit_pitch = clampf(asinf(clampf(dir[1] / len, -1.0f, 1.0f)), -VIEW_MAX_PITCH,
                                 VIEW_MAX_PITCH);
}

static void orbit_from_eye(TtViewer *viewer, const TtTransform *eye, const TtCamera *lens) {
    float q[4];
    normalize_quat(eye->rotation_xyzw, q);
    const float minus_z[3] = {0.0f, 0.0f, -1.0f};
    float forward[3];
    rotate_vector(q, minus_z, forward);
    float distance = 8.0f;
    float centroid[3];
    if (scene_centroid(viewer, centroid)) {
        float along = 0.0f;
        for (int i = 0; i < 3; ++i) {
            along += (centroid[i] - eye->position[i]) * forward[i];
        }
        if (along > 0.5f) {
            distance = along;
        }
    }
    viewer->orbit_lens = *lens;
    viewer->orbit_distance = clampf(distance, VIEW_MIN_DISTANCE, VIEW_MAX_DISTANCE);
    for (int i = 0; i < 3; ++i) {
        viewer->orbit_pivot[i] = eye->position[i] + forward[i] * viewer->orbit_distance;
    }
    float back[3] = {-forward[0], -forward[1], -forward[2]};
    set_orbit_direction(viewer, back);
    viewer->camera_mode = TT_VIEW_CAMERA_ORBIT;
}

static void orbit_default(TtViewer *viewer) {
    float centroid[3] = {0.0f, 0.0f, 0.0f};
    (void)scene_centroid(viewer, centroid);
    memcpy(viewer->orbit_pivot, centroid, sizeof centroid);
    viewer->orbit_yaw = 0.0f;
    viewer->orbit_pitch = 20.0f * VIEW_PI / 180.0f;
    viewer->orbit_distance = 10.0f;
    viewer->orbit_lens = default_lens();
    viewer->camera_mode = TT_VIEW_CAMERA_ORBIT;
}

void tt_viewer_eye(TtViewer *viewer, TtTransform *eye, TtCamera *lens) {
    TtWorld *world = world_of(viewer);
    if (viewer->camera_mode == TT_VIEW_CAMERA_ENTITY && world != NULL &&
        tt_scene_eye_from_entity(world, viewer->camera_entity, eye, lens)) {
        return;
    }
    if (viewer->camera_mode == TT_VIEW_CAMERA_ENTITY) {
        orbit_default(viewer);
    }
    orbit_eye(viewer, eye);
    *lens = viewer->orbit_lens;
}

const char *tt_viewer_camera_label(const TtViewer *viewer) {
    return viewer->camera_mode == TT_VIEW_CAMERA_ENTITY ? viewer->camera_name : "orbit";
}

static void ensure_orbit(TtViewer *viewer) {
    if (viewer->camera_mode == TT_VIEW_CAMERA_ORBIT) {
        return;
    }
    TtTransform eye;
    TtCamera lens;
    tt_viewer_eye(viewer, &eye, &lens);
    if (viewer->camera_mode == TT_VIEW_CAMERA_ENTITY) {
        orbit_from_eye(viewer, &eye, &lens);
    }
}

static bool select_entity_camera(TtViewer *viewer, const char *name) {
    TtWorld *world = world_of(viewer);
    if (world == NULL) {
        return false;
    }
    TtEntity camera = TT_ENTITY_NULL;
    if (tt_scene_camera_lookup(world, &viewer->run->scene, name, &camera) != TT_CAMERA_FOUND) {
        return false;
    }
    const char *found = tt_scene_entity_name(world, camera);
    snprintf(viewer->camera_name, sizeof viewer->camera_name, "%s", found != NULL ? found : "");
    viewer->camera_entity = camera;
    viewer->camera_mode = TT_VIEW_CAMERA_ENTITY;
    return true;
}

bool tt_viewer_use_entity_camera(TtViewer *viewer, const char *name, char *err, size_t err_size) {
    TtWorld *world = world_of(viewer);
    TtEntity camera = TT_ENTITY_NULL;
    TtCameraLookup lookup = tt_scene_camera_lookup(world, &viewer->run->scene, name, &camera);
    if (lookup == TT_CAMERA_FOUND) {
        return select_entity_camera(viewer, name);
    }
    char names[512];
    tt_scene_camera_names(world, &viewer->run->scene, names, sizeof names);
    if (lookup == TT_CAMERA_UNKNOWN_NAME) {
        snprintf(err, err_size, "no entity named '%s'%s%s", name,
                 names[0] != '\0' ? "; camera entities: " : "", names);
    } else if (lookup == TT_CAMERA_NOT_A_CAMERA) {
        snprintf(err, err_size, "entity '%s' has no camera component%s%s", name,
                 names[0] != '\0' ? "; camera entities: " : "", names);
    } else {
        snprintf(err, err_size, "the scene has no camera entities");
    }
    return false;
}

void tt_viewer_use_look_at(TtViewer *viewer, const float position[3], const float target[3]) {
    TtTransform eye;
    TtCamera lens;
    tt_viewer_eye(viewer, &eye, &lens);
    float dir[3];
    float len_sq = 0.0f;
    for (int i = 0; i < 3; ++i) {
        dir[i] = position[i] - target[i];
        len_sq += dir[i] * dir[i];
    }
    viewer->orbit_lens = lens;
    memcpy(viewer->orbit_pivot, target, 3u * sizeof(float));
    viewer->orbit_distance = clampf(sqrtf(len_sq), VIEW_MIN_DISTANCE, VIEW_MAX_DISTANCE);
    set_orbit_direction(viewer, dir);
    viewer->camera_mode = TT_VIEW_CAMERA_ORBIT;
}

void tt_viewer_reset_camera(TtViewer *viewer) {
    if (!select_entity_camera(viewer, viewer->options.camera)) {
        if (!select_entity_camera(viewer, NULL)) {
            orbit_default(viewer);
        }
    }
}

static void restore_camera_after_reload(TtViewer *viewer) {
    if (viewer->camera_mode == TT_VIEW_CAMERA_ORBIT) {
        return;
    }
    if (viewer->camera_name[0] != '\0' && select_entity_camera(viewer, viewer->camera_name)) {
        return;
    }
    tt_viewer_reset_camera(viewer);
}

static void free_run(TtHeadless *run) {
    if (run != NULL) {
        tt_headless_free(run);
        free(run);
    }
}

static char *dup_str(const char *s) {
    if (s == NULL) {
        return NULL;
    }
    size_t len = strlen(s);
    char *copy = malloc(len + 1u);
    if (copy != NULL) {
        memcpy(copy, s, len + 1u);
    }
    return copy;
}

static bool read_hash(const char *path, uint64_t *hash) {
    char *data = NULL;
    size_t len = 0u;
    if (!tt_fs_read_file(path, &data, &len, NULL, 0u)) {
        return false;
    }
    *hash = tt_agent_hash(data, len);
    free(data);
    return true;
}

static void sync_renderer_style(TtViewer *viewer, TtSceneRenderer *renderer) {
    tt_scene_renderer_set_base_path(renderer, viewer->options.scene_path);
    if (viewer->run != NULL) {
        char mesh_err[256];
        if (!tt_scene_renderer_sync_scene(renderer, &viewer->run->scene, mesh_err,
                                          sizeof mesh_err)) {
            fprintf(stderr, "view: could not upload procedural meshes: %s\n", mesh_err);
        }
    }
    if (viewer->has_style) {
        char err[256];
        if (!tt_scene_renderer_set_style(renderer, &viewer->style, err, sizeof err)) {
            fprintf(stderr, "view: could not apply style %s: %s; keeping last good style\n",
                    viewer->active_style_path != NULL ? viewer->active_style_path : "(default)",
                    err);
        }
    } else {
        tt_scene_renderer_clear_style(renderer);
    }
}

static bool load_style_path(const char *path, TtStyle *out, bool *has_style, TtDiagnostics *diags) {
    if (path == NULL) {
        tt_style_default(out);
        *has_style = false;
        return true;
    }
    if (!tt_style_load_file(path, out, diags)) {
        return false;
    }
    *has_style = true;
    return true;
}

static const char *effective_style_path(const TtViewer *viewer, const TtHeadless *run) {
    if (viewer->style_cleared) {
        return NULL;
    }
    if (viewer->style_override != NULL) {
        return viewer->style_override;
    }
    if (viewer->options.style_path != NULL) {
        return viewer->options.style_path;
    }
    if (run != NULL) {
        return run->scene.style_path;
    }
    return NULL;
}

bool tt_viewer_set_style(TtViewer *viewer, const char *path, TtDiagnostics *diags) {
    TtStyle next_style;
    bool next_has = false;
    if (!load_style_path(path, &next_style, &next_has, diags)) {
        return false;
    }
    char *override_copy = path != NULL ? dup_str(path) : NULL;
    char *active_copy = path != NULL ? dup_str(path) : NULL;
    if (path != NULL && (override_copy == NULL || active_copy == NULL)) {
        free(override_copy);
        free(active_copy);
        tt_diag_add(diags, TT_SEVERITY_ERROR, path, 0u, 0u, "out of memory");
        return false;
    }
    free(viewer->style_override);
    viewer->style_override = override_copy;
    viewer->style_cleared = path == NULL;
    free(viewer->active_style_path);
    viewer->active_style_path = active_copy;
    viewer->style = next_style;
    viewer->has_style = next_has;
    viewer->style_dirty = true;
    if (active_copy != NULL) {
        viewer->style_stamp = tt_file_stamp(active_copy);
        (void)read_hash(active_copy, &viewer->style_hash);
    } else {
        memset(&viewer->style_stamp, 0, sizeof viewer->style_stamp);
        viewer->style_hash = 0u;
    }
    return true;
}

bool tt_viewer_reload(TtViewer *viewer, TtViewReloadTrigger trigger) {
    const char *path = viewer->options.scene_path;
    viewer->stamp = tt_file_stamp(path);
    uint64_t hash = 0u;
    bool hashed = read_hash(path, &hash);
    TtDiagnostics diags;
    tt_diag_init(&diags);
    TtHeadless *next = calloc(1u, sizeof *next);
    TtHeadlessStatus status = TT_HEADLESS_SETUP_ERROR;
    if (next != NULL) {
        status = tt_headless_start(next, path, viewer->options.seed, viewer->options.hz, &diags);
    }
    if (status != TT_HEADLESS_OK && diags.count == 0u) {
        tt_diag_add(&diags, TT_SEVERITY_ERROR, path, 0u, 0u,
                    "failed to set up the simulation for this scene");
    }
    TtStyle next_style;
    tt_style_default(&next_style);
    bool next_has_style = false;
    const char *style_path = status == TT_HEADLESS_OK ? effective_style_path(viewer, next) : NULL;
    bool style_ok = true;
    if (status == TT_HEADLESS_OK) {
        style_ok = load_style_path(style_path, &next_style, &next_has_style, &diags);
    }
    if (hashed) {
        viewer->content_hash = hash;
    }
    viewer->reload.trigger = trigger;
    tt_diag_free(&viewer->reload.diags);
    free(viewer->failed_style_path);
    viewer->failed_style_path = NULL;
    if (status == TT_HEADLESS_OK && !style_ok && style_path != NULL) {
        viewer->failed_style_path = dup_str(style_path);
        viewer->failed_style_stamp = tt_file_stamp(style_path);
    }
    if (status != TT_HEADLESS_OK || !style_ok) {
        free_run(next);
        viewer->reload.ok = false;
        viewer->reload.failures += 1u;
        viewer->reload.diags = diags;
        if (trigger != TT_VIEW_RELOAD_INITIAL) {
            tt_diag_print_all_text(stderr, &diags);
            fprintf(stderr, "view: %s has %zu %s; still showing the last good scene\n", path,
                    diags.error_count, diags.error_count == 1u ? "error" : "errors");
        }
        return false;
    }
    tt_camera_rig_sync(next->world);
    tt_diag_free(&diags);
    tt_diag_init(&viewer->reload.diags);
    free_run(viewer->run);
    viewer->run = next;
    free(viewer->active_style_path);
    viewer->active_style_path = dup_str(style_path);
    free(viewer->overrides_path);
    viewer->overrides_path = dup_str(next->scene.overrides_path);
    if (viewer->overrides_path != NULL) {
        viewer->overrides_stamp = tt_file_stamp(viewer->overrides_path);
        (void)read_hash(viewer->overrides_path, &viewer->overrides_hash);
    } else {
        memset(&viewer->overrides_stamp, 0, sizeof viewer->overrides_stamp);
        viewer->overrides_hash = 0u;
    }
    viewer->style = next_style;
    viewer->has_style = next_has_style;
    viewer->style_dirty = true;
    if (viewer->active_style_path != NULL) {
        viewer->style_stamp = tt_file_stamp(viewer->active_style_path);
        (void)read_hash(viewer->active_style_path, &viewer->style_hash);
    } else {
        memset(&viewer->style_stamp, 0, sizeof viewer->style_stamp);
        viewer->style_hash = 0u;
    }
    if (trigger != TT_VIEW_RELOAD_INITIAL) {
        if (viewer->renderer_ready) {
            tt_scene_renderer_clear_cache(&viewer->renderer);
        }
        if (viewer->shot_ready) {
            tt_scene_renderer_clear_cache(&viewer->shot_renderer);
        }
    }
    viewer->reload.ok = true;
    viewer->reload.loads += 1u;
    viewer->reload.entity_count = next->scene.entity_count;
    viewer->stepped = 0u;
    if (trigger != TT_VIEW_RELOAD_INITIAL) {
        restore_camera_after_reload(viewer);
        fprintf(stderr, "view: reloaded %s (%zu %s, frame 0)\n", path, next->scene.entity_count,
                next->scene.entity_count == 1u ? "entity" : "entities");
    }
    return true;
}

static void poll_file(TtViewer *viewer) {
    if (viewer->failed_style_path != NULL) {
        TtFileStamp fstamp = tt_file_stamp(viewer->failed_style_path);
        if (!tt_file_stamp_equal(&fstamp, &viewer->failed_style_stamp)) {
            (void)tt_viewer_reload(viewer, TT_VIEW_RELOAD_FILE);
            tt_viewer_update_title(viewer);
            return;
        }
    }
    TtFileStamp stamp = tt_file_stamp(viewer->options.scene_path);
    if (!tt_file_stamp_equal(&stamp, &viewer->stamp)) {
        uint64_t hash = 0u;
        if (stamp.exists && read_hash(viewer->options.scene_path, &hash) &&
            hash == viewer->content_hash) {
            viewer->stamp = stamp;
        } else {
            (void)tt_viewer_reload(viewer, TT_VIEW_RELOAD_FILE);
            tt_viewer_update_title(viewer);
            return;
        }
    }
    if (viewer->overrides_path != NULL) {
        TtFileStamp ostamp = tt_file_stamp(viewer->overrides_path);
        if (!tt_file_stamp_equal(&ostamp, &viewer->overrides_stamp)) {
            uint64_t ohash = 0u;
            if (ostamp.exists && read_hash(viewer->overrides_path, &ohash) &&
                ohash == viewer->overrides_hash) {
                viewer->overrides_stamp = ostamp;
            } else {
                viewer->overrides_stamp = ostamp;
                (void)tt_viewer_reload(viewer, TT_VIEW_RELOAD_FILE);
                tt_viewer_update_title(viewer);
                return;
            }
        }
    }
    if (viewer->active_style_path != NULL) {
        TtFileStamp sstamp = tt_file_stamp(viewer->active_style_path);
        if (!tt_file_stamp_equal(&sstamp, &viewer->style_stamp)) {
            uint64_t shash = 0u;
            if (sstamp.exists && read_hash(viewer->active_style_path, &shash) &&
                shash == viewer->style_hash) {
                viewer->style_stamp = sstamp;
                return;
            }
            viewer->style_stamp = sstamp;
            TtDiagnostics diags;
            tt_diag_init(&diags);
            TtStyle next_style;
            if (tt_style_load_file(viewer->active_style_path, &next_style, &diags)) {
                viewer->style = next_style;
                viewer->has_style = true;
                viewer->style_dirty = true;
                if (sstamp.exists) {
                    (void)read_hash(viewer->active_style_path, &viewer->style_hash);
                }
                fprintf(stderr, "view: reloaded style %s\n", viewer->active_style_path);
            } else {
                tt_diag_print_all_text(stderr, &diags);
                fprintf(stderr, "view: %s has %zu %s; keeping last good style\n",
                        viewer->active_style_path, diags.error_count,
                        diags.error_count == 1u ? "error" : "errors");
            }
            tt_diag_free(&diags);
        }
    }
}

static const char *base_name(const char *path) {
    const char *base = path;
    for (const char *p = path; *p != '\0'; ++p) {
        if (*p == '/' || *p == '\\') {
            base = p + 1;
        }
    }
    return base;
}

void tt_viewer_update_title(TtViewer *viewer) {
    if (viewer->app.window == NULL) {
        return;
    }
    char title[VIEW_TITLE_CAPACITY];
    const char *scene = base_name(viewer->options.scene_path);
    unsigned long long frame =
        viewer->run != NULL ? (unsigned long long)tt_sim_frame(&viewer->run->sim) : 0ull;
    int used;
    if (viewer->camera_mode == TT_VIEW_CAMERA_ENTITY) {
        used = snprintf(title, sizeof title, "tattie view - %s - camera '%s' - frame %llu", scene,
                        viewer->camera_name, frame);
    } else {
        used = snprintf(title, sizeof title, "tattie view - %s - orbit camera - frame %llu",
                        scene, frame);
    }
    size_t at = used > 0 && (size_t)used < sizeof title ? (size_t)used : strlen(title);
    if (viewer->paused && at < sizeof title) {
        int n = snprintf(title + at, sizeof title - at, " - paused");
        at = n > 0 && at + (size_t)n < sizeof title ? at + (size_t)n : strlen(title);
    }
    if (viewer->fps > 0.0 && at < sizeof title) {
        int n = snprintf(title + at, sizeof title - at, " - %.0f fps", viewer->fps);
        at = n > 0 && at + (size_t)n < sizeof title ? at + (size_t)n : strlen(title);
    }
    if (!viewer->reload.ok && at < sizeof title) {
        size_t errors = viewer->reload.diags.error_count;
        snprintf(title + at, sizeof title - at,
                 " - ERROR: %zu %s in %s, showing the last good scene", errors,
                 errors == 1u ? "error" : "errors", scene);
    }
    SDL_SetWindowTitle(viewer->app.window, title);
}

char *tt_viewer_default_shot_path(const TtViewer *viewer) {
    const char *base = base_name(viewer->options.scene_path);
    size_t stem_len = strlen(base);
    if (tt_path_has_extension(base, ".jsonc") || tt_path_has_extension(base, ".json")) {
        stem_len = (size_t)(strrchr(base, '.') - base);
    }
    char name[160];
    if (stem_len == 0u || stem_len > 100u) {
        snprintf(name, sizeof name, "%s/view.png", TT_VIEW_SHOTS_DIR);
    } else {
        snprintf(name, sizeof name, "%s/%.*s-view.png", TT_VIEW_SHOTS_DIR, (int)stem_len, base);
    }
    for (char *p = name + sizeof TT_VIEW_SHOTS_DIR; *p != '\0'; ++p) {
        unsigned char c = (unsigned char)*p;
        bool keep = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                    c == '-' || c == '_' || c == '.';
        if (!keep) {
            *p = '_';
        }
    }
    char *root = tt_agent_find_root(".");
    char *path = root != NULL ? tt_agent_join(root, name) : tt_platform_absolute_path(name);
    free(root);
    return path;
}

static bool ensure_parent_dir(const char *path, char *err, size_t err_size) {
    const char *slash = NULL;
    for (const char *p = path; *p != '\0'; ++p) {
        if (*p == '/' || *p == '\\') {
            slash = p;
        }
    }
    if (slash == NULL || slash == path) {
        return true;
    }
    size_t len = (size_t)(slash - path);
    char *dir = malloc(len + 1u);
    if (dir == NULL) {
        snprintf(err, err_size, "out of memory");
        return false;
    }
    memcpy(dir, path, len);
    dir[len] = '\0';
    bool ok = tt_platform_make_dirs(dir, err, err_size);
    free(dir);
    return ok;
}

#if !defined(TATTIE_PLATFORM_WEB)
bool tt_viewer_screenshot(TtViewer *viewer, const char *path, uint32_t *width, uint32_t *height,
                          char *err, size_t err_size) {
    if (!viewer->app.renderer_ready || viewer->run == NULL) {
        snprintf(err, err_size, "the viewer is not rendering yet; try again in a moment");
        return false;
    }
    uint32_t w = viewer->app.surface.surface.width;
    uint32_t h = viewer->app.surface.surface.height;
    if (w == 0u || h == 0u) {
        snprintf(err, err_size, "the viewer window has zero size (is it minimised?)");
        return false;
    }
    if (!viewer->shot_ready) {
        if (!tt_scene_renderer_init(&viewer->shot_renderer, viewer->app.gpu.device,
                                    viewer->app.gpu.queue, TT_OFFSCREEN_FORMAT, err, err_size)) {
            return false;
        }
        viewer->shot_ready = true;
    }
    sync_renderer_style(viewer, &viewer->shot_renderer);
    TtTransform eye;
    TtCamera lens;
    tt_viewer_eye(viewer, &eye, &lens);
    TtImage image;
    if (!tt_offscreen_render_eye(&viewer->app.gpu, &viewer->shot_renderer, viewer->run->world,
                                 &eye, &lens, w, h, &image, err, err_size)) {
        return false;
    }
    char reason[256];
    bool ok = ensure_parent_dir(path, reason, sizeof reason);
    if (!ok) {
        snprintf(err, err_size, "cannot create the directory for '%s': %s", path, reason);
    } else if (!tt_png_write_rgb(path, image.rgba, image.width, image.height, reason,
                                 sizeof reason)) {
        snprintf(err, err_size, "cannot write '%s': %s", path, reason);
        ok = false;
    }
    tt_image_free(&image);
    *width = w;
    *height = h;
    return ok;
}
#else
bool tt_viewer_screenshot(TtViewer *viewer, const char *path, uint32_t *width, uint32_t *height,
                          char *err, size_t err_size) {
    (void)viewer;
    (void)path;
    (void)ensure_parent_dir;
    *width = 0u;
    *height = 0u;
    snprintf(err, err_size, "screenshots are not available in web builds");
    return false;
}
#endif

static void step_once(TtViewer *viewer) {
    viewer->paused = true;
    tt_sim_step(&viewer->run->sim);
    viewer->stepped += 1u;
    tt_viewer_update_title(viewer);
}

static TtOrbitCamera *active_orbit_comp(TtViewer *viewer) {
    TtWorld *world = world_of(viewer);
    if (viewer->camera_mode != TT_VIEW_CAMERA_ENTITY || world == NULL ||
        !tt_entity_is_alive(world, viewer->camera_entity)) {
        return NULL;
    }
    TtComponentId orbit_id = tt_component_find(world, TT_ORBIT_CAMERA_COMPONENT);
    if (orbit_id == TT_COMPONENT_INVALID) {
        return NULL;
    }
    return tt_component_get(world, viewer->camera_entity, orbit_id);
}

static void adjust_orbit(TtViewer *viewer, float dyaw, float dpitch, float zoom_steps) {
    TtOrbitCamera *orbit = active_orbit_comp(viewer);
    if (orbit != NULL) {
        orbit->yaw += dyaw;
        float lo_p = orbit->min_pitch;
        float hi_p = orbit->max_pitch;
        if (lo_p > hi_p) {
            lo_p = -VIEW_MAX_PITCH;
            hi_p = VIEW_MAX_PITCH;
        }
        orbit->pitch = clampf(orbit->pitch + dpitch, lo_p, hi_p);
        if (zoom_steps != 0.0f) {
            float lo_d = orbit->min_distance > 0.0f ? orbit->min_distance : VIEW_MIN_DISTANCE;
            float hi_d = orbit->max_distance > lo_d ? orbit->max_distance : VIEW_MAX_DISTANCE;
            orbit->distance = clampf(orbit->distance * powf(VIEW_ZOOM_STEP, zoom_steps), lo_d, hi_d);
        }
        tt_camera_rig_sync(world_of(viewer));
        return;
    }
    ensure_orbit(viewer);
    viewer->orbit_yaw += dyaw;
    viewer->orbit_pitch = clampf(viewer->orbit_pitch + dpitch, -VIEW_MAX_PITCH, VIEW_MAX_PITCH);
    if (zoom_steps != 0.0f) {
        viewer->orbit_distance = clampf(viewer->orbit_distance * powf(VIEW_ZOOM_STEP, zoom_steps),
                                        VIEW_MIN_DISTANCE, VIEW_MAX_DISTANCE);
    }
}

static void cycle_camera(TtViewer *viewer) {
    TtWorld *world = world_of(viewer);
    if (world == NULL || viewer->run == NULL) {
        return;
    }
    TtComponentId cam_id = tt_component_find(world, TT_CAMERA_COMPONENT);
    if (cam_id == TT_COMPONENT_INVALID) {
        return;
    }
    const TtScene *scene = &viewer->run->scene;
    size_t start = 0u;
    if (viewer->camera_mode == TT_VIEW_CAMERA_ENTITY) {
        for (size_t i = 0; i < scene->entity_count; ++i) {
            if (scene->entities[i] == viewer->camera_entity) {
                start = i + 1u;
                break;
            }
        }
    }
    for (size_t k = 0; k < scene->entity_count; ++k) {
        size_t idx = (start + k) % scene->entity_count;
        TtEntity e = scene->entities[idx];
        if (tt_entity_is_alive(world, e) && tt_component_has(world, e, cam_id)) {
            const char *name = tt_scene_entity_name(world, e);
            snprintf(viewer->camera_name, sizeof viewer->camera_name, "%s",
                     name != NULL ? name : "");
            viewer->camera_entity = e;
            viewer->camera_mode = TT_VIEW_CAMERA_ENTITY;
            tt_viewer_update_title(viewer);
            return;
        }
    }
}

static void on_event(TtApp *app, void *user, const SDL_Event *event) {
    (void)app;
    TtViewer *viewer = user;
    if (viewer->run == NULL) {
        return;
    }
    switch (event->type) {
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (event->button.button == SDL_BUTTON_LEFT) {
            if ((SDL_GetModState() & SDL_KMOD_SHIFT) != 0) {
                ensure_orbit(viewer);
                viewer->pan_drag = true;
            } else {
                if (active_orbit_comp(viewer) == NULL) {
                    ensure_orbit(viewer);
                }
                viewer->orbit_drag = true;
            }
        } else if (event->button.button == SDL_BUTTON_RIGHT ||
                   event->button.button == SDL_BUTTON_MIDDLE) {
            ensure_orbit(viewer);
            viewer->pan_drag = true;
        }
        break;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (event->button.button == SDL_BUTTON_LEFT) {
            viewer->orbit_drag = false;
            viewer->pan_drag = false;
        } else {
            viewer->pan_drag = false;
        }
        break;
    case SDL_EVENT_MOUSE_MOTION:
        if (viewer->orbit_drag) {
            adjust_orbit(viewer, -event->motion.xrel * VIEW_ORBIT_SPEED,
                         event->motion.yrel * VIEW_ORBIT_SPEED, 0.0f);
        } else if (viewer->pan_drag && viewer->camera_mode == TT_VIEW_CAMERA_ORBIT) {
            TtTransform eye;
            orbit_eye(viewer, &eye);
            const float unit_x[3] = {1.0f, 0.0f, 0.0f};
            const float unit_y[3] = {0.0f, 1.0f, 0.0f};
            float right[3];
            float up[3];
            rotate_vector(eye.rotation_xyzw, unit_x, right);
            rotate_vector(eye.rotation_xyzw, unit_y, up);
            float scale = viewer->orbit_distance * VIEW_PAN_SPEED;
            for (int i = 0; i < 3; ++i) {
                viewer->orbit_pivot[i] +=
                    (-right[i] * event->motion.xrel + up[i] * event->motion.yrel) * scale;
            }
        }
        break;
    case SDL_EVENT_MOUSE_WHEEL:
        if (event->wheel.y != 0.0f) {
            float steps = event->wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -event->wheel.y
                                                                            : event->wheel.y;
            adjust_orbit(viewer, 0.0f, 0.0f, steps);
        }
        break;
    case SDL_EVENT_KEY_DOWN:
        if (event->key.key == SDLK_SPACE && !event->key.repeat) {
            viewer->paused = !viewer->paused;
            tt_viewer_update_title(viewer);
        } else if (event->key.key == SDLK_R && !event->key.repeat) {
            tt_viewer_reset_camera(viewer);
            tt_viewer_update_title(viewer);
        } else if (event->key.key == SDLK_C && !event->key.repeat) {
            cycle_camera(viewer);
        } else if (event->key.key == SDLK_LEFT) {
            adjust_orbit(viewer, VIEW_KEY_ORBIT_STEP, 0.0f, 0.0f);
        } else if (event->key.key == SDLK_RIGHT) {
            adjust_orbit(viewer, -VIEW_KEY_ORBIT_STEP, 0.0f, 0.0f);
        } else if (event->key.key == SDLK_UP) {
            adjust_orbit(viewer, 0.0f, VIEW_KEY_ORBIT_STEP, 0.0f);
        } else if (event->key.key == SDLK_DOWN) {
            adjust_orbit(viewer, 0.0f, -VIEW_KEY_ORBIT_STEP, 0.0f);
        } else if (event->key.key == SDLK_EQUALS || event->key.key == SDLK_KP_PLUS) {
            adjust_orbit(viewer, 0.0f, 0.0f, 1.0f);
        } else if (event->key.key == SDLK_MINUS || event->key.key == SDLK_KP_MINUS) {
            adjust_orbit(viewer, 0.0f, 0.0f, -1.0f);
        } else if (event->key.key == SDLK_PERIOD) {
            step_once(viewer);
        } else if (event->key.key == SDLK_F5 && !event->key.repeat &&
                   viewer->options.watch) {
            (void)tt_viewer_reload(viewer, TT_VIEW_RELOAD_CTL);
            tt_viewer_update_title(viewer);
        }
        break;
    default:
        break;
    }
}

static bool on_ready(TtApp *app, void *user, char *err, size_t err_size) {
    TtViewer *viewer = user;
    if (!tt_scene_renderer_init(&viewer->renderer, app->gpu.device, app->gpu.queue,
                                app->surface.surface.format, err, err_size)) {
        return false;
    }
    viewer->renderer_ready = true;
    tt_scene_renderer_set_skip_failed_meshes(&viewer->renderer, true);
    sync_renderer_style(viewer, &viewer->renderer);
    viewer->style_dirty = false;
    tt_viewer_update_title(viewer);
    return true;
}

static void publish_fps(const TtViewer *viewer) {
#if defined(TATTIE_PLATFORM_WEB)
    char script[256];
    double ms = viewer->fps > 0.0 ? 1000.0 / viewer->fps : 0.0;
    snprintf(script, sizeof script,
             "var e=document.getElementById('fps');if(e){e.textContent='%.0f fps  %.1f ms';"
             "e.style.display='block';}",
             viewer->fps, ms);
    emscripten_run_script(script);
#else
    (void)viewer;
#endif
}

static void on_update(TtApp *app, void *user, double seconds) {
    (void)app;
    TtViewer *viewer = user;
    if (!viewer->paused) {
        (void)tt_sim_advance(&viewer->run->sim, seconds);
    }
    if (viewer->options.watch) {
        viewer->poll_timer += seconds;
        if (viewer->poll_timer >= VIEW_POLL_SECONDS) {
            viewer->poll_timer = 0.0;
            poll_file(viewer);
        }
    }
    if (viewer->listening) {
        tt_viewer_ctl_poll(viewer, seconds);
    }
    viewer->fps_timer += seconds;
    if (viewer->fps_timer >= VIEW_FPS_SECONDS) {
        viewer->fps = (double)viewer->fps_frames / viewer->fps_timer;
        viewer->fps_timer = 0.0;
        viewer->fps_frames = 0u;
        publish_fps(viewer);
    }
    viewer->title_timer += seconds;
    if (viewer->title_timer >= VIEW_TITLE_SECONDS) {
        viewer->title_timer = 0.0;
        tt_viewer_update_title(viewer);
    }
}

static bool on_render(TtApp *app, void *user, WGPUCommandEncoder encoder, WGPUTextureView target,
                      uint32_t width, uint32_t height, char *err, size_t err_size) {
    (void)app;
    TtViewer *viewer = user;
    if (viewer->style_dirty) {
        sync_renderer_style(viewer, &viewer->renderer);
        viewer->style_dirty = false;
    }
    TtTransform eye;
    TtCamera lens;
    tt_viewer_eye(viewer, &eye, &lens);
    if (!tt_scene_renderer_encode_eye(&viewer->renderer, encoder, target, width, height,
                                      viewer->run->world, &eye, &lens, err, err_size)) {
        return false;
    }
    viewer->rendered += 1u;
    viewer->fps_frames += 1u;
    return true;
}

static void cleanup(TtViewer *viewer) {
    tt_viewer_ctl_close(viewer);
    if (viewer->shot_ready) {
        tt_scene_renderer_release(&viewer->shot_renderer);
        viewer->shot_ready = false;
    }
    if (viewer->renderer_ready) {
        tt_scene_renderer_release(&viewer->renderer);
        viewer->renderer_ready = false;
    }
    free_run(viewer->run);
    viewer->run = NULL;
    tt_diag_free(&viewer->reload.diags);
    free(viewer->style_override);
    viewer->style_override = NULL;
    free(viewer->active_style_path);
    viewer->active_style_path = NULL;
    free(viewer->overrides_path);
    viewer->overrides_path = NULL;
    free(viewer->failed_style_path);
    viewer->failed_style_path = NULL;
    free(viewer->socket_path);
    viewer->socket_path = NULL;
}

static void on_release(TtApp *app, void *user) {
    (void)app;
    cleanup(user);
}

static int on_finish(TtApp *app, void *user) {
    TtViewer *viewer = user;
    bool json_mode = viewer->options.json_mode;
    if (app->failed) {
        tt_cli_error(json_mode, "view", "%s", app->error);
        return TT_EXIT_FAILURE;
    }
    unsigned long long frame =
        viewer->run != NULL ? (unsigned long long)tt_sim_frame(&viewer->run->sim) : 0ull;
    unsigned long long reloads =
        viewer->reload.loads > 0u ? (unsigned long long)(viewer->reload.loads - 1u) : 0ull;
    if (json_mode) {
        fputs("{\"ok\":true,\"command\":\"view\",\"scene\":", stdout);
        tt_json_write_string(stdout, viewer->options.scene_path);
        fputs(",\"camera\":", stdout);
        tt_json_write_string(stdout, tt_viewer_camera_label(viewer));
        printf(",\"rendered_frames\":%llu,\"sim_frame\":%llu,\"reloads\":%llu,"
               "\"reload_failures\":%llu,\"scene_ok\":%s}\n",
               (unsigned long long)viewer->rendered, frame, reloads,
               (unsigned long long)viewer->reload.failures, viewer->reload.ok ? "true" : "false");
    } else {
        printf("tattie: view rendered %llu frame%s of %s (sim frame %llu, %llu reload%s)\n",
               (unsigned long long)viewer->rendered, viewer->rendered == 1u ? "" : "s",
               viewer->options.scene_path, frame, reloads, reloads == 1u ? "" : "s");
    }
    return TT_EXIT_OK;
}

static int report_scene_errors(const TtViewer *viewer) {
    const TtDiagnostics *diags = &viewer->reload.diags;
    if (viewer->options.json_mode) {
        fputs("{\"ok\":false,\"command\":\"view\",\"scene\":", stdout);
        tt_json_write_string(stdout, viewer->options.scene_path);
        fputs(",\"diagnostics\":", stdout);
        tt_diag_write_json_array(stdout, diags);
        fputs("}\n", stdout);
    } else {
        tt_diag_print_all_text(stderr, diags);
        fprintf(stderr, "tattie: error: %s has %zu %s\n", viewer->options.scene_path,
                diags->error_count, diags->error_count == 1u ? "error" : "errors");
    }
    return TT_EXIT_FAILURE;
}

static int report_camera_error(TtViewer *viewer) {
    TtDiagnostics diags;
    tt_diag_init(&diags);
    char message[768];
    (void)tt_viewer_use_entity_camera(viewer, viewer->options.camera, message, sizeof message);
    tt_diag_add(&diags, TT_SEVERITY_ERROR, viewer->options.scene_path, 1u, 1u, "%s", message);
    tt_diag_free(&viewer->reload.diags);
    viewer->reload.diags = diags;
    return report_scene_errors(viewer);
}

static bool start_ctl(TtViewer *viewer) {
    if (viewer->options.socket_path == NULL) {
        return true;
    }
    char err[1024];
    viewer->socket_path = malloc(strlen(viewer->options.socket_path) + 1u);
    if (viewer->socket_path == NULL) {
        tt_cli_error(viewer->options.json_mode, "view", "out of memory");
        return false;
    }
    memcpy(viewer->socket_path, viewer->options.socket_path,
           strlen(viewer->options.socket_path) + 1u);
    if (!ensure_parent_dir(viewer->socket_path, err, sizeof err)) {
        tt_cli_error(viewer->options.json_mode, "view",
                     "cannot create the directory for the socket '%s': %s", viewer->socket_path,
                     err);
        return false;
    }
    TtIpcListen state = tt_ipc_listen(&viewer->server, viewer->socket_path, err, sizeof err);
    if (state == TT_IPC_IN_USE) {
        tt_cli_error(viewer->options.json_mode, "view",
                     "a viewer is already running for this project (socket %s); use 'tattie ctl "
                     "status' to inspect it, 'tattie ctl quit' to close it, or pass --no-ctl or "
                     "--socket <path> to run a second one",
                     viewer->socket_path);
        return false;
    }
    if (state != TT_IPC_LISTENING) {
        tt_cli_error(viewer->options.json_mode, "view", "%s", err);
        return false;
    }
    if (viewer->server.removed_stale) {
        fprintf(stderr, "view: removed a stale socket left by an earlier viewer: %s\n",
                viewer->socket_path);
    }
    viewer->listening = true;
    return true;
}

int tt_viewer_run(TtViewer *viewer, const TtViewOptions *options) {
    memset(viewer, 0, sizeof *viewer);
    viewer->options = *options;
    viewer->server.listener = TT_IPC_INVALID;
    for (size_t i = 0; i < TT_VIEW_MAX_CLIENTS; ++i) {
        viewer->clients[i].sock = TT_IPC_INVALID;
    }
    tt_diag_init(&viewer->reload.diags);
    if (!tt_viewer_reload(viewer, TT_VIEW_RELOAD_INITIAL)) {
        int rc = report_scene_errors(viewer);
        cleanup(viewer);
        return rc;
    }
    if (options->camera != NULL) {
        char err[16];
        if (!tt_viewer_use_entity_camera(viewer, options->camera, err, sizeof err)) {
            int rc = report_camera_error(viewer);
            cleanup(viewer);
            return rc;
        }
    } else {
        tt_viewer_reset_camera(viewer);
    }
    if (!start_ctl(viewer)) {
        cleanup(viewer);
        return TT_EXIT_FAILURE;
    }
    TtAppConfig config = {
        .title = "tattie view",
        .width = options->width,
        .height = options->height,
        .max_frames = options->max_frames,
        .raise = true,
        .on_ready = on_ready,
        .on_event = on_event,
        .on_update = on_update,
        .on_render = on_render,
        .on_release = on_release,
        .on_finish = on_finish,
        .user = viewer,
    };
    if (!tt_app_start(&viewer->app, &config)) {
        return tt_app_finish(&viewer->app);
    }
    tt_viewer_update_title(viewer);
    return tt_app_run(&viewer->app);
}

static void append_escaped(TtStrBuf *out, const char *text) {
    tt_sb_append_json_string(out, text != NULL ? text : "");
}

void tt_view_append_rounded(TtStrBuf *out, double value) {
    char text[TT_NUMBER_TEXT_CAPACITY];
    tt_format_rounded(text, sizeof text, value, 1e-5);
    tt_sb_append(out, text);
}

void tt_view_append_vec3(TtStrBuf *out, const float v[3]) {
    tt_sb_append(out, "[");
    for (int i = 0; i < 3; ++i) {
        if (i > 0) {
            tt_sb_append(out, ",");
        }
        tt_view_append_rounded(out, (double)v[i]);
    }
    tt_sb_append(out, "]");
}

void tt_view_append_diags(TtStrBuf *out, const TtDiagnostics *diags) {
    tt_sb_append(out, "[");
    for (size_t i = 0; i < diags->count; ++i) {
        const TtDiagnostic *diag = &diags->items[i];
        if (i > 0u) {
            tt_sb_append(out, ",");
        }
        tt_sb_append(out, "{\"file\":");
        append_escaped(out, diag->file);
        tt_sb_appendf(out, ",\"line\":%u,\"col\":%u,\"severity\":", (unsigned int)diag->line,
                      (unsigned int)diag->col);
        append_escaped(out, tt_severity_name(diag->severity));
        tt_sb_append(out, ",\"message\":");
        append_escaped(out, diag->message);
        tt_sb_append(out, ",\"hint\":");
        if (diag->hint != NULL) {
            append_escaped(out, diag->hint);
        } else {
            tt_sb_append(out, "null");
        }
        tt_sb_append(out, "}");
    }
    tt_sb_append(out, "]");
}
