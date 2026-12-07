/*
 * rng.c — Deterministic PCG32 generator (O'Neill 2014, "PCG XSH RR 64/32") and pure hashes.
 *
 * Owner: engine-core (src/core/).
 * Thread-safety: sc_rng objects are single-owner values; the hash functions are pure.
 * Determinism: results are bit-identical across platforms/compilers (integer-only; float
 *   conversion uses the top 24 bits so every value is exactly representable).
 */
#include "sc/sc_core.h"

#define PCG_MULT 6364136223846793005ull

void sc_rng_seed(sc_rng *r, uint64_t seed, uint64_t stream)
{
    r->state = 0u;
    r->inc = (stream << 1u) | 1u;
    (void)sc_rng_u32(r);
    r->state += seed;
    (void)sc_rng_u32(r);
}

uint32_t sc_rng_u32(sc_rng *r)
{
    uint64_t old = r->state;
    r->state = old * PCG_MULT + r->inc;
    uint32_t xorshifted = (uint32_t)(((old >> 18u) ^ old) >> 27u);
    uint32_t rot = (uint32_t)(old >> 59u);
    return (xorshifted >> rot) | (xorshifted << ((32u - rot) & 31u));
}

float sc_rng_f01(sc_rng *r)
{
    return (float)(sc_rng_u32(r) >> 8) * (1.0f / 16777216.0f);
}

float sc_rng_range(sc_rng *r, float lo, float hi)
{
    return lo + (hi - lo) * sc_rng_f01(r);
}

uint64_t sc_hash64(uint64_t x)
{
    /* splitmix64 finaliser (Steele, Lea, Flood 2014). */
    x ^= x >> 30; x *= 0xBF58476D1CE4E5B9ull;
    x ^= x >> 27; x *= 0x94D049BB133111EBull;
    x ^= x >> 31;
    return x;
}

uint64_t sc_hash_coords(uint64_t seed, int32_t x, int32_t y, int32_t z)
{
    uint64_t h = sc_hash64(seed ^ 0x9E3779B97F4A7C15ull);
    h = sc_hash64(h ^ (uint64_t)(uint32_t)x);
    h = sc_hash64(h ^ ((uint64_t)(uint32_t)y << 21));
    h = sc_hash64(h ^ ((uint64_t)(uint32_t)z << 42));
    return h;
}
