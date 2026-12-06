#ifndef TATTIE_WORLD_STATE_H
#define TATTIE_WORLD_STATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "ecs.h"
#include "sim.h"

#define TT_HASH_TEXT_CAPACITY 17u

typedef struct TtEntityList {
    TtEntity *items;
    size_t count;
} TtEntityList;

bool tt_world_live_entities(const TtWorld *world, TtEntityList *out);
void tt_entity_list_free(TtEntityList *list);
TtEntity tt_world_find_named(TtWorld *world, const char *name, size_t len, size_t *out_matches);

void tt_world_write_entity_json(FILE *out, TtWorld *world, TtEntity entity);
void tt_world_print_entity_text(FILE *out, TtWorld *world, TtEntity entity);

uint64_t tt_world_state_hash(TtWorld *world, const TtSim *sim);
void tt_format_hash(char *buf, size_t size, uint64_t hash);

#endif
