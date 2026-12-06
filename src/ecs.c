#include "ecs.h"

#include <stdlib.h>
#include <string.h>

#define ABSENT UINT32_MAX
#define NO_FREE_SLOT UINT32_MAX
#define INITIAL_CAPACITY 8u

typedef struct {
    uint32_t generation;
    uint32_t next_free_slot;
    bool alive;
} EntitySlot;

typedef struct {
    char *name;
    size_t element_size;
    size_t alignment;
    size_t stride;
    uint32_t *sparse;
    uint32_t sparse_capacity;
    TtEntity *dense_entities;
    unsigned char *dense_data;
    unsigned char *dense_data_allocation;
    uint32_t count;
    uint32_t capacity;
} ComponentPool;

typedef struct {
    char *name;
    TtSystemFn fn;
    void *user;
} System;

struct TtWorld {
    EntitySlot *slots;
    uint32_t slot_count;
    uint32_t slot_capacity;
    uint32_t free_head;
    uint32_t free_tail;
    uint32_t alive_count;

    ComponentPool *pools;
    uint32_t pool_count;
    uint32_t pool_capacity;

    System *systems;
    uint32_t system_count;
    uint32_t system_capacity;

    TtEntity *deferred_destroys;
    uint32_t deferred_destroy_count;
    uint32_t deferred_destroy_capacity;

    void *context;
};

static TtEntity make_entity(uint32_t index, uint32_t generation) {
    return (TtEntity)((generation << TT_ENTITY_INDEX_BITS) | index);
}

static uint32_t next_generation(uint32_t generation) {
    uint32_t next = (generation + 1u) & TT_ENTITY_GENERATION_MASK;
    return next == 0u ? 1u : next;
}

static uint32_t grown_capacity(uint32_t current, uint32_t required) {
    uint32_t capacity = current > 0u ? current : INITIAL_CAPACITY;
    while (capacity < required) {
        if (capacity > UINT32_MAX / 2u) {
            return required;
        }
        capacity *= 2u;
    }
    return capacity;
}

static void *resize_array(void *items, uint32_t count, size_t item_size) {
    if (item_size != 0u && (size_t)count > SIZE_MAX / item_size) {
        return NULL;
    }
    return realloc(items, (size_t)count * item_size);
}

static char *copy_string(const char *text) {
    size_t length = strlen(text);
    char *copy = malloc(length + 1u);
    if (copy != NULL) {
        memcpy(copy, text, length + 1u);
    }
    return copy;
}

static bool is_power_of_two(size_t value) {
    return value != 0u && (value & (value - 1u)) == 0u;
}

static bool component_is_valid(const TtWorld *world, TtComponentId component) {
    return world != NULL && component < world->pool_count;
}

static unsigned char *pool_element(const ComponentPool *pool, uint32_t dense_index) {
    return pool->dense_data + (size_t)dense_index * pool->stride;
}

static uint32_t pool_dense_index(const ComponentPool *pool, TtEntity entity) {
    uint32_t index = tt_entity_index(entity);
    if (index >= pool->sparse_capacity) {
        return ABSENT;
    }
    uint32_t dense_index = pool->sparse[index];
    if (dense_index == ABSENT || pool->dense_entities[dense_index] != entity) {
        return ABSENT;
    }
    return dense_index;
}

static bool pool_reserve_sparse(ComponentPool *pool, uint32_t entity_index, uint32_t minimum_capacity) {
    uint32_t required = entity_index + 1u;
    if (required <= pool->sparse_capacity) {
        return true;
    }
    if (required < minimum_capacity) {
        required = minimum_capacity;
    }
    uint32_t new_capacity = grown_capacity(pool->sparse_capacity, required);
    uint32_t *sparse = resize_array(pool->sparse, new_capacity, sizeof *sparse);
    if (sparse == NULL) {
        return false;
    }
    for (uint32_t i = pool->sparse_capacity; i < new_capacity; ++i) {
        sparse[i] = ABSENT;
    }
    pool->sparse = sparse;
    pool->sparse_capacity = new_capacity;
    return true;
}

static bool pool_reserve_dense(ComponentPool *pool, uint32_t required) {
    if (required <= pool->capacity) {
        return true;
    }
    uint32_t new_capacity = grown_capacity(pool->capacity, required);
    if ((size_t)new_capacity > (SIZE_MAX - pool->alignment) / pool->stride) {
        return false;
    }
    TtEntity *entities = resize_array(pool->dense_entities, new_capacity, sizeof *entities);
    if (entities == NULL) {
        return false;
    }
    pool->dense_entities = entities;

    unsigned char *allocation = malloc((size_t)new_capacity * pool->stride + pool->alignment - 1u);
    if (allocation == NULL) {
        return false;
    }
    size_t misalignment = (size_t)((uintptr_t)allocation % pool->alignment);
    unsigned char *data = allocation + (misalignment == 0u ? 0u : pool->alignment - misalignment);
    if (pool->count > 0u) {
        memcpy(data, pool->dense_data, (size_t)pool->count * pool->stride);
    }
    free(pool->dense_data_allocation);
    pool->dense_data_allocation = allocation;
    pool->dense_data = data;
    pool->capacity = new_capacity;
    return true;
}

static void pool_remove_at(ComponentPool *pool, uint32_t dense_index) {
    uint32_t last = pool->count - 1u;
    TtEntity removed = pool->dense_entities[dense_index];
    if (dense_index != last) {
        TtEntity moved = pool->dense_entities[last];
        pool->dense_entities[dense_index] = moved;
        memcpy(pool_element(pool, dense_index), pool_element(pool, last), pool->stride);
        pool->sparse[tt_entity_index(moved)] = dense_index;
    }
    pool->sparse[tt_entity_index(removed)] = ABSENT;
    pool->count = last;
}

static void pool_free(ComponentPool *pool) {
    free(pool->name);
    free(pool->sparse);
    free(pool->dense_entities);
    free(pool->dense_data_allocation);
}

TtWorld *tt_world_create(void) {
    TtWorld *world = calloc(1u, sizeof *world);
    if (world == NULL) {
        return NULL;
    }
    world->free_head = NO_FREE_SLOT;
    world->free_tail = NO_FREE_SLOT;
    return world;
}

void tt_world_destroy(TtWorld *world) {
    if (world == NULL) {
        return;
    }
    for (uint32_t i = 0; i < world->pool_count; ++i) {
        pool_free(&world->pools[i]);
    }
    for (uint32_t i = 0; i < world->system_count; ++i) {
        free(world->systems[i].name);
    }
    free(world->slots);
    free(world->pools);
    free(world->systems);
    free(world->deferred_destroys);
    free(world);
}

uint32_t tt_entity_index(TtEntity entity) {
    return entity & TT_ENTITY_INDEX_MASK;
}

uint32_t tt_entity_generation(TtEntity entity) {
    return (entity >> TT_ENTITY_INDEX_BITS) & TT_ENTITY_GENERATION_MASK;
}

TtEntity tt_entity_create(TtWorld *world) {
    if (world == NULL) {
        return TT_ENTITY_NULL;
    }
    uint32_t index;
    if (world->free_head != NO_FREE_SLOT) {
        index = world->free_head;
        world->free_head = world->slots[index].next_free_slot;
        if (world->free_head == NO_FREE_SLOT) {
            world->free_tail = NO_FREE_SLOT;
        }
    } else {
        if (world->slot_count >= TT_ENTITY_MAX_COUNT) {
            return TT_ENTITY_NULL;
        }
        if (world->slot_count == world->slot_capacity) {
            uint32_t new_capacity = grown_capacity(world->slot_capacity, world->slot_count + 1u);
            EntitySlot *slots = resize_array(world->slots, new_capacity, sizeof *slots);
            if (slots == NULL) {
                return TT_ENTITY_NULL;
            }
            world->slots = slots;
            world->slot_capacity = new_capacity;
        }
        index = world->slot_count++;
        world->slots[index].generation = 1u;
    }
    EntitySlot *slot = &world->slots[index];
    slot->alive = true;
    slot->next_free_slot = NO_FREE_SLOT;
    world->alive_count++;
    return make_entity(index, slot->generation);
}

bool tt_entity_is_alive(const TtWorld *world, TtEntity entity) {
    if (world == NULL) {
        return false;
    }
    uint32_t index = tt_entity_index(entity);
    if (index >= world->slot_count) {
        return false;
    }
    const EntitySlot *slot = &world->slots[index];
    return slot->alive && slot->generation == tt_entity_generation(entity);
}

bool tt_entity_destroy(TtWorld *world, TtEntity entity) {
    if (!tt_entity_is_alive(world, entity)) {
        return false;
    }
    for (uint32_t i = 0; i < world->pool_count; ++i) {
        ComponentPool *pool = &world->pools[i];
        uint32_t dense_index = pool_dense_index(pool, entity);
        if (dense_index != ABSENT) {
            pool_remove_at(pool, dense_index);
        }
    }
    uint32_t index = tt_entity_index(entity);
    EntitySlot *slot = &world->slots[index];
    slot->alive = false;
    slot->generation = next_generation(slot->generation);
    slot->next_free_slot = NO_FREE_SLOT;
    if (world->free_tail == NO_FREE_SLOT) {
        world->free_head = index;
    } else {
        world->slots[world->free_tail].next_free_slot = index;
    }
    world->free_tail = index;
    world->alive_count--;
    return true;
}

bool tt_entity_destroy_deferred(TtWorld *world, TtEntity entity) {
    if (!tt_entity_is_alive(world, entity)) {
        return false;
    }
    if (world->deferred_destroy_count == world->deferred_destroy_capacity) {
        uint32_t new_capacity = grown_capacity(world->deferred_destroy_capacity, world->deferred_destroy_count + 1u);
        TtEntity *queue = resize_array(world->deferred_destroys, new_capacity, sizeof *queue);
        if (queue == NULL) {
            return false;
        }
        world->deferred_destroys = queue;
        world->deferred_destroy_capacity = new_capacity;
    }
    world->deferred_destroys[world->deferred_destroy_count++] = entity;
    return true;
}

void tt_world_flush_deferred_destroys(TtWorld *world) {
    if (world == NULL) {
        return;
    }
    for (uint32_t i = 0; i < world->deferred_destroy_count; ++i) {
        tt_entity_destroy(world, world->deferred_destroys[i]);
    }
    world->deferred_destroy_count = 0;
}

uint32_t tt_world_entity_count(const TtWorld *world) {
    return world != NULL ? world->alive_count : 0u;
}

uint32_t tt_world_slot_count(const TtWorld *world) {
    return world != NULL ? world->slot_count : 0u;
}

TtEntity tt_world_entity_at_slot(const TtWorld *world, uint32_t index) {
    if (world == NULL || index >= world->slot_count || !world->slots[index].alive) {
        return TT_ENTITY_NULL;
    }
    return make_entity(index, world->slots[index].generation);
}

TtComponentId tt_component_register(TtWorld *world, const char *name, size_t size, size_t alignment) {
    if (world == NULL || name == NULL || name[0] == '\0' || size == 0u) {
        return TT_COMPONENT_INVALID;
    }
    if (!is_power_of_two(alignment) || alignment > TT_COMPONENT_MAX_ALIGNMENT) {
        return TT_COMPONENT_INVALID;
    }
    if (tt_component_find(world, name) != TT_COMPONENT_INVALID || world->pool_count == TT_COMPONENT_INVALID) {
        return TT_COMPONENT_INVALID;
    }
    if (size > SIZE_MAX - alignment) {
        return TT_COMPONENT_INVALID;
    }
    if (world->pool_count == world->pool_capacity) {
        uint32_t new_capacity = grown_capacity(world->pool_capacity, world->pool_count + 1u);
        ComponentPool *pools = resize_array(world->pools, new_capacity, sizeof *pools);
        if (pools == NULL) {
            return TT_COMPONENT_INVALID;
        }
        world->pools = pools;
        world->pool_capacity = new_capacity;
    }
    char *name_copy = copy_string(name);
    if (name_copy == NULL) {
        return TT_COMPONENT_INVALID;
    }
    ComponentPool *pool = &world->pools[world->pool_count];
    memset(pool, 0, sizeof *pool);
    pool->name = name_copy;
    pool->element_size = size;
    pool->alignment = alignment;
    pool->stride = (size + alignment - 1u) & ~(alignment - 1u);
    return world->pool_count++;
}

TtComponentId tt_component_find(const TtWorld *world, const char *name) {
    if (world == NULL || name == NULL) {
        return TT_COMPONENT_INVALID;
    }
    for (uint32_t i = 0; i < world->pool_count; ++i) {
        if (strcmp(world->pools[i].name, name) == 0) {
            return i;
        }
    }
    return TT_COMPONENT_INVALID;
}

const char *tt_component_name(const TtWorld *world, TtComponentId component) {
    return component_is_valid(world, component) ? world->pools[component].name : NULL;
}

size_t tt_component_size(const TtWorld *world, TtComponentId component) {
    return component_is_valid(world, component) ? world->pools[component].element_size : 0u;
}

uint32_t tt_world_component_type_count(const TtWorld *world) {
    return world != NULL ? world->pool_count : 0u;
}

uint32_t tt_component_instance_count(const TtWorld *world, TtComponentId component) {
    return component_is_valid(world, component) ? world->pools[component].count : 0u;
}

void *tt_component_add(TtWorld *world, TtEntity entity, TtComponentId component) {
    if (!component_is_valid(world, component) || !tt_entity_is_alive(world, entity)) {
        return NULL;
    }
    ComponentPool *pool = &world->pools[component];
    uint32_t dense_index = pool_dense_index(pool, entity);
    if (dense_index != ABSENT) {
        return pool_element(pool, dense_index);
    }
    if (!pool_reserve_sparse(pool, tt_entity_index(entity), world->slot_capacity)) {
        return NULL;
    }
    if (!pool_reserve_dense(pool, pool->count + 1u)) {
        return NULL;
    }
    dense_index = pool->count++;
    pool->dense_entities[dense_index] = entity;
    pool->sparse[tt_entity_index(entity)] = dense_index;
    unsigned char *element = pool_element(pool, dense_index);
    memset(element, 0, pool->stride);
    return element;
}

void *tt_component_set(TtWorld *world, TtEntity entity, TtComponentId component, const void *value) {
    void *element = tt_component_add(world, entity, component);
    if (element != NULL && value != NULL) {
        memcpy(element, value, world->pools[component].element_size);
    }
    return element;
}

void *tt_component_get(TtWorld *world, TtEntity entity, TtComponentId component) {
    if (!component_is_valid(world, component) || !tt_entity_is_alive(world, entity)) {
        return NULL;
    }
    ComponentPool *pool = &world->pools[component];
    uint32_t dense_index = pool_dense_index(pool, entity);
    return dense_index != ABSENT ? pool_element(pool, dense_index) : NULL;
}

bool tt_component_has(const TtWorld *world, TtEntity entity, TtComponentId component) {
    if (!component_is_valid(world, component) || !tt_entity_is_alive(world, entity)) {
        return false;
    }
    return pool_dense_index(&world->pools[component], entity) != ABSENT;
}

bool tt_component_remove(TtWorld *world, TtEntity entity, TtComponentId component) {
    if (!component_is_valid(world, component) || !tt_entity_is_alive(world, entity)) {
        return false;
    }
    ComponentPool *pool = &world->pools[component];
    uint32_t dense_index = pool_dense_index(pool, entity);
    if (dense_index == ABSENT) {
        return false;
    }
    pool_remove_at(pool, dense_index);
    return true;
}

TtQuery tt_query_begin(TtWorld *world, const TtComponentId *terms, uint32_t term_count) {
    TtQuery query;
    memset(&query, 0, sizeof query);
    query.world = world;
    query.entity = TT_ENTITY_NULL;
    if (world == NULL || terms == NULL || term_count == 0u || term_count > TT_QUERY_MAX_TERMS) {
        return query;
    }
    for (uint32_t i = 0; i < term_count; ++i) {
        if (!component_is_valid(world, terms[i])) {
            return query;
        }
        query.terms[i] = terms[i];
    }
    query.term_count = term_count;
    for (uint32_t i = 1; i < term_count; ++i) {
        if (world->pools[terms[i]].count < world->pools[terms[query.driving_term]].count) {
            query.driving_term = i;
        }
    }
    query.unvisited_count = world->pools[terms[query.driving_term]].count;
    return query;
}

bool tt_query_next(TtQuery *query) {
    if (query == NULL || query->world == NULL) {
        return false;
    }
    TtWorld *world = query->world;
    while (query->unvisited_count > 0u) {
        const ComponentPool *driving_pool = &world->pools[query->terms[query->driving_term]];
        uint32_t dense_index = --query->unvisited_count;
        if (dense_index >= driving_pool->count) {
            continue;
        }
        TtEntity candidate = driving_pool->dense_entities[dense_index];
        bool matches = true;
        for (uint32_t i = 0; i < query->term_count; ++i) {
            const ComponentPool *pool = &world->pools[query->terms[i]];
            uint32_t term_index = pool_dense_index(pool, candidate);
            if (term_index == ABSENT) {
                matches = false;
                break;
            }
            query->term_data[i] = pool_element(pool, term_index);
        }
        if (matches) {
            query->entity = candidate;
            return true;
        }
    }
    query->entity = TT_ENTITY_NULL;
    memset(query->term_data, 0, sizeof query->term_data);
    return false;
}

void *tt_query_term(const TtQuery *query, uint32_t term_index) {
    if (query == NULL || term_index >= query->term_count || query->entity == TT_ENTITY_NULL) {
        return NULL;
    }
    return query->term_data[term_index];
}

void tt_world_set_context(TtWorld *world, void *context) {
    if (world != NULL) {
        world->context = context;
    }
}

void *tt_world_context(const TtWorld *world) {
    return world != NULL ? world->context : NULL;
}

bool tt_system_register(TtWorld *world, const char *name, TtSystemFn fn, void *user) {
    if (world == NULL || name == NULL || name[0] == '\0' || fn == NULL) {
        return false;
    }
    if (world->system_count == world->system_capacity) {
        uint32_t new_capacity = grown_capacity(world->system_capacity, world->system_count + 1u);
        System *systems = resize_array(world->systems, new_capacity, sizeof *systems);
        if (systems == NULL) {
            return false;
        }
        world->systems = systems;
        world->system_capacity = new_capacity;
    }
    char *name_copy = copy_string(name);
    if (name_copy == NULL) {
        return false;
    }
    System *system = &world->systems[world->system_count++];
    system->name = name_copy;
    system->fn = fn;
    system->user = user;
    return true;
}

uint32_t tt_world_system_count(const TtWorld *world) {
    return world != NULL ? world->system_count : 0u;
}

const char *tt_system_name(const TtWorld *world, uint32_t system_index) {
    if (world == NULL || system_index >= world->system_count) {
        return NULL;
    }
    return world->systems[system_index].name;
}

void tt_world_run_systems(TtWorld *world, float dt) {
    if (world == NULL) {
        return;
    }
    tt_world_flush_deferred_destroys(world);
    for (uint32_t i = 0; i < world->system_count; ++i) {
        TtSystemFn fn = world->systems[i].fn;
        void *user = world->systems[i].user;
        fn(world, dt, user);
        tt_world_flush_deferred_destroys(world);
    }
}
