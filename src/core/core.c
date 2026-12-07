/*
 * core.c — Core lifecycle (init/shutdown order), frame/tick hooks, main-thread identity and
 *          the global quit flag.
 *
 * Owner: engine-core (src/core/).
 * Thread-safety: init/shutdown/frame/tick hooks main thread only. sc_core_frame_index,
 *   sc_core_is_main_thread, request/quit_requested any thread.
 * Init order:   time -> log -> files/roots -> log file -> cvars -> archive (+ hot-reload
 *               watch on config/user.ini) -> console -> profiler -> tick arena.
 * Shutdown:     reverse; leak report last (after every subsystem freed its memory).
 * The job system, ECS and event bus are initialised separately by the main loop.
 */
#include "core_private.h"
#include "atomic.h"

#include <stdio.h>
#include <string.h>

static SC_THREAD_LOCAL bool t_is_main;
static SC_ATOMIC(uint64_t)  g_frame_index;
static SC_ATOMIC(bool)      g_quit;
static bool                 g_inited;
static char                 g_user_ini[1024];

void sc_core_desc_defaults(sc_core_desc *d)
{
    memset(d, 0, sizeof(*d));
    d->user_dir = ".";
    d->assets_dir = "assets";
    d->log_file = NULL;
    d->log_level = SC_LOG_INFO;
    d->log_stdout = true;
    d->load_user_config = true;
}

bool sc_core_is_main_thread(void) { return t_is_main; }

/* acquire: pairs with the release increment in sc_core_frame_begin, so a thread that sees
 * frame N also sees everything main wrote before starting frame N. */
uint64_t sc_core_frame_index(void) { return atomic_load_explicit(&g_frame_index, memory_order_acquire); }

void sc_core_request_quit(void)  { atomic_store_explicit(&g_quit, true, memory_order_relaxed); }
bool sc_core_quit_requested(void){ return atomic_load_explicit(&g_quit, memory_order_relaxed); }

/* config/user.ini hot reload: re-applies [cvars] (validated, clamped, events emitted). */
static void on_user_ini_changed(const char *path, void *user)
{
    (void)user;
    sc_cvar_load_archive(path);
}

bool sc_core_init(const sc_core_desc *desc)
{
    sc_core_desc def;
    if (!desc) { sc_core_desc_defaults(&def); desc = &def; }
    t_is_main = true;
    atomic_store_explicit(&g_quit, false, memory_order_relaxed);
    sc_time_init();
    sc_log_init(desc->log_level, desc->log_stdout);
    sc_file_set_root(SC_ROOT_USER, desc->user_dir ? desc->user_dir : ".");
    sc_file_set_root(SC_ROOT_ASSETS, desc->assets_dir ? desc->assets_dir : "assets");

    const char *log_rel = desc->log_file ? desc->log_file : "logs/shitcraft2.log";
    if (*log_rel) {
        char path[1024];
        if (sc_file_resolve(SC_ROOT_USER, log_rel, path, sizeof(path))) sc_log_open_file(path);
    }
    sc_cvars_init();
    sc_file_resolve(SC_ROOT_USER, "config/user.ini", g_user_ini, sizeof(g_user_ini));
    if (desc->load_user_config && sc_file_exists(SC_ROOT_ABSOLUTE, g_user_ini))
        sc_cvar_load_archive(g_user_ini);
    sc_hotreload_watch(g_user_ini, on_user_ini_changed, NULL);
    sc_console_init();
    sc_prof_init();
    sc_tick_arena_init();
    g_inited = true;
    sc_log(SC_LOG_INFO, "core", "core initialised (mem tracking %s)", sc_mem_tracking_enabled() ? "on" : "off");
    return true;
}

size_t sc_core_shutdown(bool save_user_config)
{
    if (!g_inited) return 0;
    sc_hotreload_unwatch(g_user_ini, on_user_ini_changed, NULL);
    if (save_user_config) {
        if (sc_cvar_save_archive(g_user_ini)) sc_log(SC_LOG_INFO, "core", "saved %s", g_user_ini);
    }
    sc_console_shutdown();
    sc_hotreload_shutdown();
    sc_prof_shutdown();
    sc_frame_arenas_shutdown();
    sc_cvars_shutdown();
    size_t leaks = sc_mem_report_leaks_count();
    sc_log_shutdown();
    g_inited = false;
    return leaks;
}

void sc_core_frame_begin(void)
{
    atomic_fetch_add_explicit(&g_frame_index, 1u, memory_order_release);
    sc_frame_arena_thread_sync();   /* main: reset its frame arena */
    sc_prof_frame_mark();
    sc_hotreload_poll(sc_time_now());
}

void sc_core_tick_begin(void)
{
    sc_arena_reset(sc_tick_arena());
}
