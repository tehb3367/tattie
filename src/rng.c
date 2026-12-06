#include "rng.h"

#include <string.h>

#define PCG32_MULTIPLIER UINT64_C(6364136223846793005)
#define SPLITMIX64_GAMMA UINT64_C(0x9E3779B97F4A7C15)
#define FNV1A64_OFFSET UINT64_C(0xCBF29CE484222325)
#define FNV1A64_PRIME UINT64_C(0x00000100000001B3)
#define FLOAT01_SCALE 0x1.0p-24f

static uint32_t rotate_right_u32(uint32_t value, uint32_t amount) {
    return (value >> amount) | (value << ((0u - amount) & 31u));
}

static int32_t u32_to_i32(uint32_t value) {
    if (value <= (uint32_t)INT32_MAX) {
        return (int32_t)value;
    }
    return -(int32_t)(UINT32_MAX - value) - 1;
}

static float float_below(float value) {
    uint32_t bits;
    memcpy(&bits, &value, sizeof bits);
    if (value > 0.0f) {
        bits -= 1u;
    } else if (value < 0.0f) {
        bits += 1u;
    } else {
        bits = UINT32_C(0x80000001);
    }
    float result;
    memcpy(&result, &bits, sizeof result);
    return result;
}

void tt_rng_seed(TtRng *rng, uint64_t seed, uint64_t stream) {
    rng->state = 0u;
    rng->increment = (stream << 1u) | 1u;
    (void)tt_rng_next_u32(rng);
    rng->state += seed;
    (void)tt_rng_next_u32(rng);
}

TtRng tt_rng_make(uint64_t seed, uint64_t stream) {
    TtRng rng;
    tt_rng_seed(&rng, seed, stream);
    return rng;
}

uint64_t tt_rng_mix64(uint64_t value) {
    uint64_t z = value + SPLITMIX64_GAMMA;
    z = (z ^ (z >> 30u)) * UINT64_C(0xBF58476D1CE4E5B9);
    z = (z ^ (z >> 27u)) * UINT64_C(0x94D049BB133111EB);
    return z ^ (z >> 31u);
}

uint64_t tt_rng_derive_seed(uint64_t seed, uint64_t key) {
    return tt_rng_mix64(tt_rng_mix64(seed) ^ tt_rng_mix64(key ^ SPLITMIX64_GAMMA));
}

TtRng tt_rng_derive(uint64_t seed, uint64_t key) {
    uint64_t derived = tt_rng_derive_seed(seed, key);
    return tt_rng_make(derived, tt_rng_mix64(derived));
}

TtRng tt_rng_split(TtRng *parent) {
    uint64_t seed = tt_rng_next_u64(parent);
    uint64_t stream = tt_rng_next_u64(parent);
    return tt_rng_make(seed, stream);
}

uint32_t tt_rng_next_u32(TtRng *rng) {
    uint64_t old_state = rng->state;
    rng->state = old_state * PCG32_MULTIPLIER + rng->increment;
    uint32_t xorshifted = (uint32_t)(((old_state >> 18u) ^ old_state) >> 27u);
    uint32_t rotation = (uint32_t)(old_state >> 59u);
    return rotate_right_u32(xorshifted, rotation);
}

uint64_t tt_rng_next_u64(TtRng *rng) {
    uint64_t high = tt_rng_next_u32(rng);
    uint64_t low = tt_rng_next_u32(rng);
    return (high << 32u) | low;
}

uint32_t tt_rng_below_u32(TtRng *rng, uint32_t bound) {
    if (bound == 0u) {
        return 0u;
    }
    uint64_t product = (uint64_t)tt_rng_next_u32(rng) * bound;
    uint32_t low = (uint32_t)product;
    if (low < bound) {
        uint32_t threshold = (0u - bound) % bound;
        while (low < threshold) {
            product = (uint64_t)tt_rng_next_u32(rng) * bound;
            low = (uint32_t)product;
        }
    }
    return (uint32_t)(product >> 32u);
}

int32_t tt_rng_range_i32(TtRng *rng, int32_t lo, int32_t hi) {
    if (hi < lo) {
        int32_t swap = lo;
        lo = hi;
        hi = swap;
    }
    uint32_t span = (uint32_t)hi - (uint32_t)lo + 1u;
    uint32_t offset = span == 0u ? tt_rng_next_u32(rng) : tt_rng_below_u32(rng, span);
    return u32_to_i32((uint32_t)lo + offset);
}

float tt_rng_float01(TtRng *rng) {
    uint32_t mantissa = tt_rng_next_u32(rng) >> 8u;
    return (float)mantissa * FLOAT01_SCALE;
}

float tt_rng_range_f32(TtRng *rng, float lo, float hi) {
    float unit = tt_rng_float01(rng);
    if (!(lo < hi)) {
        return lo;
    }
    float span = hi - lo;
    float scaled = span * unit;
    float value = lo + scaled;
    if (value >= hi) {
        value = float_below(hi);
    }
    if (value < lo) {
        value = lo;
    }
    return value;
}

bool tt_rng_chance(TtRng *rng, uint32_t numerator, uint32_t denominator) {
    if (denominator == 0u || numerator == 0u) {
        return false;
    }
    if (numerator >= denominator) {
        return true;
    }
    return tt_rng_below_u32(rng, denominator) < numerator;
}

uint64_t tt_rng_key_from_string(const char *text) {
    uint64_t hash = FNV1A64_OFFSET;
    if (text == NULL) {
        return hash;
    }
    for (const unsigned char *cursor = (const unsigned char *)text; *cursor != '\0'; ++cursor) {
        hash ^= *cursor;
        hash *= FNV1A64_PRIME;
    }
    return hash;
}
