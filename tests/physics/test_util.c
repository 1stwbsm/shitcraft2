/*
 * test_util.c — Physics test harness helpers: check counters, summary, wall-clock timer for
 *   benchmarks, and core start/stop that uses the real sc_core when it is linked
 *   (SC_PHYS_TEST_REAL_CORE) or the core shim otherwise.
 *
 * Owner: physics (tests/physics/). Test-only. Portable C17 (timespec_get, MSVC-safe).
 * Thread-safety: single-threaded tests.
 */
#include "shim.h"
#include "sc/sc_core.h"

#include <time.h>

#if defined(SC_PHYS_TEST_REAL_CORE)
#  include "sc/sc_engine.h"
#else
size_t core_shim_live_bytes(void);
#endif

int g_test_failures = 0;
int g_test_checks = 0;

int test_summary(const char *suite)
{
    printf("%s: %d checks, %d failures\n", suite, g_test_checks, g_test_failures);
    return g_test_failures ? 1 : 0;
}

double shim_now_ms(void)   /* benchmarks only: never used by simulation code */
{
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec * 1e-6;
}

void test_core_init(void)
{
#if defined(SC_PHYS_TEST_REAL_CORE)
    sc_core_desc d;
    sc_core_desc_defaults(&d);
    d.log_file = "";
    d.log_stdout = false;
    d.load_user_config = false;
    if (!sc_core_init(&d)) { fprintf(stderr, "sc_core_init failed\n"); exit(2); }
#endif
}

size_t test_core_shutdown(void)
{
#if defined(SC_PHYS_TEST_REAL_CORE)
    return sc_core_shutdown(false);
#else
    sc_mem_report_leaks();
    return core_shim_live_bytes();
#endif
}
