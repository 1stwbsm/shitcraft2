/*
 * time.c — Monotonic high-resolution clock and the simulation tick counter.
 *
 * Owner: engine-core (src/core/).
 * Thread-safety: all readers any thread. sc_time_init and tick advancement: main thread.
 *   The completed-tick counter is published with release (sc_core_tick_end) and read with
 *   acquire so a job that observes tick N also observes the state committed by tick N.
 * Simulation code must use sc_sim_tick_index()/SC_TICK_DT, never wall-clock time.
 */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#  define _POSIX_C_SOURCE 200809L
#endif

#include "core_private.h"
#include "atomic.h"

#if defined(_WIN32)
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#else
#  include <time.h>
#endif

/* Written once by sc_time_init on main before any other thread exists. */
static uint64_t            g_start_ticks;
static SC_ATOMIC(uint64_t) g_sim_ticks;

uint64_t sc_time_ticks(void)
{
#if defined(_WIN32)
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (uint64_t)c.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
#endif
}

#if defined(_WIN32)
static double g_ticks_per_sec;
#endif

double sc_time_ticks_to_sec(uint64_t ticks)
{
#if defined(_WIN32)
    return (double)ticks / g_ticks_per_sec;
#else
    return (double)ticks * 1e-9;
#endif
}

void sc_time_init(void)
{
#if defined(_WIN32)
    LARGE_INTEGER q;
    QueryPerformanceFrequency(&q);
    g_ticks_per_sec = (double)q.QuadPart;
#endif
    if (!g_start_ticks) g_start_ticks = sc_time_ticks();
}

double sc_time_now(void)
{
    uint64_t start = g_start_ticks;
    if (!start) return 0.0;   /* before sc_core_init */
    return sc_time_ticks_to_sec(sc_time_ticks() - start);
}

uint64_t sc_sim_tick_index(void) { return sc_atomic_load_acquire(&g_sim_ticks); }

void sc_core_tick_end(void)
{
    /* release: see header comment. */
    atomic_fetch_add_explicit(&g_sim_ticks, 1u, memory_order_release);
}
