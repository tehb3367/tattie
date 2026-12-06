#ifndef TATTIE_FS_H
#define TATTIE_FS_H

#include <stdbool.h>
#include <stddef.h>

#include "diag.h"

typedef enum TtPathKind {
    TT_PATH_MISSING,
    TT_PATH_FILE,
    TT_PATH_DIRECTORY,
    TT_PATH_OTHER
} TtPathKind;

typedef struct TtPathList {
    char **items;
    size_t count;
    size_t capacity;
} TtPathList;

bool tt_fs_read_file(const char *path, char **out_data, size_t *out_len, char *err,
                     size_t err_size);
TtPathKind tt_fs_path_kind(const char *path);
bool tt_fs_collect_files(const char *dir, const char *extension, TtPathList *out,
                         TtDiagnostics *diags);
bool tt_path_has_extension(const char *path, const char *extension);
char *tt_path_resolve(const char *base_file, const char *relative);
char *tt_path_resolve_asset(const char *base_file, const char *relative);

void tt_path_list_init(TtPathList *list);
void tt_path_list_free(TtPathList *list);
bool tt_path_list_push(TtPathList *list, const char *path);
bool tt_path_list_contains(const TtPathList *list, const char *path);

#endif
