/*
 * mesh.c — Greedy voxel mesher (see mesh.h for the API and contracts).
 *
 * Owner: voxel-mesher (src/world/mesh*).
 * Thread-safety: no global mutable state. sc_mesh_tables is immutable after creation;
 *   sc_mesh_ctx is single-owner scratch (one per worker). No locks.
 *
 * Algorithm (per section):
 *   1. Classify (one branchless pass over the 34^3 padded ids): a per-id class byte
 *      (occluder bit | render layer << 1) gives, per (y,z) row, 64-bit masks over x of
 *      occluders (O) and opaque-layer emitters (E), plus one transposed occluder set with bits
 *      over y (needed for X-face AO). Bit i = padded coordinate i.
 *   2. Opaque face visibility is pure bit arithmetic:
 *        +/-Y faces, slice y, row z:  E[y][z] & ~O[y+-1][z]      (bits over x)
 *        +/-Z faces, slice z, row y:  E[y][z] & ~O[y][z+-1]      (bits over x)
 *        +/-X faces: E[y][z] & ~(O[y][z] >> 1 or << 1), bits scattered to slice x, row z, bit y
 *      The same masks run for every layer (E = cells of that layer). Only faces whose front
 *      cell has the same layer need a per-face check (translucent/fluid cull group, cutout id
 *      with SC_MESH_CULL_CUTOUT_SAME); see docs/mesher/MESHER.md.
 *   3. Per slice: the occupancy rows of the plane in front of the faces give AO for 32 faces at
 *      once, bit-sliced (2-bit AO per corner as two 32-bit planes). A 64-bit key per visible
 *      unit face = texture layer | 4 x AO | 4 x sky | 4 x block light.
 *   4. Lysenko-style greedy sweep over the bit rows merges rectangles of *identical* keys.
 *      This is exact: two adjacent visible faces share their common edge's corner values (same
 *      cells in front of that edge), so identical keys imply the values are constant along the
 *      merge direction and the GPU's interpolation over the merged quad reproduces the unit faces
 *      exactly. tests/mesher verifies this against a naive mesher with per-triangle
 *      interpolation at every unit corner.
 *   5. Each quad emits 4 packed vertices CCW-from-outside; if ao0+ao2 < ao1+ao3 the vertex
 *      order is rotated by one so the shared {0,1,2,2,3,0} index pattern splits the quad along
 *      the 1-3 diagonal (0fps.net anisotropy fix).
 *
 * Per-face axes: "bit" axis bu and "row" axis bv are X/Z for Y faces, X/Y for Z faces and Y/Z for
 * X faces (chosen so masks come straight from x-rows). bu x bv = +d for X and Z, -d for Y; the
 * CCW corner table is picked accordingly.
 *
 * AO rule (per vertex, from the 3 cells in front of the face around that vertex):
 *   ao = (side1 && side2) ? 0 : 3 - (side1 + side2 + corner)   (3 = unoccluded)
 * Only occluders (full opaque cubes) occlude. Translucent and fluid faces get ao = 3.
 * Smooth light per vertex: rounded mean over the front cell, side1, side2 and corner, skipping
 * occluders (and the corner when both sides are occluders), separately for sky and block.
 * Dense slices (>= MESH_LIGHT_GRID_MIN_FACES faces) compute it once per vertex on a 33x33 grid,
 * which gives identical results (tested against the naive mesher).
 */
#include "mesh.h"

#include "sc/sc_core.h"

#include <string.h>

/* Bit intrinsics. Callers never pass 0 to ctz. MSVC x64 uses intrinsics; other MSVC targets
 * (ARM64, x86) use portable code (no __popcnt on ARM64, no _BitScanForward64 on x86). */
#if defined(_MSC_VER) && defined(_M_X64)
#  include <intrin.h>
static inline int mesh_ctz32(uint32_t x) { unsigned long i; _BitScanForward(&i, x); return (int)i; }
static inline int mesh_ctz64(uint64_t x) { unsigned long i; _BitScanForward64(&i, x); return (int)i; }
static inline int mesh_popcnt32(uint32_t x) { return (int)__popcnt(x); }
static inline int mesh_popcnt64(uint64_t x) { return (int)__popcnt64(x); }
#elif defined(_MSC_VER)
#  include <intrin.h>
static inline int mesh_ctz32(uint32_t x) { unsigned long i; _BitScanForward(&i, x); return (int)i; }
static inline int mesh_ctz64(uint64_t x) {
    unsigned long i;
    if ((uint32_t)x) { _BitScanForward(&i, (uint32_t)x); return (int)i; }
    _BitScanForward(&i, (uint32_t)(x >> 32));
    return (int)i + 32;
}
static inline int mesh_popcnt64(uint64_t x) {
    x = x - ((x >> 1) & 0x5555555555555555ull);
    x = (x & 0x3333333333333333ull) + ((x >> 2) & 0x3333333333333333ull);
    x = (x + (x >> 4)) & 0x0F0F0F0F0F0F0F0Full;
    return (int)((x * 0x0101010101010101ull) >> 56);
}
static inline int mesh_popcnt32(uint32_t x) { return mesh_popcnt64(x); }
#else
static inline int mesh_ctz32(uint32_t x) { return __builtin_ctz(x); }
static inline int mesh_ctz64(uint64_t x) { return __builtin_ctzll(x); }
static inline int mesh_popcnt32(uint32_t x) { return __builtin_popcount(x); }
static inline int mesh_popcnt64(uint64_t x) { return __builtin_popcountll(x); }
#endif

#define N   SC_MESH_SIZE   /* 32 */
#define P   SC_MESH_PAD    /* 34 */
#define INTERIOR_BITS 0x1FFFFFFFEull   /* padded coords 1..32 */

#define CLS_OCCLUDER    0x01u
#define CLS_LAYER(c)    ((uint32_t)(c) >> 1)

#define INITIAL_QUADS   ((uint32_t)SC_MESH_INITIAL_QUADS)

/* Key layout (also the merge criterion): [0..15] tex, [16..23] ao 2 bits x corner k,
 * [24..39] sky 4 bits x k, [40..55] block light 4 bits x k. */
#define KEY_AO_SHIFT  16
#define KEY_SKY_SHIFT 24
#define KEY_BLK_SHIFT 40

/* Slices with at least this many visible faces compute smooth light once per vertex
 * (33x33 grid, ~2.2k cell reads) instead of per face corner (up to 16 reads per face). */
#define MESH_LIGHT_GRID_MIN_FACES 96u

struct sc_mesh_tables {
    uint32_t  count;
    uint8_t  *cls;          /* [65536] occluder | layer << 1; ids >= count are 0 (air), so
                               the hot classify loop needs no range check (64 KiB, shared) */
    uint16_t *cull_group;   /* [count] translucent/fluid: same layer+group => shared face culled */
    uint16_t *face_tex;     /* [SC_FACE_COUNT][count] texture array layer */
};

typedef struct mesh_stream_buf {
    sc_mesh_vertex *verts;
    uint32_t        quads;
    uint32_t        cap_quads;
    uint32_t        underused;   /* consecutive under-used calls (shrink hysteresis) */
    uint32_t        face_first[SC_FACE_COUNT + 1];
} mesh_stream_buf;

struct sc_mesh_ctx {
    const sc_mesh_tables *tables;
    /* per-call inputs */
    const sc_block_id *blocks;
    const uint8_t     *light;
    uint8_t            default_light;
    uint32_t           flags;
    /* scratch */
    uint64_t occx[P][P];    /* [y][z] occluders, bits over x */
    uint64_t occy[P][P];    /* [z][x] occluders, bits over y */
    uint64_t lay[SC_MESH_STREAM_COUNT][P][P];    /* [stream][y][z] cells of layer stream+1, bits over x */
    uint32_t streams_present;                    /* bit per stream with any cell in the 34^3 box */
    uint32_t rows[SC_MESH_STREAM_COUNT][N][N];   /* current face: [stream][slice][row] bits */
    uint64_t keys[N][N];                         /* current slice: [row][bit] */
    uint8_t  vlight[N + 1][N + 1];               /* current slice: smoothed light per vertex [row][bit] */
    /* output */
    mesh_stream_buf out[SC_MESH_STREAM_COUNT];
};

static const int32_t k_stride[3] = { 1, P * P, P };   /* x, y, z strides in padded layout */
static const int k_bit_axis[3]   = { 1, 0, 0 };       /* bu per face axis d */
static const int k_row_axis[3]   = { 2, 2, 1 };       /* bv per face axis d */
static const int k_handed[3]     = { 1, 0, 1 };       /* bu x bv == +d ? */

/* Corner (cb, cr) along (bit axis, row axis) per corner index, CCW seen from the side
 * bu x bv points to (table 0) or the opposite side (table 1). */
static const uint8_t k_corner[2][4][2] = {
    { {0, 0}, {1, 0}, {1, 1}, {0, 1} },
    { {0, 0}, {0, 1}, {1, 1}, {1, 0} },
};

/* Rounded mean of n in 1..4 light samples (sum 0..60): k_light_avg[n][sum] = (2*sum+n)/(2n).
 * Replaces 8 integer divisions per face. Generated; row 0 unused. */
static const uint8_t k_light_avg[5][61] = {
    { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
      0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
      0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
      0 },
    { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 15, 15, 15, 15,
      15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15,
      15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15,
      15 },
    { 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10,
      10, 11, 11, 12, 12, 13, 13, 14, 14, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15,
      15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15,
      15 },
    { 0, 0, 1, 1, 1, 2, 2, 2, 3, 3, 3, 4, 4, 4, 5, 5, 5, 6, 6, 6,
      7, 7, 7, 8, 8, 8, 9, 9, 9, 10, 10, 10, 11, 11, 11, 12, 12, 12, 13, 13,
      13, 14, 14, 14, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15,
      15 },
    { 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5,
      5, 5, 6, 6, 6, 6, 7, 7, 7, 7, 8, 8, 8, 8, 9, 9, 9, 9, 10, 10,
      10, 10, 11, 11, 11, 11, 12, 12, 12, 12, 13, 13, 13, 13, 14, 14, 14, 14, 15, 15,
      15 },
};

/* ===================================== tables ======================================= */

sc_mesh_tables *sc_mesh_tables_create(void) {
    uint32_t count = sc_block_count();
    if (count == 0) count = 1;
    sc_mesh_tables *t = SC_NEW(sc_mesh_tables, SC_MEM_MESH);
    if (!t) return NULL;
    t->count = count;
    t->cls = SC_NEW_ARRAY(uint8_t, 65536u, SC_MEM_MESH);
    t->cull_group = SC_NEW_ARRAY(uint16_t, count, SC_MEM_MESH);
    t->face_tex = SC_NEW_ARRAY(uint16_t, (size_t)count * SC_FACE_COUNT, SC_MEM_MESH);
    if (!t->cls || !t->cull_group || !t->face_tex) { sc_mesh_tables_destroy(t); return NULL; }
    memset(t->cls, 0, 65536u);
    memset(t->cull_group, 0, sizeof(uint16_t) * count);
    memset(t->face_tex, 0, sizeof(uint16_t) * count * SC_FACE_COUNT);
    for (uint32_t id = 1; id < count; ++id) {
        const sc_block_def *def = sc_block_get((sc_block_id)id);
        if (!def || def->layer == SC_LAYER_INVISIBLE || def->layer > SC_LAYER_FLUID) continue;
        const uint32_t occ = def->layer == SC_LAYER_OPAQUE && (def->flags & SC_BF_OPAQUE);
        t->cls[id] = (uint8_t)(occ | ((uint32_t)def->layer << 1));
        t->cull_group[id] = def->texture_set;
        for (uint32_t f = 0; f < SC_FACE_COUNT; ++f) t->face_tex[f * count + id] = def->texture_set;
    }
    return t;
}

void sc_mesh_tables_destroy(sc_mesh_tables *t) {
    if (!t) return;
    SC_FREE(t->cls);
    SC_FREE(t->cull_group);
    SC_FREE(t->face_tex);
    SC_FREE(t);
}

bool sc_mesh_tables_set_face_texture(sc_mesh_tables *t, sc_block_id id, sc_mesh_face face,
                                     uint16_t layer) {
    if (!t || id >= t->count || (unsigned)face >= SC_FACE_COUNT) return false;
    t->face_tex[(uint32_t)face * t->count + id] = layer;
    return true;
}

/* ===================================== context ====================================== */

sc_mesh_ctx *sc_mesh_ctx_create(const sc_mesh_tables *tables) {
    if (!tables) return NULL;
    sc_mesh_ctx *ctx = (sc_mesh_ctx *)SC_ALLOC_ALIGNED(sizeof(sc_mesh_ctx), 64, SC_MEM_MESH);
    if (!ctx) return NULL;
    memset(ctx, 0, sizeof(*ctx));
    ctx->tables = tables;
    for (int s = 0; s < SC_MESH_STREAM_COUNT; ++s) {
        ctx->out[s].verts = SC_NEW_ARRAY(sc_mesh_vertex, INITIAL_QUADS * 4u, SC_MEM_MESH);
        if (!ctx->out[s].verts) { sc_mesh_ctx_destroy(ctx); return NULL; }
        ctx->out[s].cap_quads = INITIAL_QUADS;
    }
    return ctx;
}

void sc_mesh_ctx_destroy(sc_mesh_ctx *ctx) {
    if (!ctx) return;
    for (int s = 0; s < SC_MESH_STREAM_COUNT; ++s) SC_FREE(ctx->out[s].verts);
    SC_FREE(ctx);
}

size_t sc_mesh_ctx_bytes(const sc_mesh_ctx *ctx) {
    if (!ctx) return 0;
    size_t b = sizeof(*ctx);
    for (int s = 0; s < SC_MESH_STREAM_COUNT; ++s)
        b += (size_t)ctx->out[s].cap_quads * 4u * sizeof(sc_mesh_vertex);
    return b;
}

/* Doubles capacity, clamped to SC_MESH_MAX_QUADS (a stream can never need more). */
static bool mesh_grow(mesh_stream_buf *sb) {
    uint32_t ncap = sb->cap_quads * 2u;
    if (ncap > (uint32_t)SC_MESH_MAX_QUADS) ncap = (uint32_t)SC_MESH_MAX_QUADS;
    if (SC_UNLIKELY(ncap <= sb->cap_quads)) {
        /* Cannot happen: a stream holds at most SC_MESH_MAX_QUADS (one quad per face). */
        SC_ASSERT(ncap > sb->cap_quads);
        SC_LOG_E("mesh", "bug: stream would exceed SC_MESH_MAX_QUADS (%u quads)", sb->cap_quads);
        return false;
    }
    sc_mesh_vertex *nv = (sc_mesh_vertex *)SC_REALLOC(sb->verts,
                                                      (size_t)ncap * 4u * sizeof(sc_mesh_vertex),
                                                      SC_MEM_MESH);
    if (!nv) return false;
    sb->verts = nv;
    sb->cap_quads = ncap;
    return true;
}

/* Shrink policy (mesh.h), applied at the end of every sc_mesh_section(): if a stream's capacity
 * exceeds 4 x initial and SC_MESH_SHRINK_AFTER_CALLS consecutive calls used < 1/4 of it,
 * realloc down to the smallest initial x 2^k that holds this call's quads. Realloc keeps the
 * live output (at most cap/4 quads are copied). On failure the old buffer is kept. */
static void mesh_shrink_policy(mesh_stream_buf *sb) {
    if (sb->cap_quads <= 4u * INITIAL_QUADS || sb->quads >= sb->cap_quads / 4u) {
        sb->underused = 0;
        return;
    }
    if (++sb->underused < (uint32_t)SC_MESH_SHRINK_AFTER_CALLS) return;
    sb->underused = 0;
    uint32_t ncap = INITIAL_QUADS;
    while (ncap < sb->quads) ncap *= 2u;
    sc_mesh_vertex *nv = (sc_mesh_vertex *)SC_REALLOC(sb->verts,
                                                      (size_t)ncap * 4u * sizeof(sc_mesh_vertex),
                                                      SC_MEM_MESH);
    if (!nv) return;
    sb->verts = nv;
    sb->cap_quads = ncap;
}

void sc_mesh_ctx_trim(sc_mesh_ctx *ctx) {
    if (!ctx) return;
    for (int s = 0; s < SC_MESH_STREAM_COUNT; ++s) {
        mesh_stream_buf *sb = &ctx->out[s];
        if (sb->cap_quads <= INITIAL_QUADS) continue;
        sc_mesh_vertex *nv = SC_NEW_ARRAY(sc_mesh_vertex, INITIAL_QUADS * 4u, SC_MEM_MESH);
        if (!nv) continue;
        SC_FREE(sb->verts);   /* output already invalidated by contract */
        sb->verts = nv;
        sb->cap_quads = INITIAL_QUADS;
        sb->quads = 0;
        sb->underused = 0;
        memset(sb->face_first, 0, sizeof(sb->face_first));
    }
}

/* ===================================== classify ===================================== */

/* Returns false when the interior can produce no geometry at all (fast exit). */
static bool mesh_classify(sc_mesh_ctx *ctx) {
    const uint8_t *cls_of = ctx->tables->cls;
    const uint64_t full = (1ull << P) - 1u;
    memset(ctx->occy, 0, sizeof(ctx->occy));
    uint32_t layers = 0;

    for (int y = 0; y < P; ++y) {
        const uint64_t ybit = 1ull << y;
        for (int z = 0; z < P; ++z) {
            const sc_block_id *row = ctx->blocks + SC_MESH_PIDX(0, y, z);
            uint64_t *oy = ctx->occy[z];
            uint64_t o = 0;
            uint64_t lm[SC_LAYER_FLUID + 1] = { 0, 0, 0, 0, 0 };   /* per render layer */
            /* Uniform rows (all air, all stone, all water...) dominate real sections: detect
             * with 64-bit word compares (34 ids = 8 x 4 ids + 2 ids) and classify once. */
            const uint64_t pat = (uint64_t)row[0] * 0x0001000100010001ull;
            uint64_t diff = 0;
            for (int i = 0; i < 8; ++i) {
                uint64_t wv;
                memcpy(&wv, row + 4 * i, sizeof(wv));
                diff |= wv ^ pat;
            }
            diff |= (uint64_t)(row[32] ^ row[0]) | (uint64_t)(row[33] ^ row[0]);
            if (!diff) {
                const uint32_t c = cls_of[row[0]];
                const uint32_t layer = CLS_LAYER(c);
                layers |= 1u << layer;
                if (c & CLS_OCCLUDER) {
                    o = full;
                    for (int x = 0; x < P; ++x) oy[x] |= ybit;
                }
                lm[layer] = full;
            } else {
                for (int x = 0; x < P; ++x) {
                    const uint32_t c = cls_of[row[x]];
                    const uint32_t layer = CLS_LAYER(c);
                    const uint64_t oc = c & CLS_OCCLUDER;
                    o |= oc << x;
                    lm[layer] |= 1ull << x;
                    oy[x] |= oc << y;
                    layers |= 1u << layer;
                }
            }
            ctx->occx[y][z] = o;
            for (int st = 0; st < SC_MESH_STREAM_COUNT; ++st) ctx->lay[st][y][z] = lm[st + 1];
        }
    }

    ctx->streams_present = (layers >> 1) & 0xFu;   /* bit st <=> layer st+1 occurs */
    uint64_t any = 0;
    for (int st = 0; st < SC_MESH_STREAM_COUNT; ++st) {
        if (!(ctx->streams_present & (1u << st))) continue;
        for (int y = 1; y <= N; ++y)
            for (int z = 1; z <= N; ++z) any |= ctx->lay[st][y][z];
    }
    return (any & INTERIOR_BITS) != 0;
}

/* ===================================== faces ======================================== */

typedef struct mesh_face_ctx {
    int f, d, bu, bv, neg, sgn;
    const uint8_t (*corner)[2];   /* k_corner[...] for this face */
    int32_t sd, su, sv;           /* padded strides: toward the front cell, along bu, along bv */
    uint32_t shd, shu, shv;       /* bit shift of each axis inside vertex.lo */
} mesh_face_ctx;

/* Computes the merge key of every visible face in slice s (rows[r] bit b). fr[w] = occluder
 * row (bits over padded bu) of the plane in front of the faces at padded row coordinate w. */
static void mesh_slice_keys(sc_mesh_ctx *ctx, const mesh_face_ctx *fc, int stream, int s,
                            const uint32_t *rows, const uint64_t *fr) {
    const sc_mesh_tables *t = ctx->tables;
    const uint16_t *ftex = t->face_tex + (size_t)fc->f * t->count;
    const uint32_t count = t->count;
    const sc_block_id *blocks = ctx->blocks;
    const uint8_t *light = ctx->light;
    const bool do_ao = stream <= SC_MESH_STREAM_CUTOUT;
    uint64_t const_bits = 0;
    if (!light) {
        const_bits |= ((uint64_t)(ctx->default_light >> 4) * 0x1111u) << KEY_SKY_SHIFT;
        const_bits |= ((uint64_t)(ctx->default_light & 15u) * 0x1111u) << KEY_BLK_SHIFT;
    }
    if (!do_ao) const_bits |= 0xFFull << KEY_AO_SHIFT;

    /* Dense slices: smooth light per VERTEX once (33x33) instead of per face corner. Exact:
     * every face touching a vertex sees the same 2x2 front cells; the per-face rule differs
     * only when both sides are occluders, and then the result is the front cell alone. */
    bool grid = false;
    if (light) {
        uint32_t nfaces = 0;
        for (int r = 0; r < N; ++r) nfaces += (uint32_t)mesh_popcnt32(rows[r]);
        grid = nfaces >= MESH_LIGHT_GRID_MIN_FACES;
    }
    if (grid) {
        const int32_t plane = (s + 1 + fc->sgn) * k_stride[fc->d];
        uint8_t csky[P][P], cblk[P][P], ccnt[P][P];   /* per padded front cell [row][bit] */
        for (int pr = 0; pr < P; ++pr) {
            const uint64_t occ = fr[pr];
            const uint8_t *lrow = light + plane + pr * fc->sv;
            for (int pb = 0; pb < P; ++pb) {
                const uint32_t free_ = (uint32_t)(~occ >> pb) & 1u;
                const uint32_t l = lrow[pb * fc->su] * free_;
                csky[pr][pb] = (uint8_t)(l >> 4);
                cblk[pr][pb] = (uint8_t)(l & 15u);
                ccnt[pr][pb] = (uint8_t)free_;
            }
        }
        for (int vr = 0; vr <= N; ++vr)
            for (int vb = 0; vb <= N; ++vb) {
                const uint32_t n = (uint32_t)ccnt[vr][vb] + ccnt[vr][vb + 1] + ccnt[vr + 1][vb] + ccnt[vr + 1][vb + 1];
                const uint32_t sk = (uint32_t)csky[vr][vb] + csky[vr][vb + 1] + csky[vr + 1][vb] + csky[vr + 1][vb + 1];
                const uint32_t bl = (uint32_t)cblk[vr][vb] + cblk[vr][vb + 1] + cblk[vr + 1][vb] + cblk[vr + 1][vb + 1];
                ctx->vlight[vr][vb] = (uint8_t)((k_light_avg[n][sk] << 4) | k_light_avg[n][bl]);
            }
    }

    for (int r = 0; r < N; ++r) {
        uint32_t bits = rows[r];
        if (!bits) continue;
        /* bit-sliced side/side/corner occupancy and AO for the 32 faces of this row */
        uint32_t s1m[4], s2m[4], cm[4], aolo[4], aohi[4];
        const uint64_t rm = fr[r], r0 = fr[r + 1], rp = fr[r + 2];
        for (int k = 0; k < 4; ++k) {
            const int cb = fc->corner[k][0], cr = fc->corner[k][1];
            const uint64_t rv = cr ? rp : rm;
            const uint32_t a = cb ? (uint32_t)(r0 >> 2) : (uint32_t)r0;
            const uint32_t b = (uint32_t)(rv >> 1);
            const uint32_t c = cb ? (uint32_t)(rv >> 2) : (uint32_t)rv;
            const uint32_t both = a & b;
            s1m[k] = a; s2m[k] = b; cm[k] = c;
            aolo[k] = ~(a ^ b ^ c) & ~both;                    /* 3 - count, low bit  */
            aohi[k] = ~((a & b) | (a & c) | (b & c)) & ~both;  /* 3 - count, high bit */
        }
        const int32_t rowbase = (s + 1) * k_stride[fc->d] + (r + 1) * fc->sv + fc->su;
        uint64_t *krow = ctx->keys[r];
        while (bits) {
            const int b = mesh_ctz32(bits);
            bits &= bits - 1;
            const int32_t idx = rowbase + b * fc->su;
            const uint32_t id = blocks[idx];
            uint64_t key = ftex[id < count ? id : 0u] | const_bits;
            if (do_ao) {
                for (int k = 0; k < 4; ++k) {
                    const uint64_t ao = ((aolo[k] >> b) & 1u) | (((aohi[k] >> b) & 1u) << 1);
                    key |= ao << (KEY_AO_SHIFT + 2 * k);
                }
            }
            if (grid) {
                const uint32_t lf = light[idx + fc->sd];
                for (int k = 0; k < 4; ++k) {
                    const int cb = fc->corner[k][0], cr = fc->corner[k][1];
                    const uint32_t lone = (s1m[k] >> b) & (s2m[k] >> b) & 1u;   /* side+side */
                    const uint32_t l = lone ? lf : ctx->vlight[r + cr][b + cb];
                    key |= (uint64_t)(l >> 4) << (KEY_SKY_SHIFT + 4 * k);
                    key |= (uint64_t)(l & 15u) << (KEY_BLK_SHIFT + 4 * k);
                }
            } else if (light) {
                const int32_t front = idx + fc->sd;
                for (int k = 0; k < 4; ++k) {
                    const int32_t du = fc->corner[k][0] ? fc->su : -fc->su;
                    const int32_t dv = fc->corner[k][1] ? fc->sv : -fc->sv;
                    const uint32_t s1 = (s1m[k] >> b) & 1u, s2 = (s2m[k] >> b) & 1u, cc = (cm[k] >> b) & 1u;
                    uint32_t l = light[front];
                    uint32_t sky = l >> 4, blk = l & 15u, n = 1;
                    if (!s1) { l = light[front + du]; sky += l >> 4; blk += l & 15u; ++n; }
                    if (!s2) { l = light[front + dv]; sky += l >> 4; blk += l & 15u; ++n; }
                    if (!(s1 & s2) && !cc) {
                        l = light[front + du + dv]; sky += l >> 4; blk += l & 15u; ++n;
                    }
                    key |= (uint64_t)k_light_avg[n][sky] << (KEY_SKY_SHIFT + 4 * k);
                    key |= (uint64_t)k_light_avg[n][blk] << (KEY_BLK_SHIFT + 4 * k);
                }
            }
            krow[b] = key;
        }
    }
}

/* Greedy-merges one slice of one stream and emits the quads. rows_in[r] bit b = visible face
 * at (b, r). Works on a local copy of the rows and cached buffer state so the vertex stores
 * cannot alias anything the loop reads (this halved merge+emit time in the worst case). */
static bool mesh_slice_merge(sc_mesh_ctx *ctx, const mesh_face_ctx *fc, int stream, int s,
                             const uint32_t *rows_in) {
    uint32_t rows[N];
    memcpy(rows, rows_in, sizeof(rows));
    const uint64_t (*keys)[N] = (const uint64_t (*)[N])ctx->keys;
    const bool greedy = !(ctx->flags & SC_MESH_NO_GREEDY);
    mesh_stream_buf *sb = &ctx->out[stream];
    sc_mesh_vertex *verts = sb->verts;
    uint32_t quads = sb->quads, cap = sb->cap_quads;

    const uint32_t shu = fc->shu, shv = fc->shv;
    const uint32_t plane = (uint32_t)(s + (fc->neg ? 0 : 1));
    const uint32_t base = (plane << fc->shd) | ((uint32_t)fc->f << 18);
    uint32_t cb[4], cr[4];
    for (int k = 0; k < 4; ++k) { cb[k] = fc->corner[k][0]; cr[k] = fc->corner[k][1]; }

    for (int r = 0; r < N; ++r) {
        while (rows[r]) {
            const uint32_t row = rows[r];
            const int b = mesh_ctz32(row);
            const uint64_t key = keys[r][b];
            int w = 1, h = 1;
            if (greedy) {
                while (b + w < N && ((row >> (b + w)) & 1u) && keys[r][b + w] == key) ++w;
            }
            const uint32_t mask = (w == N ? 0xFFFFFFFFu : ((1u << w) - 1u)) << b;
            if (greedy) {
                for (; r + h < N; ++h) {
                    if ((rows[r + h] & mask) != mask) break;
                    const uint64_t *kr = keys[r + h] + b;
                    int i = 0;
                    while (i < w && kr[i] == key) ++i;
                    if (i != w) break;
                }
            }
            for (int j = 0; j < h; ++j) rows[r + j] &= ~mask;

            /* ---- emit ---- */
            if (SC_UNLIKELY(quads == cap)) {
                sb->quads = quads;
                if (!mesh_grow(sb)) return false;
                verts = sb->verts;
                cap = sb->cap_quads;
            }
            sc_mesh_vertex *dst = verts + (size_t)quads * 4u;
            ++quads;
            const uint32_t aob = (uint32_t)(key >> KEY_AO_SHIFT) & 0xFFu;
            const uint32_t org = base + ((uint32_t)b << shu) + ((uint32_t)r << shv);
            const uint32_t wu = (uint32_t)w << shu, hv = (uint32_t)h << shv;
            const uint32_t tex = (uint32_t)(key & 0xFFFFu);
            uint32_t lo[4], hi[4];
            for (int k = 0; k < 4; ++k) {
                lo[k] = org + cb[k] * wu + cr[k] * hv + ((uint32_t)k << 21)
                      + (((aob >> (2 * k)) & 3u) << 23)
                      + ((uint32_t)((key >> (KEY_SKY_SHIFT + 4 * k)) & 15u) << 25);
                hi[k] = tex | ((uint32_t)((key >> (KEY_BLK_SHIFT + 4 * k)) & 15u) << 16);
            }
            /* anisotropy fix: split along the brighter diagonal (rotate start corner) */
            const int start = ((aob & 3u) + ((aob >> 4) & 3u) < ((aob >> 2) & 3u) + ((aob >> 6) & 3u)) ? 1 : 0;
            for (int j = 0; j < 4; ++j) {
                const int k = (start + j) & 3;
                dst[j].lo = lo[k];
                dst[j].hi = hi[k];
            }
        }
    }
    sb->quads = quads;
    return true;
}

/* Resolves faces whose neighbour has the same (non-occluding) layer: cutout faces are culled
 * between identical ids only with SC_MESH_CULL_CUTOUT_SAME; translucent / fluid faces are
 * culled between members of the same cull group (e.g. all water levels). Both ids are valid:
 * an id >= sc_block_count() classifies as air and never reaches here. */
static inline bool mesh_same_layer_culled(const sc_mesh_ctx *ctx, int st, int32_t idx, int32_t nidx) {
    const sc_block_id a = ctx->blocks[idx], b = ctx->blocks[nidx];
    if (st == SC_MESH_STREAM_CUTOUT) return (ctx->flags & SC_MESH_CULL_CUTOUT_SAME) && a == b;
    return ctx->tables->cull_group[a] == ctx->tables->cull_group[b];
}

/* Visible faces of padded row (y,z) / column bits: vis = E & ~O(front). For streams with a
 * same-layer rule, faces whose front cell is the same layer (amb) are checked per face.
 * e, o, n: emitter, occluder and same-layer masks of the FRONT cells aligned to the emitter
 * bits; base: padded index of bit 0 of this row; bstride: padded stride of one bit. */
static inline uint64_t mesh_vis_bits(const sc_mesh_ctx *ctx, const mesh_face_ctx *fc, int st,
                                     uint64_t e, uint64_t o_front, uint64_t n_front,
                                     int32_t base, int32_t bstride) {
    uint64_t vis = e & ~o_front & INTERIOR_BITS;
    if (st != SC_MESH_STREAM_OPAQUE) {
        uint64_t amb = vis & n_front;
        if (st == SC_MESH_STREAM_CUTOUT && !(ctx->flags & SC_MESH_CULL_CUTOUT_SAME)) amb = 0;
        while (amb) {
            const int i = mesh_ctz64(amb);
            amb &= amb - 1;
            const int32_t idx = base + i * bstride;
            if (mesh_same_layer_culled(ctx, st, idx, idx + fc->sd)) vis &= ~(1ull << i);
        }
    }
    return vis;
}

/* Fills ctx->rows[st] for face fc and every present stream; returns the per-stream "has faces"
 * mask and per-stream slice masks in slice_any. Adds the visible unit faces to *visible.
 * Every layer uses the same bit arithmetic as opaque: E = cells of the stream's layer,
 * O = occluders. Only same-layer neighbours need a per-face id / cull-group check. */
static uint32_t mesh_face_rows(sc_mesh_ctx *ctx, const mesh_face_ctx *fc,
                               uint32_t slice_any[SC_MESH_STREAM_COUNT], uint32_t *visible) {
    uint32_t used = 0, vis_count = 0;
    for (int st = 0; st < SC_MESH_STREAM_COUNT; ++st) {
        slice_any[st] = 0;
        if (!(ctx->streams_present & (1u << st))) continue;
        const uint64_t (*E)[P] = (const uint64_t (*)[P])ctx->lay[st];
        uint32_t (*rows)[N] = ctx->rows[st];
        uint32_t sa = 0;
        if (fc->d == 0) {
            /* X faces: the front cell is the neighbouring bit of the same x-row; bits scatter
             * to slice x, row z, bit y. */
            memset(rows, 0, sizeof(ctx->rows[0]));
            for (int y = 1; y <= N; ++y) {
                for (int z = 1; z <= N; ++z) {
                    const uint64_t e = E[y][z];
                    if (!(e & INTERIOR_BITS)) continue;
                    const uint64_t o = ctx->occx[y][z];
                    const uint64_t of = fc->neg ? (o << 1) : (o >> 1);
                    const uint64_t nf = fc->neg ? (e << 1) : (e >> 1);
                    uint64_t vis = mesh_vis_bits(ctx, fc, st, e, of, nf, SC_MESH_PIDX(0, y, z), 1);
                    if (!vis) continue;
                    vis_count += (uint32_t)mesh_popcnt64(vis);
                    sa |= (uint32_t)(vis >> 1);
                    const uint32_t bbit = 1u << (y - 1);
                    do {
                        rows[mesh_ctz64(vis) - 1][z - 1] |= bbit;
                        vis &= vis - 1;
                    } while (vis);
                }
            }
        } else {
            /* Y faces: slice y, row z; Z faces: slice z, row y; bits over x, front = adjacent row */
            for (int s = 0; s < N; ++s) {
                uint32_t any = 0;
                for (int r = 0; r < N; ++r) {
                    int y, z, fy, fz;
                    if (fc->d == 1) { y = s + 1; z = r + 1; fy = y + fc->sgn; fz = z; }
                    else            { y = r + 1; z = s + 1; fy = y; fz = z + fc->sgn; }
                    const uint64_t e = E[y][z];
                    uint32_t v = 0;
                    if (e & INTERIOR_BITS)
                        v = (uint32_t)(mesh_vis_bits(ctx, fc, st, e, ctx->occx[fy][fz], E[fy][fz],
                                                     SC_MESH_PIDX(0, y, z), 1) >> 1);
                    rows[s][r] = v;
                    any |= v;
                    vis_count += (uint32_t)mesh_popcnt32(v);
                }
                if (any) sa |= 1u << s;
            }
        }
        slice_any[st] = sa;
        if (sa) used |= 1u << st;
    }
    *visible += vis_count;
    return used;
}

bool sc_mesh_section(sc_mesh_ctx *ctx, const sc_mesh_input *in, sc_mesh_output *out) {
    SC_PROFILE_BEGIN("mesh_section");
    bool ok = true;
    memset(out, 0, sizeof(*out));
    ctx->blocks = in->blocks;
    ctx->light = in->light;
    ctx->default_light = in->default_light;
    ctx->flags = in->flags;
    for (int s = 0; s < SC_MESH_STREAM_COUNT; ++s) {
        mesh_stream_buf *sb = &ctx->out[s];
        sb->quads = 0;
        memset(sb->face_first, 0, sizeof(sb->face_first));
    }

    uint32_t visible = 0;
    if (mesh_classify(ctx)) {
        for (int f = 0; f < SC_FACE_COUNT && ok; ++f) {
            mesh_face_ctx fc;
            fc.f = f; fc.d = f >> 1; fc.neg = f & 1; fc.sgn = fc.neg ? -1 : 1;
            fc.bu = k_bit_axis[fc.d]; fc.bv = k_row_axis[fc.d];
            fc.corner = k_corner[fc.neg ^ (k_handed[fc.d] ? 0 : 1)];
            fc.sd = fc.sgn * k_stride[fc.d];
            fc.su = k_stride[fc.bu]; fc.sv = k_stride[fc.bv];
            fc.shd = 6u * (uint32_t)fc.d; fc.shu = 6u * (uint32_t)fc.bu; fc.shv = 6u * (uint32_t)fc.bv;
            for (int s = 0; s < SC_MESH_STREAM_COUNT; ++s) ctx->out[s].face_first[f] = ctx->out[s].quads;

            uint32_t slice_any[SC_MESH_STREAM_COUNT];
            const uint32_t used = mesh_face_rows(ctx, &fc, slice_any, &visible);
            if (!used) continue;

            for (int st = 0; st < SC_MESH_STREAM_COUNT && ok; ++st) {
                uint32_t sm = slice_any[st];
                while (sm && ok) {
                    const int s = mesh_ctz32(sm);
                    sm &= sm - 1;
                    /* occluder rows of the plane in front of slice s, indexed by padded bv */
                    uint64_t fr[P];
                    const int t = s + 1 + fc.sgn;
                    for (int w = 0; w < P; ++w)
                        fr[w] = fc.d == 0 ? ctx->occy[w][t] : (fc.d == 1 ? ctx->occx[t][w] : ctx->occx[w][t]);
                    uint32_t *rows = ctx->rows[st][s];
                    mesh_slice_keys(ctx, &fc, st, s, rows, fr);
                    ok = mesh_slice_merge(ctx, &fc, st, s, rows);
                }
            }
        }
    }

    for (int s = 0; s < SC_MESH_STREAM_COUNT; ++s) {
        mesh_stream_buf *sb = &ctx->out[s];
        if (!ok) { sb->quads = 0; memset(sb->face_first, 0, sizeof(sb->face_first)); }
        sb->face_first[SC_FACE_COUNT] = sb->quads;
        mesh_shrink_policy(sb);   /* before handing out the pointer */
        out->stream[s].verts = sb->verts;
        out->stream[s].quad_count = sb->quads;
        memcpy(out->stream[s].face_first, sb->face_first, sizeof(sb->face_first));
        out->stats.quads += sb->quads;
    }
    out->stats.visible_faces = ok ? visible : 0;
    if (!ok) SC_LOG_E("mesh", "out of memory while meshing section");
    SC_PROFILE_END();
    return ok;
}

/* ===================================== gather ======================================= */

void sc_mesh_gather_snapshot(const sc_world_snapshot *snap, sc_ivec3 sc, sc_block_id *out_blocks,
                             uint8_t *out_light) {
    /* copy_box order (x fastest, then z, then y) == SC_MESH_PIDX on padded coordinates */
    const sc_ivec3 min = { sc.x * N - 1, sc.y * N - 1, sc.z * N - 1 };
    const sc_ivec3 size = { P, P, P };
    sc_world_snapshot_copy_box(snap, min, size, out_blocks, out_light);
}
