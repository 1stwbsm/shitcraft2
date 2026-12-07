/*
 * profiler.c — CPU profiler: named scopes on any thread, per-frame aggregation for the F3
 *              overlay, and an N-frame event capture exportable to CSV.
 *
 * Owner: engine-core (src/core/).
 * Design:
 *   - Each thread that profiles gets a prof_thread record (TLS, created lazily) holding
 *     per-scope accumulators (atomic ns + call counts). The owner thread fetch_adds into them;
 *     the main thread exchanges them to zero at sc_prof_frame_mark(). All relaxed: these are
 *     independent statistics, nothing else is published through them.
 *   - Capture: each registered thread owns ONE event buffer, allocated by main on the first
 *     capture and published (release) before `g_capture_on` is raised (release); it is reused
 *     by every later capture and freed at shutdown (bounded memory however many captures run).
 *     Each capture bumps `g_capture_gen`. Only the owner thread writes its buffer: when it
 *     sees a new generation it resets `count` itself, then publishes `gen` (release); it then
 *     writes each event and publishes `count` (release). The exporter (main, only while no
 *     capture is active) reads `gen` (acquire) and ignores buffers from older generations,
 *     then reads `count` (acquire) and only events below it. A late writer that saw
 *     `g_capture_on` just before it dropped writes only at/above the published count, which
 *     the exporter never reads.
 * Thread-safety: begin/end/register any thread. frame_mark, frame_stats, capture, export:
 *   main thread. Locks: `g_lock` (leaf spinlock) guards scope-name and thread registration.
 */
#include "core_private.h"
#include "atomic.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PROF_MAX_THREADS 64
#define PROF_CAPTURE_EVENTS (1u << 17)

typedef struct prof_event { uint64_t start, end; uint32_t id; uint32_t frame; } prof_event;

typedef struct prof_buffer {
    prof_event          *events;
    uint32_t             cap;
    SC_ATOMIC(uint32_t)  count;
    SC_ATOMIC(uint32_t)  gen;    /* capture generation the contents belong to (owner writes) */
} prof_buffer;

typedef struct prof_thread {
    char                    name[32];
    bool                    is_main;
    SC_ATOMIC(uint64_t)     accum[SC_PROF_MAX_SCOPES];
    SC_ATOMIC(uint32_t)     calls[SC_PROF_MAX_SCOPES];
    SC_ATOMIC(prof_buffer *) capture;
} prof_thread;

static atomic_flag        g_lock = ATOMIC_FLAG_INIT;
static const char        *g_scope_names[SC_PROF_MAX_SCOPES];   /* [0] unused */
static SC_ATOMIC(uint32_t) g_scope_count = 1;
static prof_thread       *g_threads[PROF_MAX_THREADS];
static SC_ATOMIC(uint32_t) g_thread_count;
static SC_THREAD_LOCAL prof_thread *t_prof;

static SC_ATOMIC(bool)    g_capture_on;
static SC_ATOMIC(uint32_t) g_frame_counter;
static uint32_t           g_capture_end_frame;
static uint64_t           g_capture_start_ticks;
static SC_ATOMIC(uint32_t) g_capture_gen;
static char               g_capture_export_path[512];

static sc_prof_stat       g_last_stats[SC_PROF_MAX_SCOPES];
static uint32_t           g_last_stats_count;
static uint64_t           g_last_mark_ticks;
static double             g_last_frame_ms;

static sc_cvar           *g_cv_overlay;
static double             g_gpu_last_ms;

static void lock(void)   { while (atomic_flag_test_and_set_explicit(&g_lock, memory_order_acquire)) sc_cpu_pause(); }
static void unlock(void) { atomic_flag_clear_explicit(&g_lock, memory_order_release); }

uint32_t sc_prof_register(const char *name)
{
    lock();
    uint32_t n = atomic_load_explicit(&g_scope_count, memory_order_relaxed);
    for (uint32_t i = 1; i < n; ++i) {
        if (g_scope_names[i] == name || strcmp(g_scope_names[i], name) == 0) { unlock(); return i; }
    }
    uint32_t id = 0;
    if (n < SC_PROF_MAX_SCOPES) {
        g_scope_names[n] = name;   /* names must be string literals / static storage */
        id = n;
        /* release: name pointer visible before the new count (frame_mark reads acquire). */
        atomic_store_explicit(&g_scope_count, n + 1, memory_order_release);
    }
    unlock();
    if (!id) sc_log(SC_LOG_WARN, "prof", "too many profiler scopes; '%s' ignored", name);
    return id;
}

static prof_thread *thread_rec(void)
{
    prof_thread *t = t_prof;
    if (SC_LIKELY(t)) return t;
    sc_prof_thread_begin(NULL);
    return t_prof;
}

void sc_prof_thread_begin(const char *thread_name)
{
    if (t_prof) {
        if (thread_name) snprintf(t_prof->name, sizeof(t_prof->name), "%s", thread_name);
        return;
    }
    prof_thread *t = SC_NEW(prof_thread, SC_MEM_CORE);
    if (!t) return;
    memset(t, 0, sizeof(*t));
    t->is_main = sc_core_is_main_thread();
    lock();
    uint32_t n = atomic_load_explicit(&g_thread_count, memory_order_relaxed);
    if (n >= PROF_MAX_THREADS) { unlock(); SC_FREE(t); return; }
    if (thread_name) snprintf(t->name, sizeof(t->name), "%s", thread_name);
    else snprintf(t->name, sizeof(t->name), "%s%u", t->is_main ? "main" : "thread", n);
    g_threads[n] = t;
    /* release: record fully initialised before main can see it via the count. */
    atomic_store_explicit(&g_thread_count, n + 1, memory_order_release);
    unlock();
    t_prof = t;
}

sc_prof_scope sc_prof_begin(uint32_t id)
{
    sc_prof_scope s;
    s.id = id;
    s.start_ticks = sc_time_ticks();
    return s;
}

sc_prof_scope sc_prof_begin_site(sc_prof_site *site)
{
    /* relaxed: racing first uses both call the idempotent, internally locked registry and
     * store the same id; nothing else is published through it. */
    uint32_t id = atomic_load_explicit(&site->id, memory_order_relaxed);
    if (SC_UNLIKELY(id == 0)) {
        id = sc_prof_register(site->name);
        atomic_store_explicit(&site->id, id, memory_order_relaxed);
    }
    return sc_prof_begin(id);
}

void sc_prof_end(sc_prof_scope s)
{
    uint64_t end = sc_time_ticks();
    if (s.id == 0 || s.id >= SC_PROF_MAX_SCOPES) return;
    prof_thread *t = thread_rec();
    if (!t) return;
    atomic_fetch_add_explicit(&t->accum[s.id], end - s.start_ticks, memory_order_relaxed);
    atomic_fetch_add_explicit(&t->calls[s.id], 1u, memory_order_relaxed);
    if (SC_UNLIKELY(atomic_load_explicit(&g_capture_on, memory_order_acquire))) {
        prof_buffer *b = atomic_load_explicit(&t->capture, memory_order_acquire);
        if (b) {
            /* acquire: pairs with capture_begin's release so the new generation number is
             * seen together with the buffer it applies to. */
            uint32_t cg = atomic_load_explicit(&g_capture_gen, memory_order_acquire);
            if (atomic_load_explicit(&b->gen, memory_order_relaxed) != cg) {   /* owner-only writer of gen */
                atomic_store_explicit(&b->count, 0u, memory_order_relaxed);
                /* release: the reset is ordered before the generation the exporter checks. */
                atomic_store_explicit(&b->gen, cg, memory_order_release);
            }
            uint32_t i = atomic_load_explicit(&b->count, memory_order_relaxed);   /* owner-only writer */
            if (i < b->cap) {
                b->events[i] = (prof_event){ s.start_ticks, end, s.id,
                                             atomic_load_explicit(&g_frame_counter, memory_order_relaxed) };
                atomic_store_explicit(&b->count, i + 1, memory_order_release);
            }
        }
    }
}

void sc_prof_init(void)
{
    g_cv_overlay = sc_cvar_register("prof_overlay", SC_CVAR_BOOL, "0", 0.0f, 0.0f, SC_CVAR_NONE,
                                    "F3 profiler overlay (CPU scopes per frame)");
    g_last_mark_ticks = sc_time_ticks();
    sc_prof_thread_begin("main");
}

void sc_prof_frame_mark(void)
{
    uint64_t now = sc_time_ticks();
    g_last_frame_ms = sc_time_ticks_to_sec(now - g_last_mark_ticks) * 1000.0;
    g_last_mark_ticks = now;

    uint32_t nscopes = atomic_load_explicit(&g_scope_count, memory_order_acquire);
    uint32_t nthreads = atomic_load_explicit(&g_thread_count, memory_order_acquire);
    sc_prof_stat stats[SC_PROF_MAX_SCOPES];
    memset(stats, 0, sizeof(stats));
    for (uint32_t ti = 0; ti < nthreads; ++ti) {
        prof_thread *t = g_threads[ti];
        for (uint32_t i = 1; i < nscopes; ++i) {
            uint64_t ns = atomic_exchange_explicit(&t->accum[i], 0u, memory_order_relaxed);
            uint32_t c = atomic_exchange_explicit(&t->calls[i], 0u, memory_order_relaxed);
            double ms = sc_time_ticks_to_sec(ns) * 1000.0;
            stats[i].ms_total += ms;
            if (t->is_main) stats[i].ms_main += ms;
            stats[i].calls += c;
        }
    }
    uint32_t out = 0;
    for (uint32_t i = 1; i < nscopes; ++i) {
        if (!stats[i].calls) continue;
        stats[i].name = g_scope_names[i];
        g_last_stats[out++] = stats[i];
    }
    /* insertion sort by ms_total desc (small n) */
    for (uint32_t i = 1; i < out; ++i) {
        sc_prof_stat k = g_last_stats[i];
        uint32_t j = i;
        while (j > 0 && g_last_stats[j - 1].ms_total < k.ms_total) { g_last_stats[j] = g_last_stats[j - 1]; j--; }
        g_last_stats[j] = k;
    }
    g_last_stats_count = out;

    uint32_t frame = atomic_fetch_add_explicit(&g_frame_counter, 1u, memory_order_relaxed) + 1;
    if (atomic_load_explicit(&g_capture_on, memory_order_relaxed) && frame >= g_capture_end_frame) {
        atomic_store_explicit(&g_capture_on, false, memory_order_release);
        sc_log(SC_LOG_INFO, "prof", "capture finished");
        if (g_capture_export_path[0]) {
            if (sc_prof_export_csv(g_capture_export_path))
                sc_log(SC_LOG_INFO, "prof", "wrote %s", g_capture_export_path);
            g_capture_export_path[0] = '\0';
        }
    }
}

uint32_t sc_prof_frame_stats(sc_prof_stat *out, uint32_t max)
{
    uint32_t n = SC_MIN(max, g_last_stats_count);
    memcpy(out, g_last_stats, sizeof(sc_prof_stat) * n);
    return n;
}

double sc_prof_last_frame_ms(void) { return g_last_frame_ms; }

void sc_prof_capture_begin(uint32_t frames)
{
    if (atomic_load_explicit(&g_capture_on, memory_order_relaxed)) return;
    uint32_t nthreads = atomic_load_explicit(&g_thread_count, memory_order_acquire);
    /* relaxed: main is the only writer; published by the g_capture_gen/g_capture_on releases. */
    uint32_t gen = atomic_load_explicit(&g_capture_gen, memory_order_relaxed) + 1u;
    if (gen == 0) gen = 1;   /* 0 = "never written" */
    for (uint32_t ti = 0; ti < nthreads; ++ti) {
        if (atomic_load_explicit(&g_threads[ti]->capture, memory_order_relaxed)) continue;   /* reuse */
        prof_buffer *b = SC_NEW(prof_buffer, SC_MEM_CORE);
        if (!b) continue;
        b->events = SC_NEW_ARRAY(prof_event, PROF_CAPTURE_EVENTS, SC_MEM_CORE);
        b->cap = b->events ? PROF_CAPTURE_EVENTS : 0;
        atomic_init(&b->count, 0u);
        atomic_init(&b->gen, 0u);
        /* release: buffer initialised before the owner can load it (acquire). */
        atomic_store_explicit(&g_threads[ti]->capture, b, memory_order_release);
    }
    /* release: pairs with the owner's acquire in sc_prof_end. */
    atomic_store_explicit(&g_capture_gen, gen, memory_order_release);
    g_capture_start_ticks = sc_time_ticks();
    g_capture_end_frame = atomic_load_explicit(&g_frame_counter, memory_order_relaxed) + frames;
    atomic_store_explicit(&g_capture_on, true, memory_order_release);
    sc_log(SC_LOG_INFO, "prof", "capturing %u frames on %u threads", frames, nthreads);
}

void sc_prof_capture_to_csv(uint32_t frames, const char *abs_path)
{
    snprintf(g_capture_export_path, sizeof(g_capture_export_path), "%s", abs_path ? abs_path : "");
    sc_prof_capture_begin(frames);
}

bool sc_prof_capture_active(void) { return atomic_load_explicit(&g_capture_on, memory_order_relaxed); }

bool sc_prof_export_csv(const char *abs_path)
{
    size_t cap = 1 << 20, len = 0;
    char *out = (char *)SC_ALLOC(cap, SC_MEM_TEMP);
    if (!out) return false;
    if (atomic_load_explicit(&g_capture_on, memory_order_relaxed)) {
        SC_FREE(out);
        sc_log(SC_LOG_WARN, "prof", "export refused: capture still running");
        return false;
    }
    uint32_t cg = atomic_load_explicit(&g_capture_gen, memory_order_relaxed);   /* main-only writer */
    len += (size_t)snprintf(out, cap, "thread,scope,frame,start_us,dur_us\n");
    uint32_t nthreads = atomic_load_explicit(&g_thread_count, memory_order_acquire);
    for (uint32_t ti = 0; ti < nthreads; ++ti) {
        prof_thread *t = g_threads[ti];
        prof_buffer *b = atomic_load_explicit(&t->capture, memory_order_acquire);
        if (!b) continue;
        /* acquire: pairs with the owner's release of gen (its count reset is visible). */
        if (atomic_load_explicit(&b->gen, memory_order_acquire) != cg) continue;   /* stale: no scope this capture */
        uint32_t n = atomic_load_explicit(&b->count, memory_order_acquire);
        for (uint32_t i = 0; i < n; ++i) {
            const prof_event *e = &b->events[i];
            if (len + 256 > cap) {
                cap *= 2;
                char *nb = (char *)SC_REALLOC(out, cap, SC_MEM_TEMP);
                if (!nb) { SC_FREE(out); return false; }
                out = nb;
            }
            double start_us = e->start >= g_capture_start_ticks ? sc_time_ticks_to_sec(e->start - g_capture_start_ticks) * 1e6 : 0.0;
            double dur_us = sc_time_ticks_to_sec(e->end - e->start) * 1e6;
            len += (size_t)snprintf(out + len, cap - len, "%s,%s,%u,%.3f,%.3f\n", t->name,
                                    g_scope_names[e->id], e->frame, start_us, dur_us);
        }
    }
    bool ok = sc_file_write_all(SC_ROOT_ABSOLUTE, abs_path, out, len);
    SC_FREE(out);
    return ok;
}

bool sc_prof_overlay_enabled(void) { return g_cv_overlay && sc_cvar_bool(g_cv_overlay); }

void sc_prof_overlay_toggle(void)
{
    if (g_cv_overlay) sc_cvar_set(g_cv_overlay, sc_cvar_bool(g_cv_overlay) ? "0" : "1");
}

/* GPU stub: the RHI timer queries (render-graphics) will call this per pass per frame. */
void sc_prof_gpu_report(const char *pass_name, double ms)
{
    (void)pass_name;
    g_gpu_last_ms = ms;
}

double sc_prof_gpu_frame_ms(void) { return g_gpu_last_ms; }

void sc_prof_shutdown(void)
{
    g_cv_overlay = NULL;
    g_gpu_last_ms = 0.0;
    /* All other threads have been joined. */
    atomic_store_explicit(&g_capture_on, false, memory_order_relaxed);
    uint32_t nthreads = atomic_load_explicit(&g_thread_count, memory_order_relaxed);
    for (uint32_t i = 0; i < nthreads; ++i) {
        prof_buffer *b = atomic_load_explicit(&g_threads[i]->capture, memory_order_relaxed);
        if (b) { SC_FREE(b->events); SC_FREE(b); }
        SC_FREE(g_threads[i]);
        g_threads[i] = NULL;
    }
    atomic_store_explicit(&g_thread_count, 0u, memory_order_relaxed);
    /* Scope ids are cached in call-site statics (SC_PROFILE_BEGIN) and names are static
     * strings, so the scope registry deliberately survives shutdown/re-init. */
    t_prof = NULL;
    g_last_stats_count = 0;
}
