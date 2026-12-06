#ifndef TATTIE_CLI_UTIL_H
#define TATTIE_CLI_UTIL_H

#include <stdbool.h>

#include "diag.h"

#define TT_EXIT_OK 0
#define TT_EXIT_FAILURE 1
#define TT_EXIT_USAGE 2

void tt_cli_error(bool json_mode, const char *command, const char *fmt, ...) TT_PRINTF(3, 4);
int tt_cli_usage_error(bool json_mode, const char *command, const char *fmt, ...) TT_PRINTF(3, 4);
bool tt_cli_is_json_flag(const char *arg);
int tt_cli_reject_extra_args(int argc, char **argv, const char *command, bool json_mode);

int tt_cmd_build(int argc, char **argv, bool json_mode);
int tt_cmd_check(int argc, char **argv, bool json_mode);
int tt_cmd_inspect(int argc, char **argv, bool json_mode);
int tt_cmd_run(int argc, char **argv, bool json_mode);
int tt_cmd_test(int argc, char **argv, bool json_mode);
int tt_cmd_agent(int argc, char **argv, bool json_mode);
int tt_cmd_gpu_info(int argc, char **argv, bool json_mode);
int tt_cmd_triangle(int argc, char **argv, bool json_mode);
int tt_cmd_shot(int argc, char **argv, bool json_mode);
int tt_cmd_serve(int argc, char **argv, bool json_mode);
int tt_cmd_view(int argc, char **argv, bool json_mode);
int tt_cmd_ctl(int argc, char **argv, bool json_mode);
int tt_cmd_world(int argc, char **argv, bool json_mode);

#endif
