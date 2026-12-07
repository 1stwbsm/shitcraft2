/*
 * ecs_private.h — Engine-internal ECS hooks (not a cross-module contract).
 *
 * Owner: engine-core (src/ecs/). Used by src/main.c and engine-core tests only.
 * Thread-safety: main thread only.
 */
#ifndef SC_ECS_PRIVATE_H
#define SC_ECS_PRIVATE_H

#include "sc/sc_ecs.h"

/* Plays back every thread's command buffer (main first, then workers by index, then the
 * foreign buffer). sc_ecs_run_tick does this after each phase. */
void sc_ecs_cmd_flush(void);
/* Destroys entities whose destruction was requested (sc_ecs_run_tick: end of POST_SIM). */
void sc_ecs_flush_destroyed(void);

typedef struct sc_ecs_stats {
    uint32_t entities, archetypes, chunks, queries, systems;
    uint32_t pending_destroy;
    size_t   chunk_bytes;
} sc_ecs_stats;
void sc_ecs_get_stats(sc_ecs_stats *out);

#endif /* SC_ECS_PRIVATE_H */
