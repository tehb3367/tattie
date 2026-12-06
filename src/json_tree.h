#ifndef TATTIE_JSON_TREE_H
#define TATTIE_JSON_TREE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "jsonc.h"
#include "strbuf.h"

typedef struct TtJsonTreeSlab TtJsonTreeSlab;
typedef struct TtJsonNode TtJsonNode;

struct TtJsonNode {
    TtJsoncKind kind;
    bool boolean;
    bool is_integer;
    uint8_t alloc_flags;
    char *key;
    size_t key_len;
    double number;
    int64_t integer;
    char *text;
    size_t text_len;
    TtJsonNode **items;
    size_t count;
    size_t capacity;
    TtJsonTreeSlab *slab;
};

TtJsonNode *tt_json_node_from_jsonc(const TtJsoncValue *value);
TtJsonNode *tt_json_node_new(TtJsoncKind kind);
TtJsonNode *tt_json_node_string(const char *text);
TtJsonNode *tt_json_node_int(int64_t value);
void tt_json_node_free(TtJsonNode *node);

bool tt_json_node_insert(TtJsonNode *container, size_t index, TtJsonNode *child);
bool tt_json_node_push(TtJsonNode *container, TtJsonNode *child);
bool tt_json_node_set(TtJsonNode *object, const char *key, TtJsonNode *child);
void tt_json_node_remove(TtJsonNode *container, size_t index);
TtJsonNode *tt_json_node_get(const TtJsonNode *object, const char *key);
bool tt_json_node_is_string(const TtJsonNode *node, const char *text);

bool tt_json_node_write_pretty(const TtJsonNode *node, TtStrBuf *out);
bool tt_json_node_write_compact(const TtJsonNode *node, TtStrBuf *out);

#endif
