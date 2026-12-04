/*
 * sc_ecs.h — Data-oriented ECS: archetype tables with SoA columns in 16 KiB chunks.
 *
 * Owner: Lead (contract) / engine-core (src/ecs/).
 * Thread-safety:
 *   - Structural changes (create/destroy/add/remove) : main thread only, or via sc_ecs_cmd
 *     buffers (any thread) played back on main at the end of the current phase.
 *   - Component reads/writes through query chunk iteration: any thread, provided the calling
 *     system guarantees disjoint writes (the scheduler does not lock).
 */
#ifndef SC_ECS_H
#define SC_ECS_H

#include "sc_types.h"

#define SC_ECS_API_VERSION 1

/* 64-bit entity id: low 32 = index, high 32 = generation. 0 = null. */
typedef uint64_t sc_entity;
#define SC_ENTITY_NULL ((sc_entity)0)
#define SC_ENTITY_INDEX(e) ((uint32_t)((e) & 0xFFFFFFFFu))
#define SC_ENTITY_GEN(e)   ((uint32_t)((e) >> 32))

typedef uint16_t sc_component_id;
#define SC_MAX_COMPONENTS 256
#define SC_COMPONENT_INVALID ((sc_component_id)0xFFFF)

/* ---------------- registration --------------------------------------------------- */
sc_component_id sc_ecs_register_component(const char *name, uint32_t size, uint32_t align);
sc_component_id sc_ecs_component_id(const char *name);
#define SC_ECS_REGISTER(T) sc_ecs_register_component(#T, (uint32_t)sizeof(T), (uint32_t)_Alignof(T))

/* ---------------- entities (main thread) ------------------------------------------ */
sc_entity sc_ecs_create(const sc_component_id *components, uint32_t count);
void      sc_ecs_destroy(sc_entity e);                    /* deferred to POST_SIM */
bool      sc_ecs_alive(sc_entity e);
void     *sc_ecs_add(sc_entity e, sc_component_id c);     /* returns zeroed component */
void      sc_ecs_remove(sc_entity e, sc_component_id c);
void     *sc_ecs_get(sc_entity e, sc_component_id c);     /* NULL if absent; not for hot loops */
bool      sc_ecs_has(sc_entity e, sc_component_id c);
uint32_t  sc_ecs_entity_count(void);

/* ---------------- queries ---------------------------------------------------------- */
#define SC_QUERY_MAX_TERMS 16
typedef struct sc_query_desc {
    sc_component_id all[SC_QUERY_MAX_TERMS];   uint32_t all_count;   /* required */
    sc_component_id none[SC_QUERY_MAX_TERMS];  uint32_t none_count;  /* excluded */
} sc_query_desc;

typedef struct sc_query sc_query;          /* cached; rebuilt lazily when archetypes change */
sc_query *sc_ecs_query_create(const sc_query_desc *desc);
void      sc_ecs_query_destroy(sc_query *q);

/* A view of one archetype chunk. columns[i] matches desc->all[i]. */
typedef struct sc_ecs_chunk_view {
    uint32_t         count;
    const sc_entity *entities;
    void            *columns[SC_QUERY_MAX_TERMS];
} sc_ecs_chunk_view;

typedef void (*sc_ecs_chunk_fn)(const sc_ecs_chunk_view *view, void *user);
void     sc_ecs_query_each_chunk(sc_query *q, sc_ecs_chunk_fn fn, void *user);
/* Parallel variant: one job per chunk batch, blocks until done. */
void     sc_ecs_query_each_chunk_parallel(sc_query *q, sc_ecs_chunk_fn fn, void *user);
uint32_t sc_ecs_query_count(sc_query *q);

/* ---------------- command buffers (any thread) ------------------------------------ */
typedef struct sc_ecs_cmd sc_ecs_cmd;
sc_ecs_cmd *sc_ecs_cmd_get(void);               /* calling thread's buffer for this phase */
sc_entity   sc_ecs_cmd_create(sc_ecs_cmd *cb, const sc_component_id *components, uint32_t count);
void        sc_ecs_cmd_destroy(sc_ecs_cmd *cb, sc_entity e);
void        sc_ecs_cmd_set(sc_ecs_cmd *cb, sc_entity e, sc_component_id c, const void *data);
void        sc_ecs_cmd_remove(sc_ecs_cmd *cb, sc_entity e, sc_component_id c);

/* ---------------- systems & tick phases -------------------------------------------- */
typedef enum sc_tick_phase {
    SC_PHASE_INPUT = 0,
    SC_PHASE_PRE_SIM,
    SC_PHASE_AI,
    SC_PHASE_GAMEPLAY,
    SC_PHASE_PHYSICS,
    SC_PHASE_ANIM,
    SC_PHASE_EVENTS,
    SC_PHASE_WORLD_COMMIT,
    SC_PHASE_POST_SIM,
    SC_PHASE_COUNT
} sc_tick_phase;

typedef void (*sc_system_fn)(float dt, void *user);
void sc_ecs_register_system(const char *name, sc_tick_phase phase, int32_t priority,
                            sc_system_fn fn, void *user);
void sc_ecs_run_tick(float dt);     /* runs all phases in order; main thread */

/* ---------------- core components (registered by engine-core) ---------------------- */
typedef struct sc_c_transform      { sc_xform xf; } sc_c_transform;
typedef struct sc_c_prev_transform { sc_xform xf; } sc_c_prev_transform;   /* for render interp */
typedef struct sc_c_velocity       { sc_vec3 linear; sc_vec3 angular; } sc_c_velocity;
typedef struct sc_c_lifetime       { float remaining; } sc_c_lifetime;
typedef struct sc_c_health {
    float hp, hp_max;
    float bleed_rate;        /* hp per second */
    float radiation_dose;    /* Sieverts (gameplay-scaled) */
    uint8_t dead;            /* set by damage system; death event already emitted */
    uint8_t pad[3];
} sc_c_health;
typedef struct sc_c_faction { uint16_t faction; uint16_t flags; } sc_c_faction;

typedef struct sc_core_components {
    sc_component_id transform, prev_transform, velocity, lifetime, health, faction;
} sc_core_components;
extern sc_core_components SC_CC;   /* filled at sc_ecs_init */

bool sc_ecs_init(void);
void sc_ecs_shutdown(void);

#endif /* SC_ECS_H */
