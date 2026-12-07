/*
 * sc_test.h — Minimal unit-test helpers for engine-core tests (no framework dependency).
 *
 * Owner: engine-core (tests/core/). qa-tester owns the shared harness in tests/harness/.
 * Thread-safety: CHECK may be used from any thread (atomic failure counter).
 * Every test binary: argv[1] = scratch directory (user dir); exits non-zero on any failed
 * CHECK or on heap leaks reported by sc_core_shutdown.
 */
#ifndef SC_TEST_H
#define SC_TEST_H

#include "sc/sc_engine.h"
#include "core/core_private.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static _Atomic int g_test_failures;
static const char *g_test_dir = ".";

#define CHECK(c) do { if (!(c)) { \
        fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); \
        atomic_fetch_add(&g_test_failures, 1); } } while (0)
#define CHECK_EQ_INT(a, b) do { long long a_ = (long long)(a), b_ = (long long)(b); if (a_ != b_) { \
        fprintf(stderr, "%s:%d: CHECK_EQ failed: %s (%lld) != %s (%lld)\n", __FILE__, __LINE__, \
                #a, a_, #b, b_); atomic_fetch_add(&g_test_failures, 1); } } while (0)
#define CHECK_STR(a, b) do { const char *a_ = (a), *b_ = (b); if (!a_ || !b_ || strcmp(a_, b_)) { \
        fprintf(stderr, "%s:%d: CHECK_STR failed: '%s' != '%s'\n", __FILE__, __LINE__, \
                a_ ? a_ : "(null)", b_ ? b_ : "(null)"); atomic_fetch_add(&g_test_failures, 1); } } while (0)

#define RUN(fn) do { printf("[ RUN  ] %s\n", #fn); fflush(stdout); int f0_ = g_test_failures; fn(); \
        printf("[ %s ] %s\n", g_test_failures == f0_ ? " OK " : "FAIL", #fn); } while (0)

static inline void test_init(int argc, char **argv)
{
    g_test_dir = argc > 1 ? argv[1] : ".";
    sc_core_desc d;
    sc_core_desc_defaults(&d);
    d.user_dir = g_test_dir;
    d.log_file = "test.log";
    d.log_level = SC_LOG_INFO;
    d.load_user_config = false;
    if (!sc_core_init(&d)) { fprintf(stderr, "core init failed\n"); exit(2); }
}

static inline int test_finish(void)
{
    size_t leaks = sc_core_shutdown(false);
    if (leaks) { fprintf(stderr, "LEAKS: %zu blocks\n", leaks); atomic_fetch_add(&g_test_failures, 1); }
    printf("%s: %d failure(s)\n", g_test_failures ? "FAILED" : "PASSED", g_test_failures);
    return g_test_failures ? 1 : 0;
}

#endif /* SC_TEST_H */
