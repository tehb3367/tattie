#include "jsonc.h"

#include <float.h>
#include <locale.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TT_JSONC_BLOCK_SIZE ((size_t)65536)
#define TT_JSONC_ALIGN ((size_t)16)
#define TT_JSONC_SNIPPET_MAX 40

typedef struct TtJsoncBlock TtJsoncBlock;

struct TtJsoncBlock {
  TtJsoncBlock *next;
  unsigned char *data;
  size_t used;
  size_t cap;
};

struct TtJsoncDoc {
  TtJsoncBlock *blocks;
  TtJsoncValue root;
};

typedef struct TtJsoncKeySlot {
  const char *key;
  size_t len;
  uint32_t obj;
  uint32_t hash;
} TtJsoncKeySlot;

typedef struct TtJsoncParser {
  const unsigned char *src;
  size_t len;
  size_t pos;
  uint32_t line;
  uint32_t col;
  int depth;
  bool failed;
  TtJsoncError *err;
  TtJsoncDoc *doc;
  TtJsoncValue *values;
  size_t value_count;
  size_t value_cap;
  TtJsoncMember *members;
  size_t member_count;
  size_t member_cap;
  char *scratch;
  size_t scratch_len;
  size_t scratch_cap;
  TtJsoncKeySlot *keys;
  size_t key_count;
  size_t key_cap;
  uint32_t next_obj;
  const char *decimal_point;
  size_t decimal_point_len;
} TtJsoncParser;

static bool parse_value(TtJsoncParser *p, TtJsoncValue *out);

static void *arena_alloc(TtJsoncDoc *doc, size_t size) {
  TtJsoncBlock *b = doc->blocks;
  if (b) {
    uintptr_t base = (uintptr_t)b->data;
    uintptr_t at = (base + b->used + (TT_JSONC_ALIGN - 1)) & ~(uintptr_t)(TT_JSONC_ALIGN - 1);
    size_t off = (size_t)(at - base);
    if (off <= b->cap && size <= b->cap - off) {
      b->used = off + size;
      return b->data + off;
    }
  }
  if (size > SIZE_MAX - sizeof(TtJsoncBlock) - 2 * TT_JSONC_ALIGN) {
    return NULL;
  }
  size_t cap = size + TT_JSONC_ALIGN;
  if (cap < TT_JSONC_BLOCK_SIZE) {
    cap = TT_JSONC_BLOCK_SIZE;
  }
  b = malloc(sizeof(TtJsoncBlock) + cap);
  if (!b) {
    return NULL;
  }
  b->data = (unsigned char *)(b + 1);
  b->cap = cap;
  b->next = doc->blocks;
  doc->blocks = b;
  uintptr_t base = (uintptr_t)b->data;
  uintptr_t at = (base + (TT_JSONC_ALIGN - 1)) & ~(uintptr_t)(TT_JSONC_ALIGN - 1);
  size_t off = (size_t)(at - base);
  b->used = off + size;
  return b->data + off;
}

static void *grow(void *buf, size_t *cap, size_t need, size_t elem) {
  if (need <= *cap) {
    return buf;
  }
  size_t next = *cap ? *cap : 16;
  while (next < need) {
    if (next > SIZE_MAX / 2) {
      return NULL;
    }
    next *= 2;
  }
  if (next > SIZE_MAX / elem) {
    return NULL;
  }
  void *mem = realloc(buf, next * elem);
  if (mem) {
    *cap = next;
  }
  return mem;
}

static bool fail_at(TtJsoncParser *p, uint32_t line, uint32_t col, const char *fmt, ...) {
  if (!p->failed) {
    p->failed = true;
    if (p->err) {
      va_list ap;
      p->err->line = line;
      p->err->col = col;
      va_start(ap, fmt);
      vsnprintf(p->err->message, sizeof(p->err->message), fmt, ap);
      va_end(ap);
    }
  }
  return false;
}

static bool fail_oom(TtJsoncParser *p) {
  return fail_at(p, p->line, p->col, "out of memory");
}

static void snippet(char *dst, size_t dst_size, const char *src, size_t len) {
  size_t o = 0;
  size_t i = 0;
  size_t limit = dst_size - 4;
  while (i < len && o < limit) {
    unsigned char c = (unsigned char)src[i];
    size_t n = 1;
    if (c >= 0xF0) {
      n = 4;
    } else if (c >= 0xE0) {
      n = 3;
    } else if (c >= 0xC0) {
      n = 2;
    }
    if (i + n > len || o + n > limit) {
      break;
    }
    if (n == 1) {
      dst[o++] = (c < 0x20 || c == 0x7F || c >= 0x80) ? '?' : (char)c;
    } else {
      memcpy(dst + o, src + i, n);
      o += n;
    }
    i += n;
  }
  if (i < len) {
    memcpy(dst + o, "...", 3);
    o += 3;
  }
  dst[o] = '\0';
}

static int peek(const TtJsoncParser *p) {
  return p->pos < p->len ? p->src[p->pos] : -1;
}

static int peek_at(const TtJsoncParser *p, size_t ahead) {
  return ahead < p->len - p->pos ? p->src[p->pos + ahead] : -1;
}

static void advance(TtJsoncParser *p) {
  unsigned char c = p->src[p->pos++];
  if (c == '\n') {
    p->line++;
    p->col = 1;
  } else if ((c & 0xC0) != 0x80) {
    p->col++;
  }
}

static bool is_digit(int c) {
  return c >= '0' && c <= '9';
}

static bool is_ident(int c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || is_digit(c) || c == '_' || c == '$';
}

static bool skip_space(TtJsoncParser *p) {
  for (;;) {
    int c = peek(p);
    if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
      advance(p);
    } else if (c == '/' && peek_at(p, 1) == '/') {
      while (p->pos < p->len && p->src[p->pos] != '\n') {
        advance(p);
      }
    } else if (c == '/' && peek_at(p, 1) == '*') {
      uint32_t line = p->line;
      uint32_t col = p->col;
      advance(p);
      advance(p);
      for (;;) {
        if (p->pos >= p->len) {
          return fail_at(p, line, col, "unterminated block comment");
        }
        if (p->src[p->pos] == '*' && peek_at(p, 1) == '/') {
          advance(p);
          advance(p);
          break;
        }
        advance(p);
      }
    } else if (c == '/') {
      return fail_at(p, p->line, p->col, "unexpected '/' (comments start with '//' or '/*')");
    } else {
      return true;
    }
  }
}

static bool scratch_push(TtJsoncParser *p, const char *bytes, size_t n) {
  if (n > SIZE_MAX - p->scratch_len - 1) {
    return fail_oom(p);
  }
  char *buf = grow(p->scratch, &p->scratch_cap, p->scratch_len + n + 1, 1);
  if (!buf) {
    return fail_oom(p);
  }
  p->scratch = buf;
  memcpy(p->scratch + p->scratch_len, bytes, n);
  p->scratch_len += n;
  p->scratch[p->scratch_len] = '\0';
  return true;
}

static int hex_value(int c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  if (c >= 'A' && c <= 'F') {
    return c - 'A' + 10;
  }
  return -1;
}

static bool read_hex4(const TtJsoncParser *p, size_t at, uint32_t *out) {
  if (at > p->len || p->len - at < 4) {
    return false;
  }
  uint32_t v = 0;
  for (size_t i = 0; i < 4; i++) {
    int h = hex_value(p->src[at + i]);
    if (h < 0) {
      return false;
    }
    v = (v << 4) | (uint32_t)h;
  }
  *out = v;
  return true;
}

static size_t encode_utf8(uint32_t cp, char *out) {
  if (cp < 0x80) {
    out[0] = (char)cp;
    return 1;
  }
  if (cp < 0x800) {
    out[0] = (char)(0xC0 | (cp >> 6));
    out[1] = (char)(0x80 | (cp & 0x3F));
    return 2;
  }
  if (cp < 0x10000) {
    out[0] = (char)(0xE0 | (cp >> 12));
    out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[2] = (char)(0x80 | (cp & 0x3F));
    return 3;
  }
  out[0] = (char)(0xF0 | (cp >> 18));
  out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
  out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
  out[3] = (char)(0x80 | (cp & 0x3F));
  return 4;
}

static size_t utf8_sequence_len(const TtJsoncParser *p) {
  const unsigned char *s = p->src + p->pos;
  size_t avail = p->len - p->pos;
  unsigned char c = s[0];
  size_t n;
  unsigned char lo = 0x80;
  unsigned char hi = 0xBF;
  if (c >= 0xC2 && c <= 0xDF) {
    n = 2;
  } else if (c >= 0xE0 && c <= 0xEF) {
    n = 3;
    if (c == 0xE0) {
      lo = 0xA0;
    } else if (c == 0xED) {
      hi = 0x9F;
    }
  } else if (c >= 0xF0 && c <= 0xF4) {
    n = 4;
    if (c == 0xF0) {
      lo = 0x90;
    } else if (c == 0xF4) {
      hi = 0x8F;
    }
  } else {
    return 0;
  }
  if (avail < n) {
    return 0;
  }
  if (s[1] < lo || s[1] > hi) {
    return 0;
  }
  for (size_t i = 2; i < n; i++) {
    if ((s[i] & 0xC0) != 0x80) {
      return 0;
    }
  }
  return n;
}

static bool parse_string(TtJsoncParser *p, const char **out, size_t *out_len) {
  uint32_t line = p->line;
  uint32_t col = p->col;
  p->scratch_len = 0;
  advance(p);
  for (;;) {
    if (p->pos >= p->len) {
      return fail_at(p, line, col, "unterminated string");
    }
    unsigned char c = p->src[p->pos];
    if (c == '"') {
      advance(p);
      break;
    }
    if (c < 0x20) {
      if (c == '\n') {
        return fail_at(p, line, col, "unterminated string (newline in string)");
      }
      return fail_at(p, p->line, p->col, "control character 0x%02X in string", (unsigned)c);
    }
    if (c == '\\') {
      uint32_t esc_line = p->line;
      uint32_t esc_col = p->col;
      int e = peek_at(p, 1);
      char ch;
      switch (e) {
      case '"': ch = '"'; break;
      case '\\': ch = '\\'; break;
      case '/': ch = '/'; break;
      case 'b': ch = '\b'; break;
      case 'f': ch = '\f'; break;
      case 'n': ch = '\n'; break;
      case 'r': ch = '\r'; break;
      case 't': ch = '\t'; break;
      case 'u': ch = 0; break;
      case -1: return fail_at(p, line, col, "unterminated string");
      default: return fail_at(p, esc_line, esc_col, "invalid escape sequence in string");
      }
      if (e != 'u') {
        advance(p);
        advance(p);
        if (!scratch_push(p, &ch, 1)) {
          return false;
        }
        continue;
      }
      uint32_t cp;
      if (!read_hex4(p, p->pos + 2, &cp)) {
        return fail_at(p, esc_line, esc_col, "invalid \\u escape (expected 4 hex digits)");
      }
      size_t consumed = 6;
      if (cp >= 0xDC00 && cp <= 0xDFFF) {
        return fail_at(p, esc_line, esc_col, "unpaired surrogate in \\u escape");
      }
      if (cp >= 0xD800 && cp <= 0xDBFF) {
        uint32_t lo;
        if (peek_at(p, 6) != '\\' || peek_at(p, 7) != 'u' || !read_hex4(p, p->pos + 8, &lo) || lo < 0xDC00 ||
            lo > 0xDFFF) {
          return fail_at(p, esc_line, esc_col, "unpaired surrogate in \\u escape");
        }
        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
        consumed = 12;
      }
      for (size_t i = 0; i < consumed; i++) {
        advance(p);
      }
      char buf[4];
      size_t n = encode_utf8(cp, buf);
      if (!scratch_push(p, buf, n)) {
        return false;
      }
      continue;
    }
    if (c >= 0x80) {
      size_t n = utf8_sequence_len(p);
      if (n == 0) {
        return fail_at(p, p->line, p->col, "invalid UTF-8 in string");
      }
      if (!scratch_push(p, (const char *)p->src + p->pos, n)) {
        return false;
      }
      for (size_t i = 0; i < n; i++) {
        advance(p);
      }
      continue;
    }
    size_t run = 1;
    while (p->pos + run < p->len) {
      unsigned char d = p->src[p->pos + run];
      if (d == '"' || d == '\\' || d < 0x20 || d >= 0x80) {
        break;
      }
      run++;
    }
    if (!scratch_push(p, (const char *)p->src + p->pos, run)) {
      return false;
    }
    p->pos += run;
    p->col += (uint32_t)run;
  }
  char *mem = arena_alloc(p->doc, p->scratch_len + 1);
  if (!mem) {
    return fail_oom(p);
  }
  if (p->scratch_len) {
    memcpy(mem, p->scratch, p->scratch_len);
  }
  mem[p->scratch_len] = '\0';
  *out = mem;
  *out_len = p->scratch_len;
  return true;
}

static bool parse_number(TtJsoncParser *p, TtJsoncValue *out) {
  size_t start = p->pos;
  uint32_t line = p->line;
  uint32_t col = p->col;
  bool neg = false;
  bool integral = true;
  if (peek(p) == '-') {
    neg = true;
    advance(p);
  }
  int c = peek(p);
  if (c == '0') {
    advance(p);
    if (is_digit(peek(p))) {
      return fail_at(p, line, col, "leading zeros are not allowed in numbers");
    }
  } else if (is_digit(c)) {
    while (is_digit(peek(p))) {
      advance(p);
    }
  } else {
    return fail_at(p, line, col, "expected digit after '-'");
  }
  if (peek(p) == '.') {
    integral = false;
    advance(p);
    if (!is_digit(peek(p))) {
      return fail_at(p, p->line, p->col, "expected digit after decimal point");
    }
    while (is_digit(peek(p))) {
      advance(p);
    }
  }
  if (peek(p) == 'e' || peek(p) == 'E') {
    integral = false;
    advance(p);
    if (peek(p) == '+' || peek(p) == '-') {
      advance(p);
    }
    if (!is_digit(peek(p))) {
      return fail_at(p, p->line, p->col, "expected digit in exponent");
    }
    while (is_digit(peek(p))) {
      advance(p);
    }
  }
  size_t end = p->pos;
  p->scratch_len = 0;
  for (size_t i = start; i < end; i++) {
    bool ok = p->src[i] == '.' ? scratch_push(p, p->decimal_point, p->decimal_point_len)
                               : scratch_push(p, (const char *)p->src + i, 1);
    if (!ok) {
      return false;
    }
  }
  char *endp = NULL;
  double d = strtod(p->scratch, &endp);
  if (endp != p->scratch + p->scratch_len) {
    return fail_at(p, line, col, "invalid number");
  }
  if (d > DBL_MAX || d < -DBL_MAX) {
    return fail_at(p, line, col, "number out of range");
  }
  out->kind = TT_JSONC_NUMBER;
  out->as.number.value = d;
  out->as.number.integer = 0;
  out->as.number.is_integer = false;
  if (integral) {
    uint64_t limit = neg ? (uint64_t)INT64_MAX + 1u : (uint64_t)INT64_MAX;
    uint64_t mag = 0;
    bool fits = true;
    for (size_t i = start + (neg ? 1u : 0u); i < end; i++) {
      uint64_t digit = (uint64_t)(p->src[i] - '0');
      if (mag > (limit - digit) / 10u) {
        fits = false;
        break;
      }
      mag = mag * 10u + digit;
    }
    if (fits) {
      out->as.number.is_integer = true;
      if (!neg) {
        out->as.number.integer = (int64_t)mag;
      } else if (mag == (uint64_t)INT64_MAX + 1u) {
        out->as.number.integer = INT64_MIN;
      } else {
        out->as.number.integer = -(int64_t)mag;
      }
    }
  }
  return true;
}

static uint32_t hash_key(const char *key, size_t len, uint32_t obj) {
  uint32_t h = 2166136261u ^ (obj * 0x9E3779B1u);
  for (size_t i = 0; i < len; i++) {
    h ^= (unsigned char)key[i];
    h *= 16777619u;
  }
  h ^= h >> 16;
  h *= 0x85EBCA6Bu;
  h ^= h >> 13;
  return h;
}

static bool key_insert_slot(TtJsoncKeySlot *slots, size_t cap, TtJsoncKeySlot slot) {
  size_t mask = cap - 1;
  size_t i = slot.hash & mask;
  for (;;) {
    TtJsoncKeySlot *s = &slots[i];
    if (!s->key) {
      *s = slot;
      return true;
    }
    if (s->hash == slot.hash && s->obj == slot.obj && s->len == slot.len && memcmp(s->key, slot.key, slot.len) == 0) {
      return false;
    }
    i = (i + 1) & mask;
  }
}

static bool key_insert(TtJsoncParser *p, const char *key, size_t len, uint32_t obj, bool *dup) {
  *dup = false;
  if ((p->key_count + 1) * 2 > p->key_cap) {
    size_t cap = p->key_cap ? p->key_cap * 2 : 64;
    if (cap > SIZE_MAX / sizeof(TtJsoncKeySlot)) {
      return fail_oom(p);
    }
    TtJsoncKeySlot *slots = calloc(cap, sizeof(TtJsoncKeySlot));
    if (!slots) {
      return fail_oom(p);
    }
    for (size_t i = 0; i < p->key_cap; i++) {
      if (p->keys[i].key) {
        key_insert_slot(slots, cap, p->keys[i]);
      }
    }
    free(p->keys);
    p->keys = slots;
    p->key_cap = cap;
  }
  TtJsoncKeySlot slot;
  slot.key = key;
  slot.len = len;
  slot.obj = obj;
  slot.hash = hash_key(key, len, obj);
  if (!key_insert_slot(p->keys, p->key_cap, slot)) {
    *dup = true;
    return true;
  }
  p->key_count++;
  return true;
}

static bool enter(TtJsoncParser *p) {
  if (p->depth >= TT_JSONC_MAX_DEPTH) {
    return fail_at(p, p->line, p->col, "nesting too deep (limit %d)", TT_JSONC_MAX_DEPTH);
  }
  p->depth++;
  advance(p);
  return skip_space(p);
}

static bool parse_array(TtJsoncParser *p, TtJsoncValue *out) {
  size_t base = p->value_count;
  if (!enter(p)) {
    return false;
  }
  if (peek(p) != ']') {
    for (;;) {
      TtJsoncValue item;
      if (!parse_value(p, &item)) {
        return false;
      }
      TtJsoncValue *values = grow(p->values, &p->value_cap, p->value_count + 1, sizeof(TtJsoncValue));
      if (!values) {
        return fail_oom(p);
      }
      p->values = values;
      p->values[p->value_count++] = item;
      if (!skip_space(p)) {
        return false;
      }
      int c = peek(p);
      if (c == ',') {
        advance(p);
        if (!skip_space(p)) {
          return false;
        }
        if (peek(p) == ']') {
          break;
        }
      } else if (c == ']') {
        break;
      } else {
        return fail_at(p, p->line, p->col, "expected ',' or ']' after array element");
      }
    }
  }
  advance(p);
  p->depth--;
  size_t count = p->value_count - base;
  out->kind = TT_JSONC_ARRAY;
  out->as.array.items = NULL;
  out->as.array.count = count;
  if (count) {
    if (count > SIZE_MAX / sizeof(TtJsoncValue)) {
      return fail_oom(p);
    }
    TtJsoncValue *items = arena_alloc(p->doc, count * sizeof(TtJsoncValue));
    if (!items) {
      return fail_oom(p);
    }
    memcpy(items, p->values + base, count * sizeof(TtJsoncValue));
    out->as.array.items = items;
  }
  p->value_count = base;
  return true;
}

static bool parse_object(TtJsoncParser *p, TtJsoncValue *out) {
  size_t base = p->member_count;
  uint32_t obj = p->next_obj++;
  if (!enter(p)) {
    return false;
  }
  if (peek(p) != '}') {
    for (;;) {
      int c = peek(p);
      if (c != '"') {
        if (c == '\'' || is_ident(c)) {
          return fail_at(p, p->line, p->col, "object keys must be double-quoted strings");
        }
        if (c == -1) {
          return fail_at(p, p->line, p->col, "unexpected end of input, expected object key or '}'");
        }
        return fail_at(p, p->line, p->col, "expected object key or '}'");
      }
      TtJsoncMember member;
      member.key_line = p->line;
      member.key_col = p->col;
      if (!parse_string(p, &member.key, &member.key_len)) {
        return false;
      }
      bool dup;
      if (!key_insert(p, member.key, member.key_len, obj, &dup)) {
        return false;
      }
      if (dup) {
        char name[TT_JSONC_SNIPPET_MAX + 4];
        snippet(name, sizeof(name), member.key, member.key_len);
        return fail_at(p, member.key_line, member.key_col, "duplicate key '%s'", name);
      }
      if (!skip_space(p)) {
        return false;
      }
      if (peek(p) != ':') {
        return fail_at(p, p->line, p->col, "expected ':' after object key");
      }
      advance(p);
      if (!skip_space(p)) {
        return false;
      }
      if (!parse_value(p, &member.value)) {
        return false;
      }
      TtJsoncMember *members = grow(p->members, &p->member_cap, p->member_count + 1, sizeof(TtJsoncMember));
      if (!members) {
        return fail_oom(p);
      }
      p->members = members;
      p->members[p->member_count++] = member;
      if (!skip_space(p)) {
        return false;
      }
      c = peek(p);
      if (c == ',') {
        advance(p);
        if (!skip_space(p)) {
          return false;
        }
        if (peek(p) == '}') {
          break;
        }
      } else if (c == '}') {
        break;
      } else {
        return fail_at(p, p->line, p->col, "expected ',' or '}' after object member");
      }
    }
  }
  advance(p);
  p->depth--;
  size_t count = p->member_count - base;
  out->kind = TT_JSONC_OBJECT;
  out->as.object.members = NULL;
  out->as.object.count = count;
  if (count) {
    if (count > SIZE_MAX / sizeof(TtJsoncMember)) {
      return fail_oom(p);
    }
    TtJsoncMember *members = arena_alloc(p->doc, count * sizeof(TtJsoncMember));
    if (!members) {
      return fail_oom(p);
    }
    memcpy(members, p->members + base, count * sizeof(TtJsoncMember));
    out->as.object.members = members;
  }
  p->member_count = base;
  return true;
}

static bool parse_word(TtJsoncParser *p, TtJsoncValue *out) {
  size_t start = p->pos;
  uint32_t line = p->line;
  uint32_t col = p->col;
  while (is_ident(peek(p))) {
    advance(p);
  }
  const char *word = (const char *)p->src + start;
  size_t n = p->pos - start;
  if (n == 4 && memcmp(word, "true", 4) == 0) {
    out->kind = TT_JSONC_BOOL;
    out->as.boolean = true;
    return true;
  }
  if (n == 5 && memcmp(word, "false", 5) == 0) {
    out->kind = TT_JSONC_BOOL;
    out->as.boolean = false;
    return true;
  }
  if (n == 4 && memcmp(word, "null", 4) == 0) {
    out->kind = TT_JSONC_NULL;
    return true;
  }
  char name[TT_JSONC_SNIPPET_MAX + 4];
  snippet(name, sizeof(name), word, n);
  return fail_at(p, line, col, "unexpected identifier '%s'", name);
}

static bool parse_value(TtJsoncParser *p, TtJsoncValue *out) {
  memset(out, 0, sizeof(*out));
  out->line = p->line;
  out->col = p->col;
  int c = peek(p);
  if (c == -1) {
    return fail_at(p, p->line, p->col, "unexpected end of input, expected a value");
  }
  if (c == '{') {
    return parse_object(p, out);
  }
  if (c == '[') {
    return parse_array(p, out);
  }
  if (c == '"') {
    out->kind = TT_JSONC_STRING;
    return parse_string(p, &out->as.string.data, &out->as.string.len);
  }
  if (c == '-' || is_digit(c)) {
    return parse_number(p, out);
  }
  if (c == '\'') {
    return fail_at(p, p->line, p->col, "single-quoted strings are not allowed");
  }
  if (is_ident(c)) {
    return parse_word(p, out);
  }
  if (c > 0x20 && c < 0x7F) {
    return fail_at(p, p->line, p->col, "unexpected character '%c'", c);
  }
  return fail_at(p, p->line, p->col, "unexpected byte 0x%02X", (unsigned)c);
}

void tt_jsonc_free(TtJsoncDoc *doc) {
  if (!doc) {
    return;
  }
  TtJsoncBlock *b = doc->blocks;
  while (b) {
    TtJsoncBlock *next = b->next;
    free(b);
    b = next;
  }
  free(doc);
}

TtJsoncDoc *tt_jsonc_parse(const char *src, size_t len, TtJsoncError *err) {
  if (err) {
    err->line = 0;
    err->col = 0;
    err->message[0] = '\0';
  }
  TtJsoncParser p;
  memset(&p, 0, sizeof(p));
  p.src = (const unsigned char *)src;
  p.len = src ? len : 0;
  p.line = 1;
  p.col = 1;
  p.err = err;
  p.decimal_point = ".";
  p.decimal_point_len = 1;
  const struct lconv *lc = localeconv();
  if (lc && lc->decimal_point && lc->decimal_point[0]) {
    p.decimal_point = lc->decimal_point;
    p.decimal_point_len = strlen(lc->decimal_point);
  }
  p.doc = calloc(1, sizeof(TtJsoncDoc));
  if (!p.doc) {
    fail_oom(&p);
    return NULL;
  }
  if (p.len >= 3 && p.src[0] == 0xEF && p.src[1] == 0xBB && p.src[2] == 0xBF) {
    p.pos = 3;
  }
  bool ok = skip_space(&p);
  if (ok && p.pos >= p.len) {
    ok = fail_at(&p, p.line, p.col, "empty document");
  }
  ok = ok && parse_value(&p, &p.doc->root);
  ok = ok && skip_space(&p);
  if (ok && p.pos < p.len) {
    ok = fail_at(&p, p.line, p.col, "unexpected content after top-level value");
  }
  free(p.values);
  free(p.members);
  free(p.scratch);
  free(p.keys);
  if (!ok) {
    tt_jsonc_free(p.doc);
    return NULL;
  }
  return p.doc;
}

const TtJsoncValue *tt_jsonc_root(const TtJsoncDoc *doc) {
  return doc ? &doc->root : NULL;
}

const char *tt_jsonc_kind_name(TtJsoncKind kind) {
  switch (kind) {
  case TT_JSONC_NULL: return "null";
  case TT_JSONC_BOOL: return "bool";
  case TT_JSONC_NUMBER: return "number";
  case TT_JSONC_STRING: return "string";
  case TT_JSONC_ARRAY: return "array";
  case TT_JSONC_OBJECT: return "object";
  }
  return "unknown";
}

size_t tt_jsonc_len(const TtJsoncValue *v) {
  if (!v) {
    return 0;
  }
  if (v->kind == TT_JSONC_ARRAY) {
    return v->as.array.count;
  }
  if (v->kind == TT_JSONC_OBJECT) {
    return v->as.object.count;
  }
  return 0;
}

const TtJsoncValue *tt_jsonc_at(const TtJsoncValue *arr, size_t index) {
  if (!arr || arr->kind != TT_JSONC_ARRAY || index >= arr->as.array.count) {
    return NULL;
  }
  return &arr->as.array.items[index];
}

const TtJsoncMember *tt_jsonc_member_at(const TtJsoncValue *obj, size_t index) {
  if (!obj || obj->kind != TT_JSONC_OBJECT || index >= obj->as.object.count) {
    return NULL;
  }
  return &obj->as.object.members[index];
}

const TtJsoncValue *tt_jsonc_get(const TtJsoncValue *obj, const char *key) {
  if (!obj || !key || obj->kind != TT_JSONC_OBJECT) {
    return NULL;
  }
  size_t n = strlen(key);
  for (size_t i = 0; i < obj->as.object.count; i++) {
    const TtJsoncMember *m = &obj->as.object.members[i];
    if (m->key_len == n && memcmp(m->key, key, n) == 0) {
      return &m->value;
    }
  }
  return NULL;
}

bool tt_jsonc_bool(const TtJsoncValue *v, bool def) {
  return v && v->kind == TT_JSONC_BOOL ? v->as.boolean : def;
}

double tt_jsonc_number(const TtJsoncValue *v, double def) {
  return v && v->kind == TT_JSONC_NUMBER ? v->as.number.value : def;
}

int64_t tt_jsonc_int(const TtJsoncValue *v, int64_t def) {
  return v && v->kind == TT_JSONC_NUMBER && v->as.number.is_integer ? v->as.number.integer : def;
}

const char *tt_jsonc_string(const TtJsoncValue *v, const char *def) {
  return v && v->kind == TT_JSONC_STRING ? v->as.string.data : def;
}
