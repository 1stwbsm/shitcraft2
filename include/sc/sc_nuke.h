/*
 * sc_nuke.h — Nuclear detonation entry points and fallout queries.
 *
 * Owner: Lead (contract) / nuclear-destruction (src/game/nuke/).
 * The nuke module orchestrates the detonation sequence (brief §8.3) and emits SC_EVT_NUKE_*
 * events; render/physics/world/audio/gore/creatures react through their own contracts.
 * Crater carving runs as LOW-priority jobs streaming sc_edit_batch commits over many frames.
 * Thread-safety: detonate/main-thread; radiation queries any thread (read-only grid).
 */
#ifndef SC_NUKE_H
#define SC_NUKE_H

#include "sc_types.h"
#include "sc_ecs.h"
#include "sc_events.h"

#define SC_NUKE_API_VERSION 1

typedef struct sc_nuke_yield_def {
    float radius_inner;    /* vaporise blocks & creatures */
    float radius_middle;   /* debris launch, gib/ragdoll */
    float radius_outer;    /* scorch, glass, fire, burn + radiation */
    float fireball_radius, fireball_duration_s;
    float cloud_height;    /* mushroom cap altitude (blocks) */
    float fallout_strength;
} sc_nuke_yield_def;

/* Defaults: tactical inner/middle/outer = 15/40/80, strategic 55/150/300, tsar 150/400/800. */
const sc_nuke_yield_def *sc_nuke_yield_get(sc_nuke_yield y);

bool     sc_nuke_init(void);       /* registers cvar nukes_enabled, console /nuke */
void     sc_nuke_shutdown(void);
uint32_t sc_nuke_detonate(sc_nuke_yield y, sc_vec3 ground_zero, sc_entity instigator); /* 0 if disabled */
bool     sc_nuke_active(void);

/* Radiation field (Sv/h gameplay-scaled) used by survival, creatures, Geiger counter, crops. */
float sc_radiation_at(sc_vec3 pos);
/* Number of detonations weighted by yield; drives nuclear winter in environment. */
float sc_nuke_winter_factor(void);

#endif /* SC_NUKE_H */
