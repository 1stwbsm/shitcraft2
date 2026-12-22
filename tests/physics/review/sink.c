/*
 * sink.c — Repro for review finding R5 (M5b backlog, not fixed in M5a). Recreated by physics
 *   from the reviewer's description after the original scratchpad copy was lost.
 *
 * A box slightly embedded (< PHYS_VOXEL_PEN_TOL) in a floor and swept down fast: the start
 * overlap depth is measured on the latest-entering axis rather than the minimum spatial
 * overlap, so at high speed the start-overlapping floor cell can be skipped and the box sinks.
 * Prints, per speed, where the box ends relative to the floor top (y = 1).
 *
 * STATUS: this reconstruction does NOT reproduce R5 yet: 0 sunk in the fixed cases and 0 in 400k
 * random embedded sweeps up to 1200 m/s on a floor with holes. The reviewer's original geometry
 * was lost with the scratchpad. In M5b, adapt it (the trigger is an axis whose overlap/|d| ratio
 * makes it the latest-entering one while its spatial overlap exceeds PHYS_VOXEL_PEN_TOL), then
 * move it into test_phys_voxel.c together with the min-spatial-overlap depth fix.
 */
#include "shim.h"
#include "phys_voxel_internal.h"

#include <math.h>
#include <stdio.h>

int main(void)
{
    test_core_init();
    phys_voxel_refresh_registry();
    shim_world_clear();
    shim_world_fill(-20, 0, -20, 20, 0, 20, SHIM_STONE);     /* one-block floor, top at y=1 */
    const phys_voxel_src live = { NULL };
    const float embeds[] = { 0.0f, 5e-4f, 1.5e-3f };
    const float speeds[] = { 10.0f, 60.0f, 150.0f, 300.0f, 600.0f, 1200.0f };
    int sunk = 0;
    for (size_t e = 0; e < sizeof(embeds) / sizeof(embeds[0]); ++e) {
        for (size_t s = 0; s < sizeof(speeds) / sizeof(speeds[0]); ++s) {
            float y0 = 1.0f - embeds[e];
            sc_aabb b = aabb_make(v3(0.25f, y0, 0.25f), v3(0.75f, y0 + 0.5f, 0.75f));
            sc_vec3 d = v3(0.3f * speeds[s] / 60.0f, -speeds[s] / 60.0f, 0.0f);
            phys_sweep_hit h = phys_voxel_sweep_aabb(&live, &b, d);
            float end_y = b.min.y + d.y * h.t;
            bool bad = end_y < 1.0f - 2e-3f;
            sunk += bad;
            printf("embed %.4f m speed %6.0f m/s: hit=%d t=%.4f start_solid=%d end bottom y=%.4f%s\n",
                   (double)embeds[e], (double)speeds[s], h.hit, (double)h.t, h.start_solid, (double)end_y,
                   bad ? "  <-- SUNK" : "");
        }
    }
    printf("sink repro (flat floor, fixed cases): %d sunk\n", sunk);

    /* Search: boxes embedded 0..1.9 mm in a floor with holes, at random offsets and
     * velocities up to 1200 m/s; report the first few that end >2 mm below the floor top. */
    for (int x = -20; x <= 20; x += 3) shim_world_fill(x, 0, -20, x, 0, 20, SHIM_AIR);
    uint32_t seed = 99;
    int found = 0, tried = 0;
    for (int i = 0; i < 400000 && found < 5; ++i) {
        seed = seed * 1664525u + 1013904223u; float rx = (float)(seed >> 8) / 16777216.0f;
        seed = seed * 1664525u + 1013904223u; float rz = (float)(seed >> 8) / 16777216.0f;
        seed = seed * 1664525u + 1013904223u; float re = (float)(seed >> 8) / 16777216.0f;
        seed = seed * 1664525u + 1013904223u; float rv = (float)(seed >> 8) / 16777216.0f;
        seed = seed * 1664525u + 1013904223u; float rh = (float)(seed >> 8) / 16777216.0f;
        float hs = 0.1f + 0.4f * rz;
        float x0 = -10.0f + 20.0f * rx, z0 = -5.0f + 10.0f * rz;
        float y0 = 1.0f - 1.9e-3f * re;
        sc_aabb b = aabb_make(v3(x0, y0, z0), v3(x0 + 2 * hs, y0 + 2 * hs, z0 + 2 * hs));
        float v = 1200.0f * rv;
        sc_vec3 d = v3((rh - 0.5f) * v / 60.0f, -v / 60.0f, (rx - 0.5f) * 0.2f * v / 60.0f);
        phys_sweep_hit h = phys_voxel_sweep_aabb(&live, &b, d);
        sc_aabb e = aabb_make(v3_add(b.min, v3_scale(d, h.t)), v3_add(b.max, v3_scale(d, h.t)));
        ++tried;
        /* sunk: ends >2 mm below the floor top while still overlapping a solid floor cell */
        bool over_floor = false;
        for (int cx = (int)floorf(e.min.x); cx <= (int)floorf(e.max.x); ++cx)
            for (int cz = (int)floorf(e.min.z); cz <= (int)floorf(e.max.z); ++cz)
                if (sc_world_get_block(cx, 0, cz) == SHIM_STONE &&
                    fminf(e.max.x, (float)cx + 1) - fmaxf(e.min.x, (float)cx) > 2e-3f &&
                    fminf(e.max.z, (float)cz + 1) - fmaxf(e.min.z, (float)cz) > 2e-3f) over_floor = true;
        if (over_floor && e.min.y < 1.0f - 2e-3f && e.max.y > 2e-3f) {   /* 3D overlap with a floor cell */
            ++found;
            printf("  SUNK: min=(%.6f,%.6f,%.6f) hs=%.3f d=(%.3f,%.3f,%.3f) (%.0f m/s) t=%.5f start_solid=%d end y=%.4f\n",
                   (double)b.min.x, (double)b.min.y, (double)b.min.z, (double)hs, (double)d.x, (double)d.y,
                   (double)d.z, (double)v, (double)h.t, h.start_solid, (double)e.min.y);
        }
    }
    printf("sink search: %d sweeps, %d sunk (first 5 shown)\n", tried, found);
    (void)test_core_shutdown();
    return 0;
}
