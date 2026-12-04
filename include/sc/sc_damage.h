/*
 * sc_damage.h — Unified damage model. Every source of harm (bullets, blades, blasts, fire,
 *               radiation, falls, nukes) is expressed as an sc_damage_info and applied through
 *               sc_damage_apply(), which emits SC_EVT_DAMAGE (and SC_EVT_DEATH when lethal).
 *
 * Owner: Lead (contract) / weapons-combat (src/game/weapons/damage*).
 * Thread-safety: sc_damage_apply main thread (GAMEPLAY/PHYSICS phases). Pure helpers any thread.
 */
#ifndef SC_DAMAGE_H
#define SC_DAMAGE_H

#include "sc_types.h"
#include "sc_ecs.h"

#define SC_DAMAGE_API_VERSION 1

typedef enum sc_damage_type {
    SC_DMG_BALLISTIC = 0,  /* bullets, shrapnel */
    SC_DMG_SLASH,          /* machete, cleaver */
    SC_DMG_BLUNT,          /* fists, sledgehammer, debris, knockback */
    SC_DMG_PIERCE,         /* animal bites, horns, arrows */
    SC_DMG_BLAST,          /* overpressure */
    SC_DMG_BURN,           /* fire, incendiary, thermal pulse */
    SC_DMG_RADIATION,
    SC_DMG_FALL,
    SC_DMG_DROWN,
    SC_DMG_STARVE,
    SC_DMG_BLEED,
    SC_DMG_VAPORIZE,       /* nuke inner radius: instant, leaves shadow-burn */
    SC_DMG_TYPE_COUNT
} sc_damage_type;

typedef enum sc_damage_flags {
    SC_DMGF_HEADSHOT     = 1 << 0,
    SC_DMGF_EXIT_WOUND   = 1 << 1,   /* round passed through */
    SC_DMGF_ARMOR_PIERCE = 1 << 2,
    SC_DMGF_INCENDIARY   = 1 << 3,
    SC_DMGF_EXPLOSIVE    = 1 << 4,
    SC_DMGF_NO_GORE      = 1 << 5,
    SC_DMGF_GIB          = 1 << 6,   /* request full gib if gore_level allows */
    SC_DMGF_NUCLEAR      = 1 << 7
} sc_damage_flags;

typedef struct sc_damage_info {
    sc_entity  target;
    sc_entity  instigator;     /* who caused it (player, soldier, nuke owner) */
    sc_entity  weapon;         /* weapon entity or NULL */
    uint8_t    type;           /* sc_damage_type */
    uint8_t    bone;           /* rig bone hit, SC_BONE_NONE if not localised */
    uint8_t    zone;           /* sc_hit_zone */
    uint8_t    ammo_type;      /* weapons-defined */
    uint32_t   flags;          /* sc_damage_flags */
    float      amount;         /* raw before armor/zone multipliers */
    float      final_amount;   /* filled by sc_damage_apply */
    sc_vec3    point;          /* world-space impact */
    sc_vec3    normal;         /* surface normal at impact */
    sc_vec3    direction;      /* travel direction of the damaging thing (normalised) */
    sc_vec3    impulse;        /* N·s to apply to body/ragdoll */
    float      penetration_depth; /* metres travelled inside target */
} sc_damage_info;

/* Applies armor, zone multiplier, bleed/limp effects; emits SC_EVT_DAMAGE / SC_EVT_DEATH.
 * Returns damage actually dealt. */
float sc_damage_apply(sc_damage_info *info);

/* Radial damage (explosions). Traces occlusion against voxels; emits per-target damage. */
void  sc_damage_radial(sc_entity instigator, sc_vec3 center, float radius, float peak,
                       uint8_t type, uint32_t flags);

/* Per-entity status effects component (registered by weapons-combat). */
typedef struct sc_c_wounds {
    float limp;            /* 0..1 movement penalty */
    float arm_shake;       /* 0..1 accuracy penalty */
    float grounded;        /* birds: wing damage prevents flight when >= 1 */
    float burn;            /* 0..1 charred amount (render) */
    uint8_t splinted, bandaged, pad[2];
} sc_c_wounds;
extern sc_component_id SC_C_WOUNDS;

#endif /* SC_DAMAGE_H */
