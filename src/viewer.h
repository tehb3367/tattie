#ifndef TATTIE_VIEWER_H
#define TATTIE_VIEWER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "app.h"
#include "components.h"
#include "diag.h"
#include "file_stamp.h"
#include "headless.h"
#include "ipc.h"
#include "render_scene.h"
#include "strbuf.h"
#include "style.h"

#define TT_VIEW_MAX_CLIENTS 8u
#define TT_VIEW_REQUEST_CAPACITY 65536u
#define TT_VIEW_SOCKET_RELATIVE "build/view.sock"
#define TT_VIEW_SHOTS_DIR "build/shots"
#define TT_VIEW_SPAWN_FILE "<spawn>"
#define TT_VIEW_MAX_STEP 100000u

typedef enum TtViewCameraMode {
    TT_VIEW_CAMERA_ENTITY,
    TT_VIEW_CAMERA_ORBIT
} TtViewCameraMode;

typedef enum TtViewReloadTrigger {
    TT_VIEW_RELOAD_INITIAL,
    TT_VIEW_RELOAD_FILE,
    TT_VIEW_RELOAD_CTL
} TtViewReloadTrigger;

typedef struct TtViewOptions {
    const char *scene_path;
    const char *camera;
    const char *style_path;
    uint64_t seed;
    uint32_t hz;
    int width;
    int height;
    uint64_t max_frames;
    const char *socket_path;
    bool watch;
    bool json_mode;
} TtViewOptions;

typedef struct TtViewClient {
    TtIpcSocket sock;
    size_t len;
    double idle_seconds;
    char *buffer;
} TtViewClient;

typedef struct TtViewReload {
    bool ok;
    TtViewReloadTrigger trigger;
    uint64_t loads;
    uint64_t failures;
    size_t entity_count;
    TtDiagnostics diags;
} TtViewReload;

typedef struct TtViewer {
    TtViewOptions options;
    TtApp app;
    TtHeadless *run;
    TtSceneRenderer renderer;
    bool renderer_ready;
    TtSceneRenderer shot_renderer;
    bool shot_ready;
    TtViewCameraMode camera_mode;
    char camera_name[TT_NAME_CAPACITY];
    TtEntity camera_entity;
    TtCamera orbit_lens;
    float orbit_pivot[3];
    float orbit_yaw;
    float orbit_pitch;
    float orbit_distance;
    bool orbit_drag;
    bool pan_drag;
    bool paused;
    TtFileStamp stamp;
    uint64_t content_hash;
    char *overrides_path;
    TtFileStamp overrides_stamp;
    uint64_t overrides_hash;
    char *style_override;
    bool style_cleared;
    char *active_style_path;
    char *failed_style_path;
    TtFileStamp failed_style_stamp;
    bool has_style;
    TtStyle style;
    bool style_dirty;
    TtFileStamp style_stamp;
    uint64_t style_hash;
    double poll_timer;
    TtViewReload reload;
    double title_timer;
    double fps;
    double fps_timer;
    uint64_t fps_frames;
    uint64_t rendered;
    uint64_t stepped;
    char *socket_path;
    TtIpcServer server;
    bool listening;
    TtViewClient clients[TT_VIEW_MAX_CLIENTS];
    int exit_code;
} TtViewer;

int tt_viewer_run(TtViewer *viewer, const TtViewOptions *options);

char *tt_view_default_socket(char *err, size_t err_size);

void tt_viewer_eye(TtViewer *viewer, TtTransform *eye, TtCamera *lens);
const char *tt_viewer_camera_label(const TtViewer *viewer);
bool tt_viewer_reload(TtViewer *viewer, TtViewReloadTrigger trigger);
bool tt_viewer_set_style(TtViewer *viewer, const char *path, TtDiagnostics *diags);
bool tt_viewer_use_entity_camera(TtViewer *viewer, const char *name, char *err, size_t err_size);
void tt_viewer_use_look_at(TtViewer *viewer, const float position[3], const float target[3]);
void tt_viewer_reset_camera(TtViewer *viewer);
bool tt_viewer_screenshot(TtViewer *viewer, const char *path, uint32_t *width, uint32_t *height,
                          char *err, size_t err_size);
char *tt_viewer_default_shot_path(const TtViewer *viewer);
void tt_viewer_update_title(TtViewer *viewer);

void tt_viewer_ctl_poll(TtViewer *viewer, double seconds);
void tt_viewer_ctl_close(TtViewer *viewer);

void tt_view_append_diags(TtStrBuf *out, const TtDiagnostics *diags);
void tt_view_append_rounded(TtStrBuf *out, double value);
void tt_view_append_vec3(TtStrBuf *out, const float v[3]);

#endif
