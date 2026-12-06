#if defined(TATTIE_PLATFORM_WEB)

#include <stdbool.h>
#include <stddef.h>

#include "headless.h"
#include "sim.h"
#include "viewer.h"

static TtViewer web_viewer;

int main(void) {
    TtViewOptions options = {
        .scene_path = "scenes/demo.jsonc",
        .camera = NULL,
        .style_path = NULL,
        .seed = TT_HEADLESS_DEFAULT_SEED,
        .hz = TT_SIM_DEFAULT_TICKS_PER_SECOND,
        .width = 960,
        .height = 540,
        .max_frames = 0u,
        .socket_path = NULL,
        .watch = false,
        .json_mode = false,
    };
    return tt_viewer_run(&web_viewer, &options);
}

#else

#include "cli.h"

int main(int argc, char **argv) {
    return tattie_cli_run(argc, argv);
}

#endif
