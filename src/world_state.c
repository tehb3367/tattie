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
    uint32_t slots = tt_world_slot_count(world);
    for (uint32_t index = 0; index < slots && out->count < alive; ++index) {
        TtEntity entity = tt_world_entity_at_slot(world, index);
        if (entity != TT_ENTITY_NULL) {
            out->items[out->count++] = entity;
        }
    }
    return true;
}

void tt_entity_list_free(TtEntityList *list) {
    free(list->items);
    list->items = NULL;
    list->count = 0u;
}

TtEntity tt_world_find_named(TtWorld *world, const char *name, size_t len, size_t *out_matches) {
    TtEntity found = TT_ENTITY_NULL;
    size_t matches = 0u;
    TtComponentId name_id = tt_component_find(world, TT_NAME_COMPONENT);
    uint32_t slots = tt_world_slot_count(world);
    for (uint32_t index = 0; name_id != TT_COMPONENT_INVALID && index < slots; ++index) {
        TtEntity entity = tt_world_entity_at_slot(world, index);
        if (entity == TT_ENTITY_NULL) {
            continue;
        }
        const TtName *entity_name = tt_component_get(world, entity, name_id);
        if (entity_name == NULL || strlen(entity_name->value) != len ||
            memcmp(entity_name->value, name, len) != 0) {
            continue;
        }
        if (matches == 0u) {
            found = entity;
        }
        ++matches;
    }
    if (out_matches != NULL) {
        *out_matches = matches;
    }
    return found;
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
        const void *data = tt_component_get(world, entity, id);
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
    TtComponentId name_id = tt_component_find(world, TT_NAME_COMPONENT);
    const TtName *name =
        name_id != TT_COMPONENT_INVALID ? tt_component_get(world, entity, name_id) : NULL;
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
        const void *data = tt_component_get(world, entity, id);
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

static void hash_byte(uint64_t *hash, unsigned char byte) {
    *hash = (*hash ^ byte) * FNV_PRIME;
}

static void hash_u32(uint64_t *hash, uint32_t value) {
    for (unsigned int shift = 0u; shift < 32u; shift += 8u) {
        hash_byte(hash, (unsigned char)((value >> shift) & 0xffu));
    }
}

static void hash_u64(uint64_t *hash, uint64_t value) {
    for (unsigned int shift = 0u; shift < 64u; shift += 8u) {
        hash_byte(hash, (unsigned char)((value >> shift) & 0xffu));
    }
}

static void hash_text(uint64_t *hash, const char *text, size_t len) {
    hash_u32(hash, (uint32_t)len);
    for (size_t i = 0; i < len; ++i) {
        hash_byte(hash, (unsigned char)text[i]);
    }
}

static void hash_float(uint64_t *hash, float value) {
    uint32_t bits = CANONICAL_NAN_BITS;
    if (!isnan(value)) {
        memcpy(&bits, &value, sizeof bits);
    }
    hash_u32(hash, bits);
}

static void hash_field(uint64_t *hash, const TtFieldDesc *field, const void *data) {
    hash_text(hash, field->name, strlen(field->name));
    if (field->type == TT_FIELD_STRING) {
        size_t len = 0u;
        const char *text = tt_schema_field_string(field, data, &len);
        hash_text(hash, text, len);
        return;
    }
    if (field->type == TT_FIELD_BOOL) {
        hash_byte(hash, tt_schema_field_bool(field, data) ? 1u : 0u);
        return;
    }
    const float *values = tt_schema_field_floats(field, data);
    size_t count = tt_schema_field_float_count(field);
    for (size_t i = 0; i < count; ++i) {
        hash_float(hash, values[i]);
    }
}

static void hash_entity(uint64_t *hash, TtWorld *world, TtEntity entity) {
    hash_u32(hash, tt_entity_index(entity));
    hash_u32(hash, tt_entity_generation(entity));
    size_t count = tt_schema_count();
    for (size_t i = 0; i < count; ++i) {
        const TtComponentSchema *schema = tt_schema_at(i);
        TtComponentId id = tt_component_find(world, schema->name);
        const void *data = id != TT_COMPONENT_INVALID ? tt_component_get(world, entity, id) : NULL;
        if (data == NULL) {
            continue;
        }
        hash_text(hash, schema->name, strlen(schema->name));
        for (size_t f = 0; f < schema->field_count; ++f) {
            hash_field(hash, &schema->fields[f], data);
        }
    }
}

uint64_t tt_world_state_hash(TtWorld *world, const TtSim *sim) {
    uint64_t hash = FNV_OFFSET_BASIS;
    hash_text(&hash, WORLD_HASH_FORMAT, strlen(WORLD_HASH_FORMAT));
    hash_u64(&hash, sim != NULL ? sim->frame : 0u);
    hash_u64(&hash, sim != NULL ? sim->rng.state : 0u);
    hash_u64(&hash, sim != NULL ? sim->rng.increment : 0u);
    hash_u32(&hash, tt_world_entity_count(world));
    uint32_t slots = tt_world_slot_count(world);
    for (uint32_t index = 0; index < slots; ++index) {
        TtEntity entity = tt_world_entity_at_slot(world, index);
        if (entity != TT_ENTITY_NULL) {
            hash_entity(&hash, world, entity);
        }
    }
    return hash;
}

void tt_format_hash(char *buf, size_t size, uint64_t hash) {
    snprintf(buf, size, "%016" PRIx64, hash);
}
