/*
 * testworld.h — Tiny dense voxel world for mesher tests/benchmarks: block + light arrays, a
 *               noise heightfield terrain generator (value-noise fBm, caves, water, sand,
 *               trees with leaves, glass, lava) and a padded-section extractor.
 *
 * Owner: voxel-mesher (tests/mesher/). Test code only.
 * Thread-safety: a tw_world is read-only after generation; concurrent readers are fine.
 */
#ifndef MESHER_TESTWORLD_H
#define MESHER_TESTWORLD_H

#include "sc/sc_world.h"

typedef struct tw_world {
    int          sx, sy, sz;        /* dimensions; world coords [0, s) */
    sc_block_id *b;
    uint8_t     *l;                 /* hi nibble sky, lo nibble block light */
    sc_block_id  outside;           /* block reported outside the box (default air) */
    uint8_t      outside_light;     /* default 0xF0 */
} tw_world;

tw_world   *tw_create(int sx, int sy, int sz);
void        tw_destroy(tw_world *w);
sc_block_id tw_get(const tw_world *w, int x, int y, int z);
uint8_t     tw_light(const tw_world *w, int x, int y, int z);
void        tw_set(tw_world *w, int x, int y, int z, sc_block_id id);
void        tw_fill(tw_world *w, sc_block_id id);

/* Copies the padded 34^3 input of the section whose min corner is world (bx,by,bz).
 * light may be NULL. */
void tw_extract(const tw_world *w, int bx, int by, int bz, sc_block_id *blocks, uint8_t *light);

/* Terrain-like content: surface around y = base +- amp, sea level `sea`. */
void tw_gen_terrain(tw_world *w, uint32_t seed, int base, int amp, int sea);
/* Sky light from above + lava block light, relaxed a few passes (not exact flood fill). */
void tw_compute_light(tw_world *w, int passes);

uint32_t tw_hash3(uint32_t seed, int x, int y, int z);

#endif
