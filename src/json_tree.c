#include "json_tree.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TT_JSON_INDENT 2u
#define TT_JSON_NUMBER_CAPACITY 40u

#define TT_NODE_IN_SLAB ((uint8_t)1u)
#define TT_NODE_SLAB_ROOT ((uint8_t)2u)
#define TT_NODE_ITEMS_IN_SLAB ((uint8_t)4u)
#define TT_NODE_KEY_IN_SLAB ((uint8_t)8u)
#define TT_NODE_TEXT_IN_SLAB ((uint8_t)16u)

struct TtJsonTreeSlab {
    bool dirty;
};

typedef struct TreeStats {
    size_t nodes;
    size_t ptrs;
    size_t str_bytes;
    bool overflow;
} TreeStats;

typedef struct TreeBuilder {
    TtJsonTreeSlab *slab;
    TtJsonNode *next_node;
    TtJsonNode **next_ptr;
    char *next_str;
} TreeBuilder;

static char *copy_bytes(const char *text, size_t len) {
    char *copy = malloc(len + 1u);
    if (copy == NULL) {
        return NULL;
    }
    if (len > 0u) {
        memcpy(copy, text, len);
    }
    copy[len] = '\0';
    return copy;
}

TtJsonNode *tt_json_node_new(TtJsoncKind kind) {
    TtJsonNode *node = calloc(1u, sizeof *node);
    if (node != NULL) {
        node->kind = kind;
    }
    return node;
}

TtJsonNode *tt_json_node_string(const char *text) {
    TtJsonNode *node = tt_json_node_new(TT_JSONC_STRING);
    if (node == NULL) {
        return NULL;
    }
    node->text_len = strlen(text);
    node->text = copy_bytes(text, node->text_len);
    if (node->text == NULL) {
        free(node);
        return NULL;
    }
    return node;
}

TtJsonNode *tt_json_node_int(int64_t value) {
    TtJsonNode *node = tt_json_node_new(TT_JSONC_NUMBER);
    if (node != NULL) {
        node->integer = value;
        node->number = (double)value;
        node->is_integer = true;
    }
    return node;
}

void tt_json_node_free(TtJsonNode *node) {
    if (node == NULL) {
        return;
    }
    if ((node->alloc_flags & TT_NODE_IN_SLAB) != 0u && !node->slab->dirty) {
        if ((node->alloc_flags & TT_NODE_SLAB_ROOT) != 0u) {
            free(node->slab);
        }
        return;
    }
    for (size_t i = 0; i < node->count; ++i) {
        tt_json_node_free(node->items[i]);
    }
    if ((node->alloc_flags & TT_NODE_ITEMS_IN_SLAB) == 0u) {
        free(node->items);
    }
    if ((node->alloc_flags & TT_NODE_KEY_IN_SLAB) == 0u) {
        free(node->key);
    }
    if ((node->alloc_flags & TT_NODE_TEXT_IN_SLAB) == 0u) {
        free(node->text);
    }
    if ((node->alloc_flags & TT_NODE_SLAB_ROOT) != 0u) {
        free(node->slab);
    } else if ((node->alloc_flags & TT_NODE_IN_SLAB) == 0u) {
        free(node);
    }
}

bool tt_json_node_insert(TtJsonNode *container, size_t index, TtJsonNode *child) {
    if (child == NULL || index > container->count) {
        tt_json_node_free(child);
        return false;
    }
    if (container->slab != NULL && child->slab != container->slab) {
        container->slab->dirty = true;
    }
    if (container->count == container->capacity) {
        size_t next = container->capacity == 0u ? 4u : container->capacity * 2u;
        TtJsonNode **grown;
        if ((container->alloc_flags & TT_NODE_ITEMS_IN_SLAB) != 0u) {
            grown = malloc(next * sizeof *grown);
            if (grown != NULL && container->count > 0u) {
                memcpy(grown, container->items, container->count * sizeof *grown);
            }
            if (grown != NULL) {
                container->alloc_flags &= (uint8_t)~TT_NODE_ITEMS_IN_SLAB;
                if (container->slab != NULL) {
                    container->slab->dirty = true;
                }
            }
        } else {
            grown = realloc(container->items, next * sizeof *grown);
        }
        if (grown == NULL) {
            tt_json_node_free(child);
            return false;
        }
        container->items = grown;
        container->capacity = next;
    }
    memmove(container->items + index + 1u, container->items + index,
            (container->count - index) * sizeof *container->items);
    container->items[index] = child;
    container->count += 1u;
    return true;
}

bool tt_json_node_push(TtJsonNode *container, TtJsonNode *child) {
    return tt_json_node_insert(container, container->count, child);
}

void tt_json_node_remove(TtJsonNode *container, size_t index) {
    if (index >= container->count) {
        return;
    }
    tt_json_node_free(container->items[index]);
    memmove(container->items + index, container->items + index + 1u,
            (container->count - index - 1u) * sizeof *container->items);
    container->count -= 1u;
}

static bool key_equals_len(const TtJsonNode *node, const char *key, size_t len) {
    return node->key != NULL && node->key_len == len && memcmp(node->key, key, len) == 0;
}

TtJsonNode *tt_json_node_get(const TtJsonNode *object, const char *key) {
    if (object == NULL || object->kind != TT_JSONC_OBJECT) {
        return NULL;
    }
    size_t len = strlen(key);
    for (size_t i = 0; i < object->count; ++i) {
        if (key_equals_len(object->items[i], key, len)) {
            return object->items[i];
        }
    }
    return NULL;
}

bool tt_json_node_set(TtJsonNode *object, const char *key, TtJsonNode *child) {
    if (child == NULL) {
        return false;
    }
    if ((child->alloc_flags & TT_NODE_KEY_IN_SLAB) == 0u) {
        free(child->key);
    } else {
        child->alloc_flags &= (uint8_t)~TT_NODE_KEY_IN_SLAB;
    }
    if (child->slab != NULL) {
        child->slab->dirty = true;
    }
    if (object->slab != NULL) {
        object->slab->dirty = true;
    }
    size_t len = strlen(key);
    child->key_len = len;
    child->key = copy_bytes(key, len);
    if (child->key == NULL) {
        tt_json_node_free(child);
        return false;
    }
    for (size_t i = 0; i < object->count; ++i) {
        if (key_equals_len(object->items[i], key, len)) {
            tt_json_node_free(object->items[i]);
            object->items[i] = child;
            return true;
        }
    }
    return tt_json_node_push(object, child);
}

bool tt_json_node_is_string(const TtJsonNode *node, const char *text) {
    size_t len = strlen(text);
    return node != NULL && node->kind == TT_JSONC_STRING && node->text_len == len &&
           memcmp(node->text, text, len) == 0;
}

static void add_size(size_t *acc, size_t delta, bool *overflow) {
    if (delta > SIZE_MAX - *acc) {
        *overflow = true;
    } else {
        *acc += delta;
    }
}

static void count_tree(const TtJsoncValue *value, TreeStats *st) {
    add_size(&st->nodes, 1u, &st->overflow);
    switch (value->kind) {
    case TT_JSONC_NULL:
    case TT_JSONC_BOOL:
    case TT_JSONC_NUMBER:
        break;
    case TT_JSONC_STRING:
        add_size(&st->str_bytes, value->as.string.len, &st->overflow);
        add_size(&st->str_bytes, 1u, &st->overflow);
        break;
    case TT_JSONC_ARRAY:
        add_size(&st->ptrs, value->as.array.count, &st->overflow);
        for (size_t i = 0; i < value->as.array.count; ++i) {
            count_tree(&value->as.array.items[i], st);
        }
        break;
    case TT_JSONC_OBJECT:
        add_size(&st->ptrs, value->as.object.count, &st->overflow);
        for (size_t i = 0; i < value->as.object.count; ++i) {
            const TtJsoncMember *m = &value->as.object.members[i];
            add_size(&st->str_bytes, m->key_len, &st->overflow);
            add_size(&st->str_bytes, 1u, &st->overflow);
            count_tree(&m->value, st);
        }
        break;
    }
}

static char *slab_copy_str(TreeBuilder *b, const char *text, size_t len) {
    char *dst = b->next_str;
    if (len > 0u) {
        memcpy(dst, text, len);
    }
    dst[len] = '\0';
    b->next_str = dst + len + 1u;
    return dst;
}

static TtJsonNode *build_slab_node(const TtJsoncValue *value, TreeBuilder *b, const char *key,
                                   size_t key_len) {
    TtJsonNode *node = b->next_node++;
    node->kind = value->kind;
    node->boolean = false;
    node->number = 0.0;
    node->integer = 0;
    node->is_integer = false;
    node->text = NULL;
    node->text_len = 0u;
    node->items = NULL;
    node->count = 0u;
    node->capacity = 0u;
    node->slab = b->slab;
    node->alloc_flags = TT_NODE_IN_SLAB;
    if (key != NULL) {
        node->key = slab_copy_str(b, key, key_len);
        node->key_len = key_len;
        node->alloc_flags |= TT_NODE_KEY_IN_SLAB;
    } else {
        node->key = NULL;
        node->key_len = 0u;
    }
    switch (value->kind) {
    case TT_JSONC_NULL:
        break;
    case TT_JSONC_BOOL:
        node->boolean = value->as.boolean;
        break;
    case TT_JSONC_NUMBER:
        node->number = value->as.number.value;
        node->integer = value->as.number.integer;
        node->is_integer = value->as.number.is_integer;
        break;
    case TT_JSONC_STRING:
        node->text_len = value->as.string.len;
        node->text = slab_copy_str(b, value->as.string.data, value->as.string.len);
        node->alloc_flags |= TT_NODE_TEXT_IN_SLAB;
        break;
    case TT_JSONC_ARRAY: {
        size_t count = value->as.array.count;
        if (count > 0u) {
            TtJsonNode **items = b->next_ptr;
            b->next_ptr += count;
            node->items = items;
            node->count = count;
            node->capacity = count;
            node->alloc_flags |= TT_NODE_ITEMS_IN_SLAB;
            for (size_t i = 0; i < count; ++i) {
                items[i] = build_slab_node(&value->as.array.items[i], b, NULL, 0u);
            }
        }
        break;
    }
    case TT_JSONC_OBJECT: {
        size_t count = value->as.object.count;
        if (count > 0u) {
            TtJsonNode **items = b->next_ptr;
            b->next_ptr += count;
            node->items = items;
            node->count = count;
            node->capacity = count;
            node->alloc_flags |= TT_NODE_ITEMS_IN_SLAB;
            for (size_t i = 0; i < count; ++i) {
                const TtJsoncMember *m = &value->as.object.members[i];
                items[i] = build_slab_node(&m->value, b, m->key, m->key_len);
            }
        }
        break;
    }
    }
    return node;
}

static size_t align_up(size_t value, size_t align) {
    return (value + align - 1u) & ~(align - 1u);
}

TtJsonNode *tt_json_node_from_jsonc(const TtJsoncValue *value) {
    TreeStats st = {0u, 0u, 0u, false};
    count_tree(value, &st);
    if (st.overflow || st.nodes > SIZE_MAX / sizeof(TtJsonNode) ||
        st.ptrs > SIZE_MAX / sizeof(TtJsonNode *)) {
        return NULL;
    }
    size_t nodes_off = align_up(sizeof(TtJsonTreeSlab), _Alignof(TtJsonNode));
    size_t nodes_bytes = st.nodes * sizeof(TtJsonNode);
    size_t ptrs_bytes = st.ptrs * sizeof(TtJsonNode *);
    if (nodes_bytes > SIZE_MAX - nodes_off) {
        return NULL;
    }
    size_t ptrs_off = align_up(nodes_off + nodes_bytes, _Alignof(TtJsonNode *));
    if (ptrs_bytes > SIZE_MAX - ptrs_off) {
        return NULL;
    }
    size_t str_off = ptrs_off + ptrs_bytes;
    if (st.str_bytes > SIZE_MAX - str_off) {
        return NULL;
    }
    size_t total = str_off + st.str_bytes;
    unsigned char *mem = malloc(total);
    if (mem == NULL) {
        return NULL;
    }
    TtJsonTreeSlab *slab = (TtJsonTreeSlab *)(void *)mem;
    slab->dirty = false;
    TreeBuilder b;
    b.slab = slab;
    b.next_node = (TtJsonNode *)(void *)(mem + nodes_off);
    b.next_ptr = (TtJsonNode **)(void *)(mem + ptrs_off);
    b.next_str = (char *)(mem + str_off);
    TtJsonNode *root = build_slab_node(value, &b, NULL, 0u);
    root->alloc_flags |= TT_NODE_SLAB_ROOT;
    return root;
}

static bool write_number(const TtJsonNode *node, TtStrBuf *out) {
    if (node->is_integer) {
        return tt_sb_appendf(out, "%" PRId64, node->integer);
    }
    if (!isfinite(node->number)) {
        return tt_sb_append(out, "null");
    }
    char text[TT_JSON_NUMBER_CAPACITY];
    for (int precision = 15; precision <= 17; ++precision) {
        snprintf(text, sizeof text, "%.*g", precision, node->number);
        if (strtod(text, NULL) == node->number) {
            break;
        }
    }
    return tt_sb_append(out, text);
}

static bool write_indent(TtStrBuf *out, size_t depth) {
    static const char spaces[] = "                                ";
    if (!tt_sb_append_n(out, "\n", 1u)) {
        return false;
    }
    size_t rem = depth * TT_JSON_INDENT;
    size_t max_chunk = sizeof spaces - 1u;
    while (rem > 0u) {
        size_t chunk = rem > max_chunk ? max_chunk : rem;
        if (!tt_sb_append_n(out, spaces, chunk)) {
            return false;
        }
        rem -= chunk;
    }
    return true;
}

static bool write_node(const TtJsonNode *node, TtStrBuf *out, size_t depth, bool pretty) {
    switch (node->kind) {
    case TT_JSONC_NULL:
        return tt_sb_append(out, "null");
    case TT_JSONC_BOOL:
        return tt_sb_append(out, node->boolean ? "true" : "false");
    case TT_JSONC_NUMBER:
        return write_number(node, out);
    case TT_JSONC_STRING:
        return tt_sb_append_json_string_n(out, node->text, node->text_len);
    case TT_JSONC_ARRAY:
    case TT_JSONC_OBJECT:
        break;
    }
    bool object = node->kind == TT_JSONC_OBJECT;
    if (node->count == 0u) {
        return tt_sb_append(out, object ? "{}" : "[]");
    }
    bool ok = tt_sb_append(out, object ? "{" : "[");
    for (size_t i = 0; ok && i < node->count; ++i) {
        const TtJsonNode *child = node->items[i];
        if (i > 0u) {
            ok = tt_sb_append(out, pretty ? "," : ", ");
        }
        ok = ok && (!pretty || write_indent(out, depth + 1u));
        if (ok && object) {
            ok = tt_sb_append_json_string_n(out, child->key, child->key_len) &&
                 tt_sb_append(out, ": ");
        }
        ok = ok && write_node(child, out, depth + 1u, pretty);
    }
    return ok && (!pretty || write_indent(out, depth)) && tt_sb_append(out, object ? "}" : "]");
}

bool tt_json_node_write_pretty(const TtJsonNode *node, TtStrBuf *out) {
    return write_node(node, out, 0u, true) && tt_sb_append(out, "\n");
}

bool tt_json_node_write_compact(const TtJsonNode *node, TtStrBuf *out) {
    return write_node(node, out, 0u, false);
}
