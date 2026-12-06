#include "world_state.h"

#include <inttypes.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "components.h"
#include "json_out.h"
#include "schema.h"

#define FNV_OFFSET_BASIS UINT64_C(0xcbf29ce484222325)
#define FNV_PRIME UINT64_C(0x00000100000001b3)
#define CANONICAL_NAN_BITS UINT32_C(0x7fc00000)
#define WORLD_HASH_FORMAT "tattie.world.v1"

bool tt_world_live_entities(const TtWorld *world, TtEntityList *out) {
    out->items = NULL;
    out->count = 0u;
    uint32_t alive = tt_world_entity_count(world);
    if (alive == 0u) {
        return true;
    }
    out->items = malloc((size_t)alive * sizeof *out->items);
    if (out->items == NULL) {
        return false;
    }
    uint32_t next_slot = 0u;
    out->count = tt_world_copy_live_entities_from(world, 0u, out->items, alive, &next_slot);
    return true;
}

void tt_entity_list_free(TtEntityList *list) {
    free(list->items);
    list->items = NULL;
    list->count = 0u;
}

TtEntity tt_world_find_named(TtWorld *world, const char *name, size_t len, size_t *out_matches) {
    return tt_world_find_named_cached(world, name, len, out_matches);
}

void tt_world_write_entity_json(FILE *out, TtWorld *world, TtEntity entity) {
    fputc('{', out);
    bool first = true;
    size_t count = tt_schema_count();
    for (size_t i = 0; i < count; ++i) {
        const TtComponentSchema *schema = tt_schema_at(i);
        TtComponentId id = tt_component_find(world, schema->name);
        if (id == TT_COMPONENT_INVALID) {
            continue;
        }
        const void *data = tt_component_get_const(world, entity, id);
        if (data == NULL) {
            continue;
        }
        if (!first) {
            fputc(',', out);
        }
        first = false;
        tt_json_write_string(out, schema->name);
        fputc(':', out);
        tt_schema_write_component_json(out, schema, data);
    }
    fputc('}', out);
}

void tt_world_print_entity_text(FILE *out, TtWorld *world, TtEntity entity) {
    TtComponentId name_id = tt_world_builtin_component(world, TT_BUILTIN_NAME);
    const TtName *name =
        name_id != TT_COMPONENT_INVALID ? tt_component_get_const(world, entity, name_id) : NULL;
    fprintf(out, "%s\n", name != NULL ? name->value : "(unnamed)");
    size_t count = tt_schema_count();
    for (size_t i = 0; i < count; ++i) {
        const TtComponentSchema *schema = tt_schema_at(i);
        if (schema->shorthand) {
            continue;
        }
        TtComponentId id = tt_component_find(world, schema->name);
        if (id == TT_COMPONENT_INVALID) {
            continue;
        }
        const void *data = tt_component_get_const(world, entity, id);
        if (data == NULL) {
            continue;
        }
        fprintf(out, "  %s\n", schema->name);
        int width = 0;
        for (size_t f = 0; f < schema->field_count; ++f) {
            int len = (int)strlen(schema->fields[f].name);
            width = len > width ? len : width;
        }
        for (size_t f = 0; f < schema->field_count; ++f) {
            fprintf(out, "    %-*s  ", width, schema->fields[f].name);
            tt_schema_print_field_text(out, &schema->fields[f], data);
            fputc('\n', out);
        }
    }
}

typedef struct {
    const TtFieldDesc *fields;
    const char *name;
    size_t name_len;
    size_t field_count;
    size_t field_name_lens[TT_SCHEMA_MAX_FIELDS];
    uint8_t field_float_counts[TT_SCHEMA_MAX_FIELDS];
    TtPoolView pool;
} ActiveHashSchema;

static uint64_t hash_byte_val(uint64_t h, unsigned char byte) {
    return (h ^ byte) * FNV_PRIME;
}

static uint64_t hash_u32_val(uint64_t h, uint32_t value) {
    h = (h ^ (unsigned char)(value & 0xffu)) * FNV_PRIME;
    h = (h ^ (unsigned char)((value >> 8u) & 0xffu)) * FNV_PRIME;
    h = (h ^ (unsigned char)((value >> 16u) & 0xffu)) * FNV_PRIME;
    h = (h ^ (unsigned char)((value >> 24u) & 0xffu)) * FNV_PRIME;
    return h;
}

static uint64_t hash_u64_val(uint64_t h, uint64_t value) {
    h = hash_u32_val(h, (uint32_t)(value & UINT32_MAX));
    h = hash_u32_val(h, (uint32_t)(value >> 32u));
    return h;
}

static uint64_t hash_text_val(uint64_t h, const char *text, size_t len) {
    h = hash_u32_val(h, (uint32_t)len);
    for (size_t i = 0u; i < len; ++i) {
        h = (h ^ (unsigned char)text[i]) * FNV_PRIME;
    }
    return h;
}

static uint64_t hash_float_val(uint64_t h, float value) {
    uint32_t bits;
    memcpy(&bits, &value, sizeof bits);
    if ((bits & UINT32_C(0x7f800000)) == UINT32_C(0x7f800000) &&
        (bits & UINT32_C(0x007fffff)) != 0u) {
        bits = CANONICAL_NAN_BITS;
    }
    return hash_u32_val(h, bits);
}

static uint8_t field_type_float_count(TtFieldType type) {
    switch (type) {
    case TT_FIELD_FLOAT:
        return 1u;
    case TT_FIELD_VEC3:
        return 3u;
    case TT_FIELD_VEC4:
    case TT_FIELD_QUAT:
        return 4u;
    case TT_FIELD_STRING:
    case TT_FIELD_BOOL:
        return 0u;
    }
    return 0u;
}

static uint64_t hash_active_component(uint64_t h, const ActiveHashSchema *active,
                                      const unsigned char *data) {
    h = hash_text_val(h, active->name, active->name_len);
    size_t field_count = active->field_count;
    const TtFieldDesc *fields = active->fields;
    for (size_t f = 0u; f < field_count; ++f) {
        const TtFieldDesc *field = &fields[f];
        h = hash_text_val(h, field->name, active->field_name_lens[f]);
        if (field->type == TT_FIELD_STRING) {
            const char *text = (const char *)(data + field->offset);
            const char *nul = memchr(text, '\0', field->capacity);
            size_t len = nul != NULL ? (size_t)(nul - text) : field->capacity;
            h = hash_text_val(h, text, len);
        } else if (field->type == TT_FIELD_BOOL) {
            bool b = *(const bool *)(const void *)(data + field->offset);
            h = hash_byte_val(h, b ? 1u : 0u);
        } else {
            const float *values = (const float *)(const void *)(data + field->offset);
            uint8_t count = active->field_float_counts[f];
            for (uint8_t i = 0u; i < count; ++i) {
                h = hash_float_val(h, values[i]);
            }
        }
    }
    return h;
}

uint64_t tt_world_state_hash(TtWorld *world, const TtSim *sim) {
    uint64_t h = FNV_OFFSET_BASIS;
    h = hash_text_val(h, WORLD_HASH_FORMAT, sizeof WORLD_HASH_FORMAT - 1u);
    h = hash_u64_val(h, sim != NULL ? sim->frame : 0u);
    h = hash_u64_val(h, sim != NULL ? sim->rng.state : 0u);
    h = hash_u64_val(h, sim != NULL ? sim->rng.increment : 0u);
    uint32_t alive = tt_world_entity_count(world);
    h = hash_u32_val(h, alive);
    if (alive == 0u) {
        return h;
    }

    ActiveHashSchema active[TT_SCHEMA_MAX_COMPONENTS];
    size_t active_count = 0u;
    size_t schema_count = tt_schema_count();
    for (size_t i = 0u; i < schema_count && active_count < TT_SCHEMA_MAX_COMPONENTS; ++i) {
        const TtComponentSchema *schema = tt_schema_at(i);
        TtComponentId id = tt_component_find(world, schema->name);
        if (id == TT_COMPONENT_INVALID) {
            continue;
        }
        TtPoolView view;
        if (!tt_world_pool_view_const(world, id, &view) || view.count == 0u) {
            continue;
        }
        ActiveHashSchema *dst = &active[active_count++];
        dst->fields = schema->fields;
        dst->name = schema->name;
        dst->name_len = strlen(schema->name);
        dst->field_count = schema->field_count;
        dst->pool = view;
        for (size_t f = 0u; f < schema->field_count && f < TT_SCHEMA_MAX_FIELDS; ++f) {
            dst->field_name_lens[f] = strlen(schema->fields[f].name);
            dst->field_float_counts[f] = field_type_float_count(schema->fields[f].type);
        }
    }

    TtEntity batch[256];
    uint32_t next_slot = 0u;
    uint32_t seen = 0u;
    while (seen < alive) {
        uint32_t batch_count =
            tt_world_copy_live_entities_from(world, next_slot, batch, 256u, &next_slot);
        if (batch_count == 0u) {
            break;
        }
        seen += batch_count;
        for (uint32_t b = 0u; b < batch_count; ++b) {
            TtEntity entity = batch[b];
            uint32_t index = entity & TT_ENTITY_INDEX_MASK;
            h = hash_u32_val(h, index);
            h = hash_u32_val(h, (entity >> TT_ENTITY_INDEX_BITS) & TT_ENTITY_GENERATION_MASK);
            for (size_t s = 0u; s < active_count; ++s) {
                const TtPoolView *pool = &active[s].pool;
                if (index >= pool->sparse_capacity) {
                    continue;
                }
                uint32_t dense = pool->sparse[index];
                if (dense >= pool->count || pool->dense_entities[dense] != entity) {
                    continue;
                }
                h = hash_active_component(
                    h, &active[s], pool->dense_data + (size_t)dense * pool->stride);
            }
        }
    }
    return h;
}

void tt_format_hash(char *buf, size_t size, uint64_t hash) {
    snprintf(buf, size, "%016" PRIx64, hash);
}
