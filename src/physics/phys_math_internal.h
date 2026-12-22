/*
 * phys_math_internal.h — Small vector / quaternion / 3x3-matrix library for the physics module.
 *
 * Owner: physics (src/physics/). Private to the physics module; not a cross-module contract.
 * Thread-safety: pure inline functions, no state; safe from any thread.
 *
 * Design:
 *   - Scalar vec3/quat/mat3 on top of the sc_vec3/sc_quat PODs from sc_types.h. Packed 12-byte
 *     vec3s are faster scalar than SSE for the branchy narrowphase code, so they stay scalar.
 *   - A 4-wide AABB type (phys_aabb4: 16-byte aligned min/max with a padding lane) used by the
 *     broadphase tree, where SIMD actually pays off (union, containment, overlap). It has an SSE
 *     path (PHYS_SIMD_SSE) and a scalar fallback; both are bit-identical because min/max/compare
 *     are exact operations. Build with -DPHYS_NO_SIMD to force the scalar path.
 *   - Everything is deterministic: no fast-math assumptions, no FMA contraction is relied upon.
 *     (Compile with -ffp-contract=off for cross-compiler bit-exactness; see src/physics/CMakeLists.)
 */
#ifndef PHYS_MATH_INTERNAL_H
#define PHYS_MATH_INTERNAL_H

#include "sc/sc_types.h"
#include <math.h>
#include <float.h>

#if !defined(PHYS_NO_SIMD) && (defined(__SSE2__) || defined(_M_X64) || \
                               (defined(_M_IX86_FP) && _M_IX86_FP >= 2))
#  define PHYS_SIMD_SSE 1
#  include <emmintrin.h>
#else
#  define PHYS_SIMD_SSE 0
#endif

#define PHYS_PI 3.14159265358979323846f

#if defined(_MSC_VER) && !defined(__clang__)
#  define PHYS_THREAD_LOCAL __declspec(thread)
#else
#  define PHYS_THREAD_LOCAL _Thread_local
#endif

/* ================================ input validation =================================== */
/* World coordinates are limited to +-2^30 blocks (ARCHITECTURE §2); shape extents and
 * per-query displacements are bounded so cell loops and int conversions stay well-defined.
 * All checks are written so NaN fails them (comparisons with NaN are false). */
#define PHYS_COORD_LIMIT  1073741824.0f   /* 2^30 */
#define PHYS_MAX_EXTENT   4096.0f         /* largest shape size accepted by queries, m */
#define PHYS_MAX_DISP     100000.0f       /* largest sweep displacement, m */

enum {
    PHYS_WARN_TREE_INSERT = 1u << 0, PHYS_WARN_TREE_MOVE = 1u << 1, PHYS_WARN_SWEEP_AABB = 1u << 2,
    PHYS_WARN_SWEEP_CAPSULE = 1u << 3, PHYS_WARN_VOXEL_COLLIDE = 1u << 4, PHYS_WARN_COLLIDE_TRUNC = 1u << 5,
    PHYS_WARN_NARROW = 1u << 6, PHYS_WARN_TREE_DISP = 1u << 7, PHYS_WARN_REGION_CAP = 1u << 8
};
/* Logs a warning the first time each site bit is reported (any thread). phys_common.c */
void phys_warn_invalid(uint32_t site_bit, const char *what);

SC_INLINE bool phys_v3_within(sc_vec3 v, float lim)
{
    return v.x >= -lim && v.x <= lim && v.y >= -lim && v.y <= lim && v.z >= -lim && v.z <= lim;
}
SC_INLINE bool phys_aabb_valid(const sc_aabb *b, float max_extent)
{
    return phys_v3_within(b->min, PHYS_COORD_LIMIT) && phys_v3_within(b->max, PHYS_COORD_LIMIT) &&
           b->max.x - b->min.x >= 0.0f && b->max.y - b->min.y >= 0.0f && b->max.z - b->min.z >= 0.0f &&
           b->max.x - b->min.x <= max_extent && b->max.y - b->min.y <= max_extent &&
           b->max.z - b->min.z <= max_extent;
}

/* ================================ scalar helpers ===================================== */
SC_INLINE float phys_minf(float a, float b) { return a < b ? a : b; }
SC_INLINE float phys_maxf(float a, float b) { return a > b ? a : b; }
SC_INLINE float phys_clampf(float x, float lo, float hi) { return x < lo ? lo : (x > hi ? hi : x); }
SC_INLINE float phys_absf(float a) { return a < 0.0f ? -a : a; }
SC_INLINE float phys_signf(float a) { return a < 0.0f ? -1.0f : 1.0f; }

/* ================================ vec3 =============================================== */
SC_INLINE sc_vec3 v3(float x, float y, float z) { sc_vec3 r = { x, y, z }; return r; }
SC_INLINE sc_vec3 v3_zero(void) { return v3(0.0f, 0.0f, 0.0f); }
SC_INLINE sc_vec3 v3_splat(float s) { return v3(s, s, s); }
SC_INLINE sc_vec3 v3_add(sc_vec3 a, sc_vec3 b) { return v3(a.x + b.x, a.y + b.y, a.z + b.z); }
SC_INLINE sc_vec3 v3_sub(sc_vec3 a, sc_vec3 b) { return v3(a.x - b.x, a.y - b.y, a.z - b.z); }
SC_INLINE sc_vec3 v3_mul(sc_vec3 a, sc_vec3 b) { return v3(a.x * b.x, a.y * b.y, a.z * b.z); }
SC_INLINE sc_vec3 v3_scale(sc_vec3 a, float s) { return v3(a.x * s, a.y * s, a.z * s); }
SC_INLINE sc_vec3 v3_neg(sc_vec3 a) { return v3(-a.x, -a.y, -a.z); }
SC_INLINE sc_vec3 v3_madd(sc_vec3 a, sc_vec3 b, float s) { return v3(a.x + b.x * s, a.y + b.y * s, a.z + b.z * s); }
SC_INLINE float   v3_dot(sc_vec3 a, sc_vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
SC_INLINE sc_vec3 v3_cross(sc_vec3 a, sc_vec3 b)
{
    return v3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
}
SC_INLINE float   v3_len2(sc_vec3 a) { return v3_dot(a, a); }
SC_INLINE float   v3_len(sc_vec3 a) { return sqrtf(v3_dot(a, a)); }
SC_INLINE sc_vec3 v3_min(sc_vec3 a, sc_vec3 b) { return v3(phys_minf(a.x, b.x), phys_minf(a.y, b.y), phys_minf(a.z, b.z)); }
SC_INLINE sc_vec3 v3_max(sc_vec3 a, sc_vec3 b) { return v3(phys_maxf(a.x, b.x), phys_maxf(a.y, b.y), phys_maxf(a.z, b.z)); }
SC_INLINE sc_vec3 v3_abs(sc_vec3 a) { return v3(phys_absf(a.x), phys_absf(a.y), phys_absf(a.z)); }
SC_INLINE sc_vec3 v3_lerp(sc_vec3 a, sc_vec3 b, float t) { return v3_madd(a, v3_sub(b, a), t); }
SC_INLINE float   v3_comp(sc_vec3 a, int i) { return i == 0 ? a.x : (i == 1 ? a.y : a.z); }
SC_INLINE void    v3_set_comp(sc_vec3 *a, int i, float s) { if (i == 0) a->x = s; else if (i == 1) a->y = s; else a->z = s; }
SC_INLINE sc_vec3 v3_axis(int i, float s) { sc_vec3 r = v3_zero(); v3_set_comp(&r, i, s); return r; }

/* Normalise; returns `fallback` for (near-)zero vectors instead of producing NaNs. */
SC_INLINE sc_vec3 v3_norm_or(sc_vec3 a, sc_vec3 fallback)
{
    float l2 = v3_len2(a);
    if (l2 < 1e-24f) return fallback;
    return v3_scale(a, 1.0f / sqrtf(l2));
}
SC_INLINE sc_vec3 v3_norm(sc_vec3 a) { return v3_norm_or(a, v3(0.0f, 1.0f, 0.0f)); }

/* Any unit vector perpendicular to unit vector n (Duff et al. 2017 branchless ONB). */
SC_INLINE void v3_basis(sc_vec3 n, sc_vec3 *t1, sc_vec3 *t2)
{
    float s = n.z >= 0.0f ? 1.0f : -1.0f;
    float a = -1.0f / (s + n.z);
    float b = n.x * n.y * a;
    *t1 = v3(1.0f + s * n.x * n.x * a, s * b, -s * n.x);
    *t2 = v3(b, s + n.y * n.y * a, -n.y);
}

/* ================================ quaternion ========================================= */
SC_INLINE sc_quat quat(float x, float y, float z, float w) { sc_quat q = { x, y, z, w }; return q; }
SC_INLINE sc_quat quat_identity(void) { return quat(0.0f, 0.0f, 0.0f, 1.0f); }
SC_INLINE sc_quat quat_mul(sc_quat a, sc_quat b)
{
    return quat(a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
                a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
                a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
                a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z);
}
SC_INLINE sc_quat quat_conj(sc_quat q) { return quat(-q.x, -q.y, -q.z, q.w); }
SC_INLINE sc_quat quat_norm(sc_quat q)
{
    float l2 = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
    if (l2 < 1e-24f) return quat_identity();
    float s = 1.0f / sqrtf(l2);
    return quat(q.x * s, q.y * s, q.z * s, q.w * s);
}
SC_INLINE sc_quat quat_axis_angle(sc_vec3 axis, float angle)
{
    sc_vec3 a = v3_norm(axis);
    float s = sinf(0.5f * angle);
    return quat(a.x * s, a.y * s, a.z * s, cosf(0.5f * angle));
}
/* v' = q v q*  (optimised form: t = 2 q.xyz × v; v' = v + w t + q.xyz × t). */
SC_INLINE sc_vec3 quat_rotate(sc_quat q, sc_vec3 v)
{
    sc_vec3 u = v3(q.x, q.y, q.z);
    sc_vec3 t = v3_scale(v3_cross(u, v), 2.0f);
    return v3_add(v3_add(v, v3_scale(t, q.w)), v3_cross(u, t));
}
SC_INLINE sc_vec3 quat_rotate_inv(sc_quat q, sc_vec3 v) { return quat_rotate(quat_conj(q), v); }

/* ================================ mat3 =============================================== */
/* Column-major 3x3: col[i] is the image of basis vector i (for rotations: the local axes). */
typedef struct phys_mat3 { sc_vec3 col[3]; } phys_mat3;

SC_INLINE phys_mat3 m3_identity(void)
{
    phys_mat3 m = { { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } } };
    return m;
}
SC_INLINE phys_mat3 m3_from_quat(sc_quat q)
{
    float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
    float xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
    float wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
    phys_mat3 m;
    m.col[0] = v3(1.0f - 2.0f * (yy + zz), 2.0f * (xy + wz), 2.0f * (xz - wy));
    m.col[1] = v3(2.0f * (xy - wz), 1.0f - 2.0f * (xx + zz), 2.0f * (yz + wx));
    m.col[2] = v3(2.0f * (xz + wy), 2.0f * (yz - wx), 1.0f - 2.0f * (xx + yy));
    return m;
}
SC_INLINE sc_vec3 m3_mul_v(const phys_mat3 *m, sc_vec3 v)
{
    return v3_add(v3_add(v3_scale(m->col[0], v.x), v3_scale(m->col[1], v.y)), v3_scale(m->col[2], v.z));
}
/* Transpose-multiply: for rotations, world -> local. */
SC_INLINE sc_vec3 m3_mul_tv(const phys_mat3 *m, sc_vec3 v)
{
    return v3(v3_dot(m->col[0], v), v3_dot(m->col[1], v), v3_dot(m->col[2], v));
}
SC_INLINE phys_mat3 m3_transpose(const phys_mat3 *m)
{
    phys_mat3 r;
    r.col[0] = v3(m->col[0].x, m->col[1].x, m->col[2].x);
    r.col[1] = v3(m->col[0].y, m->col[1].y, m->col[2].y);
    r.col[2] = v3(m->col[0].z, m->col[1].z, m->col[2].z);
    return r;
}
SC_INLINE phys_mat3 m3_mul(const phys_mat3 *a, const phys_mat3 *b)
{
    phys_mat3 r;
    for (int i = 0; i < 3; ++i) r.col[i] = m3_mul_v(a, b->col[i]);
    return r;
}
SC_INLINE float m3_get(const phys_mat3 *m, int row, int col) { return v3_comp(m->col[col], row); }

/* ================================ AABB helpers (sc_aabb) ============================= */
SC_INLINE sc_aabb aabb_make(sc_vec3 mn, sc_vec3 mx) { sc_aabb b = { mn, mx }; return b; }
SC_INLINE bool aabb_overlap(const sc_aabb *a, const sc_aabb *b)
{
    return a->min.x <= b->max.x && a->max.x >= b->min.x && a->min.y <= b->max.y &&
           a->max.y >= b->min.y && a->min.z <= b->max.z && a->max.z >= b->min.z;
}
SC_INLINE bool aabb_contains(const sc_aabb *outer, const sc_aabb *inner)
{
    return outer->min.x <= inner->min.x && outer->min.y <= inner->min.y && outer->min.z <= inner->min.z &&
           outer->max.x >= inner->max.x && outer->max.y >= inner->max.y && outer->max.z >= inner->max.z;
}

/* ================================ phys_aabb4 (SIMD-friendly) ========================= */
/* min[3]/max[3] are padding lanes kept at 0 so SIMD ops never see NaN garbage. */
typedef struct phys_aabb4 {
    SC_ALIGN(16) float min[4];
    SC_ALIGN(16) float max[4];
} phys_aabb4;

SC_INLINE phys_aabb4 aabb4_from(const sc_aabb *b)
{
    phys_aabb4 r;
    r.min[0] = b->min.x; r.min[1] = b->min.y; r.min[2] = b->min.z; r.min[3] = 0.0f;
    r.max[0] = b->max.x; r.max[1] = b->max.y; r.max[2] = b->max.z; r.max[3] = 0.0f;
    return r;
}
SC_INLINE sc_aabb aabb4_to(const phys_aabb4 *b)
{
    return aabb_make(v3(b->min[0], b->min[1], b->min[2]), v3(b->max[0], b->max[1], b->max[2]));
}

#if PHYS_SIMD_SSE
SC_INLINE phys_aabb4 aabb4_union(const phys_aabb4 *a, const phys_aabb4 *b)
{
    phys_aabb4 r;
    _mm_store_ps(r.min, _mm_min_ps(_mm_load_ps(a->min), _mm_load_ps(b->min)));
    _mm_store_ps(r.max, _mm_max_ps(_mm_load_ps(a->max), _mm_load_ps(b->max)));
    return r;
}
SC_INLINE bool aabb4_overlap(const phys_aabb4 *a, const phys_aabb4 *b)
{
    /* overlap iff a.min <= b.max && b.min <= a.max on all lanes (padding lanes are 0<=0). */
    __m128 c1 = _mm_cmple_ps(_mm_load_ps(a->min), _mm_load_ps(b->max));
    __m128 c2 = _mm_cmple_ps(_mm_load_ps(b->min), _mm_load_ps(a->max));
    return _mm_movemask_ps(_mm_and_ps(c1, c2)) == 0xF;
}
SC_INLINE bool aabb4_contains(const phys_aabb4 *outer, const phys_aabb4 *inner)
{
    __m128 c1 = _mm_cmple_ps(_mm_load_ps(outer->min), _mm_load_ps(inner->min));
    __m128 c2 = _mm_cmpge_ps(_mm_load_ps(outer->max), _mm_load_ps(inner->max));
    return _mm_movemask_ps(_mm_and_ps(c1, c2)) == 0xF;
}
#else
SC_INLINE phys_aabb4 aabb4_union(const phys_aabb4 *a, const phys_aabb4 *b)
{
    phys_aabb4 r;
    for (int i = 0; i < 4; ++i) {
        r.min[i] = a->min[i] < b->min[i] ? a->min[i] : b->min[i];
        r.max[i] = a->max[i] > b->max[i] ? a->max[i] : b->max[i];
    }
    return r;
}
SC_INLINE bool aabb4_overlap(const phys_aabb4 *a, const phys_aabb4 *b)
{
    return a->min[0] <= b->max[0] && b->min[0] <= a->max[0] && a->min[1] <= b->max[1] &&
           b->min[1] <= a->max[1] && a->min[2] <= b->max[2] && b->min[2] <= a->max[2];
}
SC_INLINE bool aabb4_contains(const phys_aabb4 *outer, const phys_aabb4 *inner)
{
    return outer->min[0] <= inner->min[0] && outer->min[1] <= inner->min[1] &&
           outer->min[2] <= inner->min[2] && outer->max[0] >= inner->max[0] &&
           outer->max[1] >= inner->max[1] && outer->max[2] >= inner->max[2];
}
#endif

/* Surface-area heuristic cost: half the surface area (the factor 2 cancels in comparisons).
 * Scalar on purpose (same result on both paths). */
SC_INLINE float aabb4_half_area(const phys_aabb4 *a)
{
    float dx = a->max[0] - a->min[0], dy = a->max[1] - a->min[1], dz = a->max[2] - a->min[2];
    return dx * dy + dy * dz + dz * dx;
}
SC_INLINE float aabb_half_area(const sc_aabb *a)
{
    float dx = a->max.x - a->min.x, dy = a->max.y - a->min.y, dz = a->max.z - a->min.z;
    return dx * dy + dy * dz + dz * dx;
}

#endif /* PHYS_MATH_INTERNAL_H */
