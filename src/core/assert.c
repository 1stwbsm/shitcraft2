/*
 * assert.c — sc_assert_fail: logs the failed expression, flushes logs, traps.
 *
 * Owner: engine-core (src/core/).
 * Thread-safety: any thread. Never returns.
 */
#include "core_private.h"

#include <stdio.h>
#include <stdlib.h>

void sc_assert_fail(const char *expr, const char *file, int line, const char *msg)
{
    sc_log(SC_LOG_FATAL, "assert", "%s:%d: assertion failed: %s%s%s", file ? file : "?", line,
           expr ? expr : "?", msg ? " -- " : "", msg ? msg : "");
    fflush(stdout);
    fflush(stderr);
#if defined(SC_DEBUG) && !defined(SC_ASSERT_NO_TRAP)
    SC_DEBUGBREAK();
#endif
    abort();
}
