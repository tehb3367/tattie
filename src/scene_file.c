#include "scene.h"

#include <stdlib.h>

#include "fs.h"

bool tt_scene_load_file(TtWorld *world, const char *path, TtScene *scene, TtDiagnostics *diags) {
    if (scene != NULL) {
        tt_scene_init(scene);
    }
    char *data = NULL;
    size_t len = 0;
    char reason[256];
    if (!tt_fs_read_file(path, &data, &len, reason, sizeof reason)) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, path, 0u, 0u, "cannot read file: %s", reason);
        return false;
    }
    bool ok = tt_scene_load_buffer(world, path, data, len, scene, diags);
    free(data);
    return ok;
}
