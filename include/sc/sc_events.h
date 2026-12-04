/*
 * sc_events.h — Cross-module event bus. POD events, buffered, dispatched in SC_PHASE_EVENTS.
 *
 * Owner: Lead (contract) / engine-core (src/core/events*).
 * Thread-safety: sc_event_emit any thread (per-thread buffers). Subscribe/dispatch main thread.
 * Ordering: main-thread events first in emit order, then worker buffers by worker index, then
 *           emit order — deterministic for a given job schedule. Events emitted during dispatch
 *           are dispatched in the same phase (up to 4 passes).
 * Adding an event type is a contract change (docs/ARCHITECTURE.md §11).
 */
#ifndef SC_EVENTS_H
#define SC_EVENTS_H

#include "sc_types.h"
#include "sc_ecs.h"
#include "sc_damage.h"

#define SC_EVENTS_API_VERSION 1
#define SC_EVENT_MAX_SIZE 192

typedef enum sc_event_type {
    SC_EVT_NONE = 0,
    /* core / session 1..99 */
    SC_EVT_WORLD_LOADED = 1, SC_EVT_WORLD_UNLOADING, SC_EVT_SETTINGS_CHANGED, SC_EVT_CONSOLE_CMD,
    /* world 100..199 */
    SC_EVT_BLOCK_PLACED = 100, SC_EVT_BLOCK_BROKEN, SC_EVT_BLOCK_DAMAGED, SC_EVT_SECTION_LOADED,
    SC_EVT_STRUCTURE_COLLAPSE, SC_EVT_FIRE_STARTED, SC_EVT_FLUID_CHANGED,
    /* combat 200..299 */
    SC_EVT_WEAPON_FIRED = 200, SC_EVT_PROJECTILE_IMPACT, SC_EVT_DAMAGE, SC_EVT_DEATH,
    SC_EVT_EXPLOSION, SC_EVT_SEVER, SC_EVT_RICOCHET, SC_EVT_SHELL_EJECTED, SC_EVT_RELOAD,
    /* creatures 300..399 */
    SC_EVT_CREATURE_SPAWNED = 300, SC_EVT_CREATURE_VOCALIZE, SC_EVT_CREATURE_PANIC,
    SC_EVT_CREATURE_BORN, SC_EVT_CREATURE_MUTATED, SC_EVT_FOOTSTEP,
    /* gameplay 400..499 */
    SC_EVT_ITEM_CRAFTED = 400, SC_EVT_ITEM_PICKED, SC_EVT_PLAYER_STAT_CRITICAL, SC_EVT_BUTCHER,
    SC_EVT_HARVEST,
    /* nuke 500..599 */
    SC_EVT_NUKE_DETONATE = 500, SC_EVT_NUKE_PHASE, SC_EVT_EMP, SC_EVT_FALLOUT_UPDATE,
    SC_EVT_SHOCKWAVE_HIT,
    /* ui/audio 600..699 */
    SC_EVT_UI_NOTIFY = 600, SC_EVT_MUSIC_STATE,
    SC_EVT_TYPE_MAX = 1024
} sc_event_type;

typedef struct sc_event_header {
    uint16_t type;       /* sc_event_type */
    uint16_t size;       /* total bytes incl. header */
    uint32_t seq;        /* assigned at dispatch */
    uint64_t tick;       /* simulation tick emitted in */
} sc_event_header;

/* ---------------- payloads ---------------------------------------------------------- */
typedef struct sc_evt_block {               /* PLACED / BROKEN / DAMAGED */
    sc_event_header h;
    sc_ivec3  pos;
    uint16_t  old_id, new_id;
    float     damage01;                     /* DAMAGED: accumulated 0..1 */
    sc_vec3   hit_point, hit_dir;
    sc_entity instigator;
} sc_evt_block;

typedef struct sc_evt_weapon_fired {
    sc_event_header h;
    sc_entity shooter, weapon;
    uint16_t  weapon_def, ammo_type;
    sc_vec3   muzzle_pos, direction;
    float     loudness_db;                  /* AI hearing + audio */
    uint8_t   suppressed, pad[3];
} sc_evt_weapon_fired;

typedef struct sc_evt_damage {
    sc_event_header h;
    sc_damage_info  info;
    float           hp_after;
} sc_evt_damage;

typedef struct sc_evt_death {
    sc_event_header h;
    sc_entity       victim, killer;
    sc_damage_info  fatal;                  /* the killing blow (for ragdoll impulse / gore) */
} sc_evt_death;

typedef struct sc_evt_explosion {
    sc_event_header h;
    sc_entity instigator;
    sc_vec3   center;
    float     radius;                       /* lethal/blast radius in blocks */
    float     energy_kj;
    uint8_t   kind;                         /* 0 frag,1 incendiary,2 smoke,3 flash,4 c4,5 boombrick,6 rocket */
    uint8_t   pad[3];
} sc_evt_explosion;

typedef struct sc_evt_sever {
    sc_event_header h;
    sc_entity victim, severed_part;
    uint8_t   bone, fluid, pad[2];
    sc_vec3   point, impulse;
} sc_evt_sever;

typedef struct sc_evt_creature {            /* SPAWNED / VOCALIZE / PANIC / BORN / MUTATED / FOOTSTEP */
    sc_event_header h;
    sc_entity entity;
    uint16_t  species;
    uint16_t  sound_id;                     /* vocalization / footstep material */
    sc_vec3   pos;
    float     intensity;
} sc_evt_creature;

typedef enum sc_nuke_yield { SC_NUKE_TACTICAL = 0, SC_NUKE_STRATEGIC, SC_NUKE_TSAR } sc_nuke_yield;
typedef enum sc_nuke_phase {
    SC_NPH_FLASH = 0, SC_NPH_FIREBALL, SC_NPH_SHOCKWAVE, SC_NPH_DESTRUCTION, SC_NPH_MUSHROOM,
    SC_NPH_FALLOUT, SC_NPH_DONE
} sc_nuke_phase;

typedef struct sc_evt_nuke {                /* DETONATE / PHASE */
    sc_event_header h;
    uint32_t  nuke_id;
    uint8_t   yield, phase, pad[2];         /* sc_nuke_yield, sc_nuke_phase */
    sc_vec3   ground_zero;
    float     radius_inner, radius_middle, radius_outer;
    float     elapsed;                      /* seconds since detonation */
    sc_entity instigator;
} sc_evt_nuke;

typedef struct sc_evt_shockwave_hit {
    sc_event_header h;
    uint32_t  nuke_id;
    sc_entity entity;
    float     overpressure_kpa;
    sc_vec3   direction;
} sc_evt_shockwave_hit;

typedef struct sc_evt_emp {
    sc_event_header h;
    sc_vec3 center;
    float   radius;
} sc_evt_emp;

typedef struct sc_evt_generic {             /* catch-all for small events (UI notify, music) */
    sc_event_header h;
    sc_entity entity;
    int32_t   i[4];
    float     f[4];
    char      text[96];
} sc_evt_generic;

SC_STATIC_ASSERT(sizeof(sc_evt_damage)  <= SC_EVENT_MAX_SIZE, "event too large");
SC_STATIC_ASSERT(sizeof(sc_evt_death)   <= SC_EVENT_MAX_SIZE, "event too large");
SC_STATIC_ASSERT(sizeof(sc_evt_generic) <= SC_EVENT_MAX_SIZE, "event too large");

/* ---------------- API ----------------------------------------------------------------- */
typedef void (*sc_event_fn)(const sc_event_header *evt, void *user);

bool sc_events_init(void);
void sc_events_shutdown(void);
/* Copies the event (h.type and h.size must be set; use SC_EVENT_INIT). Any thread. */
void sc_event_emit(const sc_event_header *evt);
/* Immediate synchronous dispatch — UI/console only, main thread. */
void sc_event_emit_now(const sc_event_header *evt);
/* Subscribers with lower priority run first. Returns subscription id. */
uint32_t sc_event_subscribe(sc_event_type type, sc_event_fn fn, void *user, int32_t priority);
void     sc_event_unsubscribe(uint32_t sub_id);
void     sc_events_dispatch(void);     /* main thread, SC_PHASE_EVENTS */

#define SC_EVENT_INIT(var, TYPE_ENUM) \
    do { (var).h.type = (uint16_t)(TYPE_ENUM); (var).h.size = (uint16_t)sizeof(var); \
         (var).h.seq = 0; (var).h.tick = 0; } while (0)

#endif /* SC_EVENTS_H */
