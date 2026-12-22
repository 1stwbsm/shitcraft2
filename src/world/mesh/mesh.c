/*
 * mesh.c — Greedy voxel mesher (see mesh.h for the API and contracts).
 *
 * Owner: voxel-mesher (src/world/mesh*).
 * Thread-safety: no global mutable state. sc_mesh_tables is immutable after creation;
 *   sc_mesh_ctx is single-owner scratch (one per worker). No locks.
 *
 * Algorithm (per section):
 *   1. Classify the 34^3 padded block array once through the shared per-id table into a byte
 *      per cell (occluder bit + render layer) and two sets of 64-bit occupancy columns along
 *      each axis: "occluder" (full opaque cubes) and "opaque emitter". Bit i of a column is
 *      padded coordinate i along that axis.
 *   2. For each of the 6 face directions, opaque face visibility for a whole column is one
 *      bit operation: vis = E & ~(O >> 1) (+ faces) or E & ~(O << 1) (- faces). Set bits are
 *      scattered into per-slice 32x32 bit rows. Cutout / translucent / fluid cells (usually
 *      few) are tested per cell with their layer-specific culling rules into their own rows.
 *   3. Per slice and stream: compute a 64-bit key for every visible unit face = texture layer
 *      + the four corners' AO (2 bits) + sky light (4 bits) + block light (4 bits). Then a
 *      Lysenko-style greedy sweep over the bit rows merges rectangles of *identical* keys.
 *      Merging identical keys is exact: two adjacent visible faces share their common edge's
 *      corner values (same 2x2 neighbourhood in front of the face), so identical keys imply
 *      the values are constant along the merge direction and bilinear interpolation over the
 *      merged quad reproduces the unit faces exactly (verified against a naive mesher in
 *      tests/mesher).
 *   4. Each merged quad emits 4 packed vertices CCW-from-outside; if ao0+ao2 < ao1+ao3 the
 *      vertex order is rotated by one so the shared {0,1,2,2,3,0} index pattern splits the
 *      quad along the 1-3 diagonal (0fps.net anisotropy fix).
 *
 * AO rule (per vertex, from the 3 cells in front of the face around that vertex):
 *   ao = (side1 && side2) ? 0 : 3 - (side1 + side2 + corner)   (3 = unoccluded)
 * Only occluders (full opaque cubes) occlude. Translucent and fluid faces get ao = 3.
 * Smooth light per vertex: rounded mean over the front cell, side1, side2 and corner, skipping
 * occluders (and the corner when both sides are occluders), separately for sky and block.
 */
#include "mesh.h"

#include "sc/sc_core.h"

#include <string.h>

#if defined(_MSC_VER)
#  include <intrin.h>
static inline int mesh_ctz32(uint32_t x) { unsigned long i; _BitScanForward(&i, x); return (int)i; }
static inline int mesh_ctz64(uint64_t x) { unsigned long i; _BitScanForward64(&i, x); return (int)i; }
static inline int mesh_popcnt64(uint64_t x) { return (int)__popcnt64(x); }
#else
static inline int mesh_ctz32(uint32_t x) { return __builtin_ctz(x); }
static inline int mesh_ctz64(uint64_t x) { return __builtin_ctzll(x); }
static inline int mesh_popcnt64(uint64_t x) { return __builtin_popcountll(x); }
#endif

#define N   SC_MESH_SIZE   /* 32 */
#define P   SC_MESH_PAD    /* 34 */
#define INTERIOR_BITS 0x1FFFFFFFEull   /* padded coords 1..32 */

#define CLS_OCCLUDER   0x01u
#define CLS_LAYER_SHIFT 1
#define CLS_LAYER(c)   ((uint32_t)((c) >> CLS_LAYER_SHIFT) & 7u)

#define INITIAL_QUADS  4096u

typedef struct mesh_block_info {
    uint8_t  layer;                    /* sc_render_layer */
    uint8_t  occluder;                 /* full opaque cube: culls neighbours, casts AO */
    uint16_t cull_group;               /* translucent/fluid: same layer+group => shared face culled */
    uint16_t face_tex[SC_FACE_COUNT];  /* texture array layer per face */
} mesh_block_info;

struct sc_mesh_tables {
    uint32_t         count;
    mesh_block_info *info;
};

typedef struct mesh_stream_buf {
    sc_mesh_vertex *verts;
    uint32_t        quads;
    uint32_t        cap_quads;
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
    uint8_t  cls[SC_MESH_PAD_VOLUME];
    uint64_t occ_col[3][P][P];        /* [axis][p along axis+1][q along axis+2] */
    uint64_t emit_col[3][P][P];       /* opaque-layer emitters */
    uint32_t rows[SC_MESH_STREAM_COUNT][N][N];   /* current face: [stream][slice][v] bits over u */
    uint64_t keys[N][N];              /* current slice: [v][u] */
    uint32_t other_count;
    uint32_t other_cells[N * N * N];  /* packed padded coords of non-opaque interior cells */
    /* output */
    mesh_stream_buf out[SC_MESH_STREAM_COUNT];
};

static const int32_t k_stride[3] = { 1, P * P, P };   /* x, y, z strides in padded layout */

/* Corner (cu, cv) per corner index, CCW seen from outside. [neg][corner][0=u,1=v].
 * u = axis+1, v = axis+2 (mod 3) so u x v = +axis. */
static const uint8_t k_corner_uv[2][4][2] = {
    { {0, 0}, {1, 0}, {1, 1}, {0, 1} },   /* + face */
    { {0, 0}, {0, 1}, {1, 1}, {1, 0} },   /* - face */
};

/* ===================================== tables ======================================= */

sc_mesh_tables *sc_mesh_tables_create(void) {
    uint32_t count = sc_block_count();
    if (count == 0) count = 1;
    sc_mesh_tables *t = SC_NEW(sc_mesh_tables, SC_MEM_MESH);
    if (!t) return NULL;
    t->count = count;
    t->info = SC_NEW_ARRAY(mesh_block_info, count, SC_MEM_MESH);
    if (!t->info) { SC_FREE(t); return NULL; }
    memset(t->info, 0, sizeof(mesh_block_info) * count);
    for (uint32_t id = 1; id < count; ++id) {
        const sc_block_def *def = sc_block_get((sc_block_id)id);
        mesh_block_info *bi = &t->info[id];
        if (!def || def->layer == SC_LAYER_INVISIBLE || def->layer > SC_LAYER_FLUID) continue;
        bi->layer      = (uint8_t)def->layer;
        bi->occluder   = (uint8_t)(def->layer == SC_LAYER_OPAQUE && (def->flags & SC_BF_OPAQUE));
        bi->cull_group = def->texture_set;
        for (int f = 0; f < SC_FACE_COUNT; ++f) bi->face_tex[f] = def->texture_set;
    }
    return t;
}

void sc_mesh_tables_destroy(sc_mesh_tables *t) {
    if (!t) return;
    SC_FREE(t->info);
    SC_FREE(t);
}

bool sc_mesh_tables_set_face_texture(sc_mesh_tables *t, sc_block_id id, sc_mesh_face face,
                                     uint16_t layer) {
    if (!t || id >= t->count || (unsigned)face >= SC_FACE_COUNT) return false;
    t->info[id].face_tex[face] = layer;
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

static bool mesh_grow(mesh_stream_buf *sb) {
    uint32_t ncap = sb->cap_quads * 2u;
    sc_mesh_vertex *nv = (sc_mesh_vertex *)SC_REALLOC(sb->verts,
                                                      (size_t)ncap * 4u * sizeof(sc_mesh_vertex),
                                                      SC_MEM_MESH);
    if (!nv) return false;
    sb->verts = nv;
    sb->cap_quads = ncap;
    return true;
}

/* ===================================== classify ===================================== */

static void mesh_classify(sc_mesh_ctx *ctx) {
    const mesh_block_info *info = ctx->tables->info;
    const uint32_t count = ctx->tables->count;
    const sc_block_id *blocks = ctx->blocks;
    memset(ctx->occ_col, 0, sizeof(ctx->occ_col));
    memset(ctx->emit_col, 0, sizeof(ctx->emit_col));
    ctx->other_count = 0;

    for (int y = 0; y < P; ++y) {
        const bool iy = (y >= 1 && y <= N);
        for (int z = 0; z < P; ++z) {
            const bool iyz = iy && z >= 1 && z <= N;
            const int base = SC_MESH_PIDX(0, y, z);
            uint64_t occ_x = 0, emit_x = 0;
            for (int x = 0; x < P; ++x) {
                sc_block_id id = blocks[base + x];
                if (id >= count) id = SC_BLOCK_AIR;   /* unknown ids mesh as air */
                const mesh_block_info *bi = &info[id];
                const uint8_t c = (uint8_t)(bi->occluder | (bi->layer << CLS_LAYER_SHIFT));
                ctx->cls[base + x] = c;
                if (!c) continue;
                const uint64_t bx = 1ull << x;
                if (bi->occluder) {
                    occ_x |= bx;
                    ctx->occ_col[1][z][x] |= 1ull << y;    /* axis Y: p = Z, q = X */
                    ctx->occ_col[2][x][y] |= 1ull << z;    /* axis Z: p = X, q = Y */
                }
                if (bi->layer == SC_LAYER_OPAQUE) {
                    emit_x |= bx;
                    ctx->emit_col[1][z][x] |= 1ull << y;
                    ctx->emit_col[2][x][y] |= 1ull << z;
                } else if (iyz && x >= 1 && x <= N) {
                    ctx->other_cells[ctx->other_count++] =
                        (uint32_t)x | ((uint32_t)y << 6) | ((uint32_t)z << 12);
                }
            }
            ctx->occ_col[0][y][z]  = occ_x;    /* axis X: p = Y, q = Z */
            ctx->emit_col[0][y][z] = emit_x;
        }
    }
}

/* ===================================== faces ======================================== */

typedef struct mesh_face_ctx {
    int f, d, ud, vd, neg;
    int32_t sd, su, sv;     /* strides along d (signed toward the front), u, v */
} mesh_face_ctx;

static inline uint32_t mesh_light_at(const sc_mesh_ctx *ctx, int32_t idx) {
    return ctx->light ? ctx->light[idx] : ctx->default_light;
}

/* Key layout: [0..15] tex, [16..23] ao (2 bits x 4 corners), [24..39] sky (4 x 4),
 * [40..55] block light (4 x 4). Corner k occupies sub-field k. */
static uint64_t mesh_face_key(const sc_mesh_ctx *ctx, const mesh_face_ctx *fc, int stream,
                              int s, int u, int v) {
    int c[3];
    c[fc->d] = s + 1; c[fc->ud] = u + 1; c[fc->vd] = v + 1;
    const int32_t idx = SC_MESH_PIDX(c[0], c[1], c[2]);
    const int32_t front = idx + fc->sd;
    const uint8_t *cls = ctx->cls;
    sc_block_id id = ctx->blocks[idx];
    const uint64_t tex = ctx->tables->info[id < ctx->tables->count ? id : 0].face_tex[fc->f];
    const bool do_ao = stream <= SC_MESH_STREAM_CUTOUT;

    uint64_t key = tex;
    if (!ctx->light) {
        const uint64_t sky = (uint64_t)(ctx->default_light >> 4) * 0x1111u;
        const uint64_t blk = (uint64_t)(ctx->default_light & 15u) * 0x1111u;
        key |= (sky << 24) | (blk << 40);
        if (!do_ao) return key | (0xFFull << 16);
    }
    for (int k = 0; k < 4; ++k) {
        const int32_t du = k_corner_uv[fc->neg][k][0] ? fc->su : -fc->su;
        const int32_t dv = k_corner_uv[fc->neg][k][1] ? fc->sv : -fc->sv;
        const uint32_t s1 = cls[front + du] & CLS_OCCLUDER;
        const uint32_t s2 = cls[front + dv] & CLS_OCCLUDER;
        const uint32_t cc = cls[front + du + dv] & CLS_OCCLUDER;
        uint32_t ao = 3;
        if (do_ao) ao = (s1 & s2) ? 0u : 3u - (s1 + s2 + cc);
        key |= (uint64_t)ao << (16 + 2 * k);
        if (ctx->light) {
            uint32_t l = ctx->light[front];
            uint32_t sky = l >> 4, blk = l & 15u, n = 1;
            if (!s1) { l = ctx->light[front + du]; sky += l >> 4; blk += l & 15u; ++n; }
            if (!s2) { l = ctx->light[front + dv]; sky += l >> 4; blk += l & 15u; ++n; }
            if (!(s1 & s2) && !cc) {
                l = ctx->light[front + du + dv]; sky += l >> 4; blk += l & 15u; ++n;
            }
            sky = (2u * sky + n) / (2u * n);
            blk = (2u * blk + n) / (2u * n);
            key |= (uint64_t)sky << (24 + 4 * k);
            key |= (uint64_t)blk << (40 + 4 * k);
        }
    }
    return key;
}

static bool mesh_emit_quad(sc_mesh_ctx *ctx, const mesh_face_ctx *fc, int stream, int s,
                           int u0, int v0, int w, int h, uint64_t key) {
    mesh_stream_buf *sb = &ctx->out[stream];
    if (SC_UNLIKELY(sb->quads == sb->cap_quads) && !mesh_grow(sb)) return false;
    sc_mesh_vertex *dst = sb->verts + (size_t)sb->quads * 4u;
    sb->quads++;

    uint32_t ao[4];
    for (int k = 0; k < 4; ++k) ao[k] = (uint32_t)(key >> (16 + 2 * k)) & 3u;
    const int start = (ao[0] + ao[2] < ao[1] + ao[3]) ? 1 : 0;
    const int plane = s + (fc->neg ? 0 : 1);

    sc_mesh_vertex_fields vf;
    vf.face = (uint8_t)fc->f;
    vf.tex  = (uint16_t)(key & 0xFFFFu);
    for (int j = 0; j < 4; ++j) {
        const int k = (start + j) & 3;
        int p[3];
        p[fc->d]  = plane;
        p[fc->ud] = u0 + k_corner_uv[fc->neg][k][0] * w;
        p[fc->vd] = v0 + k_corner_uv[fc->neg][k][1] * h;
        vf.x = (uint8_t)p[0]; vf.y = (uint8_t)p[1]; vf.z = (uint8_t)p[2];
        vf.corner = (uint8_t)k;
        vf.ao     = (uint8_t)ao[k];
        vf.sky    = (uint8_t)((key >> (24 + 4 * k)) & 15u);
        vf.block  = (uint8_t)((key >> (40 + 4 * k)) & 15u);
        dst[j] = sc_mesh_vertex_pack(&vf);
    }
    return true;
}

/* Greedy-merges one slice of one stream. rows[v] bit u = visible face at (u, v). */
static bool mesh_slice(sc_mesh_ctx *ctx, const mesh_face_ctx *fc, int stream, int s,
                       uint32_t *rows) {
    uint64_t (*keys)[N] = ctx->keys;
    for (int v = 0; v < N; ++v) {
        uint32_t r = rows[v];
        while (r) {
            const int u = mesh_ctz32(r);
            keys[v][u] = mesh_face_key(ctx, fc, stream, s, u, v);
            r &= r - 1;
        }
    }
    const bool greedy = !(ctx->flags & SC_MESH_NO_GREEDY);
    for (int v = 0; v < N; ++v) {
        while (rows[v]) {
            const uint32_t row = rows[v];
            const int u = mesh_ctz32(row);
            const uint64_t k = keys[v][u];
            int w = 1, h = 1;
            if (greedy) {
                while (u + w < N && ((row >> (u + w)) & 1u) && keys[v][u + w] == k) ++w;
            }
            const uint32_t mask = (w == N ? 0xFFFFFFFFu : ((1u << w) - 1u)) << u;
            if (greedy) {
                for (; v + h < N; ++h) {
                    if ((rows[v + h] & mask) != mask) break;
                    const uint64_t *kr = keys[v + h];
                    int i = 0;
                    while (i < w && kr[u + i] == k) ++i;
                    if (i != w) break;
                }
            }
            for (int j = 0; j < h; ++j) rows[v + j] &= ~mask;
            if (!mesh_emit_quad(ctx, fc, stream, s, u, v, w, h, k)) return false;
        }
    }
    return true;
}

/* Is the face of non-opaque cell `idx` (class c) toward neighbour `nidx` visible? */
static inline bool mesh_other_face_visible(const sc_mesh_ctx *ctx, int32_t idx, int32_t nidx,
                                           uint32_t layer) {
    const uint8_t nc = ctx->cls[nidx];
    if (nc & CLS_OCCLUDER) return false;
    if (CLS_LAYER(nc) != layer) return true;
    if (layer == SC_LAYER_CUTOUT) {
        return !((ctx->flags & SC_MESH_CULL_CUTOUT_SAME) && ctx->blocks[idx] == ctx->blocks[nidx]);
    }
    /* translucent / fluid: cull between members of the same cull group (e.g. water levels) */
    const mesh_block_info *info = ctx->tables->info;
    const uint32_t count = ctx->tables->count;
    const sc_block_id a = ctx->blocks[idx], b = ctx->blocks[nidx];
    return info[a < count ? a : 0].cull_group != info[b < count ? b : 0].cull_group;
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
        ctx->out[s].quads = 0;
        memset(ctx->out[s].face_first, 0, sizeof(ctx->out[s].face_first));
    }

    mesh_classify(ctx);

    uint32_t visible = 0;
    for (int f = 0; f < SC_FACE_COUNT && ok; ++f) {
        mesh_face_ctx fc;
        fc.f = f; fc.d = f >> 1; fc.neg = f & 1;
        fc.ud = (fc.d + 1) % 3; fc.vd = (fc.d + 2) % 3;
        fc.sd = fc.neg ? -k_stride[fc.d] : k_stride[fc.d];
        fc.su = k_stride[fc.ud]; fc.sv = k_stride[fc.vd];
        for (int s = 0; s < SC_MESH_STREAM_COUNT; ++s) ctx->out[s].face_first[f] = ctx->out[s].quads;

        uint32_t used = 0;   /* bit per stream with any visible face this direction */
        memset(ctx->rows[SC_MESH_STREAM_OPAQUE], 0, sizeof(ctx->rows[0]));

        /* opaque: whole-column visibility via bit ops */
        {
            uint32_t (*rows)[N] = ctx->rows[SC_MESH_STREAM_OPAQUE];
            for (int p = 1; p <= N; ++p) {
                for (int q = 1; q <= N; ++q) {
                    const uint64_t e = ctx->emit_col[fc.d][p][q];
                    if (!e) continue;
                    const uint64_t o = ctx->occ_col[fc.d][p][q];
                    uint64_t vis = e & ~(fc.neg ? (o << 1) : (o >> 1)) & INTERIOR_BITS;
                    if (!vis) continue;
                    visible += (uint32_t)mesh_popcnt64(vis);
                    const uint32_t ubit = 1u << (p - 1);
                    do {
                        rows[mesh_ctz64(vis) - 1][q - 1] |= ubit;
                        vis &= vis - 1;
                    } while (vis);
                    used |= 1u;
                }
            }
        }

        /* cutout / translucent / fluid: per-cell rules */
        if (ctx->other_count) {
            for (int s = 1; s < SC_MESH_STREAM_COUNT; ++s) memset(ctx->rows[s], 0, sizeof(ctx->rows[0]));
            for (uint32_t i = 0; i < ctx->other_count; ++i) {
                const uint32_t pc = ctx->other_cells[i];
                int c[3] = { (int)(pc & 63u), (int)((pc >> 6) & 63u), (int)((pc >> 12) & 63u) };
                const int32_t idx = SC_MESH_PIDX(c[0], c[1], c[2]);
                const uint32_t layer = CLS_LAYER(ctx->cls[idx]);
                if (!mesh_other_face_visible(ctx, idx, idx + fc.sd, layer)) continue;
                const int stream = (int)layer - 1;
                ctx->rows[stream][c[fc.d] - 1][c[fc.vd] - 1] |= 1u << (c[fc.ud] - 1);
                used |= 1u << stream;
                ++visible;
            }
        }

        for (int stream = 0; stream < SC_MESH_STREAM_COUNT && ok; ++stream) {
            if (!(used & (1u << stream))) continue;
            for (int s = 0; s < N && ok; ++s) {
                uint32_t *rows = ctx->rows[stream][s];
                uint32_t any = 0;
                for (int v = 0; v < N; ++v) any |= rows[v];
                if (any) ok = mesh_slice(ctx, &fc, stream, s, rows);
            }
        }
    }

    for (int s = 0; s < SC_MESH_STREAM_COUNT; ++s) {
        mesh_stream_buf *sb = &ctx->out[s];
        if (!ok) { sb->quads = 0; memset(sb->face_first, 0, sizeof(sb->face_first)); }
        sb->face_first[SC_FACE_COUNT] = sb->quads;
        if (!ok) for (int f = 0; f < SC_FACE_COUNT; ++f) sb->face_first[f] = 0;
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

void sc_mesh_gather_snapshot(const sc_world_snapshot *snap, sc_ivec3 sc, sc_block_id *out) {
    const int32_t bx = sc.x * N - 1, by = sc.y * N - 1, bz = sc.z * N - 1;
    for (int y = 0; y < P; ++y)
        for (int z = 0; z < P; ++z)
            for (int x = 0; x < P; ++x)
                out[SC_MESH_PIDX(x, y, z)] = sc_world_snapshot_get(snap, bx + x, by + y, bz + z);
}
