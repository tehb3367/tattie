#ifndef TATTIE_RNG_H
#define TATTIE_RNG_H

#include <stdbool.h>
#include <stdint.h>

typedef struct TtRng {
    uint64_t state;
    uint64_t increment;
} TtRng;

void tt_rng_seed(TtRng *rng, uint64_t seed, uint64_t stream);
TtRng tt_rng_make(uint64_t seed, uint64_t stream);
TtRng tt_rng_derive(uint64_t seed, uint64_t key);
TtRng tt_rng_split(TtRng *parent);

uint32_t tt_rng_next_u32(TtRng *rng);
uint64_t tt_rng_next_u64(TtRng *rng);
uint32_t tt_rng_below_u32(TtRng *rng, uint32_t bound);
int32_t tt_rng_range_i32(TtRng *rng, int32_t lo, int32_t hi);
float tt_rng_float01(TtRng *rng);
float tt_rng_range_f32(TtRng *rng, float lo, float hi);
bool tt_rng_chance(TtRng *rng, uint32_t numerator, uint32_t denominator);

uint64_t tt_rng_mix64(uint64_t value);
uint64_t tt_rng_derive_seed(uint64_t seed, uint64_t key);
uint64_t tt_rng_key_from_string(const char *text);

#endif
