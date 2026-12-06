#ifndef TATTIE_PLATFORM_H
#define TATTIE_PLATFORM_H

#include <stdbool.h>
#include <stddef.h>

#if defined(_WIN32)
#define TT_EXE_SUFFIX ".exe"
#else
#define TT_EXE_SUFFIX ""
#endif

#define TT_PROC_SPAWN_FAILED (-1)

typedef struct TtProcResult {
    int exit_code;
    char *out;
    size_t out_len;
} TtProcResult;

bool tt_platform_read_stdin(char **out_data, size_t *out_len);
bool tt_platform_write_file(const char *path, const char *data, size_t len, char *err,
                            size_t err_size);
bool tt_platform_make_dirs(const char *path, char *err, size_t err_size);
bool tt_platform_chdir(const char *path);
char *tt_platform_absolute_path(const char *path);
char *tt_platform_current_dir(void);
char *tt_platform_newest_file(const char *dir, const char *extension);

bool tt_platform_run(const char *const *argv, const char *cwd, const char *stderr_path,
                     TtProcResult *result);
void tt_proc_result_free(TtProcResult *result);

#endif
