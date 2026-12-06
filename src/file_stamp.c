#if !defined(_WIN32)
#define _XOPEN_SOURCE 700
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE 1
#endif
#endif

#include "file_stamp.h"

#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <sys/stat.h>
#endif

TtFileStamp tt_file_stamp(const char *path) {
    TtFileStamp stamp;
    memset(&stamp, 0, sizeof stamp);
#if defined(_WIN32)
    WIN32_FILE_ATTRIBUTE_DATA data;
    if (GetFileAttributesExA(path, GetFileExInfoStandard, &data) == 0 ||
        (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0u) {
        return stamp;
    }
    uint64_t ticks = ((uint64_t)data.ftLastWriteTime.dwHighDateTime << 32) |
                     (uint64_t)data.ftLastWriteTime.dwLowDateTime;
    stamp.exists = true;
    stamp.size = ((uint64_t)data.nFileSizeHigh << 32) | (uint64_t)data.nFileSizeLow;
    stamp.mtime_seconds = (int64_t)(ticks / 10000000u);
    stamp.mtime_nanos = (int64_t)(ticks % 10000000u) * 100;
#else
    struct stat info;
    if (stat(path, &info) != 0 || !S_ISREG(info.st_mode)) {
        return stamp;
    }
    stamp.exists = true;
    stamp.size = (uint64_t)info.st_size;
#if defined(__APPLE__)
    stamp.mtime_seconds = (int64_t)info.st_mtimespec.tv_sec;
    stamp.mtime_nanos = (int64_t)info.st_mtimespec.tv_nsec;
#elif defined(__EMSCRIPTEN__)
    stamp.mtime_seconds = (int64_t)info.st_mtime;
#else
    stamp.mtime_seconds = (int64_t)info.st_mtim.tv_sec;
    stamp.mtime_nanos = (int64_t)info.st_mtim.tv_nsec;
#endif
#endif
    return stamp;
}

bool tt_file_stamp_equal(const TtFileStamp *a, const TtFileStamp *b) {
    return a->exists == b->exists && a->size == b->size && a->mtime_seconds == b->mtime_seconds &&
           a->mtime_nanos == b->mtime_nanos;
}
