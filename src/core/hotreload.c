/*
 * hotreload.c — stat-polling file watcher (mtime + size + inode signature). Each watched
 *               file is stat()ed at most once per second (checks are staggered across files); callbacks fire on the main thread
 *               from sc_hotreload_poll(), called once per frame by sc_core_frame_begin().
 *
 * Owner: engine-core (src/core/).
 * Thread-safety: main thread only (watch, unwatch, poll). Callbacks may call watch/unwatch.
 * Paths are used as given (SC_ROOT_ABSOLUTE semantics: absolute or cwd-relative).
 */
#include "core_private.h"

#include <stdio.h>
#include <string.h>

#define HOTRELOAD_INTERVAL_SEC 1.0

typedef struct watch {
    char               path[512];
    sc_file_changed_fn fn;
    void              *user;
    uint64_t           sig;       /* sc_file_change_sig */
    double             next_check;
    bool               removed;
} watch;

static watch   *g_watches;
static uint32_t g_count, g_cap;
static bool     g_polling;   /* unwatch during poll only marks entries */

void sc_hotreload_watch(const char *path, sc_file_changed_fn fn, void *user)
{
    SC_ASSERT(sc_core_is_main_thread());
    if (!path || !fn) return;
    for (uint32_t i = 0; i < g_count; ++i) {
        watch *w = &g_watches[i];
        if (!w->removed && w->fn == fn && w->user == user && strcmp(w->path, path) == 0) return;
    }
    if (g_count == g_cap) {
        uint32_t ncap = g_cap ? g_cap * 2 : 16;
        watch *n = (watch *)SC_REALLOC(g_watches, sizeof(watch) * ncap, SC_MEM_CORE);
        if (!n) return;
        g_watches = n;
        g_cap = ncap;
    }
    watch *w = &g_watches[g_count++];
    memset(w, 0, sizeof(*w));
    snprintf(w->path, sizeof(w->path), "%s", path);
    w->fn = fn;
    w->user = user;
    w->sig = sc_file_change_sig(SC_ROOT_ABSOLUTE, path);
    /* Stagger: spread first checks over the interval so N files don't stat in one frame. */
    w->next_check = sc_time_now() + HOTRELOAD_INTERVAL_SEC * (double)(g_count % 16u) / 16.0;
}

static void compact(void)
{
    uint32_t j = 0;
    for (uint32_t i = 0; i < g_count; ++i)
        if (!g_watches[i].removed) g_watches[j++] = g_watches[i];
    g_count = j;
}

void sc_hotreload_unwatch(const char *path, sc_file_changed_fn fn, void *user)
{
    for (uint32_t i = 0; i < g_count; ++i) {
        watch *w = &g_watches[i];
        if (!w->removed && w->fn == fn && w->user == user && strcmp(w->path, path) == 0) w->removed = true;
    }
    if (!g_polling) compact();
}

void sc_hotreload_poll(double now)
{
    g_polling = true;
    /* Index loop: callbacks may append watches (realloc) — never hold a pointer across fn. */
    for (uint32_t i = 0; i < g_count; ++i) {
        if (g_watches[i].removed || now < g_watches[i].next_check) continue;
        g_watches[i].next_check = now + HOTRELOAD_INTERVAL_SEC;
        uint64_t m = sc_file_change_sig(SC_ROOT_ABSOLUTE, g_watches[i].path);
        if (m != 0 && m != g_watches[i].sig) {
            g_watches[i].sig = m;
            char path[512];
            memcpy(path, g_watches[i].path, sizeof(path));
            sc_log(SC_LOG_DEBUG, "hotreload", "changed: %s", path);
            g_watches[i].fn(path, g_watches[i].user);
        }
    }
    g_polling = false;
    compact();
}

uint32_t sc_hotreload_watch_count(void) { return g_count; }

void sc_hotreload_shutdown(void)
{
    SC_FREE(g_watches);
    g_watches = NULL;
    g_count = g_cap = 0;
}
