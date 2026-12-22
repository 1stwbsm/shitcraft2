#include "shim.h"
#include "sc/sc_core.h"
#include "phys_kcc_internal.h"
#include <string.h>
static volatile uint64_t sink;
int main(void)
{
    phys_voxel_refresh_registry();
    sc_rng r; sc_rng_seed(&r, 7, 1);
    shim_world_clear();
    for (int x = -100; x < 100; ++x) for (int z = -100; z < 100; ++z) {
        int h = 60 + (int)(sc_rng_u32(&r) % 2u) + ((x / 6 + z / 6) & 1) * 2;
        shim_world_fill(x, 0, z, x, h, z, SHIM_STONE);
    }
    phys_voxel_src src = { NULL };
    const int D = 2000, F = 60;
    static phys_geom deb[2000];
    for (int i = 0; i < D; ++i) {
        float hs = sc_rng_range(&r, 0.125f, 0.5f);
        int x = (int)sc_rng_range(&r, -80, 80), z = (int)sc_rng_range(&r, -80, 80);
        int top = 61; while (phys_voxel_solid(&src, x, top + 1, z)) ++top;
        deb[i] = phys_geom_make(PHYS_SHAPE_BOX, v3_splat(hs), v3((float)x + sc_rng_range(&r, 0, 1), (float)top + 1.0f + hs * 0.9f, (float)z + sc_rng_range(&r, 0, 1)),
                                quat_axis_angle(v3(sc_rng_range(&r, -1, 1), 1, sc_rng_range(&r, -1, 1)), sc_rng_range(&r, 0, 3)));
    }
    static phys_voxel_contact vc[64];
    uint64_t r0 = shim_world_reads();
    double a = shim_now_ms(); int64_t man = 0;
    for (int f = 0; f < F; ++f) for (int i = 0; i < D; ++i) man += phys_voxel_collide(&src, &deb[i], 0.02f, vc, 64, NULL);
    double t_full = (shim_now_ms() - a) / F;
    double reads_per = (double)(shim_world_reads() - r0) / (F * D);
    /* reads only: same region logic */
    a = shim_now_ms();
    int64_t solid = 0, cand = 0, exposed = 0;
    for (int f = 0; f < F; ++f) for (int i = 0; i < D; ++i) {
        sc_aabb b = phys_geom_aabb(&deb[i]);
        int lx = (int)floorf(b.min.x - 0.02f) - 1, ly = (int)floorf(b.min.y - 0.02f) - 1, lz = (int)floorf(b.min.z - 0.02f) - 1;
        int hx = (int)floorf(b.max.x + 0.02f) + 1, hy = (int)floorf(b.max.y + 0.02f) + 1, hz = (int)floorf(b.max.z + 0.02f) + 1;
        for (int z = lz; z <= hz; ++z) for (int y = ly; y <= hy; ++y) for (int x = lx; x <= hx; ++x) solid += phys_voxel_solid(&src, x, y, z);
        for (int z = lz+1; z < hz; ++z) for (int y = ly+1; y < hy; ++y) for (int x = lx+1; x < hx; ++x) { cand++; if (phys_voxel_face_mask(&src,x,y,z)) exposed++; }
    }
    double t_reads = (shim_now_ms() - a) / F; sink = (uint64_t)solid;
    /* narrowphase only: collide against exposed cells, masks precomputed */
    static struct { phys_geom cell; int deb; } list[64000]; int nl = 0;
    for (int i = 0; i < D; ++i) {
        sc_aabb b = phys_geom_aabb(&deb[i]);
        for (int z = (int)floorf(b.min.z - 0.02f); z <= (int)floorf(b.max.z + 0.02f); ++z)
        for (int y = (int)floorf(b.min.y - 0.02f); y <= (int)floorf(b.max.y + 0.02f); ++y)
        for (int x = (int)floorf(b.min.x - 0.02f); x <= (int)floorf(b.max.x + 0.02f); ++x) {
            uint8_t m = phys_voxel_face_mask(&src, x, y, z); if (!m) continue;
            phys_geom c; c.type = PHYS_SHAPE_BOX; c.face_mask = m; c.u.box.c = v3(x + 0.5f, y + 0.5f, z + 0.5f); c.u.box.R = m3_identity(); c.u.box.h = v3_splat(0.5f);
            list[nl].cell = c; list[nl].deb = i; nl++;
        }
    }
    a = shim_now_ms(); int64_t m2 = 0;
    for (int f = 0; f < F; ++f) for (int k = 0; k < nl; ++k) { phys_manifold m; m2 += phys_collide(&list[k].cell, &deb[list[k].deb], 0.02f, &m) > 0; }
    double t_np = (shim_now_ms() - a) / F;
    printf("full collide %.3f ms/frame, %.1f world reads/box, %.2f manifolds/box\n", t_full, reads_per, (double)man / (F * D));
    printf("reads only (region incl. border) %.3f ms/frame; candidate cells/box %.2f, exposed solid/box %.2f\n", t_reads, (double)cand/(F*D), (double)exposed/(F*D));
    printf("narrowphase only %.3f ms/frame over %d box-cell tests (%.2f per box), %.2f manifolds/box, %.1f ns/test\n", t_np, nl, (double)nl / D, (double)m2/(F*D), t_np*1e6/nl);
    return 0;
}
