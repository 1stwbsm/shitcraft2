/*
 * log.c — Logging: ring buffer (feeds the console), stdout/stderr echo, and a log file.
 *
 * Owner: engine-core (src/core/).
 * Thread-safety: sc_log/sc_logv/sc_log_read_recent from any thread. The ring buffer is
 *   protected by `g_ring_lock` (leaf spinlock; held only for a memcpy). stdout and the log
 *   file are written outside the lock (stdio streams lock internally), so lines from different
 *   threads never interleave mid-line. Init/shutdown/open_file: main thread.
 * Never allocates (works before core init and inside the allocator's error paths).
 */
#include "core_private.h"
#include "atomic.h"

#include <stdio.h>
#include <string.h>

#define LOG_RING_LINES 1024u

static sc_log_line         g_ring[LOG_RING_LINES];
static uint64_t            g_ring_total;            /* guarded by g_ring_lock */
static atomic_flag         g_ring_lock = ATOMIC_FLAG_INIT;
static SC_ATOMIC(int)      g_min_level = SC_LOG_INFO;
static SC_ATOMIC(bool)     g_stdout = true;
static SC_ATOMIC(uint64_t) g_total;
static FILE               *g_file;   /* set/cleared on main while no other thread logs */

static const char *const k_level_names[] = { "TRACE", "DEBUG", "INFO", "WARN", "ERROR", "FATAL" };
static const char k_level_chars[] = "TDIWEF";

const char *sc_log_level_name(sc_log_level lvl)
{
    return (unsigned)lvl <= SC_LOG_FATAL ? k_level_names[lvl] : "?";
}

void sc_log_init(sc_log_level min_level, bool to_stdout)
{
    /* relaxed: configuration flags, no dependent data. */
    sc_atomic_store_relaxed(&g_min_level, (int)min_level);
    sc_atomic_store_relaxed(&g_stdout, to_stdout);
}

void sc_log_set_level(sc_log_level lvl) { sc_atomic_store_relaxed(&g_min_level, (int)lvl); }
void sc_log_set_stdout(bool enabled)    { sc_atomic_store_relaxed(&g_stdout, enabled); }

bool sc_log_open_file(const char *abs_path)
{
    if (g_file) { fclose(g_file); g_file = NULL; }
    if (!abs_path || !*abs_path) return true;
    sc_file_mkdirs_for(abs_path);
    g_file = fopen(abs_path, "w");
    if (!g_file) {
        sc_log(SC_LOG_WARN, "log", "cannot open log file '%s'", abs_path);
        return false;
    }
    return true;
}

void sc_log_shutdown(void)
{
    if (g_file) { fflush(g_file); fclose(g_file); g_file = NULL; }
    fflush(stdout);
}

uint64_t sc_log_total_lines(void) { return sc_atomic_load_relaxed(&g_total); }

void sc_logv(sc_log_level lvl, const char *channel, const char *fmt, va_list ap)
{
    if ((int)lvl < sc_atomic_load_relaxed(&g_min_level)) return;
    if ((unsigned)lvl > SC_LOG_FATAL) lvl = SC_LOG_FATAL;

    sc_log_line line;
    line.level = lvl;
    line.time = sc_time_now();
    snprintf(line.channel, sizeof(line.channel), "%s", channel ? channel : "-");
    vsnprintf(line.text, sizeof(line.text), fmt, ap);

    while (atomic_flag_test_and_set_explicit(&g_ring_lock, memory_order_acquire)) sc_cpu_pause();
    g_ring[g_ring_total % LOG_RING_LINES] = line;
    g_ring_total++;
    atomic_flag_clear_explicit(&g_ring_lock, memory_order_release);
    sc_atomic_add_relaxed(&g_total, 1u);

    char out[320];
    snprintf(out, sizeof(out), "[%9.3f] %c %-8s %s\n", line.time, k_level_chars[lvl],
             line.channel, line.text);
    if (sc_atomic_load_relaxed(&g_stdout)) {
        FILE *s = lvl >= SC_LOG_WARN ? stderr : stdout;
        fputs(out, s);
        if (lvl >= SC_LOG_ERROR) fflush(s);
    }
    FILE *f = g_file;
    if (f) {
        fputs(out, f);
        if (lvl >= SC_LOG_WARN) fflush(f);
    }
}

void sc_log(sc_log_level lvl, const char *channel, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    sc_logv(lvl, channel, fmt, ap);
    va_end(ap);
}

uint32_t sc_log_read_recent(sc_log_line *out, uint32_t max_lines)
{
    if (!out || max_lines == 0) return 0;
    while (atomic_flag_test_and_set_explicit(&g_ring_lock, memory_order_acquire)) sc_cpu_pause();
    uint64_t total = g_ring_total;
    uint64_t avail = total < LOG_RING_LINES ? total : LOG_RING_LINES;
    uint32_t n = (uint32_t)(avail < max_lines ? avail : max_lines);
    for (uint32_t i = 0; i < n; ++i) out[i] = g_ring[(total - n + i) % LOG_RING_LINES];
    atomic_flag_clear_explicit(&g_ring_lock, memory_order_release);
    return n;
}
