#ifndef TT_JSONC_H
#define TT_JSONC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define TT_JSONC_MAX_DEPTH 256

typedef enum TtJsoncKind {
  TT_JSONC_NULL,
  TT_JSONC_BOOL,
  TT_JSONC_NUMBER,
  TT_JSONC_STRING,
  TT_JSONC_ARRAY,
  TT_JSONC_OBJECT
} TtJsoncKind;

typedef struct TtJsoncDoc TtJsoncDoc;
typedef struct TtJsoncMember TtJsoncMember;
typedef struct TtJsoncValue TtJsoncValue;

struct TtJsoncValue {
  TtJsoncKind kind;
  uint32_t line;
  uint32_t col;
  union {
    bool boolean;
    struct {
      double value;
      int64_t integer;
      bool is_integer;
    } number;
    struct {
      const char *data;
      size_t len;
    } string;
    struct {
      const TtJsoncValue *items;
      size_t count;
    } array;
    struct {
      const TtJsoncMember *members;
      size_t count;
    } object;
  } as;
};

struct TtJsoncMember {
  const char *key;
  size_t key_len;
  uint32_t key_line;
  uint32_t key_col;
  TtJsoncValue value;
};

typedef struct TtJsoncError {
  uint32_t line;
  uint32_t col;
  char message[128];
} TtJsoncError;

TtJsoncDoc *tt_jsonc_parse(const char *src, size_t len, TtJsoncError *err);
void tt_jsonc_free(TtJsoncDoc *doc);
const TtJsoncValue *tt_jsonc_root(const TtJsoncDoc *doc);

const char *tt_jsonc_kind_name(TtJsoncKind kind);
size_t tt_jsonc_len(const TtJsoncValue *v);
const TtJsoncValue *tt_jsonc_at(const TtJsoncValue *arr, size_t index);
const TtJsoncMember *tt_jsonc_member_at(const TtJsoncValue *obj, size_t index);
const TtJsoncValue *tt_jsonc_get(const TtJsoncValue *obj, const char *key);

bool tt_jsonc_bool(const TtJsoncValue *v, bool def);
double tt_jsonc_number(const TtJsoncValue *v, double def);
int64_t tt_jsonc_int(const TtJsoncValue *v, int64_t def);
const char *tt_jsonc_string(const TtJsoncValue *v, const char *def);

#endif
