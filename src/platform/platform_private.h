/*
 * platform_private.h — Engine-internal platform API (not a cross-module contract).
 *
 * Owner: engine-core (src/platform/). Used by src/core, src/main.c and engine-core tests only.
 *        Items here that other modules turn out to need are proposed for sc_platform.h via
 *        docs/contracts/proposals/ (see 0001-engine-lifecycle-and-headless.md).
 * Thread-safety: as annotated per function. Window/input/GL: main thread only.
 */
#ifndef SC_PLATFORM_PRIVATE_H
#define SC_PLATFORM_PRIVATE_H

#include "sc/sc_platform.h"

/* ---------------- lifecycle ---------------------------------------------------------- */
/* Like sc_platform_init but selects headless mode (no window, no GL, no SDL video).
 * sc_platform_init(desc) == sc_platform_init_ex(desc, false). Main thread. */
bool sc_platform_init_ex(const sc_window_desc *desc, bool headless);
/* True when the build has a windowing backend (SDL3/SDL2). Null backend returns false. */
bool sc_platform_has_window_backend(void);
const char *sc_platform_backend_name(void);
bool sc_platform_window_focused(void);
void sc_platform_set_title(const char *title);
/* True when the GL debug output extension is active (KHR_debug messages go to the log). */
bool sc_platform_gl_debug_active(void);
/* Directory of the executable (SDL_GetBasePath) and the per-user writable directory
 * (SDL_GetPrefPath). Headless: "./" for both. Main thread, after init. */
const char *sc_platform_base_path(void);
const char *sc_platform_pref_path(void);
/* QA/self-test: inject synthetic key/text events through the backend's real event queue
 * (SDL_PushEvent in the SDL3 backend; direct hooks in headless). `text` must be a string
 * with static storage (SDL keeps the pointer until the event is pumped). Main thread. */
void sc_platform_inject_key(int32_t scancode, bool down);
void sc_platform_inject_text(const char *text);
/* Backend hook used by input.c when text capture toggles (SDL_StartTextInput/StopTextInput). */
void sc_platform__text_input(bool enabled);

/* ---------------- threads (any thread) --------------------------------------------- */
void sc_thread_yield(void);
void sc_sleep_ms(uint32_t ms);
/* Waits with timeout; returns false on timeout. Caller holds m. */
bool sc_cond_wait_timeout(sc_cond *c, sc_mutex *m, uint32_t timeout_ms);
/* Sets the OS-visible name of the calling thread (best effort, <= 15 chars on Linux). */
void sc_thread_set_current_name(const char *name);

/* ---------------- input backend hooks (main thread) --------------------------------- */
/* Device codes: keys are USB-HID / SDL scancodes (see input_keys.h); mouse buttons
 * 1=left 2=middle 3=right 4=x1 5=x2, wheel up = 8, wheel down = 9 (virtual buttons);
 * pad buttons are SDL gamepad button enums; pad axes are mapped internally. */
void sc_input__key(int32_t scancode, bool down, bool repeat);
void sc_input__mouse_button(int32_t button, bool down);
void sc_input__mouse_motion(float dx, float dy);
void sc_input__wheel(float dy);
void sc_input__pad_button(int32_t button, bool down);
void sc_input__pad_axis(int32_t axis, float value);   /* value -1..1; 0 LX 1 LY 2 RX 3 RY 4 LT 5 RT */
void sc_input__text(const char *utf8);
void sc_input__focus_lost(void);
void sc_input__reset_all(void);

/* Text/key sink for the console & UI: when set and text capture is on, key/text events go
 * to the sink and not to actions (except the console toggle). */
typedef struct sc_input_text_sink {
    void (*on_text)(const char *utf8, void *user);
    void (*on_key)(int32_t scancode, bool ctrl, bool shift, void *user);   /* key presses + repeats */
    void *user;
} sc_input_text_sink;
void sc_input_set_text_sink(const sc_input_text_sink *sink);
void sc_input_set_text_capture(bool enabled);

/* Called by the main loop once per simulation tick before SC_PHASE_INPUT: advances script
 * playback (if any) and finalises the tick's input state. */
void sc_input_tick_begin(void);
bool sc_input_playback_active(void);
bool sc_input_playback_quit_requested(void);
/* Lines queued by "console" script commands are delivered through this hook (set by main). */
typedef void (*sc_input_console_fn)(const char *line);
void sc_input_set_console_hook(sc_input_console_fn fn);

const char *sc_action_name(sc_action a);
bool        sc_action_from_name(const char *name, sc_action *out);
void        sc_input_reset_default_bindings(void);
#define SC_INPUT_SLOTS 3
/* Returns true and the binding when slot is bound. */
bool sc_input_get_binding(sc_action a, uint32_t slot, sc_input_device *dev, int32_t *code);

void sc_input_init(void);
void sc_input_shutdown(void);

#endif /* SC_PLATFORM_PRIVATE_H */
