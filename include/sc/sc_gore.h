/*
 * sc_gore.h — Blood, wounds, dismemberment, gibs, butchering, decals, GPU particles.
 *
 * Owner: Lead (contract) / gore-vfx (src/game/gore/, src/render/particles/, src/render/decals/).
 * Gore is primarily driven by SC_EVT_DAMAGE / SC_EVT_DEATH / SC_EVT_EXPLOSION subscriptions;
 * the explicit API below is for other modules (nuke shadow-burns, butchering, scripted FX).
 * Every call respects cvar gore_level (0 off, 1 blood only, 2 wounds+dismemberment, 3 maximum).
 * Thread-safety: main thread only.
 */
#ifndef SC_GORE_H
#define SC_GORE_H

#include "sc_types.h"
#include "sc_ecs.h"
#include "sc_rig.h"

#define SC_GORE_API_VERSION 1

typedef enum sc_gore_level { SC_GORE_OFF = 0, SC_GORE_BLOOD = 1, SC_GORE_WOUNDS = 2, SC_GORE_MAX = 3 } sc_gore_level;
sc_gore_level sc_gore_level_get(void);

bool sc_gore_init(void);        /* registers cvar gore_level, subscribes to events */
void sc_gore_shutdown(void);

/* ---------------- particles (generic GPU particle system, also used by other modules) - */
typedef enum sc_particle_kind {
    SC_PART_BLOOD_SPRAY = 0, SC_PART_BLOOD_MIST, SC_PART_GOO, SC_PART_ICHOR, SC_PART_SPARKS,
    SC_PART_OIL, SC_PART_FEATHERS, SC_PART_FUR_TUFT, SC_PART_GIB_VOXEL, SC_PART_BLOCK_DUST,
    SC_PART_BLOCK_CHIPS, SC_PART_MUZZLE_SMOKE, SC_PART_FIRE, SC_PART_EMBERS, SC_PART_SMOKE,
    SC_PART_ASH_FALLOUT, SC_PART_RAIN, SC_PART_SNOW, SC_PART_FLIES, SC_PART_WATER_SPLASH,
    SC_PART_KIND_COUNT
} sc_particle_kind;

typedef struct sc_particle_burst {
    uint8_t  kind;          /* sc_particle_kind */
    uint8_t  pad[3];
    sc_vec3  pos, dir;      /* dir: mean emission direction (normalised) */
    float    spread_rad;
    float    speed_min, speed_max;
    uint32_t count;
    sc_vec3  color;         /* tint; zero = kind default */
    float    size_scale;
} sc_particle_burst;
void     sc_particles_emit(const sc_particle_burst *b);
uint32_t sc_particles_alive(void);

/* ---------------- decals --------------------------------------------------------------- */
typedef enum sc_decal_kind {
    SC_DECAL_BLOOD_SPLAT = 0, SC_DECAL_BLOOD_POOL, SC_DECAL_BLOOD_TRAIL, SC_DECAL_GOO,
    SC_DECAL_BULLET_HOLE, SC_DECAL_SCORCH, SC_DECAL_SHADOW_BURN, SC_DECAL_OIL, SC_DECAL_KIND_COUNT
} sc_decal_kind;

typedef struct sc_decal_desc {
    uint8_t kind, fluid, pad[2];   /* fluid: sc_fluid_type tint */
    sc_vec3 pos, normal;
    float   size, rotation;
    float   age;                   /* 0 = fresh/wet */
    sc_vec4 extra;                 /* e.g. silhouette params for shadow-burn */
} sc_decal_desc;
void sc_decal_spawn(const sc_decal_desc *d);           /* world-space projected decal (LRU) */

/* ---------------- creature-level gore ---------------------------------------------------- */
void sc_gore_wound(sc_entity e, uint8_t bone, sc_vec3 world_point, sc_vec3 dir, float severity);
bool sc_gore_sever(sc_entity e, uint8_t bone, sc_vec3 impulse);       /* gore_level >= 2 */
void sc_gore_gib(sc_entity e, sc_vec3 center, float force);           /* explosions, level >= 2 */
void sc_gore_shadow_burn(sc_entity e, sc_vec3 flash_origin);          /* nuke vaporisation */
void sc_gore_char(sc_entity e, float amount);                          /* burn: charred skin / singed fur */

/* Butchering: apply a cut with a tool; returns true and spawns drops when a part is removed. */
typedef enum sc_butcher_yield { SC_YIELD_MEAT = 0, SC_YIELD_HIDE, SC_YIELD_BONE, SC_YIELD_FAT, SC_YIELD_FEATHERS, SC_YIELD_COUNT } sc_butcher_yield;
bool sc_gore_butcher_cut(sc_entity corpse, sc_vec3 point, sc_vec3 dir, float tool_sharpness);

/* Persistence budgets: corpses rot & attract scavengers (creatures-ai queries these). */
uint32_t sc_gore_find_corpses(sc_vec3 center, float radius, sc_entity *out, uint32_t max);
uint32_t sc_gore_find_blood_trail(sc_vec3 center, float radius, sc_vec3 *out_points, float *out_age, uint32_t max);

#endif /* SC_GORE_H */
