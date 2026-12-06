#include "cli_util.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "json_out.h"

#define TT_CLI_MESSAGE_CAPACITY 1024u

static void print_error_message(bool json_mode, const char *command, const char *message) {
    if (json_mode) {
        fputs("{\"ok\":false,", stdout);
        if (command != NULL) {
            fputs("\"command\":", stdout);
            tt_json_write_string(stdout, command);
            fputc(',', stdout);
        }
        fputs("\"error\":", stdout);
        tt_json_write_string(stdout, message);
        fputs("}\n", stdout);
    } else {
        fprintf(stderr, "tattie: error: %s\n", message);
    }
}

void tt_cli_error(bool json_mode, const char *command, const char *fmt, ...) {
    char message[TT_CLI_MESSAGE_CAPACITY];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(message, sizeof message, fmt, ap);
    va_end(ap);
    print_error_message(json_mode, command, message);
}

int tt_cli_usage_error(bool json_mode, const char *command, const char *fmt, ...) {
    char message[TT_CLI_MESSAGE_CAPACITY];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(message, sizeof message, fmt, ap);
    va_end(ap);
    print_error_message(json_mode, command, message);
    return TT_EXIT_USAGE;
}

bool tt_cli_is_json_flag(const char *arg) {
    return strcmp(arg, "--json") == 0;
}

int tt_cli_reject_extra_args(int argc, char **argv, const char *command, bool json_mode) {
    for (int i = 0; i < argc; ++i) {
        if (tt_cli_is_json_flag(argv[i])) {
            continue;
        }
        return tt_cli_usage_error(json_mode, command, "unexpected argument for %s: '%s'", command,
                                  argv[i]);
    }
    return TT_EXIT_OK;
}
