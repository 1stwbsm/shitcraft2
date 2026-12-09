/*
 * sc_core.h — Core services: memory, logging, profiling, cvars/config, console, time, files.
 *
 * Owner: Lead (contract) / engine-core (implementation in src/core/, src/platform/).
 * Thread-safety:
 *   - Allocation (SC_ALLOC/SC_FREE, pools with their own lock flag) : any thread.
 *   - Arenas: single-owner; per-thread frame arenas via sc_frame_arena().
 *   - Logging, profiler scopes, cvar reads: any thread.
 *   - Cvar writes, console command execution, registration: main thread only.
 */
#ifndef SC_CORE_H
#define SC_CORE_H

#include "sc_types.h"
#include <stdarg.h>

#define SC_CORE_API_VERSION 2   /* v2: proposals 0001 (promoted APIs) + 0003 (race-free profile sites) */

/* =================================== Memory ======================================== */

typedef enum sc_mem_tag {
    SC_MEM_CORE = 0, SC_MEM_ECS, SC_MEM_WORLD, SC_MEM_MESH, SC_MEM_RENDER, SC_MEM_PHYSICS,
    SC_MEM_ANIM, SC_MEM_AI, SC_MEM_GAME, SC_MEM_GORE, SC_MEM_NUKE, SC_MEM_AUDIO, SC_MEM_UI,
    SC_MEM_ASSETS, SC_MEM_TEMP, SC_MEM_TAG_COUNT
} sc_mem_tag;

void *sc_mem_alloc(size_t size, size_t align, sc_mem_tag tag, const char *file, int line);
void *sc_mem_realloc(void *p, size_t size, size_t align, sc_mem_tag tag, const char *file, int line);
void  sc_mem_free(void *p);
size_t sc_mem_tag_bytes(sc_mem_tag tag);            /* live bytes, any thread (relaxed) */
const char *sc_mem_tag_name(sc_mem_tag tag);
void  sc_mem_report_leaks(void);                    /* debug builds: logs every live block */

#define SC_ALLOC(size, tag)        sc_mem_alloc((size), 16, (tag), __FILE__, __LINE__)
#define SC_ALLOC_ALIGNED(s, a, t)  sc_mem_alloc((s), (a), (t), __FILE__, __LINE__)
#define SC_REALLOC(p, size, tag)   sc_mem_realloc((p), (size), 16, (tag), __FILE__, __LINE__)
#define SC_FREE(p)                 sc_mem_free(p)
#define SC_NEW(T, tag)             ((T *)SC_ALLOC(sizeof(T), (tag)))
#define SC_NEW_ARRAY(T, n, tag)    ((T *)SC_ALLOC(sizeof(T) * (size_t)(n), (tag)))

/* Linear arena. Not thread-safe; one owner. */
typedef struct sc_arena {
    uint8_t   *base;
    size_t     cap;
    size_t     used;
    size_t     high_water;
    sc_mem_tag tag;
} sc_arena;

bool  sc_arena_init(sc_arena *a, size_t cap, sc_mem_tag tag);
void  sc_arena_destroy(sc_arena *a);
void *sc_arena_push(sc_arena *a, size_t size, size_t align);   /* NULL on overflow (logged) */
void *sc_arena_push_zero(sc_arena *a, size_t size, size_t align);
size_t sc_arena_mark(const sc_arena *a);
void  sc_arena_rewind(sc_arena *a, size_t mark);
void  sc_arena_reset(sc_arena *a);
#define SC_ARENA_PUSH(a, T, n) ((T *)sc_arena_push((a), sizeof(T) * (size_t)(n), _Alignof(T)))

sc_arena *sc_frame_arena(void);   /* calling thread's frame arena, reset at frame start */
sc_arena *sc_tick_arena(void);    /* main thread only, reset each tick */

/* Fixed-size block pool with generational handles. */
typedef struct sc_pool sc_pool;
sc_pool  *sc_pool_create(uint32_t elem_size, uint32_t capacity, bool thread_safe, sc_mem_tag tag);
void      sc_pool_destroy(sc_pool *p);
sc_handle sc_pool_alloc(sc_pool *p);                 /* SC_HANDLE_NULL when full */
void      sc_pool_free(sc_pool *p, sc_handle h);
void     *sc_pool_get(sc_pool *p, sc_handle h);      /* NULL if stale */
uint32_t  sc_pool_count(const sc_pool *p);

/* =================================== Logging ======================================= */

typedef enum sc_log_level {
    SC_LOG_TRACE = 0, SC_LOG_DEBUG, SC_LOG_INFO, SC_LOG_WARN, SC_LOG_ERROR, SC_LOG_FATAL
} sc_log_level;

#if defined(__GNUC__)
#  define SC_PRINTF_FMT(a, b) __attribute__((format(printf, a, b)))
#else
#  define SC_PRINTF_FMT(a, b)
#endif

void sc_log(sc_log_level lvl, const char *channel, const char *fmt, ...) SC_PRINTF_FMT(3, 4);
void sc_logv(sc_log_level lvl, const char *channel, const char *fmt, va_list ap);
/* Ring buffer access for the console UI. Returns number of lines copied (newest last). */
typedef struct sc_log_line { sc_log_level level; double time; char channel[16]; char text[240]; } sc_log_line;
uint32_t sc_log_read_recent(sc_log_line *out, uint32_t max_lines);

#define SC_LOG_I(ch, ...) sc_log(SC_LOG_INFO,  (ch), __VA_ARGS__)
#define SC_LOG_W(ch, ...) sc_log(SC_LOG_WARN,  (ch), __VA_ARGS__)
#define SC_LOG_E(ch, ...) sc_log(SC_LOG_ERROR, (ch), __VA_ARGS__)
#define SC_LOG_D(ch, ...) sc_log(SC_LOG_DEBUG, (ch), __VA_ARGS__)

/* =================================== Profiler ====================================== */
/* CPU scopes (any thread) + GPU timer queries (render backend). F3 toggles the overlay. */

typedef struct sc_prof_scope { uint32_t id; uint64_t start_ticks; } sc_prof_scope;
uint32_t      sc_prof_register(const char *name);           /* stable id for a name */
sc_prof_scope sc_prof_begin(uint32_t id);
void          sc_prof_end(sc_prof_scope s);
void          sc_prof_frame_mark(void);

#define SC_PROF_CONCAT2(a, b) a##b
#define SC_PROF_CONCAT(a, b) SC_PROF_CONCAT2(a, b)
/* v2 (proposal 0003): a static per-call-site record; the cached id is atomic (relaxed), so
 * first use of one site on several workers at once is race-free. `_Atomic` is a C11 keyword
 * (MSVC: /experimental:c11atomics, set project-wide in cmake/SCCompilerFlags.cmake).
 * sc_prof_begin_site registers the name on first use; any thread. */
#define SC_PROF_SITE_DEFINED 1
typedef struct sc_prof_site { const char *name; _Atomic uint32_t id; } sc_prof_site;
sc_prof_scope sc_prof_begin_site(sc_prof_site *site);

/* One scope per block: SC_PROFILE_BEGIN("mesh_chunk"); ... SC_PROFILE_END(); */
#define SC_PROFILE_BEGIN(name) SC_PROFILE_SCOPE_BEGIN(sc__prof_scope, name)
#define SC_PROFILE_END()       SC_PROFILE_SCOPE_END(sc__prof_scope)
/* Several scopes per block: SC_PROFILE_SCOPE_BEGIN(a, "x"); ... SC_PROFILE_SCOPE_END(a); */
#define SC_PROFILE_SCOPE_BEGIN(var, name)                                         \
    static sc_prof_site SC_PROF_CONCAT(sc__site_, var) = { (name), 0 };          \
    sc_prof_scope var = sc_prof_begin_site(&SC_PROF_CONCAT(sc__site_, var))
#define SC_PROFILE_SCOPE_END(var) sc_prof_end(var)

/* v2 (proposal 0001): per-frame stats for the F3 overlay / UI, GPU pass timings from the
 * render backend. Main thread. */
#define SC_PROF_MAX_SCOPES 256
typedef struct sc_prof_stat {
    const char *name;
    double      ms_total;      /* summed over all threads for the last completed frame */
    double      ms_main;       /* main thread only */
    uint32_t    calls;
} sc_prof_stat;
/* Copies per-scope timings of the last completed frame (sorted by ms_total desc). */
uint32_t sc_prof_frame_stats(sc_prof_stat *out, uint32_t max);
bool     sc_prof_overlay_enabled(void);   /* F3 overlay (cvar `prof_overlay`) */
/* Render backend reports each GPU pass's timer-query result once per frame. */
void     sc_prof_gpu_report(const char *pass_name, double ms);
double   sc_prof_gpu_frame_ms(void);

/* =================================== Quit ========================================== */
/* v2 (proposal 0001): ask the main loop to exit after the current frame. Any thread. */
void sc_core_request_quit(void);
bool sc_core_quit_requested(void);

/* =================================== Time ========================================== */

uint64_t sc_time_ticks(void);          /* monotonic high-res counter */
double   sc_time_ticks_to_sec(uint64_t ticks);
double   sc_time_now(void);            /* seconds since engine start */
uint64_t sc_sim_tick_index(void);      /* number of completed simulation ticks */

/* =================================== RNG =========================================== */
/* Deterministic PRNG (PCG32 or xoshiro128**). Simulation code must use this, never rand(). */
typedef struct sc_rng { uint64_t state, inc; } sc_rng;
void     sc_rng_seed(sc_rng *r, uint64_t seed, uint64_t stream);
uint32_t sc_rng_u32(sc_rng *r);
float    sc_rng_f01(sc_rng *r);                       /* [0,1) */
float    sc_rng_range(sc_rng *r, float lo, float hi);
uint64_t sc_hash64(uint64_t x);                       /* splitmix64 finaliser, pure */
uint64_t sc_hash_coords(uint64_t seed, int32_t x, int32_t y, int32_t z);   /* pure, for world gen */
/* PINNED (proposal 0005): world seeds depend on these exact formulas; never change them.
 *   sc_hash64: splitmix64 finaliser (x^=x>>30; x*=0xBF58476D1CE4E5B9; x^=x>>27;
 *              x*=0x94D049BB133111EB; x^=x>>31).
 *   sc_hash_coords: h=H(seed^0x9E3779B97F4A7C15); h=H(h^(u32)x); h=H(h^((u64)(u32)y<<21));
 *              h=H(h^((u64)(u32)z<<42)).
 *   Test vector: sc_hash_coords(1,2,3,4) == 0xC440C45BE25B0D13. */

/* =================================== Cvars ========================================= */
/* Typed configuration variables. Persisted ones (SC_CVAR_ARCHIVE) save to config/user.ini.
 * Reads are lock-free (atomic snapshot), writes main-thread only. */

typedef enum sc_cvar_type { SC_CVAR_INT, SC_CVAR_FLOAT, SC_CVAR_BOOL, SC_CVAR_STRING } sc_cvar_type;
typedef enum sc_cvar_flags {
    SC_CVAR_NONE    = 0,
    SC_CVAR_ARCHIVE = 1 << 0,   /* saved to user config */
    SC_CVAR_CHEAT   = 1 << 1,   /* only settable with cheats enabled / creative */
    SC_CVAR_WORLD   = 1 << 2,   /* stored per world/server (e.g. nukes_enabled) */
    SC_CVAR_RESTART = 1 << 3    /* takes effect on restart */
} sc_cvar_flags;

typedef struct sc_cvar sc_cvar;
sc_cvar *sc_cvar_register(const char *name, sc_cvar_type type, const char *default_value,
                          float min_value, float max_value, uint32_t flags, const char *help);
sc_cvar *sc_cvar_find(const char *name);
int32_t     sc_cvar_int(const sc_cvar *cv);
float       sc_cvar_float(const sc_cvar *cv);
bool        sc_cvar_bool(const sc_cvar *cv);
const char *sc_cvar_string(const sc_cvar *cv);
bool        sc_cvar_set(sc_cvar *cv, const char *value);   /* validates & clamps; main thread */
uint32_t    sc_cvar_modified_count(const sc_cvar *cv);     /* bumps on every change */
/* v2 (proposal 0001): enumeration for the console / settings UI. Main thread. */
uint32_t    sc_cvar_count(void);
sc_cvar    *sc_cvar_at(uint32_t i);
const char *sc_cvar_name(const sc_cvar *cv);
const char *sc_cvar_help(const sc_cvar *cv);

/* Well-known cvars (registered by their owners at startup):
 *   gore_level (int 0..3, default 1, ARCHIVE)          — gore-vfx
 *   nukes_enabled (bool, default 1, WORLD)              — nuclear-destruction
 *   r_preset (int 0..4 Potato..Ultra), r_* feature cvars — render-graphics
 *   view_distance (int chunks), fov, sensitivity        — gameplay/ui
 *   s_master, s_music, s_sfx (float 0..1)               — audio
 */

/* =================================== Config files ================================== */
/* Simple INI: [section] key = value ; comments. Hot-reloaded when the file changes. */
typedef struct sc_config sc_config;
sc_config  *sc_config_load(const char *path);
void        sc_config_free(sc_config *cfg);
const char *sc_config_get(const sc_config *cfg, const char *section, const char *key, const char *def);
float       sc_config_get_float(const sc_config *cfg, const char *section, const char *key, float def);
int32_t     sc_config_get_int(const sc_config *cfg, const char *section, const char *key, int32_t def);

/* Hot reload: callback on main thread when a watched file changes (shaders, configs). */
typedef void (*sc_file_changed_fn)(const char *path, void *user);
void sc_hotreload_watch(const char *path, sc_file_changed_fn fn, void *user);

/* =================================== Console ======================================= */
/* Commands: "/give", "/tp", "/time", "/spawn", "/nuke", "/gore", "/ragdoll_debug", ...
 * Each owner registers its own commands at startup. Executed on main thread in PRE_SIM. */

typedef void (*sc_console_cmd_fn)(int argc, const char **argv, void *user);
void sc_console_register(const char *name, sc_console_cmd_fn fn, void *user, const char *usage);
void sc_console_exec(const char *line);      /* queues; any thread */
void sc_console_print(const char *fmt, ...) SC_PRINTF_FMT(1, 2);

/* =================================== Files ========================================= */
/* Paths are UTF-8, '/'-separated, relative to the data root (assets/) or user dir (saves/). */
typedef enum sc_path_root { SC_ROOT_ASSETS, SC_ROOT_USER, SC_ROOT_ABSOLUTE } sc_path_root;
bool   sc_file_read_all(sc_path_root root, const char *path, void **out_data, size_t *out_size, sc_mem_tag tag);
bool   sc_file_write_all(sc_path_root root, const char *path, const void *data, size_t size); /* atomic rename */
bool   sc_file_exists(sc_path_root root, const char *path);
uint64_t sc_file_mtime(sc_path_root root, const char *path);

#endif /* SC_CORE_H */
