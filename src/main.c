#if defined(TATTIE_PLATFORM_WEB)

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "headless.h"
#include "sim.h"
#include "viewer.h"

static TtViewer web_viewer;

int main(int argc, char **argv) {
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
    for (int i = 1; i + 1 < argc; i += 2) {
        const char *value = argv[i + 1];
        if (value[0] == '\0') {
            continue;
        }
        if (strcmp(argv[i], "--scene") == 0) {
            options.scene_path = value;
        } else if (strcmp(argv[i], "--style") == 0) {
            options.style_path = value;
        } else if (strcmp(argv[i], "--cam") == 0) {
            options.camera = value;
        } else {
            fprintf(stderr, "tattie: unknown page option '%s'\n", argv[i]);
        }
    }
    return tt_viewer_run(&web_viewer, &options);
}

#else

#include "cli.h"

int main(int argc, char **argv) {
    return tattie_cli_run(argc, argv);
}

#endif
