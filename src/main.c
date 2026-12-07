/*
 * main.c — Shitcraft 2.0 entry point and frame loop (ARCHITECTURE §4): fixed 60 Hz simulation
 *          with an accumulator, ≤5 ticks/frame spiral-of-death clamp, interpolation alpha passed
 *          to the render step, console/profiler wiring, and QA flags.
 *
 * Owner: engine-core.
 * Thread-safety: runs on the main thread; workers only run jobs submitted by systems.
 *
 * Usage: shitcraft2 [--headless] [--ticks N] [--frames N] [--script FILE] [--unthrottled]
 *                   [--workers N] [--user-dir DIR] [--width W] [--height H] [--no-vsync]
 *                   [--gl-debug] [--screenshot FILE.ppm] [--demo N] [--log-level L]
 *   --headless     no window/GL (windowed builds use SDL without video; SC_PLATFORM_HEADLESS
 *                  builds are always headless)
 *   --ticks N      exit after exactly N simulation ticks
 *   --frames N     exit after N rendered frames
 *   --script FILE  scripted input playback (src/platform/input.c documents the format)
 *   --unthrottled  feed exactly one tick of time per frame (fast deterministic CI runs)
 *   --screenshot   write the last frame's back buffer as binary PPM before exiting
 *   --selftest-input  push synthetic key/text events through the platform event queue:
 *                  ~ opens the console, types "/gore 3" + Enter, ~ closes it, F3 toggles
 *                  the profiler overlay (verifies the SDL input path without a human)
 *
 * M1 note: the render module does not exist yet, so the "render" step here clears the screen
 * and draws the demo entities with scissored clears. render-graphics replaces render_frame().
 */
#include "sc/sc_engine.h"
#include "core/core_private.h"
#include "ecs/ecs_private.h"
#include "platform/platform_private.h"
#include "sc/sc_core.h"
#include "sc/sc_ecs.h"
#include "sc/sc_events.h"
#include "sc/sc_jobs.h"
#include "sc/sc_platform.h"

#if !defined(SC_PLATFORM_HEADLESS)
#  include <glad/gl.h>
#  define HAVE_GL 1
#else
#  define HAVE_GL 0
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct app_opts {
    bool        headless, unthrottled, vsync, gl_debug, selftest_input;
    uint64_t    max_ticks, max_frames;
    const char *script, *user_dir, *screenshot, *log_level;
    uint32_t    workers, demo_entities;
    int32_t     width, height;
} app_opts;

/* ------------------------------------------------------------------ demo sim -------- */
/* A tiny deterministic simulation so the skeleton exercises ECS queries (parallel), command
 * buffers, events from worker threads, interpolation and the determinism hash. */
#define DEMO_BOX 32.0f

typedef struct demo_state {
    sc_query *q_move;
    uint64_t  bounces;          /* counted by an event subscriber on main */
    uint32_t  bounce_sub;
} demo_state;

static void demo_copy_prev(const sc_ecs_chunk_view *v, void *user)
{
    (void)user;
    const sc_c_transform *t = (const sc_c_transform *)v->columns[0];
    sc_c_prev_transform *p = (sc_c_prev_transform *)v->columns[2];
    for (uint32_t i = 0; i < v->count; ++i) p[i].xf = t[i].xf;
}

static void demo_integrate(const sc_ecs_chunk_view *v, void *user)
{
    (void)user;
    sc_c_transform *t = (sc_c_transform *)v->columns[0];
    sc_c_velocity *vel = (sc_c_velocity *)v->columns[1];
    const float dt = SC_TICK_DT, g = -9.81f;
    for (uint32_t i = 0; i < v->count; ++i) {
        vel[i].linear.y += g * dt;
        t[i].xf.pos.x += vel[i].linear.x * dt;
        t[i].xf.pos.y += vel[i].linear.y * dt;
        t[i].xf.pos.z += vel[i].linear.z * dt;
        if (t[i].xf.pos.x < 0.0f || t[i].xf.pos.x > DEMO_BOX) {
            vel[i].linear.x = -vel[i].linear.x;
            t[i].xf.pos.x = SC_CLAMP(t[i].xf.pos.x, 0.0f, DEMO_BOX);
        }
        if (t[i].xf.pos.z < 0.0f || t[i].xf.pos.z > DEMO_BOX) {
            vel[i].linear.z = -vel[i].linear.z;
            t[i].xf.pos.z = SC_CLAMP(t[i].xf.pos.z, 0.0f, DEMO_BOX);
        }
        if (t[i].xf.pos.y < 0.0f) {
            t[i].xf.pos.y = 0.0f;
            vel[i].linear.y = -vel[i].linear.y * 0.98f + 0.2f;   /* keep them bouncing */
            sc_evt_creature e;
            memset(&e, 0, sizeof(e));
            SC_EVENT_INIT(e, SC_EVT_FOOTSTEP);
            e.entity = v->entities[i];
            e.pos = t[i].xf.pos;
            e.intensity = vel[i].linear.y;
            sc_event_emit(&e.h);   /* thread-safe from jobs */
        }
    }
}

static void demo_system(float dt, void *user)
{
    (void)dt;
    demo_state *d = (demo_state *)user;
    SC_PROFILE_SCOPE_BEGIN(prof_integrate, "demo.integrate");
    sc_ecs_query_each_chunk_parallel(d->q_move, demo_copy_prev, NULL);
    sc_ecs_query_each_chunk_parallel(d->q_move, demo_integrate, NULL);
    SC_PROFILE_SCOPE_END(prof_integrate);
}

static void demo_on_bounce(const sc_event_header *evt, void *user)
{
    (void)evt;
    ((demo_state *)user)->bounces++;
}

static void demo_init(demo_state *d, uint32_t n)
{
    memset(d, 0, sizeof(*d));
    sc_query_desc qd;
    memset(&qd, 0, sizeof(qd));
    qd.all[0] = SC_CC.transform;
    qd.all[1] = SC_CC.velocity;
    qd.all[2] = SC_CC.prev_transform;
    qd.all_count = 3;
    d->q_move = sc_ecs_query_create(&qd);
    sc_rng rng;
    sc_rng_seed(&rng, 0x5C2u, 1u);
    sc_component_id comps[3] = { SC_CC.transform, SC_CC.velocity, SC_CC.prev_transform };
    for (uint32_t i = 0; i < n; ++i) {
        sc_entity e = sc_ecs_create(comps, 3);
        sc_c_transform *t = (sc_c_transform *)sc_ecs_get(e, SC_CC.transform);
        sc_c_velocity *v = (sc_c_velocity *)sc_ecs_get(e, SC_CC.velocity);
        t->xf.pos = (sc_vec3){ sc_rng_range(&rng, 0, DEMO_BOX), sc_rng_range(&rng, 1, DEMO_BOX), sc_rng_range(&rng, 0, DEMO_BOX) };
        t->xf.rot = (sc_quat){ 0, 0, 0, 1 };
        t->xf.scale = 1.0f;
        v->linear = (sc_vec3){ sc_rng_range(&rng, -4, 4), 0.0f, sc_rng_range(&rng, -4, 4) };
        ((sc_c_prev_transform *)sc_ecs_get(e, SC_CC.prev_transform))->xf = t->xf;
    }
    d->bounce_sub = sc_event_subscribe(SC_EVT_FOOTSTEP, demo_on_bounce, d, 0);
    sc_ecs_register_system("demo.sim", SC_PHASE_PHYSICS, 0, demo_system, d);
}

typedef struct hash_ctx { uint64_t h; } hash_ctx;
static void demo_hash_chunk(const sc_ecs_chunk_view *v, void *user)
{
    hash_ctx *hc = (hash_ctx *)user;
    const sc_c_transform *t = (const sc_c_transform *)v->columns[0];
    for (uint32_t i = 0; i < v->count; ++i) {
        uint32_t b[3];
        memcpy(b, &t[i].xf.pos, sizeof(b));
        hc->h = sc_hash64(hc->h ^ b[0]);
        hc->h = sc_hash64(hc->h ^ b[1]);
        hc->h = sc_hash64(hc->h ^ b[2]);
    }
}

static uint64_t demo_hash(demo_state *d)
{
    hash_ctx hc = { 0x5C2ull };
    sc_ecs_query_each_chunk(d->q_move, demo_hash_chunk, &hc);
    return hc.h;
}

/* ------------------------------------------------------------------ engine systems -- */
static void sys_console(float dt, void *user)   { (void)dt; (void)user; sc_console_update(); }
static void sys_drain_main(float dt, void *user) { (void)dt; (void)user; sc_jobs_drain_main(256); }
static void sys_events(float dt, void *user)    { (void)dt; (void)user; sc_events_dispatch(); }

static void sys_engine_input(float dt, void *user)
{
    (void)dt; (void)user;
    const sc_input_state *in = sc_input_get();
    if (in->pressed[SC_ACT_CONSOLE]) {
        sc_console_ui_toggle();
        sc_input_set_text_capture(sc_console_ui_open());
        sc_log(SC_LOG_INFO, "console", "console %s", sc_console_ui_open() ? "opened" : "closed");
    }
    if (in->pressed[SC_ACT_PROFILER]) sc_prof_overlay_toggle();
}

/* Console key sink: SDL scancodes -> console editor keys. */
static void con_on_text(const char *utf8, void *user) { (void)user; sc_console_ui_text(utf8); }
static void con_on_key(int32_t sc, bool ctrl, bool shift, void *user)
{
    (void)shift; (void)user;
    int k = 0;
    switch (sc) {
    case 40: case 88: k = SC_CONKEY_ENTER; break;   /* Return, keypad Enter */
    case 42: k = SC_CONKEY_BACKSPACE; break;
    case 76: k = SC_CONKEY_DELETE; break;
    case 80: k = SC_CONKEY_LEFT; break;
    case 79: k = SC_CONKEY_RIGHT; break;
    case 74: k = SC_CONKEY_HOME; break;
    case 77: k = SC_CONKEY_END; break;
    case 82: k = SC_CONKEY_UP; break;
    case 81: k = SC_CONKEY_DOWN; break;
    case 43: k = SC_CONKEY_TAB; break;
    case 75: k = SC_CONKEY_PAGEUP; break;
    case 78: k = SC_CONKEY_PAGEDOWN; break;
    case 41: k = SC_CONKEY_ESCAPE; break;
    default: return;
    }
    sc_console_ui_key(k, ctrl);
    if (!sc_console_ui_open()) sc_input_set_text_capture(false);   /* Escape closed it */
}

/* ------------------------------------------------------------------ render stub ----- */
typedef struct frame_stats { float alpha_min, alpha_max; } frame_stats;

#if HAVE_GL
typedef struct draw_ctx { float alpha; int32_t w, h; } draw_ctx;

/* Side view of the demo box: x -> screen x, y -> screen y, interpolated prev->cur by alpha,
 * z -> colour. Read-only iteration on the main thread. */
static void draw_chunk(const sc_ecs_chunk_view *v, void *user)
{
    const draw_ctx *dc = (const draw_ctx *)user;
    const sc_c_transform *t = (const sc_c_transform *)v->columns[0];
    const sc_c_prev_transform *p = (const sc_c_prev_transform *)v->columns[2];
    int32_t ground = dc->h / 12;
    float sx = (float)dc->w / DEMO_BOX, sy = (float)(dc->h - ground) / (DEMO_BOX * 1.5f);
    for (uint32_t i = 0; i < v->count; ++i) {
        float x = p[i].xf.pos.x + (t[i].xf.pos.x - p[i].xf.pos.x) * dc->alpha;
        float y = p[i].xf.pos.y + (t[i].xf.pos.y - p[i].xf.pos.y) * dc->alpha;
        float z = t[i].xf.pos.z / DEMO_BOX;
        int32_t px = (int32_t)(x * sx), py = ground + (int32_t)(y * sy);
        glScissor(px - 4, py, 8, 8);
        glClearColor(0.95f - 0.5f * z, 0.55f + 0.3f * z, 0.20f + 0.6f * z, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
    }
}
#endif

static void render_frame(demo_state *d, float alpha, frame_stats *fs)
{
    if (alpha < fs->alpha_min) fs->alpha_min = alpha;
    if (alpha > fs->alpha_max) fs->alpha_max = alpha;
#if HAVE_GL
    if (sc_platform_is_headless()) return;
    int32_t w, h;
    sc_platform_get_drawable_size(&w, &h);
    glViewport(0, 0, w, h);
    glDisable(GL_SCISSOR_TEST);
    if (sc_console_ui_open()) glClearColor(0.10f, 0.05f, 0.12f, 1.0f);
    else glClearColor(0.18f, 0.26f, 0.34f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, 0, w, h / 12);
    glClearColor(0.30f, 0.22f, 0.14f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    draw_ctx dc = { alpha, w, h };
    sc_ecs_query_each_chunk(d->q_move, draw_chunk, &dc);
    glDisable(GL_SCISSOR_TEST);
#else
    (void)d;
#endif
}

#if HAVE_GL
static bool write_screenshot(const char *path)
{
    int32_t w, h;
    sc_platform_get_drawable_size(&w, &h);
    size_t row = (size_t)w * 3, hdr_max = 32;
    uint8_t *buf = (uint8_t *)SC_ALLOC(hdr_max + row * (size_t)h * 2, SC_MEM_TEMP);
    if (!buf) return false;
    uint8_t *pix = buf + hdr_max + row * (size_t)h;
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadBuffer(GL_BACK);
    glReadPixels(0, 0, w, h, GL_RGB, GL_UNSIGNED_BYTE, pix);
    int n = snprintf((char *)buf, hdr_max, "P6\n%d %d\n255\n", (int)w, (int)h);
    for (int32_t y = 0; y < h; ++y)   /* GL origin is bottom-left; PPM is top-down */
        memcpy(buf + n + (size_t)y * row, pix + (size_t)(h - 1 - y) * row, row);
    bool ok = sc_file_write_all(SC_ROOT_ABSOLUTE, path, buf, (size_t)n + row * (size_t)h);
    SC_FREE(buf);
    if (ok) sc_log(SC_LOG_INFO, "main", "screenshot %dx%d -> %s", (int)w, (int)h, path);
    return ok;
}
#endif

/* ------------------------------------------------------------------ input self-test - */
static void selftest_input_step(uint64_t frame)
{
    enum { SC_GRAVE = 53, SC_RETURN = 40, SC_F3 = 60 };
    switch (frame) {
    case 20: sc_log(SC_LOG_INFO, "selftest", "pressing ~"); sc_platform_inject_key(SC_GRAVE, true); break;
    case 21: sc_platform_inject_key(SC_GRAVE, false); break;
    case 30: sc_log(SC_LOG_INFO, "selftest", "typing '/gore 3' + Enter"); sc_platform_inject_text("/gore 3"); break;
    case 31: sc_platform_inject_key(SC_RETURN, true); break;
    case 32: sc_platform_inject_key(SC_RETURN, false); break;
    case 40: sc_log(SC_LOG_INFO, "selftest", "pressing ~"); sc_platform_inject_key(SC_GRAVE, true); break;
    case 41: sc_platform_inject_key(SC_GRAVE, false); break;
    case 50: sc_log(SC_LOG_INFO, "selftest", "pressing F3"); sc_platform_inject_key(SC_F3, true); break;
    case 51: sc_platform_inject_key(SC_F3, false); break;
    case 60: sc_log(SC_LOG_INFO, "selftest", "gore_level = %d, console %s, prof_overlay %d",
                    (int)sc_cvar_int(sc_cvar_find("gore_level")), sc_console_ui_open() ? "open" : "closed",
                    (int)sc_prof_overlay_enabled());
             break;
    default: break;
    }
}

/* ------------------------------------------------------------------ args ------------ */
static bool parse_u64(const char *s, uint64_t *out)
{
    char *end;
    unsigned long long v = strtoull(s, &end, 10);
    if (end == s || *end) return false;
    *out = v;
    return true;
}

static int usage(void)
{
    fprintf(stderr, "usage: shitcraft2 [--headless] [--ticks N] [--frames N] [--script FILE] [--unthrottled]\n"
                    "                  [--workers N] [--user-dir DIR] [--width W] [--height H] [--no-vsync]\n"
                    "                  [--gl-debug] [--screenshot FILE.ppm] [--demo N] [--selftest-input]\n"
                    "                  [--log-level trace|debug|info|warn]\n");
    return 2;
}

static bool parse_args(int argc, char **argv, app_opts *o)
{
    memset(o, 0, sizeof(*o));
    o->vsync = true;
    o->user_dir = ".";
    o->width = 1280;
    o->height = 720;
    o->demo_entities = 512;
#if defined(SC_DEBUG)
    o->gl_debug = true;
#endif
#if defined(SC_PLATFORM_HEADLESS)
    o->headless = true;
#endif
    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];
        const char *v = (i + 1 < argc) ? argv[i + 1] : NULL;
        uint64_t n = 0;
        if (!strcmp(a, "--headless")) o->headless = true;
        else if (!strcmp(a, "--unthrottled")) o->unthrottled = true;
        else if (!strcmp(a, "--no-vsync")) o->vsync = false;
        else if (!strcmp(a, "--gl-debug")) o->gl_debug = true;
        else if (!strcmp(a, "--selftest-input")) o->selftest_input = true;
        else if (!strcmp(a, "--ticks") && v && parse_u64(v, &n)) { o->max_ticks = n; i++; }
        else if (!strcmp(a, "--frames") && v && parse_u64(v, &n)) { o->max_frames = n; i++; }
        else if (!strcmp(a, "--workers") && v && parse_u64(v, &n)) { o->workers = (uint32_t)n; i++; }
        else if (!strcmp(a, "--demo") && v && parse_u64(v, &n)) { o->demo_entities = (uint32_t)n; i++; }
        else if (!strcmp(a, "--width") && v && parse_u64(v, &n)) { o->width = (int32_t)n; i++; }
        else if (!strcmp(a, "--height") && v && parse_u64(v, &n)) { o->height = (int32_t)n; i++; }
        else if (!strcmp(a, "--script") && v) { o->script = v; i++; }
        else if (!strcmp(a, "--user-dir") && v) { o->user_dir = v; i++; }
        else if (!strcmp(a, "--screenshot") && v) { o->screenshot = v; i++; }
        else if (!strcmp(a, "--log-level") && v) { o->log_level = v; i++; }
        else { fprintf(stderr, "unknown or incomplete argument: %s\n", a); return false; }
    }
    return true;
}

static sc_log_level parse_level(const char *s)
{
    if (!s) return SC_LOG_INFO;
    if (!strcmp(s, "trace")) return SC_LOG_TRACE;
    if (!strcmp(s, "debug")) return SC_LOG_DEBUG;
    if (!strcmp(s, "warn")) return SC_LOG_WARN;
    if (!strcmp(s, "error")) return SC_LOG_ERROR;
    return SC_LOG_INFO;
}

/* ------------------------------------------------------------------ main ------------ */
int main(int argc, char **argv)
{
    app_opts o;
    if (!parse_args(argc, argv, &o)) return usage();

    sc_core_desc cd;
    sc_core_desc_defaults(&cd);
    cd.user_dir = o.user_dir;
    cd.log_level = parse_level(o.log_level);
    if (!sc_core_init(&cd)) return 1;

    sc_window_desc wd = { "Shitcraft 2.0", o.width, o.height, false, o.vsync, 4, 6, o.gl_debug };
    if (!sc_platform_init_ex(&wd, o.headless)) {
        sc_log(SC_LOG_FATAL, "main", "platform init failed");
        sc_core_shutdown(false);
        return 1;
    }
    sc_log(SC_LOG_INFO, "main", "platform backend: %s", sc_platform_backend_name());
    if (!sc_jobs_init(o.workers) || !sc_events_init() || !sc_ecs_init()) {
        sc_log(SC_LOG_FATAL, "main", "engine init failed");
        return 1;
    }

    sc_ecs_register_system("engine.input", SC_PHASE_INPUT, -1000, sys_engine_input, NULL);
    sc_ecs_register_system("engine.console", SC_PHASE_PRE_SIM, -1000, sys_console, NULL);
    sc_ecs_register_system("engine.drain_main", SC_PHASE_PRE_SIM, -900, sys_drain_main, NULL);
    sc_ecs_register_system("engine.events", SC_PHASE_EVENTS, 0, sys_events, NULL);
    demo_state demo;
    demo_init(&demo, o.demo_entities);

    sc_input_text_sink sink = { con_on_text, con_on_key, NULL };
    sc_input_set_text_sink(&sink);
    if (o.script && !sc_input_playback_begin(o.script)) {
        sc_log(SC_LOG_FATAL, "main", "bad --script");
        sc_core_request_quit();
    }

    sc_timestep ts;
    sc_timestep_init(&ts, (double)SC_TICK_DT, 5);
    frame_stats fs = { 1.0f, 0.0f };
    uint64_t frames = 0, sim_ticks = 0;
    uint64_t t_start = sc_time_ticks(), t_prev = t_start;
    double frame_ms_max = 0.0, tick_ms_total = 0.0;
    sc_log(SC_LOG_INFO, "main", "entering main loop (%s%s, max ticks %llu, max frames %llu)",
           o.headless ? "headless" : "windowed", o.unthrottled ? ", unthrottled" : "",
           (unsigned long long)o.max_ticks, (unsigned long long)o.max_frames);

    for (;;) {
        sc_core_frame_begin();
        if (o.selftest_input) selftest_input_step(frames);
        if (!sc_platform_pump_events()) break;

        uint64_t now = sc_time_ticks();
        double frame_sec = o.unthrottled ? (double)SC_TICK_DT : sc_time_ticks_to_sec(now - t_prev);
        t_prev = now;
        if (frame_sec * 1000.0 > frame_ms_max && frames > 0) frame_ms_max = frame_sec * 1000.0;

        uint32_t ticks = sc_timestep_advance(&ts, frame_sec, (double)sc_console_timescale());
        if (o.max_ticks && sim_ticks + ticks > o.max_ticks) ticks = (uint32_t)(o.max_ticks - sim_ticks);
        for (uint32_t t = 0; t < ticks; ++t) {
            uint64_t t0 = sc_time_ticks();
            sc_core_tick_begin();
            sc_input_tick_begin();
            sc_ecs_run_tick(SC_TICK_DT);
            sc_input_tick_consume();
            sc_core_tick_end();
            sim_ticks++;
            tick_ms_total += sc_time_ticks_to_sec(sc_time_ticks() - t0) * 1000.0;
            if (sc_input_playback_quit_requested()) sc_core_request_quit();
        }

        render_frame(&demo, sc_timestep_alpha(&ts), &fs);
        frames++;
        bool last = sc_core_quit_requested() || (o.max_ticks && sim_ticks >= o.max_ticks) ||
                    (o.max_frames && frames >= o.max_frames);
#if HAVE_GL
        if (last && o.screenshot && !sc_platform_is_headless()) write_screenshot(o.screenshot);
#endif
        if (!sc_platform_is_headless()) {
            if (sc_console_ui_open() || sc_prof_overlay_enabled()) {
                char title[300];
                uint32_t cur = 0;
                if (sc_console_ui_open())
                    snprintf(title, sizeof(title), "Shitcraft 2.0 | console> %s_", sc_console_ui_line(&cur));
                else
                    snprintf(title, sizeof(title), "Shitcraft 2.0 | F3 %.2f ms/frame, %u entities",
                             sc_prof_last_frame_ms(), sc_ecs_entity_count());
                sc_platform_set_title(title);
            } else if ((frames & 63u) == 0) {
                sc_platform_set_title("Shitcraft 2.0");
            }
        }
        sc_platform_swap();
        if (last) break;
        if (ticks == 0 && o.headless && !o.unthrottled) sc_sleep_ms(1);   /* no vsync to pace us */
    }

    double wall = sc_time_ticks_to_sec(sc_time_ticks() - t_start);
    sc_jobs_stats js;
    sc_jobs_get_stats(&js);
    sc_ecs_stats es;
    sc_ecs_get_stats(&es);
    sc_log(SC_LOG_INFO, "summary", "sim ticks %llu in %.3f s wall (%.1f ticks/s, target %d), frames %llu",
           (unsigned long long)sim_ticks, wall, wall > 0 ? (double)sim_ticks / wall : 0.0, SC_TICK_HZ,
           (unsigned long long)frames);
    sc_log(SC_LOG_INFO, "summary", "avg tick cpu %.3f ms, max frame %.2f ms, clamp events %u, dropped %.3f s, alpha [%.6f, %.6f]",
           sim_ticks ? tick_ms_total / (double)sim_ticks : 0.0, frame_ms_max, ts.clamp_events, ts.dropped_sec,
           (double)fs.alpha_min, (double)fs.alpha_max);
    sc_log(SC_LOG_INFO, "summary", "jobs executed %llu (stolen %llu), events dispatched %llu (bounces %llu)",
           (unsigned long long)js.executed, (unsigned long long)js.stolen,
           (unsigned long long)sc_events_dispatched_total(), (unsigned long long)demo.bounces);
    sc_log(SC_LOG_INFO, "summary", "entities %u, archetypes %u, chunks %u, state hash %016llx",
           es.entities, es.archetypes, es.chunks, (unsigned long long)demo_hash(&demo));

    /* Shutdown order: stop every producer first (jobs + IO thread join here, so no async job
     * can still emit events or record ECS commands), then events, then the ECS. */
    sc_jobs_shutdown();
    sc_event_unsubscribe(demo.bounce_sub);
    sc_events_shutdown();
    sc_ecs_query_destroy(demo.q_move);
    sc_ecs_shutdown();
    sc_platform_shutdown();
    size_t leaks = sc_core_shutdown(false);
    return leaks ? 3 : 0;
}
