/* review repros for M5a physics */
#include "shim.h"
#include "sc/sc_core.h"
#include "phys_tree_internal.h"
#include "phys_kcc_internal.h"
#include <string.h>
#include <math.h>

static int box_pen(const sc_aabb *b, float tol) {
    /* returns number of solid cells the box overlaps by > tol on every axis */
    int cnt = 0;
    for (int z = (int)floorf(b->min.z); z <= (int)floorf(b->max.z); ++z)
    for (int y = (int)floorf(b->min.y); y <= (int)floorf(b->max.y); ++y)
    for (int x = (int)floorf(b->min.x); x <= (int)floorf(b->max.x); ++x) {
        if (y < 0 || sc_world_get_block(x,y,z) != SHIM_STONE) continue;
        float ox = fminf(b->max.x, x+1) - fmaxf(b->min.x, x);
        float oy = fminf(b->max.y, y+1) - fmaxf(b->min.y, y);
        float oz = fminf(b->max.z, z+1) - fmaxf(b->min.z, z);
        if (ox > tol && oy > tol && oz > tol) cnt++;
    }
    return cnt;
}

static void corner_graze(void)
{
    shim_world_clear();
    shim_world_set(0, 0, 0, SHIM_STONE);
    phys_voxel_src src = { NULL };
    /* 0.5 m box, bottom at y=1.5, moving (+1,-1): its x-overlap with the block when the bottom
     * reaches y=1 is 5e-5 m (< touch tol), so the cell is rejected as "touching" for the
     * whole sweep although the box ends 0.5 m deep inside it. */
    float x0 = -1.0f + 5e-5f;
    sc_aabb b = aabb_make(v3(x0, 1.5f, 0.25f), v3(x0 + 0.5f, 2.0f, 0.75f));
    sc_vec3 d = v3(1.0f, -1.0f, 0.0f);
    phys_sweep_hit h = phys_voxel_sweep_aabb(&src, &b, d);
    sc_aabb e = aabb_make(v3_add(b.min, v3_scale(d, h.t)), v3_add(b.max, v3_scale(d, h.t)));
    printf("corner_graze: hit=%d t=%.4f start_solid=%d end box y=[%.3f,%.3f] x=[%.4f,%.4f] pen_cells=%d\n",
           h.hit, (double)h.t, h.start_solid, (double)e.min.y, (double)e.max.y, (double)e.min.x, (double)e.max.x, box_pen(&e, 1e-3f));
    /* The next sweep from inside: deep overlap is ignored -> falls straight through */
    phys_sweep_hit h2 = phys_voxel_sweep_aabb(&src, &e, v3(0, -2, 0));
    printf("  follow-up sweep down 2 m: hit=%d start_solid=%d\n", h2.hit, h2.start_solid);
}

static uint32_t rs = 12345;
static float frand(float lo, float hi) { rs = rs * 1664525u + 1013904223u; return lo + (hi - lo) * (float)(rs >> 8) / 16777216.0f; }

static void fuzz_aabb(void)
{
    shim_world_clear();
    for (int x = -20; x < 20; ++x) for (int z = -20; z < 20; ++z) {
        int h = 2 + ((x * 7 + z * 13) & 3);
        shim_world_fill(x, 0, z, x, h, z, SHIM_STONE);
    }
    for (int i = 0; i < 40; ++i) shim_world_set((int)frand(-15,15), 7 + (int)frand(0,4), (int)frand(-15,15), SHIM_STONE);
    phys_voxel_src src = { NULL };
    int tunnels = 0, n = 0, cap_tunnels = 0;
    for (int i = 0; i < 400000; ++i) {
        sc_vec3 c = v3(frand(-12,12), frand(7,14), frand(-12,12));
        float hs = frand(0.1f, 0.6f);
        sc_aabb b = aabb_make(v3_sub(c, v3_splat(hs)), v3_add(c, v3_splat(hs)));
        if (box_pen(&b, 0.0f)) continue;
        /* snap start near integer boundaries sometimes to provoke grazes */
        if (i & 1) { float fx = roundf(b.max.x) - b.max.x; b.min.x += fx - 2e-5f*frand(0,4); b.max.x += fx - 2e-5f*frand(0,4); b.max.x = b.min.x + 2*hs; if (box_pen(&b, 0.0f)) continue; }
        sc_vec3 d = v3(frand(-3,3), frand(-6,1), frand(-3,3));
        if (i & 2) d.z = 0;
        phys_sweep_hit h = phys_voxel_sweep_aabb(&src, &b, d);
        sc_aabb e = aabb_make(v3_add(b.min, v3_scale(d, h.t)), v3_add(b.max, v3_scale(d, h.t)));
        ++n;
        if (box_pen(&e, 2e-3f)) { if (tunnels < 3) printf("  aabb tunnel #%d: min=(%.6f,%.6f,%.6f) hs=%.4f d=(%.4f,%.4f,%.4f) hit=%d t=%.4f\n", tunnels, (double)b.min.x,(double)b.min.y,(double)b.min.z,(double)hs,(double)d.x,(double)d.y,(double)d.z,h.hit,(double)h.t); ++tunnels; }
        /* capsule as sphere: check end centre distance to solid cells */
        sc_vec3 sc0 = c; float r = hs;
        phys_sweep_hit hc = phys_voxel_sweep_sphere(&src, sc0, r, d);
        sc_vec3 ec = v3_madd(sc0, d, hc.t);
        for (int z = (int)floorf(ec.z - r); z <= (int)floorf(ec.z + r); ++z)
        for (int y = (int)floorf(ec.y - r); y <= (int)floorf(ec.y + r); ++y)
        for (int x = (int)floorf(ec.x - r); x <= (int)floorf(ec.x + r); ++x) {
            if (y < 0 || sc_world_get_block(x,y,z) != SHIM_STONE) continue;
            float qx = fminf(fmaxf(ec.x, x), x+1), qy = fminf(fmaxf(ec.y, y), y+1), qz = fminf(fmaxf(ec.z, z), z+1);
            float dd = sqrtf((ec.x-qx)*(ec.x-qx)+(ec.y-qy)*(ec.y-qy)+(ec.z-qz)*(ec.z-qz));
            if (dd < r - 3e-3f) { ++cap_tunnels; goto next; }
        }
        next:;
    }
    printf("fuzz: %d aabb sweeps, %d ended >2mm inside a solid cell; sphere tunnels %d\n", n, tunnels, cap_tunnels);
}

static void nan_huge(void)
{
    shim_world_clear();
    phys_voxel_src src = { NULL };
    float big = 3e9f;
    sc_aabb b = aabb_make(v3(big, 10, 0), v3(big + 0.5f, 10.5f, 0.5f));
    printf("huge coords: sweeping at x=3e9...\n"); fflush(stdout);
    phys_sweep_hit h = phys_voxel_sweep_aabb(&src, &b, v3(1, 0, 0));
    printf("  hit=%d\n", h.hit);
}

static void nan_sweep(void)
{
    shim_world_clear();
    phys_voxel_src src = { NULL };
    sc_aabb b = aabb_make(v3(0, 10, 0), v3(0.5f, 10.5f, 0.5f));
    printf("NaN disp sweep...\n"); fflush(stdout);
    phys_sweep_hit h = phys_voxel_sweep_aabb(&src, &b, v3(0, 0, NAN));
    printf("  hit=%d\n", h.hit);
}

static bool cnt_cb(int32_t p, uint32_t u, void *c) { (void)p; (void)u; ++*(int *)c; return true; }
static void tree_nan(void)
{
    phys_tree t; phys_tree_init(&t, 64, PHYS_TREE_MARGIN);
    for (int i = 0; i < 32; ++i) { sc_aabb b = aabb_make(v3((float)i, 0, 0), v3((float)i + 0.5f, 0.5f, 0.5f)); phys_tree_insert(&t, &b, (uint32_t)i); }
    phys_tree_update_pairs(&t);
    sc_aabb q = aabb_make(v3(-100,-100,-100), v3(100,100,100));
    int c0 = 0; phys_tree_query_aabb(&t, &q, cnt_cb, &c0);
    sc_aabb nb = aabb_make(v3(NAN, 0, 0), v3(NAN, 0.5f, 0.5f));
    phys_tree_insert(&t, &nb, 99);
    int c1 = 0; phys_tree_query_aabb(&t, &q, cnt_cb, &c1);
    const char *why; int v = phys_tree_validate(&t, &why);
    printf("tree NaN: query hits before=%d after one NaN insert=%d (validate=%d %s)\n", c0, c1, v, why);
    phys_tree_destroy(&t);
}

int main(int argc, char **argv)
{
    phys_voxel_refresh_registry();
    const char *w = argc > 1 ? argv[1] : "all";
    if (!strcmp(w, "all") || !strcmp(w, "graze")) corner_graze();
    if (!strcmp(w, "all") || !strcmp(w, "fuzz")) fuzz_aabb();
    if (!strcmp(w, "all") || !strcmp(w, "tree")) tree_nan();
    if (!strcmp(w, "huge")) nan_huge();
    if (!strcmp(w, "nan")) nan_sweep();
    return 0;
}
