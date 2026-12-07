/*
 * core_private.h — Engine-internal core API: lifecycle, frame/tick hooks, introspection used by
 *                  the main loop, the debug overlay/console UI and engine-core tests.
 *
 * Owner: engine-core (src/core/). NOT a cross-module contract: other modules must not include
 *        this file. Functions that other modules need are proposed for sc_core.h in
 *        docs/contracts/proposals/0001-engine-lifecycle-and-headless.md.
 * Thread-safety: as annotated per function ("main" = main thread only).
 */
#ifndef SC_CORE_PRIVATE_H
#define SC_CORE_PRIVATE_H

#include "sc/sc_core.h"

/* ================================ lifecycle ======================================== */
typedef struct sc_core_desc {
    const char  *user_dir;      /* root for SC_ROOT_USER (config/, logs/, saves/); default "." */
    const char  *assets_dir;    /* root for SC_ROOT_ASSETS; default "assets" */
    const char  *log_file;      /* relative to user_dir; NULL = "logs/shitcraft2.log", "" = none */
    sc_log_level log_level;     /* minimum level that is recorded (default INFO) */
    bool         log_stdout;    /* echo to stdout/stderr */
    bool         load_user_config;   /* read config/user.ini cvar values at init */
} sc_core_desc;

void   sc_core_desc_defaults(sc_core_desc *d);
bool   sc_core_init(const sc_core_desc *desc);        /* main; also marks the main thread */
/* Saves archived cvars (if requested), tears down core, reports leaks.
 * Returns the number of leaked heap blocks (0 = clean). main */
size_t sc_core_shutdown(bool save_user_config);

void     sc_core_frame_begin(void);    /* main: frame index++, frame arena reset, prof frame mark, hot-reload poll */
void     sc_core_tick_begin(void);     /* main: tick arena reset */
void     sc_core_tick_end(void);       /* main: completed tick counter++ */
uint64_t sc_core_frame_index(void);    /* any thread (acquire) */
bool     sc_core_is_main_thread(void); /* any thread */
void     sc_core_request_quit(void);   /* any thread */
bool     sc_core_quit_requested(void); /* any thread */

/* ================================ memory =========================================== */
size_t sc_mem_tag_peak(sc_mem_tag tag);
size_t sc_mem_live_blocks(void);              /* tracked builds; 0 otherwise */
size_t sc_mem_total_bytes(void);
/* Logs live blocks (file:line) and returns how many there were. */
size_t sc_mem_report_leaks_count(void);
bool   sc_mem_tracking_enabled(void);
/* Large page-granular blocks straight from the OS (mmap / VirtualAlloc), 2 MiB aligned and
 * advised for transparent huge pages where available. For big long-lived pools (ECS chunk
 * slabs, later world/voxel arenas). Size is rounded up to 2 MiB. Counted in the tag stats;
 * not in the tracked-heap leak list (callers own the lifetime). Any thread. */
void  *sc_mem_alloc_pages(size_t size, sc_mem_tag tag);
void   sc_mem_free_pages(void *p, size_t size, sc_mem_tag tag);

/* Per-thread frame arenas. Workers/IO thread call this before each job so a job's frame
 * memory is stable for the duration of the job and recycled at frame boundaries. */
void sc_frame_arena_thread_sync(void);
/* Worker/IO thread exit: destroys the calling thread's frame arena (if any). */
void sc_frame_arena_thread_release(void);
void sc_frame_arenas_shutdown(void);
void sc_tick_arena_init(void);

/* ================================ logging ========================================== */
void sc_log_init(sc_log_level min_level, bool to_stdout);
bool sc_log_open_file(const char *abs_path);
void sc_log_shutdown(void);
void sc_log_set_level(sc_log_level lvl);
void sc_log_set_stdout(bool enabled);
uint64_t sc_log_total_lines(void);   /* monotonic counter of lines ever logged (console scroll) */
const char *sc_log_level_name(sc_log_level lvl);

/* ================================ time ============================================= */
void sc_time_init(void);

/* ================================ profiler ========================================= */
#define SC_PROF_MAX_SCOPES 256
typedef struct sc_prof_stat {
    const char *name;
    double      ms_total;      /* summed over all threads for the last completed frame */
    double      ms_main;       /* main thread only */
    uint32_t    calls;
} sc_prof_stat;
/* Proposal 0003 (approved with changes; the Lead moves this into sc_core.h): a static
 * per-call-site record. `_Atomic` is a C11 keyword, so the macro needs no <stdatomic.h>.
 * sc_prof_begin_site registers the name on first use (relaxed load/store of `id`: the
 * registry is internally locked and idempotent, the id is the only datum published). */
#ifndef SC_PROF_SITE_DEFINED
#define SC_PROF_SITE_DEFINED 1
typedef struct sc_prof_site { const char *name; _Atomic uint32_t id; } sc_prof_site;
sc_prof_scope sc_prof_begin_site(sc_prof_site *site);
#endif
#ifndef SC_PROFILE_SCOPE_BEGIN
/* Several scopes per block: SC_PROFILE_SCOPE_BEGIN(a, "x"); ... SC_PROFILE_SCOPE_END(a); */
#define SC_PROFILE_SCOPE_BEGIN(var, name)                                         \
    static sc_prof_site SC_PROF_CONCAT(sc__site_, var) = { (name), 0 };          \
    sc_prof_scope var = sc_prof_begin_site(&SC_PROF_CONCAT(sc__site_, var))
#define SC_PROFILE_SCOPE_END(var) sc_prof_end(var)
#endif
void     sc_prof_init(void);
void     sc_prof_shutdown(void);
void     sc_prof_thread_begin(const char *thread_name);   /* registers calling thread */
/* Copies per-scope timings of the last completed frame (sorted by ms_total desc). main */
uint32_t sc_prof_frame_stats(sc_prof_stat *out, uint32_t max);
double   sc_prof_last_frame_ms(void);
/* Capture every scope event for the next `frames` frames (into per-thread buffers). main */
void     sc_prof_capture_begin(uint32_t frames);
bool     sc_prof_capture_active(void);
/* Writes "thread,scope,frame,start_us,dur_us" rows; call when capture finished. main */
bool     sc_prof_export_csv(const char *abs_path);
/* F3 overlay toggle (cvar `prof_overlay`). main */
bool     sc_prof_overlay_enabled(void);
void     sc_prof_overlay_toggle(void);
/* GPU timings are produced by the render backend's RHI timer queries. Until render-graphics
 * lands this is a stub: sc_prof_gpu_report is accepted and stored, frame_ms returns the
 * last reported total (0 when nothing reports). main */
void     sc_prof_gpu_report(const char *pass_name, double ms);
double   sc_prof_gpu_frame_ms(void);
/* Capture `frames` frames, then export automatically to abs_path at the end of capture. main */
void     sc_prof_capture_to_csv(uint32_t frames, const char *abs_path);

/* ================================ cvars ============================================ */
void        sc_cvars_init(void);
void        sc_cvars_shutdown(void);
uint32_t    sc_cvar_count(void);
sc_cvar    *sc_cvar_at(uint32_t i);
const char *sc_cvar_name(const sc_cvar *cv);
const char *sc_cvar_help(const sc_cvar *cv);
sc_cvar_type sc_cvar_get_type(const sc_cvar *cv);
uint32_t    sc_cvar_flags_of(const sc_cvar *cv);
/* Formats the current value into buf. Returns buf. */
const char *sc_cvar_to_string(const sc_cvar *cv, char *buf, size_t n);
/* Apply "[cvars]" section of an INI; unknown names are kept and applied on registration. */
bool        sc_cvar_load_archive(const char *abs_path);
bool        sc_cvar_save_archive(const char *abs_path);   /* atomic write of ARCHIVE cvars */
void        sc_cvar_set_cheats(bool enabled);
bool        sc_cvar_cheats(void);

/* ================================ config =========================================== */
/* Parse INI text (for tests and in-memory configs). */
sc_config  *sc_config_parse(const char *text, size_t len, const char *debug_name);
uint32_t    sc_config_count(const sc_config *cfg);
bool        sc_config_entry(const sc_config *cfg, uint32_t i, const char **section,
                            const char **key, const char **value);

/* ================================ hot reload ======================================= */
void sc_hotreload_poll(double now_sec);     /* main; each file checked at most 1x/s */
void sc_hotreload_unwatch(const char *path, sc_file_changed_fn fn, void *user);
void sc_hotreload_shutdown(void);
uint32_t sc_hotreload_watch_count(void);

/* ================================ console ========================================== */
#define SC_CONSOLE_MAX_ARGS 32
void     sc_console_init(void);
void     sc_console_shutdown(void);
/* Executes all queued command lines (PRE_SIM). main */
void     sc_console_update(void);
/* Execute a line right now (main). Returns false if the command is unknown. */
bool     sc_console_exec_now(const char *line);
/* Splits a line into argv (quotes, backslash escapes, optional leading '/').
 * `storage` receives the NUL-separated tokens. Returns argc (<= max_args). Pure. */
int      sc_console_tokenize(const char *line, char *storage, size_t storage_size,
                             const char **argv, int max_args);
float    sc_console_timescale(void);   /* value of the `timescale` cvar */

/* Console UI line editor (input text, history, tab completion). main */
bool        sc_console_ui_open(void);
void        sc_console_ui_toggle(void);
void        sc_console_ui_set_open(bool open);
void        sc_console_ui_text(const char *utf8);
/* Key codes: SC_CONKEY_* below. */
void        sc_console_ui_key(int key, bool ctrl);
const char *sc_console_ui_line(uint32_t *cursor);
int         sc_console_ui_scroll(void);
/* Tab completion helper, pure over the registry: fills `out` with the completed line. */
uint32_t    sc_console_complete(const char *prefix, char *out, size_t out_size);
enum {
    SC_CONKEY_ENTER = 1, SC_CONKEY_BACKSPACE, SC_CONKEY_DELETE, SC_CONKEY_LEFT, SC_CONKEY_RIGHT,
    SC_CONKEY_HOME, SC_CONKEY_END, SC_CONKEY_UP, SC_CONKEY_DOWN, SC_CONKEY_TAB,
    SC_CONKEY_PAGEUP, SC_CONKEY_PAGEDOWN, SC_CONKEY_ESCAPE
};

/* ================================ files ============================================ */
void   sc_file_set_root(sc_path_root root, const char *dir);
/* Resolves root+path into out. Returns false if it does not fit. */
bool   sc_file_resolve(sc_path_root root, const char *path, char *out, size_t out_size);
bool   sc_file_mkdirs_for(const char *abs_file_path);   /* mkdir -p of the parent directory */
bool   sc_file_remove(sc_path_root root, const char *path);
/* Change signature for hot reload: hash of (mtime, size, inode); 0 if the file is missing.
 * mtime alone misses quick successive saves (kernel timestamps are jiffy-coarse). */
uint64_t sc_file_change_sig(sc_path_root root, const char *path);

/* ================================ fixed timestep =================================== */
/* Fixed-step accumulator (Fiedler, "Fix Your Timestep!"). Pure value type: deterministic for
 * a given sequence of frame times. Thread-safety: single owner (main loop). */
typedef struct sc_timestep {
    double   dt;              /* fixed step, seconds (SC_TICK_DT) */
    double   accumulator;     /* unsimulated time, seconds */
    uint32_t max_ticks;       /* spiral-of-death clamp per frame (5) */
    double   max_frame_sec;   /* frame times above this are clamped first (0.25 s) */
    double   dropped_sec;     /* total time discarded by the clamps */
    uint64_t total_ticks;     /* ticks handed out so far */
    uint32_t clamp_events;    /* frames where the tick clamp dropped time */
    double   warn_wall_sec;   /* wall time accumulated since the last clamp warning */
    uint32_t warn_suppressed; /* clamp events not yet reported (rate-limited log) */
} sc_timestep;
void     sc_timestep_init(sc_timestep *ts, double dt, uint32_t max_ticks);
/* Adds frame_sec * timescale to the accumulator; returns how many ticks to run now. */
uint32_t sc_timestep_advance(sc_timestep *ts, double frame_sec, double timescale);
/* Interpolation factor in [0,1) between the previous and current sim state. */
float    sc_timestep_alpha(const sc_timestep *ts);

/* ================================ jobs (internal) ================================== */
/* Number of per-thread buffer slots other systems should allocate for "one buffer per
 * thread": index 0 = main, 1..N workers. Foreign threads (IO, audio, tests) map to -1 and
 * must use a shared, locked fallback. */
uint32_t sc_jobs_thread_slots(void);
bool     sc_jobs_running(void);
typedef struct sc_jobs_stats {
    uint64_t executed, stolen, inline_overflow, sleeps;
} sc_jobs_stats;
void     sc_jobs_get_stats(sc_jobs_stats *out);

/* ================================ events (internal) ================================ */
bool     sc_events__running(void);
uint64_t sc_events_dispatched_total(void);
uint32_t sc_events_pending(void);   /* main; approximate (buffers may be appended concurrently) */

#endif /* SC_CORE_PRIVATE_H */
