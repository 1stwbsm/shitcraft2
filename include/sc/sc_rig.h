/*
 * sc_rig.h — Shared, data-driven skeletal rig format used by animation, ragdolls, damage
 *            (hit zones), gore (dismemberment) and rendering (skinning).
 *
 * Owner: Lead (contract) / ragdoll-animation (src/anim/, src/physics/ragdoll*).
 * Rig definitions are loaded from assets/models/<species>.rig (text) at startup and are
 * immutable afterwards (read from any thread). Rig *instances* are owned by the anim module
 * and referenced by handle from the ECS component sc_c_rig.
 */
#ifndef SC_RIG_H
#define SC_RIG_H

#include "sc_types.h"
#include "sc_ecs.h"

#define SC_RIG_API_VERSION 1
#define SC_RIG_MAX_BONES 64
#define SC_BONE_NONE 0xFF

typedef enum sc_rig_class {
    SC_RIG_BIPED = 0,      /* >= 15 bodies: head, neck, spine_u, spine_l, pelvis, arm_u/l x2, hand x2, leg_u/l x2, foot x2 */
    SC_RIG_QUADRUPED,      /* spine chain, neck/head, 4 multi-segment legs, tail chain */
    SC_RIG_BIRD,           /* body, neck chain, head, legs, wings */
    SC_RIG_FISH,           /* spine chain + fins */
    SC_RIG_CRITTER,        /* simplified chain (rabbit, roach) */
    SC_RIG_CLASS_COUNT
} sc_rig_class;

/* Hit zones drive damage multipliers and gameplay effects (limp, accuracy, grounding). */
typedef enum sc_hit_zone {
    SC_ZONE_NONE = 0, SC_ZONE_HEAD, SC_ZONE_NECK, SC_ZONE_TORSO_UPPER, SC_ZONE_TORSO_LOWER,
    SC_ZONE_PELVIS, SC_ZONE_ARM, SC_ZONE_HAND, SC_ZONE_LEG, SC_ZONE_FOOT, SC_ZONE_WING,
    SC_ZONE_TAIL, SC_ZONE_FIN, SC_ZONE_HORN, SC_ZONE_COUNT
} sc_hit_zone;

typedef enum sc_joint_type {
    SC_JOINT_FIXED = 0, SC_JOINT_HINGE, SC_JOINT_CONE_TWIST, SC_JOINT_BALL
} sc_joint_type;

typedef enum sc_shape_type { SC_SHAPE_SPHERE = 0, SC_SHAPE_CAPSULE, SC_SHAPE_BOX } sc_shape_type;

/* Body fluid / gore material — per species (gore-vfx consumes). */
typedef enum sc_fluid_type {
    SC_FLUID_BLOOD_RED = 0, SC_FLUID_MUTANT_GOO, SC_FLUID_ICHOR_BLACK, SC_FLUID_OIL_SPARKS,
    SC_FLUID_NONE, SC_FLUID_TYPE_COUNT
} sc_fluid_type;

typedef enum sc_covering { SC_COVER_SKIN = 0, SC_COVER_FUR, SC_COVER_FEATHERS, SC_COVER_SCALES, SC_COVER_CHITIN, SC_COVER_METAL } sc_covering;

typedef struct sc_bone_def {
    char          name[24];
    uint8_t       parent;          /* SC_BONE_NONE for root */
    uint8_t       hit_zone;        /* sc_hit_zone */
    uint8_t       severable;       /* gore may cut at the joint to parent */
    uint8_t       side;            /* 0 centre, 1 left, 2 right */
    sc_xform      rest_local;      /* bind pose relative to parent */
    /* ragdoll body */
    uint8_t       shape;           /* sc_shape_type */
    uint8_t       pad[3];
    sc_vec3       shape_size;      /* sphere: x=r; capsule: x=r, y=half-height; box: half extents */
    sc_xform      shape_offset;    /* relative to bone */
    float         mass_fraction;   /* of total body mass */
    /* joint to parent */
    uint8_t       joint;           /* sc_joint_type */
    uint8_t       pad2[3];
    sc_vec3       joint_axis;      /* hinge axis / twist axis in parent space */
    float         swing1_limit, swing2_limit, twist_min, twist_max;  /* radians */
    float         joint_stiffness; /* active ragdoll motor strength (0 = limp) */
    float         damage_mult;     /* hit multiplier for this zone */
    float         sever_threshold; /* damage on this bone to sever (gore_level >= 2) */
} sc_bone_def;

typedef struct sc_rig_def {
    char          species[32];     /* "cow", "soldier", "radroach" */
    uint8_t       rig_class;       /* sc_rig_class */
    uint8_t       fluid;           /* sc_fluid_type */
    uint8_t       covering;        /* sc_covering */
    uint8_t       bone_count;
    float         total_mass_kg;
    float         height_m;
    sc_bone_def   bones[SC_RIG_MAX_BONES];   /* parents precede children */
} sc_rig_def;

typedef uint16_t sc_rig_def_id;
sc_rig_def_id     sc_rig_def_load(const char *path);
sc_rig_def_id     sc_rig_def_find(const char *species);
const sc_rig_def *sc_rig_def_get(sc_rig_def_id id);

/* ---------------- instances --------------------------------------------------------- */
typedef sc_handle sc_rig_instance;   /* pose buffers, ragdoll bodies, severed-mask */

typedef enum sc_rig_mode {
    SC_RIG_ANIMATED = 0,   /* kinematic, driven by animation */
    SC_RIG_BLENDING,       /* animation -> ragdoll blend in progress */
    SC_RIG_RAGDOLL,        /* fully simulated, limp */
    SC_RIG_ACTIVE_RAGDOLL  /* powered joints tracking a target pose */
} sc_rig_mode;

typedef struct sc_c_rig {
    sc_rig_def_id   def;
    uint16_t        pad;
    sc_rig_instance inst;
    uint64_t        severed_mask;   /* bit per bone: severed from parent */
} sc_c_rig;

sc_rig_instance sc_rig_instance_create(sc_rig_def_id def, sc_entity owner, const sc_xform *root);
void            sc_rig_instance_destroy(sc_rig_instance inst);
sc_rig_mode     sc_rig_get_mode(sc_rig_instance inst);
/* Switch to ragdoll carrying momentum; impulse applied at world point on bone. */
void            sc_rig_go_ragdoll(sc_rig_instance inst, uint8_t bone, sc_vec3 impulse, sc_vec3 point);
void            sc_rig_apply_impulse(sc_rig_instance inst, uint8_t bone, sc_vec3 impulse, sc_vec3 point);
/* Sever bone from its parent. Returns a new entity owning the detached sub-rig (ragdoll). */
sc_entity       sc_rig_sever(sc_rig_instance inst, uint8_t bone, sc_vec3 impulse);
/* Current world-space bone transforms (render-interpolated pose on main thread). */
uint32_t        sc_rig_get_world_pose(sc_rig_instance inst, sc_xform *out, uint32_t max);
/* Raycast against the rig's hit shapes (for ballistics). Returns bone or SC_BONE_NONE. */
uint8_t         sc_rig_raycast(sc_rig_instance inst, sc_ray ray, float max_dist, sc_vec3 *out_point, sc_vec3 *out_normal, float *out_dist);

extern sc_component_id SC_C_RIG;   /* registered by anim module */

#endif /* SC_RIG_H */
