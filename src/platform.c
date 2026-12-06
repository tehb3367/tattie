#if !defined(_WIN32)
#define _XOPEN_SOURCE 700
#endif

#include "platform.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fs.h"

#if defined(TATTIE_PLATFORM_WEB)
#elif defined(_WIN32)
#include <direct.h>
#include <io.h>
#include <windows.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#endif

#define TT_PLATFORM_READ_CHUNK 4096u

static void set_error(char *err, size_t err_size, const char *message) {
    if (err != NULL && err_size > 0u) {
        snprintf(err, err_size, "%s", message);
    }
}

static char *copy_string(const char *text) {
    size_t len = strlen(text);
    char *copy = malloc(len + 1u);
    if (copy != NULL) {
        memcpy(copy, text, len + 1u);
    }
    return copy;
}

void tt_proc_result_free(TtProcResult *result) {
    free(result->out);
    result->out = NULL;
    result->out_len = 0;
}

#if defined(TATTIE_PLATFORM_WEB)

bool tt_platform_read_stdin(char **out_data, size_t *out_len) {
    *out_data = NULL;
    *out_len = 0;
    return false;
}

bool tt_platform_write_file(const char *path, const char *data, size_t len, char *err,
                            size_t err_size) {
    (void)path;
    (void)data;
    (void)len;
    set_error(err, err_size, "writing files is not supported in web builds");
    return false;
}

bool tt_platform_make_dirs(const char *path, char *err, size_t err_size) {
    (void)path;
    set_error(err, err_size, "creating directories is not supported in web builds");
    return false;
}

bool tt_platform_chdir(const char *path) {
    (void)path;
    return false;
}

char *tt_platform_absolute_path(const char *path) {
    return copy_string(path);
}

char *tt_platform_current_dir(void) {
    return copy_string("/");
}

char *tt_platform_newest_file(const char *dir, const char *extension) {
    (void)dir;
    (void)extension;
    return NULL;
}

bool tt_platform_run(const char *const *argv, const char *cwd, const char *stderr_path,
                     TtProcResult *result) {
    (void)argv;
    (void)cwd;
    (void)stderr_path;
    result->exit_code = TT_PROC_SPAWN_FAILED;
    result->out = NULL;
    result->out_len = 0;
    return false;
}

#else

static char *join_path(const char *dir, const char *name) {
    size_t dir_len = strlen(dir);
    size_t name_len = strlen(name);
    bool has_separator = dir_len > 0u && (dir[dir_len - 1u] == '/' || dir[dir_len - 1u] == '\\');
    size_t total = dir_len + (has_separator ? 0u : 1u) + name_len + 1u;
    char *path = malloc(total);
    if (path != NULL) {
        snprintf(path, total, "%s%s%s", dir, has_separator ? "" : "/", name);
    }
    return path;
}

typedef struct ByteBuf {
    char *data;
    size_t len;
    size_t capacity;
} ByteBuf;

static bool byte_buf_append(ByteBuf *buf, const char *bytes, size_t len) {
    if (buf->len + len + 1u > buf->capacity) {
        size_t next = buf->capacity == 0u ? TT_PLATFORM_READ_CHUNK : buf->capacity;
        while (next < buf->len + len + 1u) {
            next *= 2u;
        }
        char *grown = realloc(buf->data, next);
        if (grown == NULL) {
            return false;
        }
        buf->data = grown;
        buf->capacity = next;
    }
    if (len > 0u) {
        memcpy(buf->data + buf->len, bytes, len);
    }
    buf->len += len;
    buf->data[buf->len] = '\0';
    return true;
}

static bool stdin_is_terminal(void) {
#if defined(_WIN32)
    return _isatty(_fileno(stdin)) != 0;
#else
    return isatty(STDIN_FILENO) != 0;
#endif
}

bool tt_platform_read_stdin(char **out_data, size_t *out_len) {
    *out_data = NULL;
    *out_len = 0;
    ByteBuf buf = {NULL, 0, 0};
    if (!byte_buf_append(&buf, "", 0u)) {
        return false;
    }
    if (!stdin_is_terminal()) {
        char chunk[TT_PLATFORM_READ_CHUNK];
        size_t got;
        while ((got = fread(chunk, 1u, sizeof chunk, stdin)) > 0u) {
            if (!byte_buf_append(&buf, chunk, got)) {
                free(buf.data);
                return false;
            }
        }
        if (ferror(stdin) != 0) {
            free(buf.data);
            return false;
        }
    }
    *out_data = buf.data;
    *out_len = buf.len;
    return true;
}

static bool replace_file(const char *from, const char *to) {
#if defined(_WIN32)
    return MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING) != 0;
#else
    return rename(from, to) == 0;
#endif
}

bool tt_platform_write_file(const char *path, const char *data, size_t len, char *err,
                            size_t err_size) {
    size_t path_len = strlen(path);
    char *tmp = malloc(path_len + 5u);
    if (tmp == NULL) {
        set_error(err, err_size, "out of memory");
        return false;
    }
    snprintf(tmp, path_len + 5u, "%s.tmp", path);
    errno = 0;
    FILE *file = fopen(tmp, "wb");
    if (file == NULL) {
        set_error(err, err_size, errno != 0 ? strerror(errno) : "cannot open file for writing");
        free(tmp);
        return false;
    }
    bool ok = len == 0u || fwrite(data, 1u, len, file) == len;
    if (fclose(file) != 0) {
        ok = false;
    }
    if (!ok) {
        set_error(err, err_size, "write error");
        remove(tmp);
        free(tmp);
        return false;
    }
    if (!replace_file(tmp, path)) {
        set_error(err, err_size, "cannot replace file");
        remove(tmp);
        free(tmp);
        return false;
    }
    free(tmp);
    return true;
}

static bool make_one_dir(const char *path) {
#if defined(_WIN32)
    return _mkdir(path) == 0 || errno == EEXIST;
#else
    return mkdir(path, 0777) == 0 || errno == EEXIST;
#endif
}

bool tt_platform_make_dirs(const char *path, char *err, size_t err_size) {
    char *copy = copy_string(path);
    if (copy == NULL) {
        set_error(err, err_size, "out of memory");
        return false;
    }
    size_t len = strlen(copy);
    for (size_t i = 1; i < len; ++i) {
        if ((copy[i] == '/' || copy[i] == '\\') && copy[i - 1u] != ':') {
            char saved = copy[i];
            copy[i] = '\0';
            if (tt_fs_path_kind(copy) != TT_PATH_DIRECTORY) {
                (void)make_one_dir(copy);
            }
            copy[i] = saved;
        }
    }
    if (tt_fs_path_kind(copy) != TT_PATH_DIRECTORY) {
        errno = 0;
        if (!make_one_dir(copy)) {
            set_error(err, err_size, errno != 0 ? strerror(errno) : "cannot create directory");
            free(copy);
            return false;
        }
    }
    free(copy);
    return true;
}

bool tt_platform_chdir(const char *path) {
#if defined(_WIN32)
    return _chdir(path) == 0;
#else
    return chdir(path) == 0;
#endif
}

char *tt_platform_current_dir(void) {
#if defined(_WIN32)
    char *dir = _getcwd(NULL, 0);
    if (dir == NULL) {
        return NULL;
    }
    for (char *p = dir; *p != '\0'; ++p) {
        if (*p == '\\') {
            *p = '/';
        }
    }
    return dir;
#else
    size_t size = 256u;
    for (;;) {
        char *buf = malloc(size);
        if (buf == NULL) {
            return NULL;
        }
        if (getcwd(buf, size) != NULL) {
            return buf;
        }
        free(buf);
        if (errno != ERANGE || size > 65536u) {
            return NULL;
        }
        size *= 2u;
    }
#endif
}

#if !defined(_WIN32)
static bool path_is_absolute(const char *path) {
    return path[0] == '/';
}
#endif

char *tt_platform_absolute_path(const char *path) {
#if defined(_WIN32)
    DWORD needed = GetFullPathNameA(path, 0, NULL, NULL);
    if (needed == 0u) {
        return NULL;
    }
    char *full = malloc((size_t)needed + 1u);
    if (full == NULL) {
        return NULL;
    }
    DWORD written = GetFullPathNameA(path, needed + 1u, full, NULL);
    if (written == 0u || written > needed) {
        free(full);
        return NULL;
    }
    for (char *p = full; *p != '\0'; ++p) {
        if (*p == '\\') {
            *p = '/';
        }
    }
    return full;
#else
    char *resolved = realpath(path, NULL);
    if (resolved != NULL) {
        return resolved;
    }
    if (path_is_absolute(path)) {
        return copy_string(path);
    }
    char *cwd = tt_platform_current_dir();
    if (cwd == NULL) {
        return NULL;
    }
    char *joined = join_path(cwd, path);
    free(cwd);
    return joined;
#endif
}

#if defined(_WIN32)
char *tt_platform_newest_file(const char *dir, const char *extension) {
    char *pattern = join_path(dir, "*");
    if (pattern == NULL) {
        return NULL;
    }
    WIN32_FIND_DATAA data;
    HANDLE handle = FindFirstFileA(pattern, &data);
    free(pattern);
    if (handle == INVALID_HANDLE_VALUE) {
        return NULL;
    }
    char *best = NULL;
    FILETIME best_time = {0, 0};
    do {
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0u ||
            !tt_path_has_extension(data.cFileName, extension)) {
            continue;
        }
        LONG order = best == NULL ? 1 : CompareFileTime(&data.ftLastWriteTime, &best_time);
        if (order > 0 || (order == 0 && strcmp(data.cFileName, best) > 0)) {
            char *name = copy_string(data.cFileName);
            if (name == NULL) {
                break;
            }
            free(best);
            best = name;
            best_time = data.ftLastWriteTime;
        }
    } while (FindNextFileA(handle, &data));
    FindClose(handle);
    if (best == NULL) {
        return NULL;
    }
    char *path = join_path(dir, best);
    free(best);
    return path;
}
#else
char *tt_platform_newest_file(const char *dir, const char *extension) {
    DIR *handle = opendir(dir);
    if (handle == NULL) {
        return NULL;
    }
    char *best = NULL;
    time_t best_time = 0;
    struct dirent *entry;
    while ((entry = readdir(handle)) != NULL) {
        if (!tt_path_has_extension(entry->d_name, extension)) {
            continue;
        }
        char *path = join_path(dir, entry->d_name);
        if (path == NULL) {
            break;
        }
        struct stat info;
        bool newer = false;
        if (stat(path, &info) == 0 && S_ISREG(info.st_mode)) {
            newer = best == NULL || info.st_mtime > best_time ||
                    (info.st_mtime == best_time && strcmp(path, best) > 0);
        }
        if (newer) {
            free(best);
            best = path;
            best_time = info.st_mtime;
        } else {
            free(path);
        }
    }
    closedir(handle);
    return best;
}
#endif

#if defined(_WIN32)
static char *native_separators(const char *path) {
    char *copy = copy_string(path);
    for (char *p = copy; p != NULL && *p != '\0'; ++p) {
        if (*p == '/') {
            *p = '\\';
        }
    }
    return copy;
}

static bool append_quoted_arg(ByteBuf *cmd, const char *arg) {
    bool needs_quotes = arg[0] == '\0' || strpbrk(arg, " \t\"") != NULL;
    if (!needs_quotes) {
        return byte_buf_append(cmd, arg, strlen(arg));
    }
    bool ok = byte_buf_append(cmd, "\"", 1u);
    size_t backslashes = 0;
    for (const char *p = arg; ok && *p != '\0'; ++p) {
        if (*p == '\\') {
            backslashes += 1u;
            continue;
        }
        size_t repeat = *p == '"' ? backslashes * 2u + 1u : backslashes;
        for (size_t i = 0; ok && i < repeat; ++i) {
            ok = byte_buf_append(cmd, "\\", 1u);
        }
        backslashes = 0;
        ok = ok && byte_buf_append(cmd, p, 1u);
    }
    for (size_t i = 0; ok && i < backslashes * 2u; ++i) {
        ok = byte_buf_append(cmd, "\\", 1u);
    }
    return ok && byte_buf_append(cmd, "\"", 1u);
}

bool tt_platform_run(const char *const *argv, const char *cwd, const char *stderr_path,
                     TtProcResult *result) {
    result->exit_code = TT_PROC_SPAWN_FAILED;
    result->out = NULL;
    result->out_len = 0;
    ByteBuf cmd = {NULL, 0, 0};
    char *program = native_separators(argv[0]);
    char *directory = cwd != NULL ? native_separators(cwd) : NULL;
    bool ok = program != NULL && (cwd == NULL || directory != NULL) &&
              append_quoted_arg(&cmd, program);
    for (size_t i = 1; ok && argv[i] != NULL; ++i) {
        ok = byte_buf_append(&cmd, " ", 1u) && append_quoted_arg(&cmd, argv[i]);
    }
    free(program);
    if (!ok) {
        free(directory);
        free(cmd.data);
        return false;
    }
    SECURITY_ATTRIBUTES sa;
    sa.nLength = (DWORD)sizeof sa;
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = TRUE;
    HANDLE read_end = NULL;
    HANDLE write_end = NULL;
    if (!CreatePipe(&read_end, &write_end, &sa, 0)) {
        free(directory);
        free(cmd.data);
        return false;
    }
    SetHandleInformation(read_end, HANDLE_FLAG_INHERIT, 0);
    HANDLE err_handle = CreateFileA(stderr_path != NULL ? stderr_path : "NUL", GENERIC_WRITE,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, CREATE_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, NULL);
    HANDLE in_handle = CreateFileA("NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                                   OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    STARTUPINFOA si;
    memset(&si, 0, sizeof si);
    si.cb = (DWORD)sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in_handle;
    si.hStdOutput = write_end;
    si.hStdError = err_handle != INVALID_HANDLE_VALUE ? err_handle : write_end;
    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof pi);
    BOOL started =
        CreateProcessA(NULL, cmd.data, NULL, NULL, TRUE, 0, NULL, directory, &si, &pi);
    free(directory);
    free(cmd.data);
    CloseHandle(write_end);
    if (err_handle != INVALID_HANDLE_VALUE) {
        CloseHandle(err_handle);
    }
    if (in_handle != INVALID_HANDLE_VALUE) {
        CloseHandle(in_handle);
    }
    if (!started) {
        CloseHandle(read_end);
        return false;
    }
    ByteBuf out = {NULL, 0, 0};
    ok = byte_buf_append(&out, "", 0u);
    char chunk[TT_PLATFORM_READ_CHUNK];
    DWORD got = 0;
    while (ok && ReadFile(read_end, chunk, (DWORD)sizeof chunk, &got, NULL) && got > 0u) {
        ok = byte_buf_append(&out, chunk, (size_t)got);
    }
    CloseHandle(read_end);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    if (!ok) {
        free(out.data);
        return false;
    }
    result->exit_code = (int)code;
    result->out = out.data;
    result->out_len = out.len;
    return true;
}
#else
static void redirect_fd(int target, const char *path, int flags) {
    int fd = open(path, flags, 0644);
    if (fd >= 0) {
        (void)dup2(fd, target);
        close(fd);
    }
}

bool tt_platform_run(const char *const *argv, const char *cwd, const char *stderr_path,
                     TtProcResult *result) {
    result->exit_code = TT_PROC_SPAWN_FAILED;
    result->out = NULL;
    result->out_len = 0;
    if (access(argv[0], X_OK) != 0) {
        return false;
    }
    int fds[2];
    if (pipe(fds) != 0) {
        return false;
    }
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        return false;
    }
    if (pid == 0) {
        if (cwd != NULL && chdir(cwd) != 0) {
            _exit(127);
        }
        (void)dup2(fds[1], STDOUT_FILENO);
        close(fds[0]);
        close(fds[1]);
        redirect_fd(STDIN_FILENO, "/dev/null", O_RDONLY);
        redirect_fd(STDERR_FILENO, stderr_path != NULL ? stderr_path : "/dev/null",
                    O_WRONLY | O_CREAT | O_TRUNC);
        execv(argv[0], (char *const *)argv);
        _exit(127);
    }
    close(fds[1]);
    ByteBuf out = {NULL, 0, 0};
    bool ok = byte_buf_append(&out, "", 0u);
    char chunk[TT_PLATFORM_READ_CHUNK];
    for (;;) {
        ssize_t got = read(fds[0], chunk, sizeof chunk);
        if (got < 0 && errno == EINTR) {
            continue;
        }
        if (got <= 0) {
            break;
        }
        ok = ok && byte_buf_append(&out, chunk, (size_t)got);
    }
    close(fds[0]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            ok = false;
            break;
        }
    }
    if (!ok) {
        free(out.data);
        return false;
    }
    if (WIFEXITED(status)) {
        result->exit_code = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
        result->exit_code = 128 + WTERMSIG(status);
    } else {
        result->exit_code = 1;
    }
    result->out = out.data;
    result->out_len = out.len;
    return true;
}
#endif

#endif
