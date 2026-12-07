/*
 * timestep.c — Fixed-step accumulator for the 60 Hz simulation (G. Fiedler, "Fix Your
 *              Timestep!", 2004): frame time is accumulated, whole ticks are handed out,
 *              the remainder yields the render interpolation alpha.
 *
 * Owner: engine-core (src/core/).
 * Thread-safety: an sc_timestep is a plain value owned by the main loop; no shared state.
 * Determinism: integer tick counts depend only on the sequence of (frame_sec, timescale)
 *   inputs; simulation itself only ever sees the fixed dt.
 * Spiral of death: a single frame longer than max_frame_sec (250 ms: debugger, window drag,
 *   disk stall) is clamped first; then at most max_ticks ticks run and any remaining backlog
 *   beyond one tick is dropped so the sim never tries to "catch up" forever.
 */
#include "core_private.h"

#include <math.h>

void sc_timestep_init(sc_timestep *ts, double dt, uint32_t max_ticks)
{
    ts->dt = dt > 0.0 ? dt : (double)SC_TICK_DT;
    ts->accumulator = 0.0;
    ts->max_ticks = max_ticks ? max_ticks : 5u;
    ts->max_frame_sec = 0.25;
    ts->dropped_sec = 0.0;
    ts->total_ticks = 0;
    ts->clamp_events = 0;
    ts->warn_wall_sec = 1.0;   /* first clamp warns immediately */
    ts->warn_suppressed = 0;
}

uint32_t sc_timestep_advance(sc_timestep *ts, double frame_sec, double timescale)
{
    if (!(frame_sec > 0.0)) frame_sec = 0.0;            /* also rejects NaN */
    if (!(timescale >= 0.0)) timescale = 1.0;
    ts->warn_wall_sec += frame_sec;   /* unclamped wall time, for the warning rate limit */
    if (frame_sec > ts->max_frame_sec) {
        ts->dropped_sec += frame_sec - ts->max_frame_sec;
        frame_sec = ts->max_frame_sec;
    }
    ts->accumulator += frame_sec * timescale;

    /* Small epsilon so 60 frames of exactly 1/60 s produce exactly 60 ticks despite
     * floating-point rounding in the accumulator. */
    const double eps = 1e-9;
    uint32_t ticks = 0;
    while (ts->accumulator + eps >= ts->dt && ticks < ts->max_ticks) {
        ts->accumulator -= ts->dt;
        ticks++;
    }
    if (ts->accumulator < 0.0) ts->accumulator = 0.0;
    if (ticks == ts->max_ticks && ts->accumulator >= ts->dt) {
        /* Clamp hit: keep only the sub-tick remainder so alpha stays meaningful. */
        double keep = fmod(ts->accumulator, ts->dt);
        ts->dropped_sec += ts->accumulator - keep;
        ts->accumulator = keep;
        ts->clamp_events++;
        ts->warn_suppressed++;
    }
    /* Rate-limited: at most one warning per second of wall time while the sim falls behind. */
    if (ts->warn_suppressed && ts->warn_wall_sec >= 1.0) {
        sc_log(SC_LOG_WARN, "time", "simulation falling behind: tick clamp hit %u time(s), %.3f s dropped so far",
               ts->warn_suppressed, ts->dropped_sec);
        ts->warn_suppressed = 0;
        ts->warn_wall_sec = 0.0;
    }
    ts->total_ticks += ticks;
    return ticks;
}

float sc_timestep_alpha(const sc_timestep *ts)
{
    double a = ts->accumulator / ts->dt;
    if (a < 0.0) a = 0.0;
    if (a >= 1.0) a = 0.999999;
    return (float)a;
}
