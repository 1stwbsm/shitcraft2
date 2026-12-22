/*
 * phys_narrow.c — Narrowphase contact generation (see phys_narrow_internal.h).
 *
 * Owner: physics (src/physics/).
 * Thread-safety: pure functions, no global state; any thread.
 */
#include "phys_narrow_internal.h"

#define NP_EPS 1e-12f
#define NP_FACE_REL_TOL 0.95f       /* edge/face-B axis must beat face-A by 5% ... */
#define NP_FACE_ABS_TOL 0.002f      /* ... plus 2 mm to be chosen (face bias, temporal coherence) */

/* ==================================================================================== */
/* geometry helpers                                                                     */
/* ==================================================================================== */

phys_geom phys_geom_make(uint8_t type, sc_vec3 size, sc_vec3 pos, sc_quat rot)
{
    phys_geom g;
    SC_ASSERT(phys_absf(rot.x * rot.x + rot.y * rot.y + rot.z * rot.z + rot.w * rot.w - 1.0f) < 1e-3f);
    g.type = type;
    g.face_mask = PHYS_FACES_ALL;
    switch (type) {
    case PHYS_SHAPE_SPHERE:
        g.u.sphere.c = pos;
        g.u.sphere.r = size.x;
        break;
    case PHYS_SHAPE_CAPSULE: {
        sc_vec3 axis = quat_rotate(rot, v3(0.0f, size.y, 0.0f));
        g.u.capsule.a = v3_sub(pos, axis);
        g.u.capsule.b = v3_add(pos, axis);
        g.u.capsule.r = size.x;
        break;
    }
    default:
        g.type = PHYS_SHAPE_BOX;
        g.u.box.c = pos;
        g.u.box.R = m3_from_quat(rot);
        g.u.box.h = size;
        break;
    }
    return g;
}

sc_aabb phys_geom_aabb(const phys_geom *g)
{
    switch (g->type) {
    case PHYS_SHAPE_SPHERE: {
        sc_vec3 r = v3_splat(g->u.sphere.r);
        return aabb_make(v3_sub(g->u.sphere.c, r), v3_add(g->u.sphere.c, r));
    }
    case PHYS_SHAPE_CAPSULE: {
        sc_vec3 r = v3_splat(g->u.capsule.r);
        return aabb_make(v3_sub(v3_min(g->u.capsule.a, g->u.capsule.b), r),
                         v3_add(v3_max(g->u.capsule.a, g->u.capsule.b), r));
    }
    default: {
        const phys_box *b = &g->u.box;
        sc_vec3 e;   /* |R| h */
        e.x = phys_absf(b->R.col[0].x) * b->h.x + phys_absf(b->R.col[1].x) * b->h.y + phys_absf(b->R.col[2].x) * b->h.z;
        e.y = phys_absf(b->R.col[0].y) * b->h.x + phys_absf(b->R.col[1].y) * b->h.y + phys_absf(b->R.col[2].y) * b->h.z;
        e.z = phys_absf(b->R.col[0].z) * b->h.x + phys_absf(b->R.col[1].z) * b->h.y + phys_absf(b->R.col[2].z) * b->h.z;
        return aabb_make(v3_sub(b->c, e), v3_add(b->c, e));
    }
    }
}

static bool feature_allowed_eps(sc_vec3 n, uint8_t faces, float eps)
{
    if (faces == PHYS_FACES_ALL) return true;
    float c[3] = { n.x, n.y, n.z };
    for (int k = 0; k < 3; ++k) {
        if (c[k] > eps) { if (!(faces & (1u << (2 * k + 1)))) return false; }
        else if (c[k] < -eps) { if (!(faces & (1u << (2 * k)))) return false; }
    }
    return true;
}

/* SAT normals come out of rotations and carry rounding noise: tolerate 1e-3. */
bool phys_feature_allowed(sc_vec3 n, uint8_t faces) { return feature_allowed_eps(n, faces, 1e-3f); }
/* Closest-point normals (p - clamp(p)) have exactly-zero components inside a slab. */
bool phys_feature_allowed_exact(sc_vec3 n, uint8_t faces) { return feature_allowed_eps(n, faces, 0.0f); }

sc_vec3 phys_closest_on_seg(sc_vec3 a, sc_vec3 b, sc_vec3 p, float *t)
{
    sc_vec3 ab = v3_sub(b, a);
    float l2 = v3_len2(ab);
    float s = l2 > NP_EPS ? phys_clampf(v3_dot(v3_sub(p, a), ab) / l2, 0.0f, 1.0f) : 0.0f;
    if (t) *t = s;
    return v3_madd(a, ab, s);
}

float phys_closest_seg_seg(sc_vec3 p1, sc_vec3 q1, sc_vec3 p2, sc_vec3 q2,
                           float *s_out, float *t_out, sc_vec3 *c1, sc_vec3 *c2)
{
    sc_vec3 d1 = v3_sub(q1, p1), d2 = v3_sub(q2, p2), r = v3_sub(p1, p2);
    float a = v3_dot(d1, d1), e = v3_dot(d2, d2), f = v3_dot(d2, r);
    float s, t;
    if (a <= NP_EPS && e <= NP_EPS) {
        s = t = 0.0f;
    } else if (a <= NP_EPS) {
        s = 0.0f;
        t = phys_clampf(f / e, 0.0f, 1.0f);
    } else {
        float c = v3_dot(d1, r);
        if (e <= NP_EPS) {
            t = 0.0f;
            s = phys_clampf(-c / a, 0.0f, 1.0f);
        } else {
            float b = v3_dot(d1, d2);
            float denom = a * e - b * b;
            s = denom > 1e-7f * a * e ? phys_clampf((b * f - c * e) / denom, 0.0f, 1.0f) : 0.0f;
            t = (b * s + f) / e;
            if (t < 0.0f) { t = 0.0f; s = phys_clampf(-c / a, 0.0f, 1.0f); }
            else if (t > 1.0f) { t = 1.0f; s = phys_clampf((b - c) / a, 0.0f, 1.0f); }
        }
    }
    *c1 = v3_madd(p1, d1, s);
    *c2 = v3_madd(p2, d2, t);
    if (s_out) *s_out = s;
    if (t_out) *t_out = t;
    return v3_len2(v3_sub(*c1, *c2));
}

static float point_aabb_d2(sc_vec3 p, sc_vec3 h, sc_vec3 *q)
{
    sc_vec3 c = v3(phys_clampf(p.x, -h.x, h.x), phys_clampf(p.y, -h.y, h.y), phys_clampf(p.z, -h.z, h.z));
    if (q) *q = c;
    return v3_len2(v3_sub(p, c));
}

/*
 * Segment vs origin-centred AABB. d²(t) = Σ_k excess_k(t)² is convex and piecewise quadratic
 * with breakpoints where p_k(t) crosses ±h_k. On each interval the active terms are fixed, so
 * the minimiser has a closed form; the global minimum is the best interval minimum. Exact and
 * branch-bounded (<= 7 intervals), unlike iterative GJK.
 */
float phys_seg_aabb_closest(sc_vec3 a, sc_vec3 b, sc_vec3 h, float *t_out, sc_vec3 *on_seg, sc_vec3 *on_box)
{
    sc_vec3 u = v3_sub(b, a);
    float ts[8];
    int n = 0;
    ts[n++] = 0.0f;
    ts[n++] = 1.0f;
    for (int k = 0; k < 3; ++k) {
        float uk = v3_comp(u, k), ak = v3_comp(a, k), hk = v3_comp(h, k);
        if (phys_absf(uk) < 1e-12f) continue;
        float t0 = (-hk - ak) / uk, t1 = (hk - ak) / uk;
        if (t0 > 0.0f && t0 < 1.0f) ts[n++] = t0;
        if (t1 > 0.0f && t1 < 1.0f) ts[n++] = t1;
    }
    for (int i = 1; i < n; ++i) {             /* insertion sort, n <= 8 */
        float x = ts[i];
        int j = i - 1;
        while (j >= 0 && ts[j] > x) { ts[j + 1] = ts[j]; --j; }
        ts[j + 1] = x;
    }
    float best_t = 0.0f;
    float best = point_aabb_d2(a, h, NULL);
    for (int i = 0; i + 1 < n; ++i) {
        float t0 = ts[i], t1 = ts[i + 1];
        float tm = 0.5f * (t0 + t1);
        float num = 0.0f, den = 0.0f;
        for (int k = 0; k < 3; ++k) {
            float uk = v3_comp(u, k), ak = v3_comp(a, k), hk = v3_comp(h, k);
            float pk = ak + tm * uk;
            float target;
            if (pk > hk) target = hk;
            else if (pk < -hk) target = -hk;
            else continue;
            num += uk * (target - ak);
            den += uk * uk;
        }
        float tt = den > 0.0f ? phys_clampf(num / den, t0, t1) : t0;
        float d2 = point_aabb_d2(v3_madd(a, u, tt), h, NULL);
        if (d2 < best) { best = d2; best_t = tt; }
    }
    {
        float d2 = point_aabb_d2(b, h, NULL);
        if (d2 < best) { best = d2; best_t = 1.0f; }
    }
    sc_vec3 ps = v3_madd(a, u, best_t);
    sc_vec3 pb;
    best = point_aabb_d2(ps, h, &pb);
    if (t_out) *t_out = best_t;
    if (on_seg) *on_seg = ps;
    if (on_box) *on_box = pb;
    return best;
}

/* Clip segment a + u t, t in [t0, t1], to the slabs |p_k| <= h_k for k in {j, l}. */
static bool clip_seg_rect(sc_vec3 a, sc_vec3 u, sc_vec3 h, int skip_axis, float *t0, float *t1)
{
    float lo = *t0, hi = *t1;
    for (int k = 0; k < 3; ++k) {
        if (k == skip_axis) continue;
        float ak = v3_comp(a, k), uk = v3_comp(u, k), hk = v3_comp(h, k);
        if (phys_absf(uk) < 1e-12f) {
            if (ak < -hk || ak > hk) return false;
            continue;
        }
        float ta = (-hk - ak) / uk, tb = (hk - ak) / uk;
        if (ta > tb) { float tmp = ta; ta = tb; tb = tmp; }
        if (ta > lo) lo = ta;
        if (tb < hi) hi = tb;
        if (lo > hi) return false;
    }
    *t0 = lo;
    *t1 = hi;
    return true;
}

SC_INLINE void add_contact(phys_manifold *m, sc_vec3 p, float depth, uint32_t id)
{
    if (m->count >= PHYS_MAX_CONTACTS) return;
    m->pts[m->count].point = p;
    m->pts[m->count].depth = depth;
    m->pts[m->count].id = id;
    m->count++;
}

int32_t phys_reduce_contacts(phys_contact *pts, int32_t n, sc_vec3 normal)
{
    if (n <= 4) return n;
    phys_contact out[4];
    int32_t i0 = 0;
    for (int32_t i = 1; i < n; ++i) if (pts[i].depth > pts[i0].depth) i0 = i;
    int32_t i1 = -1;
    float best = -1.0f;
    for (int32_t i = 0; i < n; ++i) {
        float d = v3_len2(v3_sub(pts[i].point, pts[i0].point));
        if (i != i0 && d > best) { best = d; i1 = i; }
    }
    sc_vec3 p0 = pts[i0].point, p1 = pts[i1].point;
    int32_t i2 = -1;
    float area2 = 0.0f;
    best = -1.0f;
    for (int32_t i = 0; i < n; ++i) {
        if (i == i0 || i == i1) continue;
        float a = v3_dot(v3_cross(v3_sub(p1, p0), v3_sub(pts[i].point, p0)), normal);
        if (phys_absf(a) > best) { best = phys_absf(a); i2 = i; area2 = a; }
    }
    out[0] = pts[i0];
    out[1] = pts[i1];
    out[2] = pts[i2];
    int32_t count = 3;
    /* Orient so triangle (p0,p1,p2) is positive; 4th point is the one farthest outside an edge. */
    float sgn = area2 < 0.0f ? -1.0f : 1.0f;
    sc_vec3 p2 = pts[i2].point;
    int32_t i3 = -1;
    best = 0.0f;
    for (int32_t i = 0; i < n; ++i) {
        if (i == i0 || i == i1 || i == i2) continue;
        sc_vec3 q = pts[i].point;
        float a01 = sgn * v3_dot(v3_cross(v3_sub(p1, p0), v3_sub(q, p0)), normal);
        float a12 = sgn * v3_dot(v3_cross(v3_sub(p2, p1), v3_sub(q, p1)), normal);
        float a20 = sgn * v3_dot(v3_cross(v3_sub(p0, p2), v3_sub(q, p2)), normal);
        float outside = -phys_minf(a01, phys_minf(a12, a20));
        if (outside > best) { best = outside; i3 = i; }
    }
    if (i3 >= 0) out[count++] = pts[i3];
    for (int32_t i = 0; i < count; ++i) pts[i] = out[i];
    return count;
}

/* ==================================================================================== */
/* sphere / capsule pairs                                                               */
/* ==================================================================================== */

/* Contact between two "cores" (points) cA, cB inflated by rA, rB. Normal A -> B. */
static int32_t core_contact(sc_vec3 ca, float ra, sc_vec3 cb, float rb, sc_vec3 fallback_n,
                            float margin, uint32_t id, phys_manifold *m, bool set_normal)
{
    sc_vec3 d = v3_sub(cb, ca);
    float d2 = v3_len2(d);
    float rs = ra + rb + margin;
    if (!(d2 <= rs * rs)) return 0;   /* NaN-safe */
    float dist = sqrtf(d2);
    sc_vec3 n = dist > 1e-6f ? v3_scale(d, 1.0f / dist) : fallback_n;
    if (set_normal) m->normal = n;
    float depth = ra + rb - dist;
    sc_vec3 pa = v3_madd(ca, n, ra), pb = v3_madd(cb, n, -rb);
    add_contact(m, v3_scale(v3_add(pa, pb), 0.5f), depth, id);
    return 1;
}

int32_t phys_collide_sphere_sphere(const phys_sphere *a, const phys_sphere *b, float margin, phys_manifold *m)
{
    m->count = 0;
    return core_contact(a->c, a->r, b->c, b->r, v3(0.0f, 1.0f, 0.0f), margin, 0, m, true);
}

static sc_vec3 perp_fallback(sc_vec3 axis)
{
    sc_vec3 t1, t2;
    v3_basis(v3_norm_or(axis, v3(0.0f, 1.0f, 0.0f)), &t1, &t2);
    return t1;
}

int32_t phys_collide_sphere_capsule(const phys_sphere *a, const phys_capsule *b, float margin, phys_manifold *m)
{
    m->count = 0;
    sc_vec3 q = phys_closest_on_seg(b->a, b->b, a->c, NULL);
    return core_contact(a->c, a->r, q, b->r, perp_fallback(v3_sub(b->b, b->a)), margin, 0, m, true);
}

int32_t phys_collide_capsule_capsule(const phys_capsule *a, const phys_capsule *b, float margin, phys_manifold *m)
{
    m->count = 0;
    sc_vec3 c1, c2;
    float s, t;
    float d2 = phys_closest_seg_seg(a->a, a->b, b->a, b->b, &s, &t, &c1, &c2);
    float rs = a->r + b->r + margin;
    if (!(d2 <= rs * rs)) return 0;   /* NaN-safe */

    sc_vec3 da = v3_sub(a->b, a->a), db = v3_sub(b->b, b->a);
    float la2 = v3_len2(da), lb2 = v3_len2(db);
    sc_vec3 fallback = v3_cross(da, db);
    fallback = v3_len2(fallback) > 1e-12f ? v3_norm(fallback) : perp_fallback(da);
    sc_vec3 n = d2 > 1e-12f ? v3_scale(v3_sub(c2, c1), 1.0f / sqrtf(d2)) : fallback;

    /* Near-parallel segments: two contacts at the ends of the overlap (stable resting). */
    if (la2 > 1e-8f && lb2 > 1e-8f) {
        sc_vec3 ua = v3_scale(da, 1.0f / sqrtf(la2));
        sc_vec3 ub = v3_scale(db, 1.0f / sqrtf(lb2));
        if (phys_absf(v3_dot(ua, ub)) > 0.995f) {
            float inv = 1.0f / la2;
            float s0 = v3_dot(v3_sub(b->a, a->a), da) * inv;
            float s1 = v3_dot(v3_sub(b->b, a->a), da) * inv;
            float lo = phys_maxf(0.0f, phys_minf(s0, s1));
            float hi = phys_minf(1.0f, phys_maxf(s0, s1));
            if ((hi - lo) * sqrtf(la2) > 1e-3f) {
                m->normal = n;
                float ss[2] = { lo, hi };
                for (int k = 0; k < 2; ++k) {
                    sc_vec3 pa = v3_madd(a->a, da, ss[k]);
                    sc_vec3 pb = phys_closest_on_seg(b->a, b->b, pa, NULL);
                    float sep = v3_dot(v3_sub(pb, pa), n) - a->r - b->r;
                    if (sep > margin) continue;
                    sc_vec3 sa = v3_madd(pa, n, a->r), sb = v3_madd(pb, n, -b->r);
                    add_contact(m, v3_scale(v3_add(sa, sb), 0.5f), -sep, (uint32_t)(k + 1));
                }
                if (m->count > 0) return m->count;
            }
        }
    }
    return core_contact(c1, a->r, c2, b->r, n, margin, 0, m, true);
}

/* ==================================================================================== */
/* box vs sphere / capsule (box is A; normal box -> other)                              */
/* ==================================================================================== */

int32_t phys_collide_box_sphere(const phys_box *a, uint8_t faces, const phys_sphere *b, float margin, phys_manifold *m)
{
    m->count = 0;
    sc_vec3 p = m3_mul_tv(&a->R, v3_sub(b->c, a->c));
    sc_vec3 q;
    float d2 = point_aabb_d2(p, a->h, &q);
    float rs = b->r + margin;
    if (!(d2 <= rs * rs)) return 0;   /* NaN-safe */
    sc_vec3 nl;
    float depth;
    if (d2 > 1e-12f) {
        float dist = sqrtf(d2);
        nl = v3_scale(v3_sub(p, q), 1.0f / dist);
        if (!phys_feature_allowed_exact(nl, faces)) return 0;
        depth = b->r - dist;
    } else {
        /* centre inside: push out through the nearest allowed face */
        int best_axis = -1;
        float best_pen = FLT_MAX, best_s = 1.0f;
        for (int k = 0; k < 3; ++k) {
            for (int sgn = -1; sgn <= 1; sgn += 2) {
                float pk = v3_comp(p, k), hk = v3_comp(a->h, k);
                float pen = hk - (float)sgn * pk;
                if (!(faces & (1u << (2 * k + (sgn > 0 ? 1 : 0))))) continue;
                if (pen < best_pen) { best_pen = pen; best_axis = k; best_s = (float)sgn; }
            }
        }
        if (best_axis < 0) return 0;
        nl = v3_axis(best_axis, best_s);
        q = p;
        v3_set_comp(&q, best_axis, best_s * v3_comp(a->h, best_axis));
        depth = b->r + best_pen;
    }
    sc_vec3 n = m3_mul_v(&a->R, nl);
    m->normal = n;
    sc_vec3 qw = v3_add(a->c, m3_mul_v(&a->R, q));
    sc_vec3 sw = v3_madd(b->c, n, -b->r);
    add_contact(m, v3_scale(v3_add(qw, sw), 0.5f), depth, 0);
    return 1;
}

int32_t phys_collide_box_capsule(const phys_box *a, uint8_t faces, const phys_capsule *b, float margin, phys_manifold *m)
{
    m->count = 0;
    const sc_vec3 h = a->h;
    const float r = b->r;
    sc_vec3 la = m3_mul_tv(&a->R, v3_sub(b->a, a->c));
    sc_vec3 lb = m3_mul_tv(&a->R, v3_sub(b->b, a->c));
    sc_vec3 u = v3_sub(lb, la);
    float t;
    sc_vec3 ps, pb;
    float d2 = phys_seg_aabb_closest(la, lb, h, &t, &ps, &pb);
    float rs = r + margin;
    if (!(d2 <= rs * rs)) return 0;   /* NaN-safe */

    sc_vec3 nl;
    if (d2 > 1e-12f) {
        /* ---- shallow: segment outside the box ---- */
        float dist = sqrtf(d2);
        nl = v3_scale(v3_sub(ps, pb), 1.0f / dist);
        if (!phys_feature_allowed_exact(nl, faces)) return 0;
        /* face region (exactly one non-zero component): try two points by face clipping */
        int axis = -1, nz = 0;
        for (int k = 0; k < 3; ++k) if (v3_comp(nl, k) != 0.0f) { axis = k; ++nz; }
        if (nz == 1) {
            float s = phys_signf(v3_comp(nl, axis));
            float t0 = 0.0f, t1 = 1.0f;
            if (clip_seg_rect(la, u, h, axis, &t0, &t1) && (t1 - t0) * v3_len(u) > 1e-4f) {
                float ts2[2] = { t0, t1 };
                for (int k = 0; k < 2; ++k) {
                    sc_vec3 p = v3_madd(la, u, ts2[k]);
                    float sep = s * v3_comp(p, axis) - v3_comp(h, axis) - r;
                    if (sep > margin) continue;
                    sc_vec3 qb = p;
                    v3_set_comp(&qb, axis, s * v3_comp(h, axis));
                    sc_vec3 qc = v3_madd(p, nl, -r);
                    sc_vec3 mid = v3_scale(v3_add(qb, qc), 0.5f);
                    add_contact(m, v3_add(a->c, m3_mul_v(&a->R, mid)), -sep, (uint32_t)(0x10 + k));
                }
                if (m->count > 0) { m->normal = m3_mul_v(&a->R, nl); return m->count; }
            }
        }
        sc_vec3 qc = v3_madd(ps, nl, -r);
        sc_vec3 mid = v3_scale(v3_add(pb, qc), 0.5f);
        m->normal = m3_mul_v(&a->R, nl);
        add_contact(m, v3_add(a->c, m3_mul_v(&a->R, mid)), r - dist, 0);
        return 1;
    }

    /* ---- deep: segment intersects the box -> SAT on 3 face + 3 edge axes ---- */
    int best_kind = -1, best_axis = -1;
    float best_pen = FLT_MAX;
    sc_vec3 best_n = v3_zero();
    for (int k = 0; k < 3; ++k) {
        float pa = v3_comp(la, k), pbk = v3_comp(lb, k), hk = v3_comp(h, k);
        float smin = phys_minf(pa, pbk), smax = phys_maxf(pa, pbk);
        float pen_pos = hk - smin + r, pen_neg = smax + hk + r;
        if (faces & (1u << (2 * k + 1)) && pen_pos < best_pen) { best_pen = pen_pos; best_kind = 0; best_axis = k; best_n = v3_axis(k, 1.0f); }
        if (faces & (1u << (2 * k)) && pen_neg < best_pen) { best_pen = pen_neg; best_kind = 0; best_axis = k; best_n = v3_axis(k, -1.0f); }
    }
    float face_pen = best_pen;
    for (int k = 0; k < 3; ++k) {
        sc_vec3 L = v3_cross(u, v3_axis(k, 1.0f));
        float len = v3_len(L);
        if (len < 1e-6f) continue;
        L = v3_scale(L, 1.0f / len);
        float rb = h.x * phys_absf(L.x) + h.y * phys_absf(L.y) + h.z * phys_absf(L.z);
        float s0 = v3_dot(la, L);
        float pens[2] = { rb - s0 + r, s0 + rb + r };
        for (int sg = 0; sg < 2; ++sg) {
            sc_vec3 n = sg == 0 ? L : v3_neg(L);
            if (!phys_feature_allowed(n, faces)) continue;
            if (pens[sg] < best_pen && pens[sg] < NP_FACE_REL_TOL * face_pen - NP_FACE_ABS_TOL) {
                best_pen = pens[sg]; best_kind = 1; best_axis = k; best_n = n;
            }
        }
    }
    if (best_kind < 0) return 0;
    nl = best_n;
    m->normal = m3_mul_v(&a->R, nl);
    if (best_kind == 0) {
        int axis = best_axis;
        float s = phys_signf(v3_comp(nl, axis));
        float t0 = 0.0f, t1 = 1.0f;
        if (!clip_seg_rect(la, u, h, axis, &t0, &t1)) { t0 = t1 = t; }
        int np = (t1 - t0) * v3_len(u) > 1e-4f ? 2 : 1;
        float ts2[2] = { t0, t1 };
        for (int k = 0; k < np; ++k) {
            sc_vec3 p = v3_madd(la, u, ts2[k]);
            float depth = r + v3_comp(h, axis) - s * v3_comp(p, axis);
            if (depth < -margin) continue;
            sc_vec3 qb = p;
            v3_set_comp(&qb, axis, s * v3_comp(h, axis));
            sc_vec3 qc = v3_madd(p, nl, -r);
            sc_vec3 mid = v3_scale(v3_add(qb, qc), 0.5f);
            add_contact(m, v3_add(a->c, m3_mul_v(&a->R, mid)), depth, (uint32_t)(0x20 + k));
        }
        /* The deepest segment point may lie outside the face rectangle (clipped away); the
         * manifold must still carry the full SAT penetration or the solver under-corrects. */
        float maxd = -FLT_MAX;
        for (int k = 0; k < m->count; ++k) maxd = phys_maxf(maxd, m->pts[k].depth);
        if (m->count == 0 || maxd < best_pen - 1e-5f) {
            float pa = s * v3_comp(la, axis), pbv = s * v3_comp(lb, axis);
            sc_vec3 deep = pa < pbv ? la : lb;
            sc_vec3 qc = v3_madd(deep, nl, -r);
            sc_vec3 qb = deep;
            v3_set_comp(&qb, axis, s * v3_comp(h, axis));
            sc_vec3 mid = v3_scale(v3_add(qb, qc), 0.5f);
            if (m->count == PHYS_MAX_CONTACTS) m->count--;
            add_contact(m, v3_add(a->c, m3_mul_v(&a->R, mid)), best_pen, 0x22);
        }
    } else {
        /* box edge parallel to axis best_axis, on the side of nl */
        sc_vec3 e = v3_zero();
        for (int k = 0; k < 3; ++k) {
            if (k == best_axis) continue;
            v3_set_comp(&e, k, (v3_comp(nl, k) >= 0.0f ? 1.0f : -1.0f) * v3_comp(h, k));
        }
        sc_vec3 e0 = e, e1 = e;
        v3_set_comp(&e0, best_axis, -v3_comp(h, best_axis));
        v3_set_comp(&e1, best_axis, v3_comp(h, best_axis));
        sc_vec3 c1, c2;
        phys_closest_seg_seg(e0, e1, la, lb, NULL, NULL, &c1, &c2);
        sc_vec3 qc = v3_madd(c2, nl, -r);
        sc_vec3 mid = v3_scale(v3_add(c1, qc), 0.5f);
        add_contact(m, v3_add(a->c, m3_mul_v(&a->R, mid)), best_pen, (uint32_t)(0x30 + best_axis));
    }
    return m->count;
}

/* ==================================================================================== */
/* box vs box                                                                           */
/* ==================================================================================== */

typedef struct clip_vert { sc_vec3 p; uint32_t f; } clip_vert;

/* Keep the part of polygon `in` with dot(n, p) <= d. Returns new vertex count. */
static int clip_polygon(const clip_vert *in, int n_in, sc_vec3 n, float d, uint32_t plane_id, clip_vert *out)
{
    int n_out = 0;
    if (n_in == 0) return 0;
    clip_vert prev = in[n_in - 1];
    float dprev = v3_dot(n, prev.p) - d;
    for (int i = 0; i < n_in; ++i) {
        clip_vert cur = in[i];
        float dcur = v3_dot(n, cur.p) - d;
        if ((dprev <= 0.0f) != (dcur <= 0.0f)) {
            float tt = dprev / (dprev - dcur);
            clip_vert x;
            x.p = v3_lerp(prev.p, cur.p, tt);
            x.f = 0x80u | (plane_id << 4) | (dprev <= 0.0f ? (prev.f & 0xFu) : (cur.f & 0xFu));
            out[n_out++] = x;
        }
        if (dcur <= 0.0f) out[n_out++] = cur;
        prev = cur;
        dprev = dcur;
    }
    return n_out;
}

/*
 * Reference-face contact: ref box face (axis ri, outward normal rn pointing at the incident
 * box) against the most anti-parallel face of the incident box. Writes points into pts
 * (depth = penetration along rn). Returns count (<= 8).
 */
static int face_contacts(const phys_box *ref, int ri, sc_vec3 rn, const phys_box *inc, float margin,
                         uint32_t id_base, phys_contact *pts)
{
    /* incident face */
    int ij = 0;
    float best = -1.0f, dj_best = 0.0f;
    for (int j = 0; j < 3; ++j) {
        float dj = v3_dot(rn, inc->R.col[j]);
        if (phys_absf(dj) > best) { best = phys_absf(dj); ij = j; dj_best = dj; }
    }
    float isg = dj_best > 0.0f ? -1.0f : 1.0f;     /* incident face normal = isg * col[ij] */
    sc_vec3 ic = v3_madd(inc->c, inc->R.col[ij], isg * v3_comp(inc->h, ij));
    int j1 = (ij + 1) % 3, j2 = (ij + 2) % 3;
    sc_vec3 uu = v3_scale(inc->R.col[j1], v3_comp(inc->h, j1));
    sc_vec3 vv = v3_scale(inc->R.col[j2], v3_comp(inc->h, j2));
    clip_vert buf_a[16], buf_b[16];
    buf_a[0].p = v3_add(v3_add(ic, uu), vv);   buf_a[0].f = 0;
    buf_a[1].p = v3_add(v3_sub(ic, uu), vv);   buf_a[1].f = 1;
    buf_a[2].p = v3_sub(v3_sub(ic, uu), vv);   buf_a[2].f = 2;
    buf_a[3].p = v3_sub(v3_add(ic, uu), vv);   buf_a[3].f = 3;
    int n = 4;
    clip_vert *src = buf_a, *dst = buf_b;
    uint32_t plane = 0;
    for (int k = 0; k < 3; ++k) {
        if (k == ri) continue;
        sc_vec3 ax = ref->R.col[k];
        float c = v3_dot(ref->c, ax), hk = v3_comp(ref->h, k);
        n = clip_polygon(src, n, ax, c + hk, plane++, dst);
        { clip_vert *tmp = src; src = dst; dst = tmp; }
        n = clip_polygon(src, n, v3_neg(ax), -c + hk, plane++, dst);
        { clip_vert *tmp = src; src = dst; dst = tmp; }
        if (n == 0) return 0;
    }
    sc_vec3 fc = v3_madd(ref->c, rn, v3_comp(ref->h, ri));
    int out = 0;
    uint32_t inc_face = (uint32_t)(ij * 2 + (isg > 0.0f ? 1 : 0));
    for (int i = 0; i < n; ++i) {
        float sep = v3_dot(v3_sub(src[i].p, fc), rn);
        if (sep > margin) continue;
        pts[out].point = v3_madd(src[i].p, rn, -0.5f * sep);
        pts[out].depth = -sep;
        pts[out].id = id_base | (inc_face << 8) | src[i].f;
        ++out;
    }
    return out;
}

typedef struct sat_axis {
    float   sep;
    int     kind;          /* 0 face A, 1 face B, 2 edge */
    int     i, j;
    sc_vec3 nl;            /* A-local, oriented A -> B */
    bool    valid;
} sat_axis;

int32_t phys_collide_box_box(const phys_box *A, uint8_t faces, const phys_box *B, float margin, phys_manifold *m)
{
    m->count = 0;
    float R[3][3];
    sc_vec3 bcol[3];   /* B axes expressed in A's frame */
    for (int j = 0; j < 3; ++j) {
        for (int i = 0; i < 3; ++i) R[i][j] = v3_dot(A->R.col[i], B->R.col[j]);
        bcol[j] = v3(R[0][j], R[1][j], R[2][j]);
    }
    sc_vec3 tl = m3_mul_tv(&A->R, v3_sub(B->c, A->c));
    float t[3] = { tl.x, tl.y, tl.z };
    float ha[3] = { A->h.x, A->h.y, A->h.z };
    float hb[3] = { B->h.x, B->h.y, B->h.z };

    sat_axis fa = { -FLT_MAX, 0, 0, 0, { 0, 0, 0 }, false }, fb = fa, ed = fa;
    fb.kind = 1;
    ed.kind = 2;

    for (int i = 0; i < 3; ++i) {
        float rb = hb[0] * phys_absf(R[i][0]) + hb[1] * phys_absf(R[i][1]) + hb[2] * phys_absf(R[i][2]);
        float sep = phys_absf(t[i]) - ha[i] - rb;
        if (!(sep <= margin)) return 0;   /* NaN-safe */
        sc_vec3 nl = v3_axis(i, t[i] >= 0.0f ? 1.0f : -1.0f);
        if (sep > fa.sep && phys_feature_allowed(nl, faces)) { fa.sep = sep; fa.i = i; fa.nl = nl; fa.valid = true; }
    }
    for (int j = 0; j < 3; ++j) {
        float ra = ha[0] * phys_absf(R[0][j]) + ha[1] * phys_absf(R[1][j]) + ha[2] * phys_absf(R[2][j]);
        float tj = v3_dot(tl, bcol[j]);
        float sep = phys_absf(tj) - ra - hb[j];
        if (!(sep <= margin)) return 0;   /* NaN-safe */
        sc_vec3 nl = v3_scale(bcol[j], tj >= 0.0f ? 1.0f : -1.0f);
        if (sep > fb.sep && phys_feature_allowed(nl, faces)) { fb.sep = sep; fb.j = j; fb.nl = nl; fb.valid = true; }
    }
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            sc_vec3 L = v3_cross(v3_axis(i, 1.0f), bcol[j]);
            float len = v3_len(L);
            if (len < 1e-5f) continue;                 /* parallel edges: covered by faces */
            L = v3_scale(L, 1.0f / len);
            float ra = ha[0] * phys_absf(L.x) + ha[1] * phys_absf(L.y) + ha[2] * phys_absf(L.z);
            float rb = hb[0] * phys_absf(v3_dot(L, bcol[0])) + hb[1] * phys_absf(v3_dot(L, bcol[1])) +
                       hb[2] * phys_absf(v3_dot(L, bcol[2]));
            float dist = v3_dot(tl, L);
            float sep = phys_absf(dist) - ra - rb;
            if (!(sep <= margin)) return 0;   /* NaN-safe */
            sc_vec3 nl = dist >= 0.0f ? L : v3_neg(L);
            if (sep > ed.sep && phys_feature_allowed(nl, faces)) { ed.sep = sep; ed.i = i; ed.j = j; ed.nl = nl; ed.valid = true; }
        }
    }

    /* face bias: prefer A faces, then B faces, then edges (stable manifolds) */
    sat_axis best = fa;
    if (fb.valid && (!best.valid || fb.sep > NP_FACE_REL_TOL * best.sep + NP_FACE_ABS_TOL)) best = fb;
    if (ed.valid && (!best.valid || ed.sep > NP_FACE_REL_TOL * best.sep + NP_FACE_ABS_TOL)) best = ed;
    if (!best.valid) return 0;

    sc_vec3 n = m3_mul_v(&A->R, best.nl);
    m->normal = n;
    phys_contact pts[8];
    int np = 0;
    if (best.kind == 0) {
        np = face_contacts(A, best.i, n, B, margin, (uint32_t)(best.i * 2 + (v3_comp(best.nl, best.i) > 0.0f)) << 16, pts);
    } else if (best.kind == 1) {
        np = face_contacts(B, best.j, v3_neg(n), A, margin,
                           0x01000000u | ((uint32_t)(best.j * 2 + (v3_dot(B->R.col[best.j], n) < 0.0f)) << 16), pts);
    } else {
        sc_vec3 ca = A->c, cb = B->c;
        for (int k = 0; k < 3; ++k) {
            if (k != best.i) ca = v3_madd(ca, A->R.col[k], (v3_dot(n, A->R.col[k]) >= 0.0f ? 1.0f : -1.0f) * ha[k]);
            if (k != best.j) cb = v3_madd(cb, B->R.col[k], (v3_dot(n, B->R.col[k]) <= 0.0f ? 1.0f : -1.0f) * hb[k]);
        }
        sc_vec3 ea = v3_scale(A->R.col[best.i], ha[best.i]);
        sc_vec3 eb = v3_scale(B->R.col[best.j], hb[best.j]);
        sc_vec3 c1, c2;
        phys_closest_seg_seg(v3_sub(ca, ea), v3_add(ca, ea), v3_sub(cb, eb), v3_add(cb, eb), NULL, NULL, &c1, &c2);
        pts[0].point = v3_scale(v3_add(c1, c2), 0.5f);
        pts[0].depth = -best.sep;
        pts[0].id = 0x02000000u | (uint32_t)(best.i << 4) | (uint32_t)best.j;
        np = 1;
    }
    np = phys_reduce_contacts(pts, np, n);
    for (int i = 0; i < np; ++i) m->pts[i] = pts[i];
    m->count = np;
    return np;
}

/* ==================================================================================== */
/* dispatcher                                                                           */
/* ==================================================================================== */

static void flip(phys_manifold *m) { m->normal = v3_neg(m->normal); }

int32_t phys_collide(const phys_geom *a, const phys_geom *b, float margin, phys_manifold *m)
{
    m->count = 0;
    if (a->type > b->type) {
        int32_t n = phys_collide(b, a, margin, m);
        if (n) flip(m);
        return n;
    }
    int32_t n = 0;
    switch (a->type * 3 + b->type) {
    case PHYS_SHAPE_SPHERE * 3 + PHYS_SHAPE_SPHERE:
        return phys_collide_sphere_sphere(&a->u.sphere, &b->u.sphere, margin, m);
    case PHYS_SHAPE_SPHERE * 3 + PHYS_SHAPE_CAPSULE:
        return phys_collide_sphere_capsule(&a->u.sphere, &b->u.capsule, margin, m);
    case PHYS_SHAPE_SPHERE * 3 + PHYS_SHAPE_BOX:
        n = phys_collide_box_sphere(&b->u.box, b->face_mask, &a->u.sphere, margin, m);
        break;
    case PHYS_SHAPE_CAPSULE * 3 + PHYS_SHAPE_CAPSULE:
        return phys_collide_capsule_capsule(&a->u.capsule, &b->u.capsule, margin, m);
    case PHYS_SHAPE_CAPSULE * 3 + PHYS_SHAPE_BOX:
        n = phys_collide_box_capsule(&b->u.box, b->face_mask, &a->u.capsule, margin, m);
        break;
    case PHYS_SHAPE_BOX * 3 + PHYS_SHAPE_BOX:
        return phys_collide_box_box(&a->u.box, a->face_mask, &b->u.box, margin, m);
    default:
        return 0;
    }
    if (n) flip(m);      /* box-first generators give box -> other, i.e. B -> A here */
    return n;
}
