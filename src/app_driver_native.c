#include "app.h"

int tt_app_run(TtApp *app) {
    while (!tt_app_done(app)) {
        tt_app_frame(app);
        if (!tt_app_done(app) && !tt_app_rendering(app)) {
            SDL_Delay(1);
        }
    }
    return tt_app_finish(app);
}
