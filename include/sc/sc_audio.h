/*
 * sc_audio.h — 3D positional audio (HRTF), occlusion, reverb zones, adaptive music.
 *
 * Owner: Lead (contract) / audio (src/audio/). Backend: miniaudio on its own thread.
 * Thread-safety: every function may be called from main or jobs; commands go through a
 * lock-free ring consumed by the audio thread. Never blocks.
 * Sounds are referenced by name ("gun/rifle_ar7/shot") resolved to sc_sound_id at load.
 */
#ifndef SC_AUDIO_H
#define SC_AUDIO_H

#include "sc_types.h"

#define SC_AUDIO_API_VERSION 1

typedef uint32_t sc_sound_id;    /* sound bank entry (with variations) */
typedef uint32_t sc_voice;       /* playing instance; 0 = none */

typedef enum sc_audio_bus { SC_BUS_MASTER = 0, SC_BUS_SFX, SC_BUS_WEAPONS, SC_BUS_CREATURES, SC_BUS_AMBIENT, SC_BUS_MUSIC, SC_BUS_UI, SC_BUS_COUNT } sc_audio_bus;

typedef struct sc_sound_params {
    sc_vec3 pos;
    sc_vec3 vel;
    float   volume;        /* linear, 1 = authored */
    float   pitch;         /* 1 = authored */
    float   min_dist, max_dist;
    uint8_t bus;           /* sc_audio_bus */
    uint8_t is_2d;         /* UI / first-person sounds */
    uint8_t loop;
    uint8_t speed_of_sound_delay; /* delay start by distance / 343 m/s (gunshots, nukes) */
} sc_sound_params;

bool        sc_audio_init(void);
void        sc_audio_shutdown(void);
sc_sound_id sc_audio_find(const char *name);
sc_voice    sc_audio_play(sc_sound_id s, const sc_sound_params *p);
void        sc_audio_stop(sc_voice v, float fade_s);
void        sc_audio_set_pos(sc_voice v, sc_vec3 pos, sc_vec3 vel);
void        sc_audio_set_listener(sc_vec3 pos, sc_quat rot, sc_vec3 vel);   /* main, per frame */
void        sc_audio_set_bus_volume(sc_audio_bus bus, float v);

/* Global filters: deafness/tinnitus after shockwave, underwater lowpass, flashbang ring. */
void sc_audio_set_deafness(float amount01, float duration_s);
void sc_audio_set_underwater(float amount01);

/* Adaptive music: game reports intensity; audio picks stems/transitions. */
typedef enum sc_music_state { SC_MUSIC_EXPLORE = 0, SC_MUSIC_TENSION, SC_MUSIC_COMBAT, SC_MUSIC_AFTERMATH, SC_MUSIC_MENU } sc_music_state;
void sc_audio_music_set(sc_music_state s, float intensity01);

/* Occlusion is computed by audio via sc_world_raycast; reverb zones sampled from the world
 * (cave enclosure estimation) — callers do not need to supply them. */

#endif /* SC_AUDIO_H */
