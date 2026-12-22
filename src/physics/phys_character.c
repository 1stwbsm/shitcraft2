/*
 * phys_character.c — sc_character_* (sc_physics.h) on top of the kinematic capsule prototype.
 *
 * Owner: physics (src/physics/).
 * Thread-safety: main thread only (as the contract states). Characters live in a fixed static
 *   table (PHYS_MAX_CHARACTERS) with generational handles; no allocation.
 * Status: M5a prototype. Implemented: walk, jump, gravity, step-up, slope limit, ground snap,
 *   knockback impulses (decaying), teleport. Ignored for now: crouch, sprint, swim, fly, climb,
 *   mantle (later task). Uses the live world (sc_world_get_block), i.e. SC_PHASE_PHYSICS on main.
 */
#include "phys_kcc_internal.h"
#include "sc/sc_physics.h"

#include <string.h>

#define PHYS_MAX_CHARACTERS 256
#define KNOCKBACK_DAMP_GROUND 10.0f   /* 1/s */
#define KNOCKBACK_DAMP_AIR    0.5f

typedef struct phys_character {
    phys_kcc  kcc;
    sc_vec3   knock;        /* external horizontal velocity from impulses */
    float     inv_mass;
    sc_entity owner;
    uint16_t  gen;
    bool      used;
} phys_character;

static phys_character g_chars[PHYS_MAX_CHARACTERS];

static phys_character *char_get(sc_character c)
{
    if (c == SC_HANDLE_NULL) return NULL;
    uint32_t idx = SC_HANDLE_INDEX(c) - 1u;
    if (idx >= PHYS_MAX_CHARACTERS) return NULL;
    phys_character *ch = &g_chars[idx];
    if (!ch->used || ch->gen != SC_HANDLE_GEN(c)) return NULL;
    return ch;
}

sc_character sc_character_create(const sc_character_desc *desc)
{
    for (uint32_t i = 0; i < PHYS_MAX_CHARACTERS; ++i) {
        phys_character *ch = &g_chars[i];
        if (ch->used) continue;
        uint16_t gen = (uint16_t)((ch->gen + 1u) & 0xFFFu);
        if (gen == 0) gen = 1;
        memset(ch, 0, sizeof(*ch));
        ch->gen = gen;
        ch->used = true;
        phys_kcc_config cfg;
        phys_kcc_default_config(&cfg);
        if (desc->radius > 0.0f) cfg.radius = desc->radius;
        if (desc->height > 0.0f) cfg.height = desc->height;
        if (desc->step_height > 0.0f) cfg.step_height = desc->step_height;
        if (desc->max_slope_rad > 0.0f) cfg.max_slope_rad = desc->max_slope_rad;
        phys_kcc_init(&ch->kcc, &cfg, desc->pos);
        ch->inv_mass = desc->mass > 0.0f ? 1.0f / desc->mass : 1.0f / 80.0f;
        ch->owner = desc->owner;
        return ((uint32_t)gen << 20) | (i + 1u);
    }
    return SC_HANDLE_NULL;
}

void sc_character_destroy(sc_character c)
{
    phys_character *ch = char_get(c);
    if (ch) ch->used = false;
}

void sc_character_move(sc_character c, const sc_character_input *in, float dt)
{
    phys_character *ch = char_get(c);
    if (!ch) return;
    sc_vec3 wish = v3_scale(v3(in->wish_dir.x, 0.0f, in->wish_dir.z), in->wish_speed);
    float damp = ch->kcc.grounded ? KNOCKBACK_DAMP_GROUND : KNOCKBACK_DAMP_AIR;
    ch->knock = v3_scale(ch->knock, phys_maxf(0.0f, 1.0f - damp * dt));
    phys_voxel_src src = { NULL };
    phys_kcc_step(&ch->kcc, &src, v3_add(wish, ch->knock), in->jump, dt);
    /* Knockback must not keep pushing into a wall it hit (it would re-apply every tick):
     * remove the component going into each surface touched by this move. */
    for (int32_t i = 0; i < ch->kcc.hit_count; ++i) {
        sc_vec3 n = ch->kcc.hit_normals[i];
        float dn = ch->knock.x * n.x + ch->knock.z * n.z;
        if (dn < 0.0f) { ch->knock.x -= n.x * dn; ch->knock.z -= n.z * dn; }
    }
}

sc_vec3 sc_character_get_pos(sc_character c)
{
    phys_character *ch = char_get(c);
    return ch ? ch->kcc.pos : v3_zero();
}

sc_vec3 sc_character_get_velocity(sc_character c)
{
    phys_character *ch = char_get(c);
    return ch ? ch->kcc.vel : v3_zero();
}

sc_char_state sc_character_get_state(sc_character c)
{
    phys_character *ch = char_get(c);
    return ch ? (sc_char_state)ch->kcc.state : SC_CHAR_AIRBORNE;
}

void sc_character_add_impulse(sc_character c, sc_vec3 impulse)
{
    phys_character *ch = char_get(c);
    if (!ch) return;
    sc_vec3 dv = v3_scale(impulse, ch->inv_mass);
    ch->knock.x += dv.x;
    ch->knock.z += dv.z;
    if (dv.y != 0.0f) {
        ch->kcc.vel.y += dv.y;
        if (dv.y > 0.0f) { ch->kcc.grounded = false; ch->kcc.state = SC_CHAR_AIRBORNE; }
    }
}

void sc_character_teleport(sc_character c, sc_vec3 pos)
{
    phys_character *ch = char_get(c);
    if (!ch) return;
    ch->kcc.pos = pos;
    ch->kcc.vel = v3_zero();
    ch->knock = v3_zero();
    ch->kcc.grounded = false;
    ch->kcc.state = SC_CHAR_AIRBORNE;
}
