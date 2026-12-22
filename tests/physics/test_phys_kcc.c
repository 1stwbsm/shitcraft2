/*
 * test_phys_kcc.c — Kinematic capsule controller: flat-floor sliding without snagging,
 * landing, step-up on a 1-block stair, refusing a 2-block wall, slope limit at ledges,
 * wall sliding, jumping/ceilings, depenetration, and the sc_character_* wrapper.
 *
 * Owner: physics (tests/physics/). Single-threaded (main-thread world access).
 */
#include "shim.h"
#include "sc/sc_core.h"
#include "sc/sc_physics.h"
#include "phys_kcc_internal.h"

#include <math.h>

static const phys_voxel_src LIVE = { NULL };

static void floor_world(void)
{
    shim_world_clear();
    shim_world_fill(-60, 0, -60, 60, 0, 60, SHIM_STONE);   /* top at y = 1, separate blocks */
}

static phys_kcc make_kcc(sc_vec3 feet, float step)
{
    phys_kcc_config cfg;
    phys_kcc_default_config(&cfg);
    cfg.step_height = step;
    phys_kcc k;
    phys_kcc_init(&k, &cfg, feet);
    return k;
}

static void settle(phys_kcc *k, int ticks)
{
    for (int i = 0; i < ticks; ++i) phys_kcc_step(k, &LIVE, v3_zero(), false, SC_TICK_DT);
}

static void test_land_and_rest(void)
{
    floor_world();
    phys_kcc k = make_kcc(v3(0.5f, 6.0f, 0.5f), 1.0f);
    settle(&k, 120);
    CHECK(k.grounded && k.state == SC_CHAR_GROUNDED);
    CHECK_NEAR(k.pos.y, 1.0f + k.cfg.skin, 2e-3f);
    CHECK(k.vel.y == 0.0f);
}

static void test_flat_floor_no_snag(void)
{
    floor_world();
    const sc_vec3 dirs[3] = { { 1, 0, 0 }, { 0.70710678f, 0, 0.70710678f }, { 0.3f, 0, -0.9539392f } };
    for (int di = 0; di < 3; ++di) {
        phys_kcc k = make_kcc(v3(-20.3f, 1.2f, 0.3f), 1.0f);
        settle(&k, 30);
        float speed = 6.0f;
        int not_grounded = 0, short_ticks = 0, steps = 0;
        float y0 = k.pos.y, max_dy = 0.0f;
        for (int i = 0; i < 400; ++i) {
            sc_vec3 before = k.pos;
            phys_kcc_step(&k, &LIVE, v3_scale(dirs[di], speed), false, SC_TICK_DT);
            float moved = sqrtf((k.pos.x - before.x) * (k.pos.x - before.x) + (k.pos.z - before.z) * (k.pos.z - before.z));
            if (moved < speed * SC_TICK_DT * 0.999f) ++short_ticks;
            if (!k.grounded) ++not_grounded;
            if (k.stepped) ++steps;
            max_dy = fmaxf(max_dy, fabsf(k.pos.y - y0));
        }
        printf("  dir %d: travelled to (%.3f, %.4f, %.3f), short ticks=%d, airborne ticks=%d, step-ups=%d, max |dy|=%.2e\n",
               di, (double)k.pos.x, (double)k.pos.y, (double)k.pos.z, short_ticks, not_grounded, steps, (double)max_dy);
        CHECK(short_ticks == 0);
        CHECK(not_grounded == 0);
        CHECK(steps == 0);
        CHECK(max_dy < 1e-4f);
    }
}

static void test_step_up_one_block(void)
{
    floor_world();
    shim_world_fill(5, 1, -60, 60, 1, 60, SHIM_STONE);     /* 1-block stair at x = 5, top y = 2 */
    shim_world_fill(9, 2, -60, 60, 2, 60, SHIM_STONE);     /* another at x = 9, top y = 3 */
    phys_kcc k = make_kcc(v3(2.0f, 1.1f, 0.5f), 1.0f);
    settle(&k, 20);
    int stepped = 0;
    for (int i = 0; i < 180; ++i) {
        phys_kcc_step(&k, &LIVE, v3(4.0f, 0, 0), false, SC_TICK_DT);
        stepped += k.stepped;
    }
    printf("  stairs: feet at (%.3f, %.4f), step-ups=%d, state=%d\n", (double)k.pos.x, (double)k.pos.y, stepped, k.state);
    CHECK(stepped == 2);
    CHECK(k.pos.x > 12.0f);
    CHECK_NEAR(k.pos.y, 3.0f + k.cfg.skin, 2e-3f);
    CHECK(k.grounded);
}

static void test_refuse_two_block_wall(void)
{
    floor_world();
    shim_world_fill(5, 1, -60, 5, 2, 60, SHIM_STONE);      /* 2-block wall */
    phys_kcc k = make_kcc(v3(2.0f, 1.1f, 0.5f), 1.0f);
    settle(&k, 20);
    int stepped = 0;
    for (int i = 0; i < 180; ++i) {
        phys_kcc_step(&k, &LIVE, v3(4.0f, 0, 0), false, SC_TICK_DT);
        stepped += k.stepped;
    }
    printf("  2-block wall: feet at (%.4f, %.4f), step-ups=%d\n", (double)k.pos.x, (double)k.pos.y, stepped);
    CHECK(stepped == 0);
    CHECK(k.pos.x < 5.0f - k.cfg.radius + 1e-3f);
    CHECK(k.pos.x > 5.0f - k.cfg.radius - 0.02f);
    CHECK_NEAR(k.pos.y, 1.0f + k.cfg.skin, 2e-3f);
    /* a low step height refuses even the 1-block stair */
    floor_world();
    shim_world_fill(5, 1, -60, 60, 1, 60, SHIM_STONE);
    k = make_kcc(v3(2.0f, 1.1f, 0.5f), 0.6f);
    settle(&k, 20);
    for (int i = 0; i < 120; ++i) phys_kcc_step(&k, &LIVE, v3(4.0f, 0, 0), false, SC_TICK_DT);
    CHECK(k.pos.x < 5.0f - k.cfg.radius + 1e-3f);
    CHECK_NEAR(k.pos.y, 1.0f + k.cfg.skin, 2e-3f);
}

static void test_wall_slide(void)
{
    floor_world();
    shim_world_fill(5, 1, -60, 5, 3, 60, SHIM_STONE);
    phys_kcc k = make_kcc(v3(4.0f, 1.1f, 0.5f), 1.0f);
    settle(&k, 20);
    sc_vec3 wish = v3_scale(v3_norm(v3(1, 0, 1)), 5.0f);   /* 45 degrees into the wall */
    for (int i = 0; i < 60; ++i) phys_kcc_step(&k, &LIVE, wish, false, SC_TICK_DT);
    printf("  wall slide: feet at (%.4f, %.4f, %.4f)\n", (double)k.pos.x, (double)k.pos.y, (double)k.pos.z);
    CHECK(k.pos.x < 5.0f - k.cfg.radius + 1e-3f);
    CHECK(k.pos.z > 0.5f + 0.95f * 5.0f * 0.70710678f * 0.9f);   /* tangential speed kept */
}

/* Platform: blocks with top y = 2 for x <= 0 (edge at x = 1), lower floor top y = 1. */
static void ledge_world(void)
{
    floor_world();
    shim_world_fill(-60, 1, -60, 0, 1, 60, SHIM_STONE);
}

static void test_slope_limit_at_ledge(void)
{
    ledge_world();
    /* Start resting on the edge: bottom-sphere centre overhangs the edge (x = 1) by f * r. */
    const float r = 0.3f, skin = 0.01f;
    float fr[3] = { 0.3f, 0.8f, 0.8f };
    float limit[3] = { 0.25f * PHYS_PI, 0.25f * PHYS_PI, PHYS_PI / 3.0f };
    for (int c = 0; c < 3; ++c) {
        float off = fr[c] * r;
        float cy = 2.0f + sqrtf((r + skin) * (r + skin) - off * off);
        phys_kcc k = make_kcc(v3(1.0f + off, cy - r, 0.5f), 1.0f);
        { phys_kcc_config cc = k.cfg; cc.max_slope_rad = limit[c]; phys_kcc_set_config(&k, &cc); }
        bool saw_sliding = false, ever_grounded_high = false;
        for (int i = 0; i < 120; ++i) {
            phys_kcc_step(&k, &LIVE, v3_zero(), false, SC_TICK_DT);
            saw_sliding |= k.state == SC_CHAR_SLIDING;
            ever_grounded_high |= k.grounded && k.pos.y > 1.5f;
        }
        printf("  ledge overhang %.1fr, limit %.0f deg: feet (%.4f, %.4f) state=%d saw_sliding=%d\n", (double)fr[c],
               (double)(limit[c] * 180.0f / PHYS_PI), (double)k.pos.x, (double)k.pos.y, k.state, saw_sliding);
        CHECK(k.grounded);
        if (c == 1) {
            /* 0.8 r -> ~53 deg contact normal > 45: slides off and lands on the lower floor */
            CHECK(saw_sliding && !ever_grounded_high);
            CHECK_NEAR(k.pos.y, 1.0f + skin, 2e-3f);
            CHECK(k.pos.x > 1.0f + r - 1e-3f);
        } else {
            /* walkable: stays on the ledge, no drift */
            CHECK(!saw_sliding && k.pos.y > 1.85f);   /* resting on the rim: feet below the top */
            CHECK_NEAR(k.pos.x, 1.0f + off, 1e-4f);
        }
    }
}

static void test_jump_and_ceiling(void)
{
    floor_world();
    phys_kcc k = make_kcc(v3(0.5f, 1.1f, 0.5f), 1.0f);
    settle(&k, 20);
    phys_kcc_step(&k, &LIVE, v3_zero(), true, SC_TICK_DT);
    CHECK(!k.grounded && k.vel.y > 0.0f);
    float apex = k.pos.y;
    int ticks = 0;
    while (!k.grounded && ticks < 300) { phys_kcc_step(&k, &LIVE, v3_zero(), false, SC_TICK_DT); apex = fmaxf(apex, k.pos.y); ++ticks; }
    float expected = 1.0f + k.cfg.jump_speed * k.cfg.jump_speed / (2.0f * k.cfg.gravity);
    printf("  jump apex %.3f (ballistic %.3f), airtime %d ticks\n", (double)apex, (double)expected, ticks);
    CHECK(k.grounded);
    CHECK(fabsf(apex - expected) < 0.15f);
    /* ceiling 2.2 m above the floor: head bumps, vertical velocity is cancelled */
    shim_world_fill(-5, 4, -5, 5, 4, 5, SHIM_STONE);       /* ceiling bottom at y = 4 */
    settle(&k, 10);
    phys_kcc_step(&k, &LIVE, v3_zero(), true, SC_TICK_DT);
    float top = 0.0f;
    for (int i = 0; i < 120; ++i) { phys_kcc_step(&k, &LIVE, v3_zero(), false, SC_TICK_DT); top = fmaxf(top, k.pos.y + k.cfg.height); }
    CHECK(top <= 4.0f + 1e-4f);
    CHECK(k.grounded);
}

static void test_depenetration(void)
{
    floor_world();
    phys_kcc k = make_kcc(v3(0.5f, 1.1f, 0.5f), 1.0f);
    settle(&k, 20);
    shim_world_set(1, 1, 0, SHIM_STONE);   /* block placed overlapping the capsule side (x in [1,2]) */
    k.pos.x = 0.8f;                         /* capsule spans x [0.5, 1.1]: 0.1 m inside */
    settle(&k, 5);
    printf("  depenetrated to x=%.4f\n", (double)k.pos.x);
    CHECK(k.pos.x <= 1.0f - k.cfg.radius + 1e-3f);
    CHECK(k.grounded);
}

static void test_character_api(void)
{
    floor_world();
    sc_character_desc d = { 0.3f, 1.8f, 1.2f, 1.0f, 0.785f, 80.0f, { 0.5f, 3.0f, 0.5f }, 0 };
    sc_character c = sc_character_create(&d);
    CHECK(c != SC_HANDLE_NULL);
    sc_character_input in = { { 1, 0, 0 }, 4.0f, false, false, false, false, false };
    for (int i = 0; i < 120; ++i) sc_character_move(c, &in, SC_TICK_DT);
    sc_vec3 p = sc_character_get_pos(c);
    CHECK(sc_character_get_state(c) == SC_CHAR_GROUNDED);
    CHECK(p.x > 5.0f && fabsf(p.y - 1.01f) < 2e-3f);
    sc_character_add_impulse(c, v3(0, 400.0f, 0));
    sc_character_move(c, &in, SC_TICK_DT);
    CHECK(sc_character_get_state(c) == SC_CHAR_AIRBORNE);
    sc_character_teleport(c, v3(-3, 5, -3));
    CHECK(sc_character_get_pos(c).y == 5.0f);
    sc_character_destroy(c);
    CHECK(sc_character_get_state(c) == SC_CHAR_AIRBORNE);   /* stale handle -> default */
    CHECK(sc_character_get_pos(c).x == 0.0f);
}

int main(void)
{
    test_core_init();
    phys_voxel_refresh_registry();
    RUN(test_land_and_rest);
    RUN(test_flat_floor_no_snag);
    RUN(test_step_up_one_block);
    RUN(test_refuse_two_block_wall);
    RUN(test_wall_slide);
    RUN(test_slope_limit_at_ledge);
    RUN(test_jump_and_ceiling);
    RUN(test_depenetration);
    RUN(test_character_api);
    CHECKF(sc_mem_tag_bytes(SC_MEM_PHYSICS) == 0, "%zu physics bytes live", sc_mem_tag_bytes(SC_MEM_PHYSICS));
    size_t leaked = test_core_shutdown();
    CHECKF(leaked == 0, "%zu bytes leaked", leaked);
    return test_summary("test_phys_kcc");
}
