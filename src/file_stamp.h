#ifndef TATTIE_FILE_STAMP_H
#define TATTIE_FILE_STAMP_H

#include <stdbool.h>
#include <stdint.h>

typedef struct TtFileStamp {
    bool exists;
    uint64_t size;
    int64_t mtime_seconds;
    int64_t mtime_nanos;
} TtFileStamp;

TtFileStamp tt_file_stamp(const char *path);
bool tt_file_stamp_equal(const TtFileStamp *a, const TtFileStamp *b);

#endif
