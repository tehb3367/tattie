#include "json_tree.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TT_JSON_INDENT 2u
#define TT_JSON_NUMBER_CAPACITY 40u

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
    for (size_t i = 0; i < node->count; ++i) {
        tt_json_node_free(node->items[i]);
    }
    free(node->items);
    free(node->key);
    free(node->text);
    free(node);
}

bool tt_json_node_insert(TtJsonNode *container, size_t index, TtJsonNode *child) {
    if (child == NULL || index > container->count) {
        tt_json_node_free(child);
        return false;
    }
    if (container->count == container->capacity) {
        size_t next = container->capacity == 0u ? 4u : container->capacity * 2u;
        TtJsonNode **grown = realloc(container->items, next * sizeof *grown);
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

static bool key_equals(const TtJsonNode *node, const char *key) {
    size_t len = strlen(key);
    return node->key != NULL && node->key_len == len && memcmp(node->key, key, len) == 0;
}

TtJsonNode *tt_json_node_get(const TtJsonNode *object, const char *key) {
    if (object == NULL || object->kind != TT_JSONC_OBJECT) {
        return NULL;
    }
    for (size_t i = 0; i < object->count; ++i) {
        if (key_equals(object->items[i], key)) {
            return object->items[i];
        }
    }
    return NULL;
}

bool tt_json_node_set(TtJsonNode *object, const char *key, TtJsonNode *child) {
    if (child == NULL) {
        return false;
    }
    free(child->key);
    child->key_len = strlen(key);
    child->key = copy_bytes(key, child->key_len);
    if (child->key == NULL) {
        tt_json_node_free(child);
        return false;
    }
    for (size_t i = 0; i < object->count; ++i) {
        if (key_equals(object->items[i], key)) {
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

TtJsonNode *tt_json_node_from_jsonc(const TtJsoncValue *value) {
    TtJsonNode *node = tt_json_node_new(value->kind);
    if (node == NULL) {
        return NULL;
    }
    bool ok = true;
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
        node->text = copy_bytes(value->as.string.data, value->as.string.len);
        ok = node->text != NULL;
        break;
    case TT_JSONC_ARRAY:
        for (size_t i = 0; ok && i < value->as.array.count; ++i) {
            ok = tt_json_node_push(node, tt_json_node_from_jsonc(&value->as.array.items[i]));
        }
        break;
    case TT_JSONC_OBJECT:
        for (size_t i = 0; ok && i < value->as.object.count; ++i) {
            const TtJsoncMember *member = &value->as.object.members[i];
            TtJsonNode *child = tt_json_node_from_jsonc(&member->value);
            if (child != NULL) {
                child->key_len = member->key_len;
                child->key = copy_bytes(member->key, member->key_len);
            }
            if (child != NULL && child->key == NULL) {
                tt_json_node_free(child);
                child = NULL;
            }
            ok = tt_json_node_push(node, child);
        }
        break;
    }
    if (!ok) {
        tt_json_node_free(node);
        return NULL;
    }
    return node;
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
    bool ok = tt_sb_append_n(out, "\n", 1u);
    for (size_t i = 0; ok && i < depth * TT_JSON_INDENT; ++i) {
        ok = tt_sb_append_n(out, " ", 1u);
    }
    return ok;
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
