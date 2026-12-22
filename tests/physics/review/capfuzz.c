#include "shim.h"
#include "phys_kcc_internal.h"
#include <math.h>
static uint32_t rs = 777;
static float fr(float lo, float hi) { rs = rs * 1664525u + 1013904223u; return lo + (hi - lo) * (float)(rs >> 8) / 16777216.0f; }
static float seg_world_dist(sc_vec3 a, sc_vec3 b, float r)
{
    float best = 1e9f;
    sc_vec3 mn = v3_sub(v3_min(a,b), v3_splat(r + 0.01f)), mx = v3_add(v3_max(a,b), v3_splat(r + 0.01f));
    for (int z = (int)floorf(mn.z); z <= (int)floorf(mx.z); ++z)
    for (int y = (int)floorf(mn.y); y <= (int)floorf(mx.y); ++y)
    for (int x = (int)floorf(mn.x); x <= (int)floorf(mx.x); ++x) {
        if (y < 0 || sc_world_get_block(x,y,z) != SHIM_STONE) continue;
        sc_vec3 c = v3(x + 0.5f, y + 0.5f, z + 0.5f);
        float d2 = phys_seg_aabb_closest(v3_sub(a,c), v3_sub(b,c), v3_splat(0.5f), NULL, NULL, NULL);
        float d = sqrtf(d2); if (d < best) best = d;
    }
    return best;
}
int main(void)
{
    phys_voxel_refresh_registry();
    shim_world_clear();
    for (int x = -20; x < 20; ++x) for (int z = -20; z < 20; ++z) shim_world_fill(x, 0, z, x, 2 + ((x * 7 + z * 13) & 3), z, SHIM_STONE);
    for (int i = 0; i < 60; ++i) shim_world_set((int)fr(-15,15), 7 + (int)fr(0,4), (int)fr(-15,15), SHIM_STONE);
    phys_voxel_src src = { NULL };
    int n = 0, bad = 0, early = 0;
    for (int i = 0; i < 300000; ++i) {
        sc_vec3 a = v3(fr(-12,12), fr(7,14), fr(-12,12));
        sc_vec3 b = v3_add(a, v3(fr(-1,1), fr(-1,1), fr(-1,1)));
        if (i & 1) { a.x = roundf(a.x) + fr(-1e-4f, 1e-4f); b.x = a.x; }
        float r = fr(0.05f, 0.5f);
        if (seg_world_dist(a, b, r) <= r) continue;
        sc_vec3 d = v3(fr(-4,4), fr(-8,1), fr(-4,4));
        if (i & 2) d.x = 0;
        phys_sweep_hit h = phys_voxel_sweep_capsule(&src, a, b, r, d);
        ++n;
        float de = seg_world_dist(v3_madd(a, d, h.t), v3_madd(b, d, h.t), r);
        if (de < r - 2e-3f) { if (bad < 3) printf("  capsule penetrates %.4f at end (hit=%d t=%.3f)\n", (double)(r - de), h.hit, (double)h.t); ++bad; }
        if (h.hit && de > r + 1e-3f) { if (early < 4) printf("  early: r=%.3f de=%.4f t=%.4f n=(%.2f,%.2f,%.2f) cell=(%d,%d,%d) start_solid=%d |d|=%.2f\n", (double)r, (double)de, (double)h.t, (double)h.normal.x,(double)h.normal.y,(double)h.normal.z, h.cell.x,h.cell.y,h.cell.z, h.start_solid, (double)v3_len(d)); ++early; }
    }
    printf("capsule fuzz: %d sweeps, %d end >2mm inside, %d stopped >1mm early\n", n, bad, early);
    return 0;
}
