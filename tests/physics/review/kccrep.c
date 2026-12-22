#include "shim.h"
#include "sc/sc_core.h"
#include "phys_kcc_internal.h"
#include "sc/sc_physics.h"
#include <math.h>
int main(void)
{
    phys_voxel_refresh_registry();
    phys_voxel_src src = { NULL };
    phys_kcc_config cfg; phys_kcc_default_config(&cfg);
    for (int ang = 0; ang <= 85; ang += 5) {
        shim_world_clear();
        shim_world_fill(-40, 0, -40, 40, 9, 40, SHIM_STONE);
        shim_world_fill(5, 10, -40, 40, 10, 40, SHIM_STONE);  /* one-block step at x=5 */
        phys_kcc k; phys_kcc_init(&k, &cfg, v3(2.5f, 10.0f, 0.5f));
        float a = (float)ang * 3.14159265f / 180.0f;
        sc_vec3 w = v3(cosf(a) * 4.3f, 0, sinf(a) * 4.3f);
        int climbed = -1, airborne = 0; float maxy = 0;
        for (int i = 0; i < 180; ++i) {
            phys_kcc_step(&k, &src, w, false, SC_TICK_DT);
            if (k.state != SC_CHAR_GROUNDED) airborne++;
            if (k.pos.y > 10.9f && climbed < 0) climbed = i;
            if (k.pos.y > maxy) maxy = k.pos.y;
        }
        printf("angle %2d deg: climbed at tick %d, final pos (%.2f, %.3f, %.2f) non-grounded ticks %d\n", ang, climbed, (double)k.pos.x, (double)k.pos.y, (double)k.pos.z, airborne);
    }
    /* standing on an outer corner of a pillar, ground probe on edges */
    shim_world_clear();
    shim_world_fill(0, 0, 0, 0, 9, 0, SHIM_STONE);
    for (int i = 0; i < 9; ++i) {
        float off = 0.05f * (float)i;
        phys_kcc k; phys_kcc_init(&k, &cfg, v3(1.0f + off, 10.2f, 1.0f + off));
        for (int t = 0; t < 30; ++t) phys_kcc_step(&k, &src, v3_zero(), false, SC_TICK_DT);
        printf("corner overhang %.2f/%.2f: state %d pos (%.3f,%.3f,%.3f) n=(%.2f,%.2f,%.2f)\n", (double)off, (double)off, k.state, (double)k.pos.x, (double)k.pos.y, (double)k.pos.z, (double)k.ground_normal.x, (double)k.ground_normal.y, (double)k.ground_normal.z);
    }
    return 0;
}
