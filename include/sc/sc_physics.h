/*
 * sc_physics.h — Rigid bodies, voxel collision, debris, character controller, queries.
 *
 * Owner: Lead (contract) / physics (src/physics/, except ragdoll*).
 * Solver: sequential impulses (or XPBD) at SC_TICK_HZ with sub-steps; islands solved as jobs.
 * Thread-safety: all functions main thread except queries (raycast/sweep/overlap), which are
 * safe from jobs during phases other than SC_PHASE_PHYSICS.
 */
#ifndef SC_PHYSICS_H
#define SC_PHYSICS_H

#include "sc_types.h"
#include "sc_ecs.h"
#include "sc_world.h"

#define SC_PHYSICS_API_VERSION 2

typedef sc_handle sc_body;

typedef enum sc_body_type { SC_BODY_STATIC = 0, SC_BODY_KINEMATIC, SC_BODY_DYNAMIC } sc_body_type;

typedef enum sc_collision_layer {
    SC_LAYER_WORLD    = 1 << 0,
    SC_LAYER_DEBRIS   = 1 << 1,
    SC_LAYER_RAGDOLL  = 1 << 2,
    SC_LAYER_CHARACTER= 1 << 3,
    SC_LAYER_PROP     = 1 << 4,   /* shell casings, items */
    SC_LAYER_PROJECTILE = 1 << 5,
    SC_LAYER_TRIGGER  = 1 << 6,
    SC_LAYER_ALL      = 0x7FFFFFFF
} sc_collision_layer;

typedef struct sc_shape_desc {
    uint8_t type;          /* sc_shape_type from sc_rig.h: 0 sphere, 1 capsule, 2 box */
    uint8_t pad[3];
    sc_vec3 size;          /* sphere x=r; capsule x=r,y=half-height (along local Y); box half extents */
    sc_xform offset;
} sc_shape_desc;

typedef struct sc_body_desc {
    sc_body_type  type;
    sc_shape_desc shape;
    sc_xform      xf;
    sc_vec3       linear_velocity, angular_velocity;
    float         mass;               /* kg; ignored for static */
    float         friction, restitution, linear_damping, angular_damping;
    float         buoyancy;           /* density ratio vs water (1 = neutral) */
    uint32_t      layer, collide_mask;
    sc_entity     owner;
    sc_material_class material;       /* impact sounds / sparks */
    bool          ccd;                /* continuous collision for fast bodies */
} sc_body_desc;

bool    sc_physics_init(void);
void    sc_physics_shutdown(void);
void    sc_physics_step(float dt);    /* SC_PHASE_PHYSICS */

sc_body sc_body_create(const sc_body_desc *desc);
void    sc_body_destroy(sc_body b);
bool    sc_body_valid(sc_body b);
sc_xform sc_body_get_xform(sc_body b);
void    sc_body_set_xform(sc_body b, const sc_xform *xf);
sc_vec3 sc_body_get_velocity(sc_body b);
void    sc_body_set_velocity(sc_body b, sc_vec3 linear, sc_vec3 angular);
void    sc_body_apply_impulse(sc_body b, sc_vec3 impulse, sc_vec3 world_point);
void    sc_body_wake(sc_body b);
bool    sc_body_is_sleeping(sc_body b);

/* Joints (used by ragdoll module; XPBD/impulse constraints with limits). */
typedef sc_handle sc_joint;
typedef struct sc_joint_desc {
    uint8_t  type;          /* sc_joint_type from sc_rig.h */
    uint8_t  pad[3];
    sc_body  a, b;
    sc_xform frame_a, frame_b;     /* joint frames in body-local space */
    float    swing1, swing2, twist_min, twist_max;
    float    motor_stiffness, motor_damping;
    float    break_impulse;        /* 0 = unbreakable */
} sc_joint_desc;
sc_joint sc_joint_create(const sc_joint_desc *desc);
void     sc_joint_destroy(sc_joint j);
void     sc_joint_set_motor_target(sc_joint j, sc_quat target_rel_rot);
float    sc_joint_get_error(sc_joint j);   /* debug view */

/* ---------------- queries ------------------------------------------------------------ */
typedef struct sc_phys_hit {
    bool      hit;
    sc_body   body;            /* SC_HANDLE_NULL when the hit was voxel terrain */
    sc_entity entity;
    sc_vec3   point, normal;
    float     distance;
    sc_ivec3  block;           /* valid when body == SC_HANDLE_NULL */
} sc_phys_hit;

sc_phys_hit sc_physics_raycast(sc_ray ray, float max_dist, uint32_t mask);
sc_phys_hit sc_physics_sweep_sphere(sc_vec3 from, sc_vec3 to, float radius, uint32_t mask);
/* v2 (proposal 0006): swept capsule (segment a-b, radius) and oriented box along delta. */
sc_phys_hit sc_physics_sweep_capsule(sc_vec3 a, sc_vec3 b, float radius, sc_vec3 delta, uint32_t mask);
sc_phys_hit sc_physics_sweep_box(sc_vec3 center, sc_vec3 half_extents, sc_quat rot, sc_vec3 delta, uint32_t mask);

/* v2: debug draw. Physics calls fn per line when enabled (cvar phys_debug_draw). Main thread,
 * after sc_physics_step. Colours RGBA8. */
typedef void (*sc_phys_debug_line_fn)(sc_vec3 a, sc_vec3 b, uint32_t rgba, void *user);
enum { SC_PHYS_DRAW_AABBS = 1, SC_PHYS_DRAW_CONTACTS = 2, SC_PHYS_DRAW_TREE = 4, SC_PHYS_DRAW_SWEEPS = 8 };
void sc_physics_set_debug_draw(sc_phys_debug_line_fn fn, void *user, uint32_t flags);
uint32_t    sc_physics_overlap_sphere(sc_vec3 center, float radius, uint32_t mask,
                                      sc_entity *out, uint32_t max_out);

/* ---------------- voxel debris -------------------------------------------------------- */
typedef enum sc_debris_settle { SC_DEBRIS_FADE = 0, SC_DEBRIS_TO_BLOCK, SC_DEBRIS_KEEP } sc_debris_settle;
/* Spawn a physical mini-cube (size 0.25..1) of a block's material. Budgeted LRU pool. */
void     sc_debris_spawn(sc_block_id block, sc_vec3 pos, sc_vec3 vel, sc_vec3 ang_vel, float size);
uint32_t sc_debris_count(void);

/* Radial impulse to all bodies (explosions, shockwaves). */
void sc_physics_radial_impulse(sc_vec3 center, float radius, float impulse_at_center, uint32_t mask);

/* ---------------- character controller ------------------------------------------------ */
typedef sc_handle sc_character;
typedef struct sc_character_desc {
    float radius, height, crouch_height, step_height, max_slope_rad;
    float mass;
    sc_vec3 pos;
    sc_entity owner;
} sc_character_desc;

typedef struct sc_character_input {
    sc_vec3 wish_dir;      /* world-space, horizontal unit or zero */
    float   wish_speed;    /* m/s */
    bool    jump, crouch, sprint, swim_up, fly;
} sc_character_input;

typedef enum sc_char_state {
    SC_CHAR_GROUNDED = 0, SC_CHAR_AIRBORNE, SC_CHAR_SLIDING, SC_CHAR_MANTLING,
    SC_CHAR_SWIMMING, SC_CHAR_CLIMBING, SC_CHAR_FLYING
} sc_char_state;

sc_character  sc_character_create(const sc_character_desc *desc);
void          sc_character_destroy(sc_character c);
void          sc_character_move(sc_character c, const sc_character_input *in, float dt);
sc_vec3       sc_character_get_pos(sc_character c);       /* feet position */
sc_vec3       sc_character_get_velocity(sc_character c);
sc_char_state sc_character_get_state(sc_character c);
void          sc_character_add_impulse(sc_character c, sc_vec3 impulse);  /* knockback */
void          sc_character_teleport(sc_character c, sc_vec3 pos);

#endif /* SC_PHYSICS_H */
