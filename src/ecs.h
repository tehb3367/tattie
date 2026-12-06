#ifndef TATTIE_ECS_H
#define TATTIE_ECS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef uint32_t TtEntity;
typedef uint32_t TtComponentId;
typedef struct TtWorld TtWorld;
typedef void (*TtSystemFn)(TtWorld *world, float dt, void *user);

#define TT_ENTITY_INDEX_BITS 20u
#define TT_ENTITY_GENERATION_BITS 12u
#define TT_ENTITY_INDEX_MASK ((1u << TT_ENTITY_INDEX_BITS) - 1u)
#define TT_ENTITY_GENERATION_MASK ((1u << TT_ENTITY_GENERATION_BITS) - 1u)
#define TT_ENTITY_MAX_COUNT (1u << TT_ENTITY_INDEX_BITS)
#define TT_ENTITY_NULL ((TtEntity)0)

#define TT_COMPONENT_INVALID ((TtComponentId)UINT32_MAX)
#define TT_COMPONENT_MAX_ALIGNMENT 256u

#define TT_QUERY_MAX_TERMS 8u

typedef struct TtQuery {
    TtWorld *world;
    TtComponentId terms[TT_QUERY_MAX_TERMS];
    void *term_data[TT_QUERY_MAX_TERMS];
    uint32_t term_count;
    uint32_t driving_term;
    uint32_t unvisited_count;
    TtEntity entity;
} TtQuery;

TtWorld *tt_world_create(void);
void tt_world_destroy(TtWorld *world);

TtEntity tt_entity_create(TtWorld *world);
bool tt_entity_destroy(TtWorld *world, TtEntity entity);
bool tt_entity_destroy_deferred(TtWorld *world, TtEntity entity);
void tt_world_flush_deferred_destroys(TtWorld *world);
bool tt_entity_is_alive(const TtWorld *world, TtEntity entity);
uint32_t tt_entity_index(TtEntity entity);
uint32_t tt_entity_generation(TtEntity entity);
uint32_t tt_world_entity_count(const TtWorld *world);
uint32_t tt_world_slot_count(const TtWorld *world);
TtEntity tt_world_entity_at_slot(const TtWorld *world, uint32_t index);
void tt_world_set_context(TtWorld *world, void *context);
void *tt_world_context(const TtWorld *world);

TtComponentId tt_component_register(TtWorld *world, const char *name, size_t size, size_t alignment);
TtComponentId tt_component_find(const TtWorld *world, const char *name);
const char *tt_component_name(const TtWorld *world, TtComponentId component);
size_t tt_component_size(const TtWorld *world, TtComponentId component);
uint32_t tt_world_component_type_count(const TtWorld *world);
uint32_t tt_component_instance_count(const TtWorld *world, TtComponentId component);

void *tt_component_add(TtWorld *world, TtEntity entity, TtComponentId component);
void *tt_component_set(TtWorld *world, TtEntity entity, TtComponentId component, const void *value);
void *tt_component_get(TtWorld *world, TtEntity entity, TtComponentId component);
bool tt_component_has(const TtWorld *world, TtEntity entity, TtComponentId component);
bool tt_component_remove(TtWorld *world, TtEntity entity, TtComponentId component);

TtQuery tt_query_begin(TtWorld *world, const TtComponentId *terms, uint32_t term_count);
bool tt_query_next(TtQuery *query);
void *tt_query_term(const TtQuery *query, uint32_t term_index);

bool tt_system_register(TtWorld *world, const char *name, TtSystemFn fn, void *user);
uint32_t tt_world_system_count(const TtWorld *world);
const char *tt_system_name(const TtWorld *world, uint32_t system_index);
void tt_world_run_systems(TtWorld *world, float dt);

#endif
