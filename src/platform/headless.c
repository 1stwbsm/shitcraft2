/*
 * headless.c — Headless platform backend (build option SC_PLATFORM_HEADLESS / tests / CI):
 *              no window, no GL, no SDL. Input comes only from the scripted playback queue
 *              (input.c); clock and threads are the real ones (core/time.c, thread_*.c).
 *
 * Owner: engine-core (src/platform/).
 * Thread-safety: main thread only (same rules as the windowed backend).
 */
#include "platform_private.h"
#include "core/core_private.h"

#include <string.h>

static bool           g_inited;
static sc_window_desc g_desc;
static bool           g_relative_mouse, g_vsync;

bool sc_platform_init_ex(const sc_window_desc *desc, bool headless)
{
    (void)headless;   /* this backend is always headless */
    memset(&g_desc, 0, sizeof(g_desc));
    if (desc) g_desc = *desc;
    if (g_desc.width <= 0) g_desc.width = 1280;
    if (g_desc.height <= 0) g_desc.height = 720;
    g_vsync = g_desc.vsync;
    sc_input_init();
    g_inited = true;
    sc_log(SC_LOG_INFO, "platform", "headless backend (no window, no GL); virtual drawable %dx%d",
           (int)g_desc.width, (int)g_desc.height);
    return true;
}

bool sc_platform_init(const sc_window_desc *desc) { return sc_platform_init_ex(desc, true); }

void sc_platform_shutdown(void)
{
    if (!g_inited) return;
    sc_input_shutdown();
    g_inited = false;
}

bool sc_platform_pump_events(void) { return !sc_core_quit_requested(); }
void sc_platform_swap(void) { }
void sc_platform_get_drawable_size(int32_t *w, int32_t *h)
{
    if (w) *w = g_desc.width;
    if (h) *h = g_desc.height;
}
void  sc_platform_set_relative_mouse(bool enabled) { g_relative_mouse = enabled; }
void  sc_platform_set_vsync(bool enabled) { g_vsync = enabled; }
void *sc_platform_gl_get_proc(const char *name) { (void)name; return NULL; }
bool  sc_platform_is_headless(void) { return true; }

bool        sc_platform_has_window_backend(void) { return false; }
const char *sc_platform_backend_name(void) { return "headless"; }
bool        sc_platform_window_focused(void) { return true; }
void        sc_platform_set_title(const char *title) { (void)title; }
bool        sc_platform_gl_debug_active(void) { return false; }
const char *sc_platform_base_path(void) { return "./"; }
const char *sc_platform_pref_path(void) { return "./"; }
void        sc_platform__text_input(bool enabled) { (void)enabled; }
void        sc_platform_inject_key(int32_t scancode, bool down) { sc_input__key(scancode, down, false); }
void        sc_platform_inject_text(const char *text) { sc_input__text(text); }
