#include "strbuf.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TT_SB_INITIAL_CAPACITY 256u

void tt_sb_init(TtStrBuf *sb) {
    sb->data = NULL;
    sb->len = 0;
    sb->capacity = 0;
    sb->failed = false;
}

void tt_sb_free(TtStrBuf *sb) {
    free(sb->data);
    tt_sb_init(sb);
}

void tt_sb_clear(TtStrBuf *sb) {
    sb->len = 0;
    if (sb->data != NULL) {
        sb->data[0] = '\0';
    }
}

static bool reserve(TtStrBuf *sb, size_t extra) {
    if (sb->failed) {
        return false;
    }
    size_t needed = sb->len + extra + 1u;
    if (needed <= sb->capacity) {
        return true;
    }
    size_t next = sb->capacity == 0u ? TT_SB_INITIAL_CAPACITY : sb->capacity;
    while (next < needed) {
        next *= 2u;
    }
    char *grown = realloc(sb->data, next);
    if (grown == NULL) {
        sb->failed = true;
        return false;
    }
    sb->data = grown;
    sb->capacity = next;
    return true;
}

bool tt_sb_append_n(TtStrBuf *sb, const char *text, size_t len) {
    if (!reserve(sb, len)) {
        return false;
    }
    if (len > 0u) {
        memcpy(sb->data + sb->len, text, len);
    }
    sb->len += len;
    sb->data[sb->len] = '\0';
    return true;
}

bool tt_sb_append(TtStrBuf *sb, const char *text) {
    return tt_sb_append_n(sb, text, strlen(text));
}

bool tt_sb_appendf(TtStrBuf *sb, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    va_list measure;
    va_copy(measure, ap);
    int needed = vsnprintf(NULL, 0, fmt, measure);
    va_end(measure);
    if (needed < 0 || !reserve(sb, (size_t)needed)) {
        va_end(ap);
        sb->failed = true;
        return false;
    }
    vsnprintf(sb->data + sb->len, (size_t)needed + 1u, fmt, ap);
    va_end(ap);
    sb->len += (size_t)needed;
    return true;
}

bool tt_sb_append_json_string_n(TtStrBuf *sb, const char *text, size_t len) {
    bool ok = tt_sb_append_n(sb, "\"", 1u);
    for (size_t i = 0; ok && i < len; ++i) {
        unsigned char c = (unsigned char)text[i];
        switch (c) {
        case '"':
            ok = tt_sb_append_n(sb, "\\\"", 2u);
            break;
        case '\\':
            ok = tt_sb_append_n(sb, "\\\\", 2u);
            break;
        case '\b':
            ok = tt_sb_append_n(sb, "\\b", 2u);
            break;
        case '\f':
            ok = tt_sb_append_n(sb, "\\f", 2u);
            break;
        case '\n':
            ok = tt_sb_append_n(sb, "\\n", 2u);
            break;
        case '\r':
            ok = tt_sb_append_n(sb, "\\r", 2u);
            break;
        case '\t':
            ok = tt_sb_append_n(sb, "\\t", 2u);
            break;
        default:
            if (c < 0x20u) {
                ok = tt_sb_appendf(sb, "\\u%04x", (unsigned int)c);
            } else {
                ok = tt_sb_append_n(sb, (const char *)&text[i], 1u);
            }
            break;
        }
    }
    return ok && tt_sb_append_n(sb, "\"", 1u);
}

bool tt_sb_append_json_string(TtStrBuf *sb, const char *text) {
    return tt_sb_append_json_string_n(sb, text, strlen(text));
}

const char *tt_sb_cstr(const TtStrBuf *sb) {
    return sb->data != NULL ? sb->data : "";
}
