#include "app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <emscripten/emscripten.h>

#include "agent.h"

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

char *tt_agent_join(const char *root, const char *relative) {
    size_t total = strlen(root) + 1u + strlen(relative) + 1u;
    char *path = malloc(total);
    if (path != NULL) {
        snprintf(path, total, "%s/%s", root, relative);
    }
    return path;
}

char *tt_agent_find_root(const char *start) {
    (void)start;
    return NULL;
}

static void web_frame(void *arg) {
    TtApp *app = arg;
    tt_app_frame(app);
    if (tt_app_done(app)) {
        emscripten_cancel_main_loop();
        tt_app_finish(app);
    }
}

int tt_app_run(TtApp *app) {
    emscripten_set_main_loop_arg(web_frame, app, 0, false);
    return 0;
}
