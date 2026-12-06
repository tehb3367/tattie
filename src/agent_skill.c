#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#include "agent.h"

#ifndef TATTIE_VERSION
#define TATTIE_VERSION "0.1.0"
#endif

#define TT_SKILL_HASH_LINE "  content-hash: "
#define TT_SKILL_HASH_PREFIX "  content-hash: fnv1a64:"
#define TT_SKILL_HASH_DIGITS 16u

static const char *const skill_lines[] = {
#include "agent_skill_lines.inc"
};

static bool render(TtStrBuf *out, bool with_hash, uint64_t hash) {
    bool ok = true;
    for (size_t i = 0; ok && i < sizeof skill_lines / sizeof skill_lines[0]; ++i) {
        if (strcmp(skill_lines[i], TT_SKILL_HASH_LINE) == 0) {
            if (with_hash) {
                ok = tt_sb_appendf(out, "%s%016" PRIx64 "\n", TT_SKILL_HASH_PREFIX, hash);
            }
            continue;
        }
        ok = tt_sb_append(out, skill_lines[i]) && tt_sb_append(out, "\n");
    }
    return ok;
}

bool tt_agent_skill_render(TtStrBuf *out) {
    TtStrBuf plain;
    tt_sb_init(&plain);
    bool ok = render(&plain, false, 0u);
    uint64_t hash = ok ? tt_agent_hash(plain.data, plain.len) : 0u;
    tt_sb_free(&plain);
    return ok && render(out, true, hash);
}

static bool parse_hex(const char *text, uint64_t *out) {
    uint64_t value = 0;
    for (size_t i = 0; i < TT_SKILL_HASH_DIGITS; ++i) {
        char c = text[i];
        uint64_t digit;
        if (c >= '0' && c <= '9') {
            digit = (uint64_t)(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            digit = (uint64_t)(c - 'a' + 10);
        } else {
            return false;
        }
        value = value * 16u + digit;
    }
    *out = value;
    return true;
}

TtSkillState tt_agent_skill_classify(const char *existing, size_t len, const char *rendered,
                                     size_t rendered_len) {
    if (tt_agent_text_equal(existing, len, rendered, rendered_len)) {
        return TT_SKILL_CURRENT;
    }
    size_t prefix_len = strlen(TT_SKILL_HASH_PREFIX);
    for (size_t start = 0; start < len;) {
        const char *line = existing + start;
        const char *newline = memchr(line, '\n', len - start);
        size_t line_len = newline != NULL ? (size_t)(newline - line) + 1u : len - start;
        uint64_t recorded = 0;
        if (line_len >= prefix_len + TT_SKILL_HASH_DIGITS &&
            memcmp(line, TT_SKILL_HASH_PREFIX, prefix_len) == 0 &&
            parse_hex(line + prefix_len, &recorded)) {
            const char *tail = line + prefix_len + TT_SKILL_HASH_DIGITS;
            size_t tail_len = line_len - prefix_len - TT_SKILL_HASH_DIGITS;
            bool clean_tail = true;
            for (size_t i = 0; i < tail_len; ++i) {
                clean_tail = clean_tail && (tail[i] == '\r' || tail[i] == '\n');
            }
            if (!clean_tail) {
                return TT_SKILL_MODIFIED;
            }
            char *rest = malloc(len - line_len + 1u);
            if (rest == NULL) {
                return TT_SKILL_MODIFIED;
            }
            memcpy(rest, existing, start);
            memcpy(rest + start, line + line_len, len - start - line_len);
            uint64_t actual = tt_agent_hash(rest, len - line_len);
            free(rest);
            return actual == recorded ? TT_SKILL_GENERATED : TT_SKILL_MODIFIED;
        }
        start += line_len;
    }
    return TT_SKILL_MODIFIED;
}
