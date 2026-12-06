#include "app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <emscripten/emscripten.h>

#include "agent.h"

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
