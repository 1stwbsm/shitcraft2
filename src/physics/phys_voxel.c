/*
 * phys_voxel.c — Swept shapes and contact generation against the voxel grid.
 *
 * Owner: physics (src/physics/).
 * Thread-safety: see phys_voxel_internal.h. The solidity table is written only by
 *   phys_voxel_refresh_registry() (main thread, startup) and read-only afterwards. Stats
 *   counters are thread-local. No locks.
 * Precision: per-cell math is done in cell-local coordinates (shape minus integer cell origin),
 *   so block boundaries are exact and errors do not grow with distance from the world origin
 *   beyond the float precision of the input positions themselves.
 */
#include "phys_voxel_internal.h"
#include "sc/sc_core.h"

#include <string.h>

/* ------------------------------------------------------------------------------------ */
/* block solidity                                                                       */
/* ------------------------------------------------------------------------------------ */

static uint8_t  g_solid_bits[65536 / 8];
static bool     g_solid_built = false;
static PHYS_THREAD_LOCAL phys_voxel_stats t_stats;   /* per thread: no races */

void phys_voxel_refresh_registry(void)
{
    memset(g_solid_bits, 0, sizeof(g_solid_bits));
    uint32_t n = sc_block_count();
    if (n > 65536u) n = 65536u;
    for (uint32_t id = 0; id < n; ++id) {
        const sc_block_def *d = sc_block_get((sc_block_id)id);
        if (d && (d->flags & SC_BF_SOLID)) g_solid_bits[id >> 3] |= (uint8_t)(1u << (id & 7));
    }
    g_solid_built = true;
}

static bool block_is_solid(sc_block_id id)
{
    if (id == SC_BLOCK_AIR) return false;
    if (g_solid_built) return (g_solid_bits[id >> 3] >> (id & 7)) & 1u;
    const sc_block_def *d = sc_block_get(id);
    return d && (d->flags & SC_BF_SOLID);
}

bool phys_voxel_solid(const phys_voxel_src *src, int32_t x, int32_t y, int32_t z)
{
    if (y < 0 || y >= SC_WORLD_HEIGHT) return false;
    sc_block_id id = (src && src->snap) ? sc_world_snapshot_get(src->snap, x, y, z) : sc_world_get_block(x, y, z);
    return block_is_solid(id);
}

uint8_t phys_voxel_face_mask(const phys_voxel_src *src, int32_t x, int32_t y, int32_t z)
{
    if (!phys_voxel_solid(src, x, y, z)) return 0;
    uint8_t m = 0;
    if (!phys_voxel_solid(src, x - 1, y, z)) m |= 1u << 0;
    if (!phys_voxel_solid(src, x + 1, y, z)) m |= 1u << 1;
    if (!phys_voxel_solid(src, x, y - 1, z)) m |= 1u << 2;
    if (!phys_voxel_solid(src, x, y + 1, z)) m |= 1u << 3;
    if (!phys_voxel_solid(src, x, y, z - 1)) m |= 1u << 4;
    if (!phys_voxel_solid(src, x, y, z + 1)) m |= 1u << 5;
    return m;
}

phys_voxel_stats phys_voxel_get_stats(void) { return t_stats; }
void phys_voxel_reset_stats(void) { memset(&t_stats, 0, sizeof(t_stats)); }

/* ------------------------------------------------------------------------------------ */
/* occupancy cache: one bit per cell for a slice region (+1 border for face masks)      */
/* ------------------------------------------------------------------------------------ */

#define VOX_CACHE_BITS 8192

typedef struct vox_cache {
    const phys_voxel_src *src;
    sc_ivec3 o;
    int32_t  nx, ny, nz;
    bool     direct;
    uint64_t bits[VOX_CACHE_BITS / 64];
} vox_cache;

static void cache_fill(vox_cache *c, const phys_voxel_src *src, sc_ivec3 lo, sc_ivec3 hi)
{
    c->src = src;
    c->o = lo;
    int64_t nx = (int64_t)hi.x - lo.x + 1, ny = (int64_t)hi.y - lo.y + 1, nz = (int64_t)hi.z - lo.z + 1;
    c->direct = nx <= 0 || ny <= 0 || nz <= 0 || nx * ny * nz > VOX_CACHE_BITS;
    c->nx = c->ny = c->nz = 0;
    if (c->direct) return;
    c->nx = (int32_t)nx;
    c->ny = (int32_t)ny;
    c->nz = (int32_t)nz;
    int64_t vol = nx * ny * nz;
    memset(c->bits, 0, (size_t)((vol + 63) / 64) * sizeof(uint64_t));
    int32_t i = 0;
    for (int32_t z = lo.z; z <= hi.z; ++z)
        for (int32_t y = lo.y; y <= hi.y; ++y)
            for (int32_t x = lo.x; x <= hi.x; ++x, ++i)
                if (phys_voxel_solid(src, x, y, z)) c->bits[i >> 6] |= 1ull << (i & 63);
}

SC_INLINE bool cache_solid(const vox_cache *c, int32_t x, int32_t y, int32_t z)
{
    if (c->direct) return phys_voxel_solid(c->src, x, y, z);
    int32_t lx = x - c->o.x, ly = y - c->o.y, lz = z - c->o.z;
    if (lx < 0 || ly < 0 || lz < 0 || lx >= c->nx || ly >= c->ny || lz >= c->nz)
        return phys_voxel_solid(c->src, x, y, z);
    int32_t i = (lz * c->ny + ly) * c->nx + lx;
    return (c->bits[i >> 6] >> (i & 63)) & 1u;
}

static uint8_t cache_mask(const vox_cache *c, int32_t x, int32_t y, int32_t z)
{
    uint8_t m = 0;
    if (!cache_solid(c, x - 1, y, z)) m |= 1u << 0;
    if (!cache_solid(c, x + 1, y, z)) m |= 1u << 1;
    if (!cache_solid(c, x, y - 1, z)) m |= 1u << 2;
    if (!cache_solid(c, x, y + 1, z)) m |= 1u << 3;
    if (!cache_solid(c, x, y, z - 1)) m |= 1u << 4;
    if (!cache_solid(c, x, y, z + 1)) m |= 1u << 5;
    return m;
}

/* NaN-safe, range-clamped floor: callers validate inputs, this is the last line of defence
 * against float->int UB (|v| <= 2^30 always fits int32). */
SC_INLINE int32_t ifloor(float v)
{
    if (!(v >= -PHYS_COORD_LIMIT)) v = -PHYS_COORD_LIMIT;
    if (v > PHYS_COORD_LIMIT) v = PHYS_COORD_LIMIT;
    return (int32_t)floorf(v);
}

static void region_cells(const sc_aabb *r, float pad, sc_ivec3 *lo, sc_ivec3 *hi)
{
    lo->x = ifloor(r->min.x - pad); lo->y = ifloor(r->min.y - pad); lo->z = ifloor(r->min.z - pad);
    hi->x = ifloor(r->max.x + pad); hi->y = ifloor(r->max.y + pad); hi->z = ifloor(r->max.z + pad);
    if (lo->y < -1) lo->y = -1;
    if (hi->y > SC_WORLD_HEIGHT) hi->y = SC_WORLD_HEIGHT;
}

SC_INLINE sc_aabb aabb_translate(const sc_aabb *b, sc_vec3 d) { return aabb_make(v3_add(b->min, d), v3_add(b->max, d)); }
SC_INLINE sc_aabb aabb_union2(const sc_aabb *a, const sc_aabb *b) { return aabb_make(v3_min(a->min, b->min), v3_max(a->max, b->max)); }

/* Number of time slices so that each slice moves at most one cell along any axis. */
static int32_t slice_count(sc_vec3 d)
{
    float L = phys_maxf(phys_absf(d.x), phys_maxf(phys_absf(d.y), phys_absf(d.z)));
    if (L <= 1.0f) return 1;
    float n = ceilf(L);
    return n > 1048576.0f ? 1048576 : (int32_t)n;
}

/* Upper bound on cells a query may visit: slices x cells per slice region (+1 border).
 * Valid-but-extreme input (huge box swept far, diagonal) would otherwise take seconds. */
static bool region_work_ok(const sc_aabb *box, sc_vec3 disp, int32_t slices, float pad)
{
    double per = 1.0;
    float dd[3] = { disp.x, disp.y, disp.z };
    float ext[3] = { box->max.x - box->min.x, box->max.y - box->min.y, box->max.z - box->min.z };
    for (int i = 0; i < 3; ++i)
        per *= (double)ext[i] + (double)phys_absf(dd[i]) / (double)slices + 2.0 * (double)pad + 3.0;
    return per * (double)slices <= (double)PHYS_VOXEL_MAX_QUERY_CELLS;
}

/* ------------------------------------------------------------------------------------ */
/* swept AABB                                                                           */
/* ------------------------------------------------------------------------------------ */

/* Moving box [mn, mx] (cell-local, cell = [0,1]^3) by d. Returns true on a hit with TOI *t. */
static bool aabb_cell_toi(sc_vec3 mn, sc_vec3 mx, sc_vec3 d, uint8_t mask, float *t_out,
                          sc_vec3 *n_out, bool *start_solid)
{
    float lo[3] = { mn.x, mn.y, mn.z }, hi[3] = { mx.x, mx.y, mx.z }, dv[3] = { d.x, d.y, d.z };
    float tent[3];
    bool moving[3];
    float t_enter = -FLT_MAX, t_exit = FLT_MAX;
    int enter_axis = -1;
    for (int i = 0; i < 3; ++i) {
        moving[i] = phys_absf(dv[i]) > 1e-12f;
        if (!moving[i]) {
            if (hi[i] <= PHYS_VOXEL_TOUCH_TOL || lo[i] >= 1.0f - PHYS_VOXEL_TOUCH_TOL) return false;
            tent[i] = -FLT_MAX;
            continue;
        }
        float inv = 1.0f / dv[i];
        float ta, tb;
        if (dv[i] > 0.0f) { ta = (0.0f - hi[i]) * inv; tb = (1.0f - lo[i]) * inv; }
        else              { ta = (1.0f - lo[i]) * inv; tb = (0.0f - hi[i]) * inv; }
        tent[i] = ta;
        if (ta > t_enter) { t_enter = ta; enter_axis = i; }
        if (tb < t_exit) t_exit = tb;
    }
    if (enter_axis < 0) return false;            /* not moving */
    if (t_enter >= t_exit || t_exit <= 0.0f || t_enter > 1.0f) return false;

    float te = t_enter;
    if (te < 0.0f) {
        /* overlapping at t=0: shallow overlap blocks deeper motion, deep overlap is ignored */
        float depth = -te * phys_absf(dv[enter_axis]);
        if (depth > PHYS_VOXEL_PEN_TOL) { *start_solid = true; return false; }
        te = 0.0f;
    }
    /* tied entering axes (edge/corner hits) */
    float tie = 1e-6f * (1.0f + phys_absf(t_enter));
    bool tied[3];
    /* An axis also counts as tied when it entered only a touch-tolerance distance earlier:
     * otherwise a graze (overlap < tol on that axis at the TOI) would reject the cell for the
     * whole sweep although the box keeps moving into it (review M5a: 0.5 m tunnel). */
    for (int i = 0; i < 3; ++i)
        tied[i] = moving[i] && (tent[i] >= t_enter - tie ||
                                (t_enter - tent[i]) * phys_absf(dv[i]) <= PHYS_VOXEL_TOUCH_TOL);
    /* the other axes must overlap by more than the touch tolerance at the TOI */
    for (int i = 0; i < 3; ++i) {
        if (tied[i] || !moving[i]) continue;
        float a = lo[i] + dv[i] * te, b = hi[i] + dv[i] * te;
        float ov = phys_minf(b, 1.0f) - phys_maxf(a, 0.0f);
        if (ov <= PHYS_VOXEL_TOUCH_TOL) return false;
    }
    static const int prio[3] = { 1, 0, 2 };      /* prefer ground normals on exact ties */
    for (int k = 0; k < 3; ++k) {
        int i = prio[k];
        if (!tied[i]) continue;
        int pos = dv[i] < 0.0f;                  /* moving -i hits the cell's +i face */
        if (!(mask & (1u << (2 * i + pos)))) continue;
        *t_out = te;
        *n_out = v3_axis(i, pos ? 1.0f : -1.0f);
        return true;
    }
    return false;
}

phys_sweep_hit phys_voxel_sweep_aabb(const phys_voxel_src *src, const sc_aabb *box, sc_vec3 disp)
{
    phys_sweep_hit h;
    memset(&h, 0, sizeof(h));
    h.t = 1.0f;
    h.normal = v3(0.0f, 1.0f, 0.0f);
    if (!phys_aabb_valid(box, PHYS_MAX_EXTENT) || !phys_v3_within(disp, PHYS_MAX_DISP)) {
        phys_warn_invalid(PHYS_WARN_SWEEP_AABB, "phys_voxel_sweep_aabb");
        h.invalid = true;
        return h;
    }
    float best_t = FLT_MAX;
    int32_t n = slice_count(disp);
    if (!region_work_ok(box, disp, n, PHYS_VOXEL_PEN_TOL)) {
        phys_warn_invalid(PHYS_WARN_REGION_CAP, "voxel query region over PHYS_VOXEL_MAX_QUERY_CELLS");
        h.invalid = true;
        return h;
    }
    vox_cache cache;
    for (int32_t k = 0; k < n; ++k) {
        float t0 = (float)k / (float)n, t1 = (float)(k + 1) / (float)n;
        sc_aabb b0 = aabb_translate(box, v3_scale(disp, t0));
        sc_aabb b1 = aabb_translate(box, v3_scale(disp, t1));
        sc_aabb reg = aabb_union2(&b0, &b1);
        sc_ivec3 lo, hi;
        region_cells(&reg, PHYS_VOXEL_PEN_TOL, &lo, &hi);
        sc_ivec3 clo = { lo.x - 1, lo.y - 1, lo.z - 1 }, chi = { hi.x + 1, hi.y + 1, hi.z + 1 };
        cache_fill(&cache, src, clo, chi);
        for (int32_t z = lo.z; z <= hi.z; ++z) {
            for (int32_t y = lo.y; y <= hi.y; ++y) {
                for (int32_t x = lo.x; x <= hi.x; ++x) {
                    if (!cache_solid(&cache, x, y, z)) continue;
                    uint8_t mask = cache_mask(&cache, x, y, z);
                    if (!mask) continue;
                    t_stats.cells_tested++;
                    sc_vec3 c = v3((float)x, (float)y, (float)z);
                    float t;
                    sc_vec3 nrm;
                    bool ss = false;
                    if (aabb_cell_toi(v3_sub(box->min, c), v3_sub(box->max, c), disp, mask, &t, &nrm, &ss)) {
                        if (t < best_t) {
                            best_t = t;
                            h.hit = true;
                            h.t = t;
                            h.normal = nrm;
                            h.cell.x = x; h.cell.y = y; h.cell.z = z;
                        }
                    }
                    if (ss) h.start_solid = true;
                }
            }
        }
        if (best_t <= t1) break;
    }
    if (h.hit) {
        /* contact point: centre of the overlap of the moved box with the hit face */
        sc_aabb bm = aabb_translate(box, v3_scale(disp, h.t));
        sc_vec3 c = v3((float)h.cell.x, (float)h.cell.y, (float)h.cell.z);
        sc_vec3 cmax = v3_add(c, v3_splat(1.0f));
        sc_vec3 lo2 = v3_max(bm.min, c), hi2 = v3_min(bm.max, cmax);
        h.point = v3_scale(v3_add(lo2, hi2), 0.5f);
        for (int i = 0; i < 3; ++i) {
            float ni = v3_comp(h.normal, i);
            if (ni > 0.5f) v3_set_comp(&h.point, i, v3_comp(cmax, i));
            else if (ni < -0.5f) v3_set_comp(&h.point, i, v3_comp(c, i));
        }
    }
    return h;
}

/* ------------------------------------------------------------------------------------ */
/* swept capsule (conservative advancement on exact distance)                           */
/* ------------------------------------------------------------------------------------ */

#define CA_MAX_ITERS 48
#define CA_GAP_TOL   5e-5f

/* Segment la-lb (cell-centred local coords, cell = [-0.5,0.5]^3) radius r moving by d.
 * Returns true on a hit at *t_io (input: best t so far, used for early-out). */
static bool capsule_cell_toi(sc_vec3 la, sc_vec3 lb, float r, sc_vec3 d, uint8_t mask,
                             float *t_io, sc_vec3 *n_out, sc_vec3 *p_out, bool *start_solid)
{
    const sc_vec3 h = v3_splat(0.5f);
    float t = 0.0f;
    sc_vec3 ps, pb;
    float d2 = phys_seg_aabb_closest(la, lb, h, NULL, &ps, &pb);
    float dist = sqrtf(d2);
    if (dist < r) {
        if (dist < r - PHYS_VOXEL_PEN_TOL || dist < 1e-6f) { *start_solid = true; return false; }
        sc_vec3 n = v3_scale(v3_sub(ps, pb), 1.0f / dist);
        if (v3_dot(d, n) >= 0.0f) return false;           /* separating */
        if (!phys_feature_allowed_exact(n, mask)) return false;
        *t_io = 0.0f;
        *n_out = n;
        *p_out = pb;
        return true;
    }
    for (int it = 0; it < CA_MAX_ITERS; ++it) {
        t_stats.ca_iterations++;
        float gap = dist - r;
        sc_vec3 n = v3_scale(v3_sub(ps, pb), 1.0f / dist);
        float approach = -v3_dot(d, n);
        if (gap <= CA_GAP_TOL) {
            if (approach <= 0.0f) return false;                 /* touching, moving parallel/away */
            if (!phys_feature_allowed_exact(n, mask)) return false;   /* covered by a neighbour */
            *t_io = t;
            *n_out = n;
            *p_out = pb;
            return true;
        }
        if (approach <= 1e-9f) return false;                 /* distance is non-decreasing */
        t += gap / approach;
        if (t > 1.0f || t >= *t_io) return false;
        sc_vec3 off = v3_scale(d, t);
        d2 = phys_seg_aabb_closest(v3_add(la, off), v3_add(lb, off), h, NULL, &ps, &pb);
        dist = sqrtf(d2);
        if (dist < 1e-6f) return false;                       /* numerical: crossed the core */
    }
    return false;
}

phys_sweep_hit phys_voxel_sweep_capsule(const phys_voxel_src *src, sc_vec3 a, sc_vec3 b, float r, sc_vec3 disp)
{
    phys_sweep_hit h;
    memset(&h, 0, sizeof(h));
    h.t = 1.0f;
    h.normal = v3(0.0f, 1.0f, 0.0f);
    if (!phys_v3_within(a, PHYS_COORD_LIMIT) || !phys_v3_within(b, PHYS_COORD_LIMIT) ||
        !(r >= 0.0f && r <= PHYS_MAX_EXTENT) || !phys_v3_within(v3_sub(b, a), PHYS_MAX_EXTENT) ||
        !phys_v3_within(disp, PHYS_MAX_DISP)) {
        phys_warn_invalid(PHYS_WARN_SWEEP_CAPSULE, "phys_voxel_sweep_capsule");
        h.invalid = true;
        return h;
    }
    float best_t = FLT_MAX;
    sc_aabb box = aabb_make(v3_sub(v3_min(a, b), v3_splat(r)), v3_add(v3_max(a, b), v3_splat(r)));
    int32_t n = slice_count(disp);
    if (!region_work_ok(&box, disp, n, PHYS_VOXEL_PEN_TOL)) {
        phys_warn_invalid(PHYS_WARN_REGION_CAP, "voxel query region over PHYS_VOXEL_MAX_QUERY_CELLS");
        h.invalid = true;
        return h;
    }
    vox_cache cache;
    for (int32_t k = 0; k < n; ++k) {
        float t0 = (float)k / (float)n, t1 = (float)(k + 1) / (float)n;
        sc_aabb b0 = aabb_translate(&box, v3_scale(disp, t0));
        sc_aabb b1 = aabb_translate(&box, v3_scale(disp, t1));
        sc_aabb reg = aabb_union2(&b0, &b1);
        sc_ivec3 lo, hi;
        region_cells(&reg, PHYS_VOXEL_PEN_TOL, &lo, &hi);
        sc_ivec3 clo = { lo.x - 1, lo.y - 1, lo.z - 1 }, chi = { hi.x + 1, hi.y + 1, hi.z + 1 };
        cache_fill(&cache, src, clo, chi);
        for (int32_t z = lo.z; z <= hi.z; ++z) {
            for (int32_t y = lo.y; y <= hi.y; ++y) {
                for (int32_t x = lo.x; x <= hi.x; ++x) {
                    if (!cache_solid(&cache, x, y, z)) continue;
                    uint8_t mask = cache_mask(&cache, x, y, z);
                    if (!mask) continue;
                    t_stats.cells_tested++;
                    sc_vec3 c = v3((float)x + 0.5f, (float)y + 0.5f, (float)z + 0.5f);
                    float t = best_t;
                    sc_vec3 nrm, pt;
                    bool ss = false;
                    if (capsule_cell_toi(v3_sub(a, c), v3_sub(b, c), r, disp, mask, &t, &nrm, &pt, &ss)) {
                        if (t < best_t) {
                            best_t = t;
                            h.hit = true;
                            h.t = t;
                            h.normal = nrm;
                            h.point = v3_add(pt, c);
                            h.cell.x = x; h.cell.y = y; h.cell.z = z;
                        }
                    }
                    if (ss) h.start_solid = true;
                }
            }
        }
        if (best_t <= t1) break;
    }
    return h;
}

/* ------------------------------------------------------------------------------------ */
/* shape vs voxel contacts                                                              */
/* ------------------------------------------------------------------------------------ */

int32_t phys_voxel_collide(const phys_voxel_src *src, const phys_geom *g, float margin,
                           phys_voxel_contact *out, int32_t max_out, bool *truncated)
{
    if (truncated) *truncated = false;
    sc_aabb b = phys_geom_aabb(g);
    if (!phys_aabb_valid(&b, PHYS_MAX_EXTENT) || !(margin >= 0.0f && margin <= 1.0f)) {
        phys_warn_invalid(PHYS_WARN_VOXEL_COLLIDE, "phys_voxel_collide");
        return 0;
    }
    if (!region_work_ok(&b, v3_zero(), 1, margin)) {
        phys_warn_invalid(PHYS_WARN_REGION_CAP, "voxel query region over PHYS_VOXEL_MAX_QUERY_CELLS");
        return 0;
    }
    sc_ivec3 lo, hi;
    region_cells(&b, margin, &lo, &hi);
    vox_cache cache;
    sc_ivec3 clo = { lo.x - 1, lo.y - 1, lo.z - 1 }, chi = { hi.x + 1, hi.y + 1, hi.z + 1 };
    cache_fill(&cache, src, clo, chi);
    int32_t count = 0;
    for (int32_t z = lo.z; z <= hi.z; ++z) {
        for (int32_t y = lo.y; y <= hi.y; ++y) {
            for (int32_t x = lo.x; x <= hi.x; ++x) {
                if (!cache_solid(&cache, x, y, z)) continue;
                uint8_t mask = cache_mask(&cache, x, y, z);
                if (!mask) continue;
                phys_geom cell;
                cell.type = PHYS_SHAPE_BOX;
                cell.face_mask = mask;
                cell.u.box.c = v3((float)x + 0.5f, (float)y + 0.5f, (float)z + 0.5f);
                cell.u.box.R = m3_identity();
                cell.u.box.h = v3_splat(0.5f);
                phys_manifold m;
                if (phys_collide(&cell, g, margin, &m) > 0) {
                    if (count >= max_out) {      /* more contacts than room: report, keep first */
                        if (truncated) *truncated = true;
                        phys_warn_invalid(PHYS_WARN_COLLIDE_TRUNC, "phys_voxel_collide: max_out reached (contacts dropped)");
                        return count;
                    }
                    out[count].m = m;
                    out[count].cell.x = x; out[count].cell.y = y; out[count].cell.z = z;
                    ++count;
                }
            }
        }
    }
    return count;
}
