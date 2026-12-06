#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include "fs.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#elif !defined(TATTIE_PLATFORM_WEB)
#include <dirent.h>
#include <sys/stat.h>
#endif

#define TT_FS_READ_CHUNK 65536u

void tt_path_list_init(TtPathList *list) {
    list->items = NULL;
    list->count = 0;
    list->capacity = 0;
}

void tt_path_list_free(TtPathList *list) {
    for (size_t i = 0; i < list->count; ++i) {
        free(list->items[i]);
    }
    free(list->items);
    tt_path_list_init(list);
}

bool tt_path_list_push(TtPathList *list, const char *path) {
    if (list->count == list->capacity) {
        size_t next_capacity = list->capacity == 0u ? 16u : list->capacity * 2u;
        char **next = realloc(list->items, next_capacity * sizeof *next);
        if (next == NULL) {
            return false;
        }
        list->items = next;
        list->capacity = next_capacity;
    }
    size_t len = strlen(path);
    char *copy = malloc(len + 1u);
    if (copy == NULL) {
        return false;
    }
    memcpy(copy, path, len + 1u);
    list->items[list->count++] = copy;
    return true;
}

bool tt_path_list_contains(const TtPathList *list, const char *path) {
    for (size_t i = 0; i < list->count; ++i) {
        if (strcmp(list->items[i], path) == 0) {
            return true;
        }
    }
    return false;
}

bool tt_path_has_extension(const char *path, const char *extension) {
    size_t path_len = strlen(path);
    size_t ext_len = strlen(extension);
    if (ext_len >= path_len) {
        return false;
    }
    const char *tail = path + path_len - ext_len;
    for (size_t i = 0; i < ext_len; ++i) {
        if (tolower((unsigned char)tail[i]) != tolower((unsigned char)extension[i])) {
            return false;
        }
    }
    char before = tail[-1];
    return before != '/' && before != '\\';
}

static bool is_separator(char c) {
    return c == '/' || c == '\\';
}

static bool is_absolute_path(const char *path) {
    if (is_separator(path[0])) {
        return true;
    }
    return isalpha((unsigned char)path[0]) && path[1] == ':';
}

static size_t directory_length(const char *path) {
    size_t len = strlen(path);
    while (len > 0u && !is_separator(path[len - 1u])) {
        --len;
    }
    return len;
}

static bool segment_is(const char *segment, size_t len, const char *text) {
    return strlen(text) == len && memcmp(segment, text, len) == 0;
}

static size_t normalize_path(char *path) {
    size_t read = 0u;
    size_t write = 0u;
    size_t floor = 0u;
    if (is_separator(path[0])) {
        path[write++] = '/';
        read = 1u;
        floor = 1u;
    }
    size_t length = strlen(path);
    while (read < length) {
        size_t start = read;
        while (read < length && !is_separator(path[read])) {
            ++read;
        }
        size_t seg_len = read - start;
        ++read;
        if (seg_len == 0u || segment_is(path + start, seg_len, ".")) {
            continue;
        }
        if (segment_is(path + start, seg_len, "..")) {
            size_t last = write;
            while (last > floor && path[last - 1u] != '/') {
                --last;
            }
            bool has_segment = write > floor;
            bool last_is_parent = has_segment && segment_is(path + last, write - last, "..");
            if (has_segment && !last_is_parent) {
                write = last > floor ? last - 1u : floor;
                continue;
            }
            if (floor == 1u && !has_segment) {
                continue;
            }
        }
        if (write > floor) {
            path[write++] = '/';
        }
        memmove(path + write, path + start, seg_len);
        write += seg_len;
    }
    if (write == 0u) {
        path[write++] = '.';
    }
    path[write] = '\0';
    return write;
}

char *tt_path_resolve(const char *base_file, const char *relative) {
    size_t dir_len = is_absolute_path(relative) ? 0u : directory_length(base_file);
    size_t rel_len = strlen(relative);
    char *path = malloc(dir_len + rel_len + 1u);
    if (path == NULL) {
        return NULL;
    }
    memcpy(path, base_file, dir_len);
    memcpy(path + dir_len, relative, rel_len + 1u);
    normalize_path(path);
    return path;
}

char *tt_path_resolve_asset(const char *base_file, const char *relative) {
    char *resolved = tt_path_resolve(base_file != NULL ? base_file : "", relative);
    if (resolved == NULL || tt_fs_path_kind(resolved) == TT_PATH_FILE) {
        return resolved;
    }
    if (relative[0] != '.' && !is_absolute_path(relative) &&
        tt_fs_path_kind(relative) == TT_PATH_FILE) {
        size_t len = strlen(relative);
        char *copy = malloc(len + 1u);
        if (copy != NULL) {
            memcpy(copy, relative, len + 1u);
            free(resolved);
            return copy;
        }
    }
    return resolved;
}

static void set_error(char *err, size_t err_size, const char *message) {
    if (err != NULL && err_size > 0u) {
        snprintf(err, err_size, "%s", message);
    }
}

bool tt_fs_read_file(const char *path, char **out_data, size_t *out_len, char *err,
                     size_t err_size) {
    *out_data = NULL;
    *out_len = 0;
    errno = 0;
    FILE *file = fopen(path, "rb");
    if (file == NULL) {
        set_error(err, err_size, errno != 0 ? strerror(errno) : "cannot open file");
        return false;
    }
    char *data = NULL;
    size_t len = 0;
    size_t capacity = 0;
    for (;;) {
        if (capacity - len < TT_FS_READ_CHUNK) {
            size_t next_capacity = capacity == 0u ? TT_FS_READ_CHUNK + 1u : capacity * 2u;
            char *next = realloc(data, next_capacity);
            if (next == NULL) {
                free(data);
                fclose(file);
                set_error(err, err_size, "out of memory");
                return false;
            }
            data = next;
            capacity = next_capacity;
        }
        size_t got = fread(data + len, 1u, capacity - len - 1u, file);
        len += got;
        if (got == 0u) {
            break;
        }
    }
    bool failed = ferror(file) != 0;
    fclose(file);
    if (failed) {
        free(data);
        set_error(err, err_size, "read error");
        return false;
    }
    data[len] = '\0';
    *out_data = data;
    *out_len = len;
    return true;
}

static char *join_path(const char *dir, const char *name) {
    size_t dir_len = strlen(dir);
    size_t name_len = strlen(name);
    bool is_current = dir_len == 1u && dir[0] == '.';
    bool has_separator = dir_len > 0u && (dir[dir_len - 1u] == '/' || dir[dir_len - 1u] == '\\');
    size_t prefix_len = is_current ? 0u : dir_len + (has_separator ? 0u : 1u);
    char *path = malloc(prefix_len + name_len + 1u);
    if (path == NULL) {
        return NULL;
    }
    if (!is_current) {
        memcpy(path, dir, dir_len);
        if (!has_separator) {
            path[dir_len] = '/';
        }
    }
    memcpy(path + prefix_len, name, name_len + 1u);
    return path;
}

static bool skip_directory(const char *name) {
    return name[0] == '.' || strcmp(name, "build") == 0;
}

static int compare_names(const void *a, const void *b) {
    const char *const *left = a;
    const char *const *right = b;
    return strcmp(*left, *right);
}

static void report_dir_error(TtDiagnostics *diags, const char *dir, const char *reason) {
    if (diags != NULL) {
        tt_diag_add(diags, TT_SEVERITY_ERROR, dir, 0u, 0u, "cannot read directory: %s", reason);
    }
}

#if defined(_WIN32)
TtPathKind tt_fs_path_kind(const char *path) {
    DWORD attributes = GetFileAttributesA(path);
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        return TT_PATH_MISSING;
    }
    return (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0u ? TT_PATH_DIRECTORY : TT_PATH_FILE;
}

static bool list_directory(const char *dir, TtPathList *names, TtPathList *dirs,
                           TtDiagnostics *diags) {
    char *pattern = join_path(dir, "*");
    if (pattern == NULL) {
        return false;
    }
    WIN32_FIND_DATAA data;
    HANDLE handle = FindFirstFileA(pattern, &data);
    free(pattern);
    if (handle == INVALID_HANDLE_VALUE) {
        report_dir_error(diags, dir, "FindFirstFile failed");
        return true;
    }
    bool ok = true;
    do {
        const char *name = data.cFileName;
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
            continue;
        }
        bool is_dir = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0u;
        bool is_link = (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0u;
        if (is_dir) {
            if (!is_link) {
                ok = ok && tt_path_list_push(dirs, name);
            }
        } else {
            ok = ok && tt_path_list_push(names, name);
        }
    } while (ok && FindNextFileA(handle, &data));
    FindClose(handle);
    return ok;
}
#elif !defined(TATTIE_PLATFORM_WEB)
TtPathKind tt_fs_path_kind(const char *path) {
    struct stat info;
    if (stat(path, &info) != 0) {
        return TT_PATH_MISSING;
    }
    if (S_ISDIR(info.st_mode)) {
        return TT_PATH_DIRECTORY;
    }
    return S_ISREG(info.st_mode) ? TT_PATH_FILE : TT_PATH_OTHER;
}

static bool list_directory(const char *dir, TtPathList *names, TtPathList *dirs,
                           TtDiagnostics *diags) {
    errno = 0;
    DIR *handle = opendir(dir);
    if (handle == NULL) {
        report_dir_error(diags, dir, errno != 0 ? strerror(errno) : "opendir failed");
        return true;
    }
    bool ok = true;
    struct dirent *entry;
    while (ok && (entry = readdir(handle)) != NULL) {
        const char *name = entry->d_name;
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
            continue;
        }
        char *path = join_path(dir, name);
        if (path == NULL) {
            ok = false;
            break;
        }
        struct stat info;
        if (lstat(path, &info) == 0) {
            if (S_ISDIR(info.st_mode)) {
                ok = tt_path_list_push(dirs, name);
            } else if (S_ISREG(info.st_mode)) {
                ok = tt_path_list_push(names, name);
            } else if (S_ISLNK(info.st_mode) && stat(path, &info) == 0 &&
                       S_ISREG(info.st_mode)) {
                ok = tt_path_list_push(names, name);
            }
        }
        free(path);
    }
    closedir(handle);
    return ok;
}
#else
TtPathKind tt_fs_path_kind(const char *path) {
    FILE *file = fopen(path, "rb");
    if (file == NULL) {
        return TT_PATH_MISSING;
    }
    fclose(file);
    return TT_PATH_FILE;
}

static bool list_directory(const char *dir, TtPathList *names, TtPathList *dirs,
                           TtDiagnostics *diags) {
    (void)names;
    (void)dirs;
    report_dir_error(diags, dir, "directory walking is not supported in web builds");
    return true;
}
#endif

typedef struct WalkEntry {
    const char *name;
    bool is_dir;
} WalkEntry;

static int compare_entries(const void *a, const void *b) {
    const WalkEntry *left = a;
    const WalkEntry *right = b;
    return compare_names(&left->name, &right->name);
}

bool tt_fs_collect_files(const char *dir, const char *extension, TtPathList *out,
                         TtDiagnostics *diags) {
    TtPathList names;
    TtPathList dirs;
    tt_path_list_init(&names);
    tt_path_list_init(&dirs);
    bool ok = list_directory(dir, &names, &dirs, diags);
    size_t total = names.count + dirs.count;
    WalkEntry *entries = NULL;
    if (ok && total > 0u) {
        entries = malloc(total * sizeof *entries);
        ok = entries != NULL;
    }
    if (ok && total > 0u) {
        for (size_t i = 0; i < names.count; ++i) {
            entries[i].name = names.items[i];
            entries[i].is_dir = false;
        }
        for (size_t i = 0; i < dirs.count; ++i) {
            entries[names.count + i].name = dirs.items[i];
            entries[names.count + i].is_dir = true;
        }
        qsort(entries, total, sizeof *entries, compare_entries);
        for (size_t i = 0; i < total && ok; ++i) {
            if (entries[i].is_dir ? skip_directory(entries[i].name)
                                  : !tt_path_has_extension(entries[i].name, extension)) {
                continue;
            }
            char *path = join_path(dir, entries[i].name);
            if (path == NULL) {
                ok = false;
                break;
            }
            ok = entries[i].is_dir ? tt_fs_collect_files(path, extension, out, diags)
                                   : tt_path_list_push(out, path);
            free(path);
        }
    }
    free(entries);
    tt_path_list_free(&names);
    tt_path_list_free(&dirs);
    return ok;
}
