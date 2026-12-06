#include "ecs.h"

#include <stdlib.h>
#include <string.h>

#define ABSENT UINT32_MAX
#define NO_FREE_SLOT UINT32_MAX
#define INITIAL_CAPACITY 8u
#define NAME_INDEX_MIN_CAPACITY 16u
#define POOL_HASH_MIN_CAPACITY 16u
#define FNV_OFFSET_BASIS UINT64_C(0xcbf29ce484222325)
#define FNV_PRIME UINT64_C(0x00000100000001b3)

static uint64_t g_name_mutation_epoch = 1u;

static const char *const builtin_component_names[TT_BUILTIN_COMPONENT_COUNT] = {
    "name",
    "transform",
    "velocity",
    "camera",
    "shape",
    "mesh",
    "orbit_camera",
    "follow_camera",
};

typedef struct {
    uint32_t generation;
    uint32_t next_free_slot;
    bool alive;
} EntitySlot;

typedef struct {
    uint32_t *sparse;
    TtEntity *dense_entities;
    unsigned char *dense_data;
    size_t stride;
    uint32_t sparse_capacity;
    uint32_t count;
    uint32_t capacity;
    bool dense_sorted_by_slot;
    uint64_t version;
    size_t element_size;
} ComponentPool;

typedef struct {
    char *name;
    uint64_t name_hash;
    size_t name_len;
    size_t alignment;
    unsigned char *dense_data_allocation;
} PoolMeta;

typedef struct {
    uint64_t hash;
    TtEntity first_entity;
    uint32_t first_dense_index;
    uint32_t match_count;
    uint32_t name_len;
} NameIndexEntry;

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
    PoolMeta *pool_meta;
    uint32_t pool_count;
    uint32_t pool_capacity;
    uint32_t *pool_hash_slots;
    uint32_t pool_hash_capacity;
    TtComponentId builtin_ids[TT_BUILTIN_COMPONENT_COUNT];

    NameIndexEntry *name_index;
    uint32_t name_index_capacity;
    uint64_t name_index_pool_version;
    uint64_t name_index_global_epoch;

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

static uint32_t next_power_of_two_u32(uint32_t min_cap, uint32_t required) {
    uint32_t cap = min_cap;
    while (cap < required) {
        if (cap > UINT32_MAX / 2u) {
            return 0u;
        }
        cap *= 2u;
    }
    return cap;
}

static void *resize_array(void *items, uint32_t count, size_t item_size) {
    if (item_size != 0u && (size_t)count > SIZE_MAX / item_size) {
        return NULL;
    }
    return realloc(items, (size_t)count * item_size);
}

static char *copy_string(const char *text, size_t length) {
    char *copy = malloc(length + 1u);
    if (copy != NULL) {
        memcpy(copy, text, length + 1u);
    }
    return copy;
}

static bool is_power_of_two(size_t value) {
    return value != 0u && (value & (value - 1u)) == 0u;
}

static uint64_t hash_bytes(const char *text, size_t len) {
    uint64_t h = FNV_OFFSET_BASIS;
    for (size_t i = 0u; i < len; ++i) {
        h = (h ^ (unsigned char)text[i]) * FNV_PRIME;
    }
    return h;
}

static uint64_t hash_cstr(const char *text, size_t *out_len) {
    uint64_t h = FNV_OFFSET_BASIS;
    size_t len = 0u;
    while (text[len] != '\0') {
        h = (h ^ (unsigned char)text[len]) * FNV_PRIME;
        ++len;
    }
    *out_len = len;
    return h;
}

static uint64_t hash_bounded_str(const char *text, size_t max_len, uint32_t *out_len) {
    uint64_t h = FNV_OFFSET_BASIS;
    uint32_t len = 0u;
    while ((size_t)len < max_len && text[len] != '\0') {
        h = (h ^ (unsigned char)text[len]) * FNV_PRIME;
        ++len;
    }
    *out_len = len;
    return h;
}

static bool component_is_valid(const TtWorld *world, TtComponentId component) {
    return world != NULL && component < world->pool_count;
}

static unsigned char *pool_element(const ComponentPool *pool, uint32_t dense_index) {
    return pool->dense_data + (size_t)dense_index * pool->stride;
}

static uint32_t pool_dense_index_raw(const ComponentPool *pool, TtEntity entity, uint32_t index) {
    if (index >= pool->sparse_capacity) {
        return ABSENT;
    }
    uint32_t dense_index = pool->sparse[index];
    if (dense_index >= pool->count || pool->dense_entities[dense_index] != entity) {
        return ABSENT;
    }
    return dense_index;
}

static uint32_t pool_dense_index(const ComponentPool *pool, TtEntity entity) {
    return pool_dense_index_raw(pool, entity, entity & TT_ENTITY_INDEX_MASK);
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

static bool pool_reserve_dense(ComponentPool *pool, PoolMeta *meta, uint32_t required) {
    if (required <= pool->capacity) {
        return true;
    }
    uint32_t new_capacity = grown_capacity(pool->capacity, required);
    if ((size_t)new_capacity > (SIZE_MAX - meta->alignment) / pool->stride) {
        return false;
    }
    TtEntity *entities = resize_array(pool->dense_entities, new_capacity, sizeof *entities);
    if (entities == NULL) {
        return false;
    }
    pool->dense_entities = entities;

    unsigned char *allocation = malloc((size_t)new_capacity * pool->stride + meta->alignment - 1u);
    if (allocation == NULL) {
        return false;
    }
    size_t misalignment = (size_t)((uintptr_t)allocation % meta->alignment);
    unsigned char *data = allocation + (misalignment == 0u ? 0u : meta->alignment - misalignment);
    if (pool->count > 0u) {
        memcpy(data, pool->dense_data, (size_t)pool->count * pool->stride);
    }
    free(meta->dense_data_allocation);
    meta->dense_data_allocation = allocation;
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
        pool->sparse[moved & TT_ENTITY_INDEX_MASK] = dense_index;
        pool->dense_sorted_by_slot = false;
    }
    pool->sparse[removed & TT_ENTITY_INDEX_MASK] = ABSENT;
    pool->count = last;
    if (last == 0u) {
        pool->dense_sorted_by_slot = true;
    }
    pool->version += 1u;
}

static void pool_free(ComponentPool *pool, PoolMeta *meta) {
    free(meta->name);
    free(pool->sparse);
    free(pool->dense_entities);
    free(meta->dense_data_allocation);
}

static void rebuild_pool_hash(TtWorld *world) {
    uint32_t needed = world->pool_count < UINT32_MAX / 2u ? world->pool_count * 2u : UINT32_MAX;
    uint32_t cap = next_power_of_two_u32(POOL_HASH_MIN_CAPACITY, needed);
    if (cap == 0u) {
        free(world->pool_hash_slots);
        world->pool_hash_slots = NULL;
        world->pool_hash_capacity = 0u;
        return;
    }
    if (cap > world->pool_hash_capacity) {
        uint32_t *slots = malloc((size_t)cap * sizeof *slots);
        if (slots == NULL) {
            free(world->pool_hash_slots);
            world->pool_hash_slots = NULL;
            world->pool_hash_capacity = 0u;
            return;
        }
        free(world->pool_hash_slots);
        world->pool_hash_slots = slots;
        world->pool_hash_capacity = cap;
    }
    memset(world->pool_hash_slots, 0, (size_t)world->pool_hash_capacity * sizeof *world->pool_hash_slots);
    uint32_t mask = world->pool_hash_capacity - 1u;
    for (uint32_t i = 0u; i < world->pool_count; ++i) {
        uint32_t slot = (uint32_t)world->pool_meta[i].name_hash & mask;
        while (world->pool_hash_slots[slot] != 0u) {
            slot = (slot + 1u) & mask;
        }
        world->pool_hash_slots[slot] = i + 1u;
    }
}

TtWorld *tt_world_create(void) {
    TtWorld *world = calloc(1u, sizeof *world);
    if (world == NULL) {
        return NULL;
    }
    world->free_head = NO_FREE_SLOT;
    world->free_tail = NO_FREE_SLOT;
    for (uint32_t i = 0u; i < TT_BUILTIN_COMPONENT_COUNT; ++i) {
        world->builtin_ids[i] = TT_COMPONENT_INVALID;
    }
    return world;
}

void tt_world_destroy(TtWorld *world) {
    if (world == NULL) {
        return;
    }
    for (uint32_t i = 0u; i < world->pool_count; ++i) {
        pool_free(&world->pools[i], &world->pool_meta[i]);
    }
    for (uint32_t i = 0u; i < world->system_count; ++i) {
        free(world->systems[i].name);
    }
    free(world->slots);
    free(world->pools);
    free(world->pool_meta);
    free(world->pool_hash_slots);
    free(world->name_index);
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
    uint32_t index = entity & TT_ENTITY_INDEX_MASK;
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
    uint32_t index = entity & TT_ENTITY_INDEX_MASK;
    for (uint32_t i = 0u; i < world->pool_count; ++i) {
        ComponentPool *pool = &world->pools[i];
        uint32_t dense_index = pool_dense_index_raw(pool, entity, index);
        if (dense_index != ABSENT) {
            pool_remove_at(pool, dense_index);
        }
    }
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
    if (world == NULL || world->deferred_destroy_count == 0u) {
        return;
    }
    for (uint32_t i = 0u; i < world->deferred_destroy_count; ++i) {
        tt_entity_destroy(world, world->deferred_destroys[i]);
    }
    world->deferred_destroy_count = 0u;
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

uint32_t tt_world_copy_live_entities_from(const TtWorld *world, uint32_t start_slot, TtEntity *out,
                                          uint32_t capacity, uint32_t *out_next_slot) {
    if (world == NULL || out == NULL || capacity == 0u || start_slot >= world->slot_count) {
        if (out_next_slot != NULL) {
            *out_next_slot = world != NULL ? world->slot_count : start_slot;
        }
        return 0u;
    }
    const EntitySlot *slots = world->slots;
    uint32_t slot_count = world->slot_count;
    uint32_t written = 0u;
    uint32_t index = start_slot;
    for (; index < slot_count && written < capacity; ++index) {
        if (slots[index].alive) {
            out[written++] = make_entity(index, slots[index].generation);
        }
    }
    if (out_next_slot != NULL) {
        *out_next_slot = index;
    }
    return written;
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
        PoolMeta *meta = resize_array(world->pool_meta, new_capacity, sizeof *meta);
        if (meta == NULL) {
            return TT_COMPONENT_INVALID;
        }
        world->pool_meta = meta;
        world->pool_capacity = new_capacity;
    }
    size_t name_len = 0u;
    uint64_t name_hash = hash_cstr(name, &name_len);
    char *name_copy = copy_string(name, name_len);
    if (name_copy == NULL) {
        return TT_COMPONENT_INVALID;
    }
    TtComponentId id = world->pool_count++;
    ComponentPool *pool = &world->pools[id];
    PoolMeta *meta = &world->pool_meta[id];
    memset(pool, 0, sizeof *pool);
    memset(meta, 0, sizeof *meta);
    meta->name = name_copy;
    meta->name_hash = name_hash;
    meta->name_len = name_len;
    meta->alignment = alignment;
    pool->element_size = size;
    pool->stride = (size + alignment - 1u) & ~(alignment - 1u);
    pool->version = 1u;
    pool->dense_sorted_by_slot = true;
    for (uint32_t i = 0u; i < TT_BUILTIN_COMPONENT_COUNT; ++i) {
        if (strcmp(name, builtin_component_names[i]) == 0) {
            world->builtin_ids[i] = id;
            break;
        }
    }
    if (world->pool_hash_slots == NULL || world->pool_count * 2u > world->pool_hash_capacity) {
        rebuild_pool_hash(world);
    } else {
        uint32_t mask = world->pool_hash_capacity - 1u;
        uint32_t slot = (uint32_t)name_hash & mask;
        while (world->pool_hash_slots[slot] != 0u) {
            slot = (slot + 1u) & mask;
        }
        world->pool_hash_slots[slot] = id + 1u;
    }
    return id;
}

TtComponentId tt_component_find(const TtWorld *world, const char *name) {
    if (world == NULL || name == NULL || world->pool_count == 0u) {
        return TT_COMPONENT_INVALID;
    }
    if (world->pool_hash_slots != NULL) {
        size_t len = 0u;
        uint64_t h = hash_cstr(name, &len);
        uint32_t mask = world->pool_hash_capacity - 1u;
        uint32_t slot = (uint32_t)h & mask;
        for (;;) {
            uint32_t entry = world->pool_hash_slots[slot];
            if (entry == 0u) {
                return TT_COMPONENT_INVALID;
            }
            const PoolMeta *meta = &world->pool_meta[entry - 1u];
            if (meta->name_hash == h && meta->name_len == len && memcmp(meta->name, name, len) == 0) {
                return entry - 1u;
            }
            slot = (slot + 1u) & mask;
        }
    }
    for (uint32_t i = 0u; i < world->pool_count; ++i) {
        if (strcmp(world->pool_meta[i].name, name) == 0) {
            return i;
        }
    }
    return TT_COMPONENT_INVALID;
}

TtComponentId tt_world_builtin_component(const TtWorld *world, TtBuiltinComponent builtin) {
    if (world == NULL || (unsigned int)builtin >= TT_BUILTIN_COMPONENT_COUNT) {
        return TT_COMPONENT_INVALID;
    }
    return world->builtin_ids[builtin];
}

const char *tt_component_name(const TtWorld *world, TtComponentId component) {
    return component_is_valid(world, component) ? world->pool_meta[component].name : NULL;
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
    uint32_t index = entity & TT_ENTITY_INDEX_MASK;
    uint32_t dense_index = pool_dense_index_raw(pool, entity, index);
    if (dense_index != ABSENT) {
        pool->version += 1u;
        return pool_element(pool, dense_index);
    }
    if (!pool_reserve_sparse(pool, index, world->slot_capacity)) {
        return NULL;
    }
    if (!pool_reserve_dense(pool, &world->pool_meta[component], pool->count + 1u)) {
        return NULL;
    }
    if (pool->count == 0u) {
        pool->dense_sorted_by_slot = true;
    } else if (pool->dense_sorted_by_slot &&
               index <= (pool->dense_entities[pool->count - 1u] & TT_ENTITY_INDEX_MASK)) {
        pool->dense_sorted_by_slot = false;
    }
    dense_index = pool->count++;
    pool->dense_entities[dense_index] = entity;
    pool->sparse[index] = dense_index;
    pool->version += 1u;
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
    if (!component_is_valid(world, component)) {
        return NULL;
    }
    ComponentPool *pool = &world->pools[component];
    uint32_t dense_index = pool_dense_index(pool, entity);
    if (dense_index == ABSENT) {
        return NULL;
    }
    if (component == world->builtin_ids[TT_BUILTIN_NAME]) {
        pool->version += 1u;
    }
    return pool_element(pool, dense_index);
}

const void *tt_component_get_const(const TtWorld *world, TtEntity entity, TtComponentId component) {
    if (!component_is_valid(world, component)) {
        return NULL;
    }
    const ComponentPool *pool = &world->pools[component];
    uint32_t dense_index = pool_dense_index(pool, entity);
    return dense_index != ABSENT ? pool_element(pool, dense_index) : NULL;
}

bool tt_component_has(const TtWorld *world, TtEntity entity, TtComponentId component) {
    if (!component_is_valid(world, component)) {
        return false;
    }
    return pool_dense_index(&world->pools[component], entity) != ABSENT;
}

bool tt_component_remove(TtWorld *world, TtEntity entity, TtComponentId component) {
    if (!component_is_valid(world, component)) {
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

bool tt_world_pool_view(TtWorld *world, TtComponentId component, TtPoolView *out) {
    if (!component_is_valid(world, component) || out == NULL) {
        return false;
    }
    ComponentPool *pool = &world->pools[component];
    if (component == world->builtin_ids[TT_BUILTIN_NAME]) {
        pool->version += 1u;
    }
    out->sparse = pool->sparse;
    out->sparse_capacity = pool->sparse_capacity;
    out->dense_entities = pool->dense_entities;
    out->dense_data = pool->dense_data;
    out->stride = pool->stride;
    out->count = pool->count;
    out->dense_sorted_by_slot = pool->dense_sorted_by_slot;
    return true;
}

bool tt_world_pool_view_const(const TtWorld *world, TtComponentId component, TtPoolView *out) {
    if (!component_is_valid(world, component) || out == NULL) {
        return false;
    }
    const ComponentPool *pool = &world->pools[component];
    out->sparse = pool->sparse;
    out->sparse_capacity = pool->sparse_capacity;
    out->dense_entities = pool->dense_entities;
    out->dense_data = pool->dense_data;
    out->stride = pool->stride;
    out->count = pool->count;
    out->dense_sorted_by_slot = pool->dense_sorted_by_slot;
    return true;
}

void tt_ecs_notify_name_mutation(void) {
    g_name_mutation_epoch += 1u;
}

static bool rebuild_name_index(TtWorld *world, const ComponentPool *name_pool) {
    uint32_t count = name_pool->count;
    uint32_t needed = count < UINT32_MAX / 2u ? count * 2u : UINT32_MAX;
    uint32_t cap = next_power_of_two_u32(NAME_INDEX_MIN_CAPACITY, needed);
    if (cap == 0u) {
        return false;
    }
    if (cap > world->name_index_capacity) {
        NameIndexEntry *entries = malloc((size_t)cap * sizeof *entries);
        if (entries == NULL) {
            return false;
        }
        free(world->name_index);
        world->name_index = entries;
        world->name_index_capacity = cap;
    }
    NameIndexEntry *entries = world->name_index;
    memset(entries, 0, (size_t)world->name_index_capacity * sizeof *entries);
    uint32_t mask = world->name_index_capacity - 1u;
    const TtEntity *dense_entities = name_pool->dense_entities;
    const unsigned char *dense_data = name_pool->dense_data;
    size_t stride = name_pool->stride;
    size_t max_len = name_pool->element_size;

    for (uint32_t d = 0u; d < count; ++d) {
        TtEntity entity = dense_entities[d];
        const char *str = (const char *)(dense_data + (size_t)d * stride);
        uint32_t len = 0u;
        uint64_t h = hash_bounded_str(str, max_len, &len);
        uint32_t slot = (uint32_t)h & mask;
        for (;;) {
            NameIndexEntry *entry = &entries[slot];
            if (entry->match_count == 0u) {
                entry->hash = h;
                entry->first_entity = entity;
                entry->first_dense_index = d;
                entry->match_count = 1u;
                entry->name_len = len;
                break;
            }
            if (entry->hash == h && entry->name_len == len) {
                const char *existing =
                    (const char *)(dense_data + (size_t)entry->first_dense_index * stride);
                if (memcmp(existing, str, len) == 0) {
                    entry->match_count += 1u;
                    if ((entity & TT_ENTITY_INDEX_MASK) <
                        (entry->first_entity & TT_ENTITY_INDEX_MASK)) {
                        entry->first_entity = entity;
                        entry->first_dense_index = d;
                    }
                    break;
                }
            }
            slot = (slot + 1u) & mask;
        }
    }
    world->name_index_pool_version = name_pool->version;
    world->name_index_global_epoch = g_name_mutation_epoch;
    return true;
}

static TtEntity find_named_linear(const ComponentPool *name_pool, const char *name, size_t len,
                                  size_t *out_matches) {
    TtEntity found = TT_ENTITY_NULL;
    uint32_t found_slot = UINT32_MAX;
    size_t matches = 0u;
    const TtEntity *dense_entities = name_pool->dense_entities;
    const unsigned char *dense_data = name_pool->dense_data;
    size_t stride = name_pool->stride;
    size_t max_len = name_pool->element_size;
    for (uint32_t d = 0u; d < name_pool->count; ++d) {
        const char *str = (const char *)(dense_data + (size_t)d * stride);
        size_t slen = 0u;
        while (slen < max_len && str[slen] != '\0') {
            ++slen;
        }
        if (slen != len || memcmp(str, name, len) != 0) {
            continue;
        }
        TtEntity entity = dense_entities[d];
        uint32_t slot = entity & TT_ENTITY_INDEX_MASK;
        if (matches == 0u || slot < found_slot) {
            found = entity;
            found_slot = slot;
        }
        matches += 1u;
    }
    if (out_matches != NULL) {
        *out_matches = matches;
    }
    return found;
}

static TtEntity find_named_with_hash(TtWorld *world, const char *name, size_t len, uint64_t h,
                                     size_t *out_matches) {
    if (out_matches != NULL) {
        *out_matches = 0u;
    }
    if (world == NULL || name == NULL) {
        return TT_ENTITY_NULL;
    }
    TtComponentId name_id = world->builtin_ids[TT_BUILTIN_NAME];
    if (name_id == TT_COMPONENT_INVALID) {
        return TT_ENTITY_NULL;
    }
    const ComponentPool *name_pool = &world->pools[name_id];
    if (name_pool->count == 0u) {
        return TT_ENTITY_NULL;
    }
    if (world->name_index == NULL ||
        world->name_index_pool_version != name_pool->version ||
        world->name_index_global_epoch != g_name_mutation_epoch) {
        if (!rebuild_name_index(world, name_pool)) {
            return find_named_linear(name_pool, name, len, out_matches);
        }
    }
    const NameIndexEntry *entries = world->name_index;
    uint32_t mask = world->name_index_capacity - 1u;
    uint32_t slot = (uint32_t)h & mask;
    const unsigned char *dense_data = name_pool->dense_data;
    size_t stride = name_pool->stride;
    for (;;) {
        const NameIndexEntry *entry = &entries[slot];
        if (entry->match_count == 0u) {
            return TT_ENTITY_NULL;
        }
        if (entry->hash == h && entry->name_len == len) {
            const char *existing =
                (const char *)(dense_data + (size_t)entry->first_dense_index * stride);
            if (memcmp(existing, name, len) == 0) {
                if (out_matches != NULL) {
                    *out_matches = entry->match_count;
                }
                return entry->first_entity;
            }
        }
        slot = (slot + 1u) & mask;
    }
}

TtEntity tt_world_find_named_cached(TtWorld *world, const char *name, size_t len,
                                    size_t *out_matches) {
    if (world == NULL || name == NULL) {
        if (out_matches != NULL) {
            *out_matches = 0u;
        }
        return TT_ENTITY_NULL;
    }
    return find_named_with_hash(world, name, len, hash_bytes(name, len), out_matches);
}

TtEntity tt_world_find_named_cstr(TtWorld *world, const char *name) {
    if (world == NULL || name == NULL) {
        return TT_ENTITY_NULL;
    }
    size_t len = 0u;
    uint64_t h = hash_cstr(name, &len);
    return find_named_with_hash(world, name, len, h, NULL);
}

TtQuery tt_query_begin(TtWorld *world, const TtComponentId *terms, uint32_t term_count) {
    TtQuery query;
    query.world = world;
    query.term_count = 0u;
    query.driving_term = 0u;
    query.unvisited_count = 0u;
    query.entity = TT_ENTITY_NULL;
    if (world == NULL || terms == NULL || term_count == 0u || term_count > TT_QUERY_MAX_TERMS) {
        return query;
    }
    TtComponentId name_id = world->builtin_ids[TT_BUILTIN_NAME];
    for (uint32_t i = 0u; i < term_count; ++i) {
        if (terms[i] >= world->pool_count) {
            return query;
        }
        query.terms[i] = terms[i];
        if (terms[i] == name_id) {
            world->pools[terms[i]].version += 1u;
        }
    }
    query.term_count = term_count;
    uint32_t driving = 0u;
    uint32_t min_count = world->pools[terms[0]].count;
    for (uint32_t i = 1u; i < term_count; ++i) {
        uint32_t c = world->pools[terms[i]].count;
        if (c < min_count) {
            min_count = c;
            driving = i;
        }
    }
    query.driving_term = driving;
    query.unvisited_count = min_count;
    return query;
}

bool tt_query_next(TtQuery *query) {
    if (query == NULL || query->world == NULL) {
        return false;
    }
    uint32_t unvisited = query->unvisited_count;
    if (unvisited == 0u) {
        query->entity = TT_ENTITY_NULL;
        return false;
    }
    const ComponentPool *pools = query->world->pools;
    uint32_t driving_term = query->driving_term;
    const ComponentPool *driving_pool = &pools[query->terms[driving_term]];
    uint32_t driving_count = driving_pool->count;
    uint32_t term_count = query->term_count;

    if (term_count == 1u) {
        uint32_t dense_index = unvisited - 1u;
        if (dense_index >= driving_count) {
            if (driving_count == 0u) {
                query->unvisited_count = 0u;
                query->entity = TT_ENTITY_NULL;
                return false;
            }
            dense_index = driving_count - 1u;
        }
        query->unvisited_count = dense_index;
        query->entity = driving_pool->dense_entities[dense_index];
        query->term_data[0] = pool_element(driving_pool, dense_index);
        return true;
    }

    if (term_count == 2u) {
        uint32_t other_term = 1u - driving_term;
        const ComponentPool *other_pool = &pools[query->terms[other_term]];
        while (unvisited > 0u) {
            uint32_t dense_index = --unvisited;
            if (dense_index >= driving_count) {
                unvisited = driving_count;
                continue;
            }
            TtEntity candidate = driving_pool->dense_entities[dense_index];
            uint32_t other_dense =
                pool_dense_index_raw(other_pool, candidate, candidate & TT_ENTITY_INDEX_MASK);
            if (other_dense != ABSENT) {
                query->unvisited_count = unvisited;
                query->entity = candidate;
                query->term_data[driving_term] = pool_element(driving_pool, dense_index);
                query->term_data[other_term] = pool_element(other_pool, other_dense);
                return true;
            }
        }
        query->unvisited_count = 0u;
        query->entity = TT_ENTITY_NULL;
        return false;
    }

    while (unvisited > 0u) {
        uint32_t dense_index = --unvisited;
        if (dense_index >= driving_count) {
            unvisited = driving_count;
            continue;
        }
        TtEntity candidate = driving_pool->dense_entities[dense_index];
        uint32_t idx = candidate & TT_ENTITY_INDEX_MASK;
        bool matches = true;
        for (uint32_t i = 0u; i < term_count; ++i) {
            if (i == driving_term) {
                query->term_data[i] = pool_element(driving_pool, dense_index);
                continue;
            }
            const ComponentPool *pool = &pools[query->terms[i]];
            uint32_t term_index = pool_dense_index_raw(pool, candidate, idx);
            if (term_index == ABSENT) {
                matches = false;
                break;
            }
            query->term_data[i] = pool_element(pool, term_index);
        }
        if (matches) {
            query->unvisited_count = unvisited;
            query->entity = candidate;
            return true;
        }
    }
    query->unvisited_count = 0u;
    query->entity = TT_ENTITY_NULL;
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
    char *name_copy = copy_string(name, strlen(name));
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
    if (world->deferred_destroy_count > 0u) {
        tt_world_flush_deferred_destroys(world);
    }
    for (uint32_t i = 0u; i < world->system_count; ++i) {
        TtSystemFn fn = world->systems[i].fn;
        void *user = world->systems[i].user;
        fn(world, dt, user);
        if (world->deferred_destroy_count > 0u) {
            tt_world_flush_deferred_destroys(world);
        }
    }
}
