#include "shim.h"
#include "sc/sc_core.h"
#include "phys_narrow_internal.h"
#include <math.h>
static uint32_t rs = 99;
static float fr(float lo, float hi) { rs = rs * 1664525u + 1013904223u; return lo + (hi - lo) * (float)(rs >> 8) / 16777216.0f; }
static int bad(const phys_manifold *m, int n) {
    if (!n) return 0;
    float l = sqrtf(v3_len2(m->normal));
    if (!(fabsf(l - 1.0f) < 1e-3f)) return 1;
    for (int i = 0; i < n; ++i) if (!isfinite(m->pts[i].depth) || !isfinite(m->pts[i].point.x) || !isfinite(m->pts[i].point.y)|| !isfinite(m->pts[i].point.z)) return 2;
    return 0;
}
int main(void)
{
    int fails = 0, total = 0, signerr = 0;
    for (int i = 0; i < 2000000; ++i) {
        uint8_t ta = (uint8_t)(rs % 3u); fr(0,1); uint8_t tb = (uint8_t)(rs % 3u); fr(0,1);
        int mode = i % 6;
        sc_quat qa = quat_norm(quat(fr(-1,1), fr(-1,1), fr(-1,1), fr(-1,1)));
        sc_quat qb = mode == 0 ? qa : quat_norm(quat(fr(-1,1), fr(-1,1), fr(-1,1), fr(-1,1)));
        if (mode == 1) { qa = quat_identity(); qb = quat_axis_angle(v3(0,1,0), fr(-1e-4f, 1e-4f)); }
        sc_vec3 sa = v3(fr(0.01f,0.6f), mode == 2 ? 0.0f : fr(0.0f,0.6f), fr(0.01f,0.6f));
        sc_vec3 sb = v3(fr(0.01f,0.6f), mode == 2 ? 0.0f : fr(0.0f,0.6f), fr(0.01f,0.6f));
        sc_vec3 pb = mode == 0 ? v3_zero() : (mode == 3 ? v3(fr(-1e-6f,1e-6f), fr(-1e-6f,1e-6f), 0) : v3(fr(-1,1), fr(-1,1), fr(-1,1)));
        phys_geom a = phys_geom_make(ta, sa, v3_zero(), qa), b = phys_geom_make(tb, sb, pb, qb);
        phys_manifold m, m2;
        int n = phys_collide(&a, &b, 0.02f, &m);
        int n2 = phys_collide(&b, &a, 0.02f, &m2);
        ++total;
        int e = bad(&m, n) | bad(&m2, n2);
        if (e) { if (fails < 5) printf("bad (%d) types %d,%d mode %d n=%d\n", e, ta, tb, mode, n); ++fails; }
        /* swap convention: normals should be roughly opposite for swapped pairs */
        if (n && n2 && mode >= 4 && v3_dot(m.normal, m2.normal) > 0.0f) { if (signerr < 1) { FILE *f = fopen("case.bin","wb"); fwrite(&a,sizeof a,1,f); fwrite(&b,sizeof b,1,f); fclose(f); } if (signerr < 8) printf("swap normal not flipped: types %d,%d dot=%.3f depth %.3f/%.3f offset.n %.4f/%.4f\n", ta, tb, (double)v3_dot(m.normal, m2.normal), (double)m.pts[0].depth, (double)m2.pts[0].depth, (double)v3_dot(pb, m.normal), (double)-v3_dot(pb, m2.normal)); ++signerr; }
        /* direction check: moving B along +n should not reduce separation: centre delta */
        (void)pb;
    }
    printf("degenerate fuzz: %d pairs, %d with NaN/non-unit, %d swap sign errors\n", total, fails, signerr);
    return 0;
}
