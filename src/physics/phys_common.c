/*
 * phys_common.c — Shared physics helpers: input validation and warn-once logging.
 *
 * Owner: physics (src/physics/).
 * Thread-safety: phys_warn_invalid may be called from any thread (one atomic bitmask; each
 *   site logs at most once per process). Validation helpers are pure.
 */
#include "phys_math_internal.h"
#include "sc/sc_core.h"

#include <stdatomic.h>

static atomic_uint g_warned;

void phys_warn_invalid(uint32_t site_bit, const char *what)
{
    uint32_t prev = atomic_fetch_or(&g_warned, site_bit);
    if (!(prev & site_bit)) SC_LOG_W("physics", "rejected non-finite / out-of-range input: %s (logged once)", what);
}
