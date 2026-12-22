/*
 * phys_kcc_internal.h — Kinematic capsule controller: move-and-slide against the voxel grid.
 *
 * Owner: physics (src/physics/). Private to the physics module; the public face is the
 *   sc_character_* API in sc_physics.h (phys_character.c).
 * Thread-safety: a phys_kcc is owned by one thread at a time. phys_kcc_step only reads the
 *   world through phys_voxel_src (main thread with snap == NULL, any thread with a snapshot).
 *
 * Algorithm (prototype; the full controller — crouch/sprint/mantle/swim/ladders — follows):
 *   1. Velocity: horizontal from the wish velocity (instant for now), gravity when airborne.
 *   2. Depenetrate (push out of blocks placed into the capsule) from voxel contacts.
 *   3. Move-and-slide: up to 4 sweeps; after each hit move to TOI minus a skin, clip the
 *      remaining motion against all hit planes (two planes -> slide along the crease, three ->
 *      stop). Quake-style "clip velocity" (id Software; Fauerby 2003 "Improved Collision
 *      detection and Response"). When grounded, steep surfaces act as vertical walls, so the
 *      capsule cannot climb them.
 *   4. Step-up: if grounded and the plain slide was blocked horizontally, retry as
 *      up (step_height) -> slide -> down, and keep it if it lands on walkable ground and got
 *      further. A wall taller than step_height gains nothing and is refused.
 *   5. Ground probe: sweep down by the snap distance; walkable normal (n.y >= cos(max_slope))
 *      -> GROUNDED and snap to the ground; steeper -> SLIDING (gravity slides it off);
 *      Step-up only lands when the forward probe (>= radius) reaches walkable ground, so a
 *      step snaps up to ~radius forward in one tick (smooth it in the camera).
 *      nothing -> AIRBORNE.
 */
#ifndef PHYS_KCC_INTERNAL_H
#define PHYS_KCC_INTERNAL_H

#include "phys_voxel_internal.h"

typedef struct phys_kcc_config {
    float radius;          /* m */
    float height;          /* total capsule height, feet to head, m (>= 2 * radius) */
    float step_height;     /* max step-up, m (0.5 .. 1.0 block typical) */
    float max_slope_rad;   /* steepest walkable surface */
    float skin;            /* separation kept from surfaces, m */
    float gravity;         /* m/s^2, positive down */
    float ground_snap;     /* max snap-down distance while grounded (walk down steps), m */
    float jump_speed;      /* m/s */
    float terminal_speed;  /* m/s */
} phys_kcc_config;

typedef struct phys_kcc {
    phys_kcc_config cfg;
    sc_vec3 pos;           /* feet (bottom of the capsule) */
    sc_vec3 vel;
    sc_vec3 ground_normal;
    uint8_t state;         /* sc_char_state */
    bool    grounded;
    bool    stepped;       /* last step used the step-up path (debug/tests) */
    uint8_t pad;
    int32_t ground_cell[3];
    float   cos_max_slope;  /* cached cosf(cfg.max_slope_rad); set via phys_kcc_set_config */
    int32_t hit_count;      /* surfaces hit by the last move (walls, floors, ceilings) */
    sc_vec3 hit_normals[4];
} phys_kcc;

void phys_kcc_default_config(phys_kcc_config *cfg);
void phys_kcc_init(phys_kcc *k, const phys_kcc_config *cfg, sc_vec3 feet);
/* Change the configuration (keeps position/velocity). Always use this rather than writing
 * k->cfg directly so derived values (cos of the slope limit) stay in sync. */
void phys_kcc_set_config(phys_kcc *k, const phys_kcc_config *cfg);
/* wish_vel: desired horizontal velocity (m/s, y ignored). */
void phys_kcc_step(phys_kcc *k, const phys_voxel_src *src, sc_vec3 wish_vel, bool jump, float dt);

/* Ground check without moving (call after spawn/teleport; phys_kcc_step also does it). */
void phys_kcc_probe_ground(phys_kcc *k, const phys_voxel_src *src);

/* Helpers exposed for tests: capsule segment for a feet position. */
void phys_kcc_segment(const phys_kcc_config *cfg, sc_vec3 feet, sc_vec3 *a, sc_vec3 *b);

#endif /* PHYS_KCC_INTERNAL_H */
