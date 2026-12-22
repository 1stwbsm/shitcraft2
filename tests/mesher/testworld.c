/*
 * testworld.c — See testworld.h. Test-only dense world + terrain generator.
 *
 * Owner: voxel-mesher (tests/mesher/). Uses libc calloc directly (test code, not engine code).
 * Thread-safety: generation is single-threaded; reads are thread-safe.
 */
#include "testworld.h"

#include "shim.h"
#include "mesh.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static size_t tw_idx(const tw_world *w, int x, int y, int z) {
    return (size_t)x + (size_t)w->sx * ((size_t)z + (size_t)w->sz * (size_t)y);
}

static bool tw_in(const tw_world *w, int x, int y, int z) {
    return x >= 0 && y >= 0 && z >= 0 && x < w->sx && y < w->sy && z < w->sz;
}

tw_world *tw_create(int sx, int sy, int sz) {
    tw_world *w = calloc(1, sizeof(*w));
    if (!w) return NULL;
    w->sx = sx; w->sy = sy; w->sz = sz;
    size_t n = (size_t)sx * (size_t)sy * (size_t)sz;
    w->b = calloc(n, sizeof(sc_block_id));
    w->l = calloc(n, 1);
    if (!w->b || !w->l) { tw_destroy(w); return NULL; }
    memset(w->l, 0xF0, n);
    w->outside = SC_BLOCK_AIR;
    w->outside_light = 0xF0;
    return w;
}

void tw_destroy(tw_world *w) {
    if (!w) return;
    free(w->b);
    free(w->l);
    free(w);
}

sc_block_id tw_get(const tw_world *w, int x, int y, int z) {
    return tw_in(w, x, y, z) ? w->b[tw_idx(w, x, y, z)] : w->outside;
}

uint8_t tw_light(const tw_world *w, int x, int y, int z) {
    return tw_in(w, x, y, z) ? w->l[tw_idx(w, x, y, z)] : w->outside_light;
}

void tw_set(tw_world *w, int x, int y, int z, sc_block_id id) {
    if (tw_in(w, x, y, z)) w->b[tw_idx(w, x, y, z)] = id;
}

void tw_fill(tw_world *w, sc_block_id id) {
    size_t n = (size_t)w->sx * (size_t)w->sy * (size_t)w->sz;
    for (size_t i = 0; i < n; ++i) w->b[i] = id;
}

void tw_extract(const tw_world *w, int bx, int by, int bz, sc_block_id *blocks, uint8_t *light) {
    for (int y = 0; y < SC_MESH_PAD; ++y)
        for (int z = 0; z < SC_MESH_PAD; ++z)
            for (int x = 0; x < SC_MESH_PAD; ++x) {
                const int i = SC_MESH_PIDX(x, y, z);
                blocks[i] = tw_get(w, bx + x - 1, by + y - 1, bz + z - 1);
                if (light) light[i] = tw_light(w, bx + x - 1, by + y - 1, bz + z - 1);
            }
}

/* ---- noise ------------------------------------------------------------------------- */

uint32_t tw_hash3(uint32_t seed, int x, int y, int z) {
    uint32_t h = seed ^ 0x9E3779B9u;
    h ^= (uint32_t)x * 0x85EBCA6Bu; h = (h << 13) | (h >> 19); h *= 5u; h += 0xE6546B64u;
    h ^= (uint32_t)y * 0xC2B2AE35u; h = (h << 13) | (h >> 19); h *= 5u; h += 0xE6546B64u;
    h ^= (uint32_t)z * 0x27D4EB2Fu;
    h ^= h >> 16; h *= 0x85EBCA6Bu; h ^= h >> 13; h *= 0xC2B2AE35u; h ^= h >> 16;
    return h;
}

static float tw_rand01(uint32_t seed, int x, int y, int z) {
    return (float)(tw_hash3(seed, x, y, z) >> 8) * (1.0f / 16777216.0f);
}

static float tw_smooth(float t) { return t * t * (3.0f - 2.0f * t); }

static float tw_value2(uint32_t seed, float x, float z) {
    const int x0 = (int)floorf(x), z0 = (int)floorf(z);
    const float fx = tw_smooth(x - (float)x0), fz = tw_smooth(z - (float)z0);
    const float a = tw_rand01(seed, x0, 0, z0), b = tw_rand01(seed, x0 + 1, 0, z0);
    const float c = tw_rand01(seed, x0, 0, z0 + 1), d = tw_rand01(seed, x0 + 1, 0, z0 + 1);
    return (a + (b - a) * fx) + ((c + (d - c) * fx) - (a + (b - a) * fx)) * fz;
}

static float tw_value3(uint32_t seed, float x, float y, float z) {
    const int x0 = (int)floorf(x), y0 = (int)floorf(y), z0 = (int)floorf(z);
    const float fx = tw_smooth(x - (float)x0), fy = tw_smooth(y - (float)y0), fz = tw_smooth(z - (float)z0);
    float v[2];
    for (int j = 0; j < 2; ++j) {
        const float a = tw_rand01(seed, x0, y0 + j, z0), b = tw_rand01(seed, x0 + 1, y0 + j, z0);
        const float c = tw_rand01(seed, x0, y0 + j, z0 + 1), d = tw_rand01(seed, x0 + 1, y0 + j, z0 + 1);
        const float ab = a + (b - a) * fx, cd = c + (d - c) * fx;
        v[j] = ab + (cd - ab) * fz;
    }
    return v[0] + (v[1] - v[0]) * fy;
}

static float tw_fbm2(uint32_t seed, float x, float z) {
    float sum = 0.0f, amp = 0.5f, freq = 1.0f / 64.0f;
    for (int o = 0; o < 5; ++o) {
        sum += amp * tw_value2(seed + (uint32_t)o * 101u, x * freq, z * freq);
        amp *= 0.5f; freq *= 2.0f;
    }
    return sum / 0.96875f;   /* ~[0,1] */
}

void tw_gen_terrain(tw_world *w, uint32_t seed, int base, int amp, int sea) {
    tw_fill(w, SC_BLOCK_AIR);
    int *height = calloc((size_t)w->sx * (size_t)w->sz, sizeof(int));
    if (!height) return;
    for (int z = 0; z < w->sz; ++z) {
        for (int x = 0; x < w->sx; ++x) {
            const float n = tw_fbm2(seed, (float)x, (float)z);
            const int h = base + (int)((n - 0.5f) * 2.0f * (float)amp);
            height[x + z * w->sx] = h;
            for (int y = 0; y < w->sy && y <= h; ++y) {
                sc_block_id id = B_STONE;
                if (y == h) id = (h <= sea + 1) ? B_SAND : B_GRASS;
                else if (y >= h - 3) id = (h <= sea + 1) ? B_SAND : B_DIRT;
                /* caves: 3D noise, kept below the surface crust */
                if (y < h - 4) {
                    const float c = tw_value3(seed ^ 0xCAFEu, (float)x / 16.0f, (float)y / 10.0f, (float)z / 16.0f);
                    if (c > 0.72f) id = (y < base - amp) ? B_LAVA : SC_BLOCK_AIR;
                }
                tw_set(w, x, y, z, id);
            }
            for (int y = h + 1; y <= sea && y < w->sy; ++y)
                tw_set(w, x, y, z, (y == sea && (tw_hash3(seed, x, y, z) & 7u) == 0) ? B_WATER_LOW : B_WATER);
        }
    }
    /* decorations: trees (log + leaf blob) and small glass cubes on grass */
    for (int z = 2; z < w->sz - 2; ++z) {
        for (int x = 2; x < w->sx - 2; ++x) {
            const int h = height[x + z * w->sx];
            if (h <= sea + 1 || h + 8 >= w->sy) continue;
            const uint32_t r = tw_hash3(seed ^ 0x7EEu, x, 0, z);
            if (r % 70u == 0) {
                const int th = 4 + (int)(r >> 8) % 3;
                for (int y = h + 1; y <= h + th; ++y) tw_set(w, x, y, z, B_LOG);
                for (int dy = -2; dy <= 2; ++dy)
                    for (int dz = -2; dz <= 2; ++dz)
                        for (int dx = -2; dx <= 2; ++dx) {
                            if (dx * dx + dy * dy + dz * dz > 5) continue;
                            const int yy = h + th + dy;
                            if (tw_get(w, x + dx, yy, z + dz) == SC_BLOCK_AIR)
                                tw_set(w, x + dx, yy, z + dz, B_LEAVES);
                        }
            } else if (r % 401u == 3) {
                for (int dy = 1; dy <= 2; ++dy)
                    for (int dz = 0; dz < 2; ++dz)
                        for (int dx = 0; dx < 2; ++dx) tw_set(w, x + dx, h + dy, z + dz, B_GLASS);
            }
        }
    }
    free(height);
}

static bool tw_occluder(sc_block_id id) {
    const sc_block_def *d = sc_block_get(id);
    return d && d->layer == SC_LAYER_OPAQUE && (d->flags & SC_BF_OPAQUE);
}

void tw_compute_light(tw_world *w, int passes) {
    for (int z = 0; z < w->sz; ++z)
        for (int x = 0; x < w->sx; ++x) {
            int sky = 15;
            for (int y = w->sy - 1; y >= 0; --y) {
                const sc_block_id id = w->b[tw_idx(w, x, y, z)];
                if (tw_occluder(id)) sky = 0;
                else if (id == B_LEAVES || id == B_WATER || id == B_WATER_LOW) sky = sky > 2 ? sky - 2 : 0;
                const int blk = (id == B_LAVA) ? 15 : 0;
                w->l[tw_idx(w, x, y, z)] = (uint8_t)((sky << 4) | blk);
            }
        }
    for (int p = 0; p < passes; ++p) {
        for (int y = 1; y < w->sy - 1; ++y)
            for (int z = 1; z < w->sz - 1; ++z)
                for (int x = 1; x < w->sx - 1; ++x) {
                    const size_t i = tw_idx(w, x, y, z);
                    if (tw_occluder(w->b[i])) { w->l[i] = 0; continue; }
                    int sky = w->l[i] >> 4, blk = w->l[i] & 15;
                    const size_t nb[6] = { i - 1, i + 1, i - (size_t)w->sx, i + (size_t)w->sx,
                                           i - (size_t)w->sx * (size_t)w->sz, i + (size_t)w->sx * (size_t)w->sz };
                    for (int k = 0; k < 6; ++k) {
                        const int ns = (w->l[nb[k]] >> 4) - 1, nbk = (w->l[nb[k]] & 15) - 1;
                        if (ns > sky) sky = ns;
                        if (nbk > blk) blk = nbk;
                    }
                    w->l[i] = (uint8_t)((sky << 4) | blk);
                }
    }
}
