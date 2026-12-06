#include "cli.h"

#if defined(TATTIE_PLATFORM_WEB)

#include <stddef.h>

int main(void) {
    static char program[] = "tattie";
    static char command[] = "view";
    static char scene[] = "scenes/demo.jsonc";
    char *argv[] = {program, command, scene, NULL};
    return tattie_cli_run(3, argv);
}

#else

int main(int argc, char **argv) {
    return tattie_cli_run(argc, argv);
}

#endif
