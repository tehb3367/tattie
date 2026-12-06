#include "jsonc.h"

#include <float.h>
#include <locale.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TT_JSONC_MIN_BLOCK ((size_t)1024)
#define TT_JSONC_MAX_INIT_BLOCK ((size_t)1048576)
#define TT_JSONC_GROW_BLOCK ((size_t)65536)
#define TT_JSONC_ALIGN ((size_t)8)
#define TT_JSONC_SNIPPET_MAX 40
#define TT_JSONC_INLINE_VALUES 64
#define TT_JSONC_INLINE_MEMBERS 32
#define TT_JSONC_INLINE_SCRATCH 256
#define TT_JSONC_SMALL_OBJ_LIMIT 24
#define TT_JSONC_MAX_EXACT_MANTISSA UINT64_C(9007199254740991)

typedef struct TtJsoncBlock TtJsoncBlock;

struct TtJsoncBlock {
  TtJsoncBlock *next;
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
  unsigned char *arena_ptr;
  unsigned char *arena_end;
  size_t next_block_cap;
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
  bool locale_checked;
  const char *decimal_point;
  size_t decimal_point_len;
  TtJsoncValue values_inline[TT_JSONC_INLINE_VALUES];
  TtJsoncMember members_inline[TT_JSONC_INLINE_MEMBERS];
  char scratch_inline[TT_JSONC_INLINE_SCRATCH];
} TtJsoncParser;

static const double pow10_exact[23] = {
    1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,  1e8,  1e9,  1e10, 1e11,
    1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22,
};

static bool parse_value(TtJsoncParser *p, TtJsoncValue *out);

static void *arena_alloc_slow(TtJsoncParser *p, size_t size, size_t align) {
  if (size > SIZE_MAX - sizeof(TtJsoncBlock) - 2 * TT_JSONC_ALIGN) {
    return NULL;
  }
  size_t cap = size + TT_JSONC_ALIGN;
  if (cap < p->next_block_cap) {
    cap = p->next_block_cap;
  }
  if (p->next_block_cap < TT_JSONC_MAX_INIT_BLOCK) {
    size_t doubled = p->next_block_cap * 2;
    p->next_block_cap = doubled > TT_JSONC_MAX_INIT_BLOCK ? TT_JSONC_MAX_INIT_BLOCK : doubled;
  }
  TtJsoncBlock *b = malloc(sizeof(TtJsoncBlock) + cap);
  if (!b) {
    return NULL;
  }
  b->cap = cap;
  b->next = p->doc->blocks;
  p->doc->blocks = b;
  unsigned char *base = (unsigned char *)(b + 1);
  uintptr_t addr = ((uintptr_t)base + (align - 1)) & ~(uintptr_t)(align - 1);
  unsigned char *res = (unsigned char *)addr;
  p->arena_ptr = res + size;
  p->arena_end = base + cap;
  return res;
}

static inline void *arena_alloc_aligned(TtJsoncParser *p, size_t size) {
  uintptr_t cur = (uintptr_t)p->arena_ptr;
  uintptr_t aligned = (cur + (TT_JSONC_ALIGN - 1)) & ~(uintptr_t)(TT_JSONC_ALIGN - 1);
  unsigned char *res = (unsigned char *)aligned;
  if (res <= p->arena_end && size <= (size_t)(p->arena_end - res)) {
    p->arena_ptr = res + size;
    return res;
  }
  return arena_alloc_slow(p, size, TT_JSONC_ALIGN);
}

static inline char *arena_alloc_str(TtJsoncParser *p, size_t size) {
  if (size <= (size_t)(p->arena_end - p->arena_ptr)) {
    char *res = (char *)p->arena_ptr;
    p->arena_ptr += size;
    return res;
  }
  return (char *)arena_alloc_slow(p, size, 1);
}

static void *grow_buf(void *buf, void *inline_buf, size_t *cap, size_t used, size_t need,
                      size_t elem) {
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
  void *mem;
  if (buf == inline_buf) {
    mem = malloc(next * elem);
    if (mem && used > 0) {
      memcpy(mem, inline_buf, used * elem);
    }
  } else {
    mem = realloc(buf, next * elem);
  }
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

static inline int peek(const TtJsoncParser *p) {
  return p->pos < p->len ? p->src[p->pos] : -1;
}

static inline int peek_at(const TtJsoncParser *p, size_t ahead) {
  return ahead < p->len - p->pos ? p->src[p->pos + ahead] : -1;
}

static inline bool is_digit(int c) {
  return (unsigned)(c - '0') <= 9u;
}

static inline bool is_ident(int c) {
  return ((unsigned)(c - 'a') <= 25u) || ((unsigned)(c - 'A') <= 25u) ||
         ((unsigned)(c - '0') <= 9u) || c == '_' || c == '$';
}

static bool skip_space_slow(TtJsoncParser *p) {
  const unsigned char *s = p->src;
  size_t pos = p->pos;
  size_t len = p->len;
  uint32_t line = p->line;
  uint32_t col = p->col;
  for (;;) {
    while (pos < len) {
      unsigned char c = s[pos];
      if (c == ' ' || c == '\t' || c == '\r') {
        pos++;
        col++;
      } else if (c == '\n') {
        pos++;
        line++;
        col = 1;
      } else {
        break;
      }
    }
    if (pos >= len || s[pos] != '/') {
      p->pos = pos;
      p->line = line;
      p->col = col;
      return true;
    }
    if (pos + 1 < len && s[pos + 1] == '/') {
      pos += 2;
      const unsigned char *nl = memchr(s + pos, '\n', len - pos);
      if (nl) {
        pos = (size_t)(nl - s) + 1;
        line++;
        col = 1;
      } else {
        col += 2;
        while (pos < len) {
          if ((s[pos] & 0xC0) != 0x80) {
            col++;
          }
          pos++;
        }
      }
      continue;
    }
    if (pos + 1 < len && s[pos + 1] == '*') {
      uint32_t start_line = line;
      uint32_t start_col = col;
      pos += 2;
      col += 2;
      for (;;) {
        if (pos >= len) {
          p->pos = pos;
          p->line = line;
          p->col = col;
          return fail_at(p, start_line, start_col, "unterminated block comment");
        }
        unsigned char c = s[pos];
        if (c == '*' && pos + 1 < len && s[pos + 1] == '/') {
          pos += 2;
          col += 2;
          break;
        }
        pos++;
        if (c == '\n') {
          line++;
          col = 1;
        } else if ((c & 0xC0) != 0x80) {
          col++;
        }
      }
      continue;
    }
    p->pos = pos;
    p->line = line;
    p->col = col;
    return fail_at(p, line, col, "unexpected '/' (comments start with '//' or '/*')");
  }
}

static inline bool skip_space(TtJsoncParser *p) {
  if (p->pos < p->len) {
    unsigned char c = p->src[p->pos];
    if (c > ' ' && c != '/') {
      return true;
    }
    if (c == ' ' && p->pos + 1 < p->len) {
      unsigned char c2 = p->src[p->pos + 1];
      if (c2 > ' ' && c2 != '/') {
        p->pos++;
        p->col++;
        return true;
      }
    }
  }
  return skip_space_slow(p);
}

static bool scratch_push(TtJsoncParser *p, const char *bytes, size_t n) {
  if (n > SIZE_MAX - p->scratch_len - 1) {
    return fail_oom(p);
  }
  char *buf = grow_buf(p->scratch, p->scratch_inline, &p->scratch_cap, p->scratch_len,
                       p->scratch_len + n + 1, 1);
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
  if ((unsigned)(c - '0') <= 9u) {
    return c - '0';
  }
  if ((unsigned)(c - 'a') <= 5u) {
    return c - 'a' + 10;
  }
  if ((unsigned)(c - 'A') <= 5u) {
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
  const unsigned char *s = p->src;
  size_t len = p->len;
  size_t start = p->pos + 1;
  size_t pos = start;
  while (pos < len) {
    unsigned char c = s[pos];
    if (c >= 0x20 && c < 0x80 && c != '"' && c != '\\') {
      pos++;
      continue;
    }
    if (c == '"') {
      size_t slen = pos - start;
      p->pos = pos + 1;
      p->col = col + (uint32_t)slen + 2u;
      char *mem = arena_alloc_str(p, slen + 1);
      if (!mem) {
        return fail_oom(p);
      }
      if (slen) {
        memcpy(mem, s + start, slen);
      }
      mem[slen] = '\0';
      *out = mem;
      *out_len = slen;
      return true;
    }
    break;
  }

  p->scratch_len = 0;
  size_t prefix = pos - start;
  if (prefix > 0) {
    if (!scratch_push(p, (const char *)s + start, prefix)) {
      return false;
    }
  }
  p->pos = pos;
  p->col = col + (uint32_t)prefix + 1u;

  for (;;) {
    if (p->pos >= p->len) {
      return fail_at(p, line, col, "unterminated string");
    }
    unsigned char c = p->src[p->pos];
    if (c == '"') {
      p->pos++;
      p->col++;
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
        p->pos += 2;
        p->col += 2;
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
        if (peek_at(p, 6) != '\\' || peek_at(p, 7) != 'u' || !read_hex4(p, p->pos + 8, &lo) ||
            lo < 0xDC00 || lo > 0xDFFF) {
          return fail_at(p, esc_line, esc_col, "unpaired surrogate in \\u escape");
        }
        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
        consumed = 12;
      }
      p->pos += consumed;
      p->col += (uint32_t)consumed;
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
      p->pos += n;
      p->col++;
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
  char *mem = arena_alloc_str(p, p->scratch_len + 1);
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

static void ensure_locale(TtJsoncParser *p) {
  if (p->locale_checked) {
    return;
  }
  p->locale_checked = true;
  p->decimal_point = ".";
  p->decimal_point_len = 1;
  const struct lconv *lc = localeconv();
  if (lc && lc->decimal_point && lc->decimal_point[0]) {
    p->decimal_point = lc->decimal_point;
    p->decimal_point_len = strlen(lc->decimal_point);
  }
}

static bool parse_number_strtod(TtJsoncParser *p, size_t start, size_t end, uint32_t line,
                                uint32_t col, bool has_dot, double *out_val) {
  size_t num_len = end - start;
  const char *num_str;
  size_t str_len;
  char stack_buf[128];
  if (has_dot) {
    ensure_locale(p);
  }
  if (!has_dot || (p->decimal_point_len == 1 && p->decimal_point[0] == '.')) {
    if (num_len < sizeof(stack_buf)) {
      memcpy(stack_buf, p->src + start, num_len);
      stack_buf[num_len] = '\0';
      num_str = stack_buf;
      str_len = num_len;
    } else {
      p->scratch_len = 0;
      if (!scratch_push(p, (const char *)p->src + start, num_len)) {
        return false;
      }
      num_str = p->scratch;
      str_len = p->scratch_len;
    }
  } else {
    p->scratch_len = 0;
    for (size_t i = start; i < end; i++) {
      bool ok = p->src[i] == '.' ? scratch_push(p, p->decimal_point, p->decimal_point_len)
                                 : scratch_push(p, (const char *)p->src + i, 1);
      if (!ok) {
        return false;
      }
    }
    num_str = p->scratch;
    str_len = p->scratch_len;
  }
  char *endp = NULL;
  double d = strtod(num_str, &endp);
  if (endp != num_str + str_len) {
    return fail_at(p, line, col, "invalid number");
  }
  if (d > DBL_MAX || d < -DBL_MAX) {
    return fail_at(p, line, col, "number out of range");
  }
  *out_val = d;
  return true;
}

static bool parse_number(TtJsoncParser *p, TtJsoncValue *out) {
  const unsigned char *s = p->src;
  size_t len = p->len;
  size_t start = p->pos;
  size_t pos = start;
  uint32_t line = p->line;
  uint32_t col = p->col;
  bool neg = false;
  bool has_dot = false;
  bool has_exp = false;
  uint64_t mantissa = 0;
  bool mantissa_overflow = false;
  int64_t exp10 = 0;

  if (pos < len && s[pos] == '-') {
    neg = true;
    pos++;
  }
  if (pos >= len) {
    p->pos = pos;
    p->col = col + (uint32_t)(pos - start);
    return fail_at(p, line, col, "expected digit after '-'");
  }
  unsigned char c = s[pos];
  if (c == '0') {
    pos++;
    if (pos < len && is_digit(s[pos])) {
      p->pos = pos;
      p->col = col + (uint32_t)(pos - start);
      return fail_at(p, line, col, "leading zeros are not allowed in numbers");
    }
  } else if (is_digit(c)) {
    while (pos < len && is_digit(s[pos])) {
      uint64_t d = (uint64_t)(s[pos] - '0');
      if (mantissa < UINT64_C(900719925474099)) {
        mantissa = mantissa * 10u + d;
      } else {
        mantissa_overflow = true;
      }
      pos++;
    }
  } else {
    p->pos = pos;
    p->col = col + (uint32_t)(pos - start);
    return fail_at(p, line, col, "expected digit after '-'");
  }

  if (pos < len && s[pos] == '.') {
    has_dot = true;
    pos++;
    if (pos >= len || !is_digit(s[pos])) {
      p->pos = pos;
      p->col = col + (uint32_t)(pos - start);
      return fail_at(p, line, p->col, "expected digit after decimal point");
    }
    while (pos < len && is_digit(s[pos])) {
      uint64_t d = (uint64_t)(s[pos] - '0');
      if (!mantissa_overflow && mantissa < UINT64_C(900719925474099)) {
        mantissa = mantissa * 10u + d;
        exp10--;
      } else {
        mantissa_overflow = true;
      }
      pos++;
    }
  }

  if (pos < len && (s[pos] == 'e' || s[pos] == 'E')) {
    has_exp = true;
    pos++;
    bool exp_neg = false;
    if (pos < len && (s[pos] == '+' || s[pos] == '-')) {
      exp_neg = (s[pos] == '-');
      pos++;
    }
    if (pos >= len || !is_digit(s[pos])) {
      p->pos = pos;
      p->col = col + (uint32_t)(pos - start);
      return fail_at(p, line, p->col, "expected digit in exponent");
    }
    int64_t e_val = 0;
    while (pos < len && is_digit(s[pos])) {
      if (e_val < 1000000) {
        e_val = e_val * 10 + (int64_t)(s[pos] - '0');
      }
      pos++;
    }
    exp10 += exp_neg ? -e_val : e_val;
  }

  size_t end = pos;
  p->pos = end;
  p->col = col + (uint32_t)(end - start);

  double d;
  if (!mantissa_overflow && mantissa == 0) {
    d = neg ? -0.0 : 0.0;
  } else if (!mantissa_overflow && exp10 >= -22 && exp10 <= 22) {
    d = (double)mantissa;
    if (exp10 > 0) {
      d *= pow10_exact[exp10];
    } else if (exp10 < 0) {
      d /= pow10_exact[-exp10];
    }
    if (neg) {
      d = -d;
    }
  } else {
    if (!parse_number_strtod(p, start, end, line, col, has_dot, &d)) {
      return false;
    }
  }

  out->kind = TT_JSONC_NUMBER;
  out->as.number.value = d;
  out->as.number.integer = 0;
  out->as.number.is_integer = false;
  if (!has_dot && !has_exp) {
    if (!mantissa_overflow) {
      out->as.number.is_integer = true;
      out->as.number.integer = neg ? -(int64_t)mantissa : (int64_t)mantissa;
    } else {
      uint64_t limit = neg ? (uint64_t)INT64_MAX + 1u : (uint64_t)INT64_MAX;
      uint64_t mag = 0;
      bool fits = true;
      for (size_t i = start + (neg ? 1u : 0u); i < end; i++) {
        uint64_t digit = (uint64_t)(s[i] - '0');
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
    if (s->hash == slot.hash && s->obj == slot.obj && s->len == slot.len &&
        memcmp(s->key, slot.key, slot.len) == 0) {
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

static inline bool enter(TtJsoncParser *p) {
  if (p->depth >= TT_JSONC_MAX_DEPTH) {
    return fail_at(p, p->line, p->col, "nesting too deep (limit %d)", TT_JSONC_MAX_DEPTH);
  }
  p->depth++;
  p->pos++;
  p->col++;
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
      if (p->value_count == p->value_cap) {
        TtJsoncValue *values = grow_buf(p->values, p->values_inline, &p->value_cap, p->value_count,
                                        p->value_count + 1, sizeof(TtJsoncValue));
        if (!values) {
          return fail_oom(p);
        }
        p->values = values;
      }
      p->values[p->value_count++] = item;
      if (!skip_space(p)) {
        return false;
      }
      int c = peek(p);
      if (c == ',') {
        p->pos++;
        p->col++;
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
  p->pos++;
  p->col++;
  p->depth--;
  size_t count = p->value_count - base;
  out->kind = TT_JSONC_ARRAY;
  out->as.array.items = NULL;
  out->as.array.count = count;
  if (count) {
    if (count > SIZE_MAX / sizeof(TtJsoncValue)) {
      return fail_oom(p);
    }
    TtJsoncValue *items = arena_alloc_aligned(p, count * sizeof(TtJsoncValue));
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
  uint32_t obj = 0;
  bool use_hash = false;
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
      bool dup = false;
      size_t cur_count = p->member_count - base;
      if (!use_hash) {
        if (cur_count < TT_JSONC_SMALL_OBJ_LIMIT) {
          for (size_t i = base; i < p->member_count; i++) {
            const TtJsoncMember *prev = &p->members[i];
            if (prev->key_len == member.key_len &&
                memcmp(prev->key, member.key, member.key_len) == 0) {
              dup = true;
              break;
            }
          }
        } else {
          use_hash = true;
          obj = ++p->next_obj;
          for (size_t i = base; i < p->member_count; i++) {
            bool ignored = false;
            if (!key_insert(p, p->members[i].key, p->members[i].key_len, obj, &ignored)) {
              return false;
            }
          }
          if (!key_insert(p, member.key, member.key_len, obj, &dup)) {
            return false;
          }
        }
      } else {
        if (!key_insert(p, member.key, member.key_len, obj, &dup)) {
          return false;
        }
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
      p->pos++;
      p->col++;
      if (!skip_space(p)) {
        return false;
      }
      if (!parse_value(p, &member.value)) {
        return false;
      }
      if (p->member_count == p->member_cap) {
        TtJsoncMember *members = grow_buf(p->members, p->members_inline, &p->member_cap,
                                          p->member_count, p->member_count + 1,
                                          sizeof(TtJsoncMember));
        if (!members) {
          return fail_oom(p);
        }
        p->members = members;
      }
      p->members[p->member_count++] = member;
      if (!skip_space(p)) {
        return false;
      }
      c = peek(p);
      if (c == ',') {
        p->pos++;
        p->col++;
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
  p->pos++;
  p->col++;
  p->depth--;
  size_t count = p->member_count - base;
  out->kind = TT_JSONC_OBJECT;
  out->as.object.members = NULL;
  out->as.object.count = count;
  if (count) {
    if (count > SIZE_MAX / sizeof(TtJsoncMember)) {
      return fail_oom(p);
    }
    TtJsoncMember *members = arena_alloc_aligned(p, count * sizeof(TtJsoncMember));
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
  const unsigned char *s = p->src;
  size_t len = p->len;
  size_t start = p->pos;
  size_t rem = len - start;
  uint32_t line = p->line;
  uint32_t col = p->col;

  if (rem >= 4 && s[start] == 't' && memcmp(s + start, "true", 4) == 0 &&
      (rem == 4 || !is_ident(s[start + 4]))) {
    p->pos = start + 4;
    p->col = col + 4u;
    out->kind = TT_JSONC_BOOL;
    out->as.boolean = true;
    return true;
  }
  if (rem >= 5 && s[start] == 'f' && memcmp(s + start, "false", 5) == 0 &&
      (rem == 5 || !is_ident(s[start + 5]))) {
    p->pos = start + 5;
    p->col = col + 5u;
    out->kind = TT_JSONC_BOOL;
    out->as.boolean = false;
    return true;
  }
  if (rem >= 4 && s[start] == 'n' && memcmp(s + start, "null", 4) == 0 &&
      (rem == 4 || !is_ident(s[start + 4]))) {
    p->pos = start + 4;
    p->col = col + 4u;
    out->kind = TT_JSONC_NULL;
    return true;
  }

  size_t pos = start;
  while (pos < len && is_ident(s[pos])) {
    pos++;
  }
  p->pos = pos;
  p->col = col + (uint32_t)(pos - start);
  char name[TT_JSONC_SNIPPET_MAX + 4];
  snippet(name, sizeof(name), (const char *)s + start, pos - start);
  return fail_at(p, line, col, "unexpected identifier '%s'", name);
}

static bool parse_value(TtJsoncParser *p, TtJsoncValue *out) {
  out->line = p->line;
  out->col = p->col;
  int c = peek(p);
  switch (c) {
  case '{':
    return parse_object(p, out);
  case '[':
    return parse_array(p, out);
  case '"':
    out->kind = TT_JSONC_STRING;
    return parse_string(p, &out->as.string.data, &out->as.string.len);
  case '-':
  case '0':
  case '1':
  case '2':
  case '3':
  case '4':
  case '5':
  case '6':
  case '7':
  case '8':
  case '9':
    return parse_number(p, out);
  case -1:
    return fail_at(p, p->line, p->col, "unexpected end of input, expected a value");
  case '\'':
    return fail_at(p, p->line, p->col, "single-quoted strings are not allowed");
  default:
    if (is_ident(c)) {
      return parse_word(p, out);
    }
    if (c > 0x20 && c < 0x7F) {
      return fail_at(p, p->line, p->col, "unexpected character '%c'", c);
    }
    return fail_at(p, p->line, p->col, "unexpected byte 0x%02X", (unsigned)c);
  }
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
  p.src = (const unsigned char *)src;
  p.len = src ? len : 0;
  p.pos = 0;
  p.line = 1;
  p.col = 1;
  p.depth = 0;
  p.failed = false;
  p.err = err;
  p.doc = NULL;
  p.arena_ptr = NULL;
  p.arena_end = NULL;
  p.next_block_cap = TT_JSONC_GROW_BLOCK;
  p.values = p.values_inline;
  p.value_count = 0;
  p.value_cap = TT_JSONC_INLINE_VALUES;
  p.members = p.members_inline;
  p.member_count = 0;
  p.member_cap = TT_JSONC_INLINE_MEMBERS;
  p.scratch = p.scratch_inline;
  p.scratch_len = 0;
  p.scratch_cap = TT_JSONC_INLINE_SCRATCH;
  p.keys = NULL;
  p.key_count = 0;
  p.key_cap = 0;
  p.next_obj = 0;
  p.locale_checked = false;
  p.decimal_point = ".";
  p.decimal_point_len = 1;

  if (p.len >= 3 && p.src[0] == 0xEF && p.src[1] == 0xBB && p.src[2] == 0xBF) {
    p.pos = 3;
  }
  if (!skip_space(&p)) {
    return NULL;
  }
  if (p.pos >= p.len) {
    fail_at(&p, p.line, p.col, "empty document");
    return NULL;
  }

  size_t rem = p.len - p.pos;
  size_t init_cap = TT_JSONC_MIN_BLOCK;
  if (rem > (TT_JSONC_MAX_INIT_BLOCK / 6)) {
    init_cap = TT_JSONC_MAX_INIT_BLOCK;
  } else {
    size_t est = rem * 6 + 512;
    if (est > init_cap) {
      init_cap = est;
    }
    if (init_cap > TT_JSONC_MAX_INIT_BLOCK) {
      init_cap = TT_JSONC_MAX_INIT_BLOCK;
    }
  }
  p.doc = malloc(sizeof(TtJsoncDoc) + init_cap);
  if (!p.doc) {
    fail_oom(&p);
    return NULL;
  }
  p.doc->blocks = NULL;
  memset(&p.doc->root, 0, sizeof(p.doc->root));
  p.arena_ptr = (unsigned char *)(p.doc + 1);
  p.arena_end = p.arena_ptr + init_cap;

  bool ok = parse_value(&p, &p.doc->root);
  ok = ok && skip_space(&p);
  if (ok && p.pos < p.len) {
    ok = fail_at(&p, p.line, p.col, "unexpected content after top-level value");
  }
  if (p.values != p.values_inline) {
    free(p.values);
  }
  if (p.members != p.members_inline) {
    free(p.members);
  }
  if (p.scratch != p.scratch_inline) {
    free(p.scratch);
  }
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
  const TtJsoncMember *members = obj->as.object.members;
  size_t count = obj->as.object.count;
  for (size_t i = 0; i < count; i++) {
    const TtJsoncMember *m = &members[i];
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
