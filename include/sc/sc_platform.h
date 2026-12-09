/*
 * sc_platform.h — Window, GL context, input, threads primitives. SDL3 lives behind this.
 *
 * Owner: Lead (contract) / engine-core (src/platform/).
 * Thread-safety: window/input functions main thread only. Thread/mutex/atomic helpers any thread.
 */
#ifndef SC_PLATFORM_H
#define SC_PLATFORM_H

#include "sc_types.h"

#define SC_PLATFORM_API_VERSION 2   /* v2: proposal 0001 (init_ex, text sink/capture) */

/* ---------------- window ----------------------------------------------------------- */
typedef struct sc_window_desc {
    const char *title;
    int32_t width, height;
    bool fullscreen, vsync;
    int32_t gl_major, gl_minor;   /* 4.6 default; 4.1 on macOS */
    bool gl_debug;
} sc_window_desc;

bool  sc_platform_init(const sc_window_desc *desc);
/* v2: like sc_platform_init but can select headless mode (no window, no GL, no SDL video).
 * sc_platform_init(desc) == sc_platform_init_ex(desc, false). main.c / test harnesses. */
bool  sc_platform_init_ex(const sc_window_desc *desc, bool headless);
void  sc_platform_shutdown(void);
bool  sc_platform_pump_events(void);          /* false when quit requested */
void  sc_platform_swap(void);
void  sc_platform_get_drawable_size(int32_t *w, int32_t *h);
void  sc_platform_set_relative_mouse(bool enabled);
void  sc_platform_set_vsync(bool enabled);
void *sc_platform_gl_get_proc(const char *name);   /* for glad */
bool  sc_platform_is_headless(void);               /* true for --headless test runs */

/* ---------------- input ------------------------------------------------------------ */
/* Raw device state; gameplay reads *actions* (bindings remappable by ui-ux settings). */
typedef enum sc_action {
    SC_ACT_MOVE_FWD, SC_ACT_MOVE_BACK, SC_ACT_MOVE_LEFT, SC_ACT_MOVE_RIGHT,
    SC_ACT_JUMP, SC_ACT_CROUCH, SC_ACT_SPRINT, SC_ACT_PRONE,
    SC_ACT_PRIMARY, SC_ACT_SECONDARY, SC_ACT_AIM, SC_ACT_RELOAD, SC_ACT_INTERACT,
    SC_ACT_USE_ITEM, SC_ACT_DROP, SC_ACT_INVENTORY, SC_ACT_CRAFTING, SC_ACT_MAP,
    SC_ACT_SLOT_1, SC_ACT_SLOT_2, SC_ACT_SLOT_3, SC_ACT_SLOT_4, SC_ACT_SLOT_5,
    SC_ACT_SLOT_6, SC_ACT_SLOT_7, SC_ACT_SLOT_8, SC_ACT_SLOT_9,
    SC_ACT_SLOT_NEXT, SC_ACT_SLOT_PREV, SC_ACT_FIRE_MODE, SC_ACT_LEAN_LEFT, SC_ACT_LEAN_RIGHT,
    SC_ACT_CONSOLE, SC_ACT_PROFILER, SC_ACT_PAUSE, SC_ACT_SCREENSHOT,
    SC_ACT_FLY_TOGGLE, SC_ACT_FLY_UP, SC_ACT_FLY_DOWN,
    SC_ACT_COUNT
} sc_action;

typedef struct sc_input_state {
    bool    down[SC_ACT_COUNT];
    bool    pressed[SC_ACT_COUNT];     /* edge since last tick */
    bool    released[SC_ACT_COUNT];
    sc_vec2 look_delta;                /* mouse/stick, already sensitivity-scaled, radians */
    sc_vec2 move_axis;                 /* analog stick / WASD, -1..1 */
    float   scroll;
    bool    gamepad_active;
    bool    text_input_active;         /* console/UI capturing keys */
} sc_input_state;

const sc_input_state *sc_input_get(void);     /* consumed per tick; edges reset by sc_input_tick_consume */
void sc_input_tick_consume(void);
/* Binding API used by ui-ux keybinding screen. Keycodes are SDL scancodes / gamepad buttons. */
typedef enum sc_input_device { SC_DEV_KEY, SC_DEV_MOUSE, SC_DEV_PAD } sc_input_device;
void sc_input_bind(sc_action a, uint32_t slot, sc_input_device dev, int32_t code);
bool sc_input_save_bindings(const char *path);
bool sc_input_load_bindings(const char *path);
/* Scripted input for QA (replays a recorded/authored input stream deterministically). */
/* v2: text/key sink for the console & UI. When a sink is set and text capture is on, key
 * and text events go to the sink and not to actions (except the console toggle). Main thread. */
typedef struct sc_input_text_sink {
    void (*on_text)(const char *utf8, void *user);
    void (*on_key)(int32_t scancode, bool ctrl, bool shift, void *user);   /* presses + repeats */
    void *user;
} sc_input_text_sink;
void sc_input_set_text_sink(const sc_input_text_sink *sink);
void sc_input_set_text_capture(bool enabled);

bool sc_input_playback_begin(const char *script_path);

/* ---------------- threads & sync --------------------------------------------------- */
typedef struct sc_thread sc_thread;
typedef struct sc_mutex  sc_mutex;
typedef struct sc_cond   sc_cond;
typedef int (*sc_thread_fn)(void *user);
sc_thread *sc_thread_create(sc_thread_fn fn, void *user, const char *name);
int        sc_thread_join(sc_thread *t);
sc_mutex  *sc_mutex_create(void);
void       sc_mutex_destroy(sc_mutex *m);
void       sc_mutex_lock(sc_mutex *m);
void       sc_mutex_unlock(sc_mutex *m);
sc_cond   *sc_cond_create(void);
void       sc_cond_destroy(sc_cond *c);
void       sc_cond_wait(sc_cond *c, sc_mutex *m);
void       sc_cond_signal(sc_cond *c);
void       sc_cond_broadcast(sc_cond *c);
uint32_t   sc_cpu_count(void);
/* Atomics: use C11 <stdatomic.h> directly (MSVC: /experimental:c11atomics) behind SC_ATOMIC macros
 * defined in src/core/atomic.h. */

#endif /* SC_PLATFORM_H */
