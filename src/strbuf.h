#ifndef TATTIE_STRBUF_H
#define TATTIE_STRBUF_H

#include <stdbool.h>
#include <stddef.h>

#include "diag.h"

typedef struct TtStrBuf {
    char *data;
    size_t len;
    size_t capacity;
    bool failed;
} TtStrBuf;

void tt_sb_init(TtStrBuf *sb);
void tt_sb_free(TtStrBuf *sb);
void tt_sb_clear(TtStrBuf *sb);
bool tt_sb_append_n(TtStrBuf *sb, const char *text, size_t len);
bool tt_sb_append(TtStrBuf *sb, const char *text);
bool tt_sb_appendf(TtStrBuf *sb, const char *fmt, ...) TT_PRINTF(2, 3);
bool tt_sb_append_json_string_n(TtStrBuf *sb, const char *text, size_t len);
bool tt_sb_append_json_string(TtStrBuf *sb, const char *text);
const char *tt_sb_cstr(const TtStrBuf *sb);

#endif
