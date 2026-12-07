/*
 * input.c — Backend-independent input: raw device state -> remappable actions, per-tick
 *           edges, mouse/stick look, text capture for the console/UI, binding persistence,
 *           and deterministic scripted input playback for QA.
 *
 * Owner: engine-core (src/platform/). Shared by the SDL3 and headless backends; backends feed
 *        it through the sc_input__* hooks (platform_private.h).
 * Thread-safety: main thread only (like all window/input functions in sc_platform.h).
 *
 * Timing model: backends deliver events once per frame (pump). The main loop calls
 *   sc_input_tick_begin() before each simulation tick: it advances playback, folds latched
 *   presses (so a press+release inside one frame is never lost) and computes the tick's
 *   action state; sc_input_tick_consume() after the tick clears edges and deltas. With several
 *   ticks in one frame, accumulated mouse look goes to the first tick.
 *
 * Script format (one command per line, '#' comments; ticks relative to playback start):
 *     <tick> press <ACTION>        <tick> release <ACTION>      <tick> tap <ACTION>
 *     <tick> look <dx_rad> <dy_rad>
 *     <tick> move <x> <y>          (analog override; "move 0 0" clears it)
 *     <tick> console <command line...>
 *     <tick> quit
 *   ACTION is the sc_action name without the SC_ACT_ prefix, e.g. MOVE_FWD, CONSOLE.
 */
#include "platform_private.h"
#include "core/core_private.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define INPUT_MAX_KEYS    512
#define INPUT_MAX_MOUSE   16
#define INPUT_MAX_PAD     128
#define PAD_VBTN_LT       100   /* virtual pad buttons for analog triggers */
#define PAD_VBTN_RT       101
#define MOUSE_WHEEL_UP    8
#define MOUSE_WHEEL_DOWN  9

/* USB-HID usage ids == SDL3 scancodes. */
enum {
    K_A = 4, K_B = 5, K_C = 6, K_D = 7, K_E = 8, K_F = 9, K_G = 10, K_M = 16, K_Q = 20, K_R = 21,
    K_S = 22, K_V = 25, K_W = 26, K_X = 27, K_Z = 29, K_1 = 30, K_ESC = 41, K_TAB = 43,
    K_SPACE = 44, K_GRAVE = 53, K_F2 = 59, K_F3 = 60, K_LCTRL = 224, K_LSHIFT = 225,
    K_RCTRL = 228, K_RSHIFT = 229
};
/* SDL_GamepadButton values. */
enum { P_SOUTH = 0, P_EAST = 1, P_WEST = 2, P_NORTH = 3, P_BACK = 4, P_START = 6,
       P_LSTICK = 7, P_RSTICK = 8, P_LSHOULDER = 9, P_RSHOULDER = 10, P_DPAD_UP = 11 };

typedef struct binding { int8_t dev; int32_t code; } binding;   /* dev -1 = unbound */

typedef enum { PB_PRESS, PB_RELEASE, PB_TAP, PB_LOOK, PB_MOVE, PB_CONSOLE, PB_QUIT } pb_op;
typedef struct pb_event {
    uint32_t tick;
    pb_op    op;
    sc_action action;
    float    x, y;
    char    *text;       /* console line (heap) */
} pb_event;

static const char *const k_action_names[SC_ACT_COUNT] = {
    "MOVE_FWD", "MOVE_BACK", "MOVE_LEFT", "MOVE_RIGHT", "JUMP", "CROUCH", "SPRINT", "PRONE",
    "PRIMARY", "SECONDARY", "AIM", "RELOAD", "INTERACT", "USE_ITEM", "DROP", "INVENTORY",
    "CRAFTING", "MAP", "SLOT_1", "SLOT_2", "SLOT_3", "SLOT_4", "SLOT_5", "SLOT_6", "SLOT_7",
    "SLOT_8", "SLOT_9", "SLOT_NEXT", "SLOT_PREV", "FIRE_MODE", "LEAN_LEFT", "LEAN_RIGHT",
    "CONSOLE", "PROFILER", "PAUSE", "SCREENSHOT", "FLY_TOGGLE", "FLY_UP", "FLY_DOWN"
};
static const char *const k_dev_names[] = { "key", "mouse", "pad" };

static binding  g_bind[SC_ACT_COUNT][SC_INPUT_SLOTS];
static bool     g_key[INPUT_MAX_KEYS], g_mouse[INPUT_MAX_MOUSE], g_pad[INPUT_MAX_PAD];
static float    g_axis[6];
static bool     g_latched[SC_ACT_COUNT];      /* pressed since the last tick_begin */
static bool     g_prev_down[SC_ACT_COUNT];
static sc_vec2  g_mouse_accum;
static float    g_scroll_accum;
static sc_input_state g_state;
static bool     g_text_capture;
static sc_input_text_sink g_sink;
static bool     g_has_sink;
static sc_cvar *g_cv_sens, *g_cv_invert, *g_cv_pad_look, *g_cv_deadzone;

static pb_event *g_pb;
static uint32_t  g_pb_count, g_pb_cap, g_pb_next, g_pb_tick;
static bool      g_pb_active, g_pb_quit;
static bool      g_pb_down[SC_ACT_COUNT];
static bool      g_pb_tap_release[SC_ACT_COUNT];
static sc_vec2   g_pb_move;
static bool      g_pb_move_set;
static sc_vec2   g_pb_look;
static sc_input_console_fn g_console_hook;

/* ------------------------------------------------------------------ names ----------- */
const char *sc_action_name(sc_action a)
{
    return (unsigned)a < SC_ACT_COUNT ? k_action_names[a] : "?";
}

static bool ieq(const char *a, const char *b)
{
    for (; *a && *b; ++a, ++b) if (toupper((unsigned char)*a) != toupper((unsigned char)*b)) return false;
    return *a == *b;
}

bool sc_action_from_name(const char *name, sc_action *out)
{
    if (!name) return false;
    if (strncmp(name, "SC_ACT_", 7) == 0) name += 7;
    for (int i = 0; i < SC_ACT_COUNT; ++i) {
        if (ieq(name, k_action_names[i])) { *out = (sc_action)i; return true; }
    }
    return false;
}

/* ------------------------------------------------------------------ bindings -------- */
void sc_input_bind(sc_action a, uint32_t slot, sc_input_device dev, int32_t code)
{
    if ((unsigned)a >= SC_ACT_COUNT || slot >= SC_INPUT_SLOTS) return;
    g_bind[a][slot].dev = (int8_t)dev;
    g_bind[a][slot].code = code;
}

static void unbind_all(void)
{
    for (int a = 0; a < SC_ACT_COUNT; ++a)
        for (int s = 0; s < SC_INPUT_SLOTS; ++s) g_bind[a][s] = (binding){ -1, 0 };
}

bool sc_input_get_binding(sc_action a, uint32_t slot, sc_input_device *dev, int32_t *code)
{
    if ((unsigned)a >= SC_ACT_COUNT || slot >= SC_INPUT_SLOTS || g_bind[a][slot].dev < 0) return false;
    if (dev) *dev = (sc_input_device)g_bind[a][slot].dev;
    if (code) *code = g_bind[a][slot].code;
    return true;
}

void sc_input_reset_default_bindings(void)
{
    unbind_all();
    static const struct { sc_action a; int8_t dev; int32_t code; } k_defaults[] = {
        { SC_ACT_MOVE_FWD, SC_DEV_KEY, K_W }, { SC_ACT_MOVE_BACK, SC_DEV_KEY, K_S },
        { SC_ACT_MOVE_LEFT, SC_DEV_KEY, K_A }, { SC_ACT_MOVE_RIGHT, SC_DEV_KEY, K_D },
        { SC_ACT_JUMP, SC_DEV_KEY, K_SPACE }, { SC_ACT_JUMP, SC_DEV_PAD, P_SOUTH },
        { SC_ACT_CROUCH, SC_DEV_KEY, K_LCTRL }, { SC_ACT_CROUCH, SC_DEV_PAD, P_EAST },
        { SC_ACT_SPRINT, SC_DEV_KEY, K_LSHIFT }, { SC_ACT_SPRINT, SC_DEV_PAD, P_LSTICK },
        { SC_ACT_PRONE, SC_DEV_KEY, K_Z },
        { SC_ACT_PRIMARY, SC_DEV_MOUSE, 1 }, { SC_ACT_PRIMARY, SC_DEV_PAD, PAD_VBTN_RT },
        { SC_ACT_SECONDARY, SC_DEV_MOUSE, 2 },
        { SC_ACT_AIM, SC_DEV_MOUSE, 3 }, { SC_ACT_AIM, SC_DEV_PAD, PAD_VBTN_LT },
        { SC_ACT_RELOAD, SC_DEV_KEY, K_R }, { SC_ACT_RELOAD, SC_DEV_PAD, P_WEST },
        { SC_ACT_INTERACT, SC_DEV_KEY, K_E }, { SC_ACT_INTERACT, SC_DEV_PAD, P_NORTH },
        { SC_ACT_USE_ITEM, SC_DEV_KEY, K_F }, { SC_ACT_DROP, SC_DEV_KEY, K_G },
        { SC_ACT_INVENTORY, SC_DEV_KEY, K_TAB }, { SC_ACT_INVENTORY, SC_DEV_PAD, P_BACK },
        { SC_ACT_CRAFTING, SC_DEV_KEY, K_C }, { SC_ACT_MAP, SC_DEV_KEY, K_M },
        { SC_ACT_SLOT_NEXT, SC_DEV_MOUSE, MOUSE_WHEEL_DOWN }, { SC_ACT_SLOT_NEXT, SC_DEV_PAD, P_RSHOULDER },
        { SC_ACT_SLOT_PREV, SC_DEV_MOUSE, MOUSE_WHEEL_UP }, { SC_ACT_SLOT_PREV, SC_DEV_PAD, P_LSHOULDER },
        { SC_ACT_FIRE_MODE, SC_DEV_KEY, K_B }, { SC_ACT_FIRE_MODE, SC_DEV_PAD, P_DPAD_UP },
        { SC_ACT_LEAN_LEFT, SC_DEV_KEY, K_Q }, { SC_ACT_LEAN_RIGHT, SC_DEV_KEY, K_X },
        { SC_ACT_CONSOLE, SC_DEV_KEY, K_GRAVE }, { SC_ACT_PROFILER, SC_DEV_KEY, K_F3 },
        { SC_ACT_PAUSE, SC_DEV_KEY, K_ESC }, { SC_ACT_PAUSE, SC_DEV_PAD, P_START },
        { SC_ACT_SCREENSHOT, SC_DEV_KEY, K_F2 }, { SC_ACT_FLY_TOGGLE, SC_DEV_KEY, K_V },
        { SC_ACT_FLY_UP, SC_DEV_KEY, K_SPACE }, { SC_ACT_FLY_DOWN, SC_DEV_KEY, K_LCTRL },
        { SC_ACT_FLY_DOWN, SC_DEV_PAD, P_RSTICK },
    };
    uint32_t used[SC_ACT_COUNT] = { 0 };
    for (size_t i = 0; i < SC_ARRAY_COUNT(k_defaults); ++i) {
        sc_action a = k_defaults[i].a;
        if (used[a] < SC_INPUT_SLOTS) sc_input_bind(a, used[a]++, (sc_input_device)k_defaults[i].dev, k_defaults[i].code);
    }
    for (int i = 0; i < 9; ++i) sc_input_bind((sc_action)(SC_ACT_SLOT_1 + i), 0, SC_DEV_KEY, K_1 + i);
}

bool sc_input_save_bindings(const char *path)
{
    char buf[8192];
    size_t len = 0;
    int n = snprintf(buf, sizeof(buf), "; Shitcraft 2.0 input bindings (device:code; keys are USB-HID scancodes)\n[bindings]\n");
    if (n < 0) return false;
    len = (size_t)n;
    for (int a = 0; a < SC_ACT_COUNT; ++a) {
        n = snprintf(buf + len, sizeof(buf) - len, "%s =", k_action_names[a]);
        if (n < 0 || (size_t)n >= sizeof(buf) - len) return false;
        len += (size_t)n;
        bool first = true;
        for (int s = 0; s < SC_INPUT_SLOTS; ++s) {
            if (g_bind[a][s].dev < 0) continue;
            n = snprintf(buf + len, sizeof(buf) - len, "%s %s:%d", first ? "" : ",",
                         k_dev_names[g_bind[a][s].dev], (int)g_bind[a][s].code);
            if (n < 0 || (size_t)n >= sizeof(buf) - len) return false;
            len += (size_t)n;
            first = false;
        }
        if (len + 2 >= sizeof(buf)) return false;
        buf[len++] = '\n';
    }
    return sc_file_write_all(SC_ROOT_ABSOLUTE, path, buf, len);
}

bool sc_input_load_bindings(const char *path)
{
    void *data = NULL;
    size_t size = 0;
    if (!sc_file_read_all(SC_ROOT_ABSOLUTE, path, &data, &size, SC_MEM_CORE)) return false;
    sc_config *cfg = sc_config_parse((const char *)data, size, path);
    SC_FREE(data);
    if (!cfg) return false;
    uint32_t applied = 0;
    for (int a = 0; a < SC_ACT_COUNT; ++a) {
        const char *v = sc_config_get(cfg, "bindings", k_action_names[a], NULL);
        if (!v) continue;
        for (int s = 0; s < SC_INPUT_SLOTS; ++s) g_bind[a][s] = (binding){ -1, 0 };
        int slot = 0;
        const char *p = v;
        while (*p && slot < SC_INPUT_SLOTS) {
            while (*p == ' ' || *p == ',') p++;
            if (!*p) break;
            int dev = -1;
            for (int d = 0; d < 3; ++d) {
                size_t dl = strlen(k_dev_names[d]);
                if (strncmp(p, k_dev_names[d], dl) == 0 && p[dl] == ':') { dev = d; p += dl + 1; break; }
            }
            char *end;
            long code = strtol(p, &end, 10);
            if (dev < 0 || end == p) {
                sc_log(SC_LOG_WARN, "input", "%s: bad binding for %s: '%s'", path, k_action_names[a], v);
                break;
            }
            p = end;
            g_bind[a][slot++] = (binding){ (int8_t)dev, (int32_t)code };
        }
        applied++;
    }
    sc_config_free(cfg);
    sc_log(SC_LOG_INFO, "input", "loaded %u action bindings from %s", applied, path);
    return true;
}

/* ------------------------------------------------------------------ raw hooks ------- */
static bool *raw_slot(int dev, int32_t code)
{
    switch (dev) {
    case SC_DEV_KEY:   return (code >= 0 && code < INPUT_MAX_KEYS) ? &g_key[code] : NULL;
    case SC_DEV_MOUSE: return (code >= 0 && code < INPUT_MAX_MOUSE) ? &g_mouse[code] : NULL;
    case SC_DEV_PAD:   return (code >= 0 && code < INPUT_MAX_PAD) ? &g_pad[code] : NULL;
    default:           return NULL;
    }
}

static void latch(int dev, int32_t code)
{
    for (int a = 0; a < SC_ACT_COUNT; ++a)
        for (int s = 0; s < SC_INPUT_SLOTS; ++s)
            if (g_bind[a][s].dev == dev && g_bind[a][s].code == code) g_latched[a] = true;
}

static bool is_console_key(int32_t scancode)
{
    for (int s = 0; s < SC_INPUT_SLOTS; ++s)
        if (g_bind[SC_ACT_CONSOLE][s].dev == SC_DEV_KEY && g_bind[SC_ACT_CONSOLE][s].code == scancode) return true;
    return false;
}

void sc_input__key(int32_t scancode, bool down, bool repeat)
{
    if (scancode < 0 || scancode >= INPUT_MAX_KEYS) return;
    if (g_text_capture && g_has_sink && !is_console_key(scancode)) {
        /* Captured: keys go to the sink, never to actions. Releases still clear raw state. */
        if (down && g_sink.on_key) {
            bool ctrl = g_key[K_LCTRL] || g_key[K_RCTRL];
            bool shift = g_key[K_LSHIFT] || g_key[K_RSHIFT];
            g_sink.on_key(scancode, ctrl, shift, g_sink.user);
        }
        if (scancode == K_LCTRL || scancode == K_RCTRL || scancode == K_LSHIFT || scancode == K_RSHIFT || !down)
            g_key[scancode] = down;
        return;
    }
    if (repeat) return;
    if (down && !g_key[scancode]) latch(SC_DEV_KEY, scancode);
    g_key[scancode] = down;
}

void sc_input__mouse_button(int32_t button, bool down)
{
    if (button < 0 || button >= INPUT_MAX_MOUSE) return;
    if (down && !g_mouse[button]) latch(SC_DEV_MOUSE, button);
    g_mouse[button] = down;
}

void sc_input__mouse_motion(float dx, float dy)
{
    g_mouse_accum.x += dx;
    g_mouse_accum.y += dy;
}

void sc_input__wheel(float dy)
{
    g_scroll_accum += dy;
    if (dy > 0.0f) latch(SC_DEV_MOUSE, MOUSE_WHEEL_UP);
    else if (dy < 0.0f) latch(SC_DEV_MOUSE, MOUSE_WHEEL_DOWN);
}

void sc_input__pad_button(int32_t button, bool down)
{
    if (button < 0 || button >= INPUT_MAX_PAD) return;
    if (down && !g_pad[button]) latch(SC_DEV_PAD, button);
    g_pad[button] = down;
    g_state.gamepad_active = true;
}

void sc_input__pad_axis(int32_t axis, float value)
{
    if (axis < 0 || axis >= 6) return;
    g_axis[axis] = SC_CLAMP(value, -1.0f, 1.0f);
    if (axis >= 4) {   /* triggers -> virtual buttons with hysteresis */
        int32_t vb = axis == 4 ? PAD_VBTN_LT : PAD_VBTN_RT;
        bool was = g_pad[vb];
        bool now = was ? value > 0.35f : value > 0.5f;
        if (now && !was) latch(SC_DEV_PAD, vb);
        g_pad[vb] = now;
    }
    float dz = g_cv_deadzone ? sc_cvar_float(g_cv_deadzone) : 0.2f;
    if (value > dz || value < -dz) g_state.gamepad_active = true;
}

void sc_input__text(const char *utf8)
{
    if (g_text_capture && g_has_sink && g_sink.on_text && utf8) g_sink.on_text(utf8, g_sink.user);
}

void sc_input__reset_all(void)
{
    memset(g_key, 0, sizeof(g_key));
    memset(g_mouse, 0, sizeof(g_mouse));
    memset(g_pad, 0, sizeof(g_pad));
    memset(g_axis, 0, sizeof(g_axis));
    memset(g_latched, 0, sizeof(g_latched));
    g_mouse_accum = (sc_vec2){ 0, 0 };
    g_scroll_accum = 0.0f;
}

void sc_input__focus_lost(void) { sc_input__reset_all(); }

void sc_input_set_text_sink(const sc_input_text_sink *sink)
{
    if (sink) { g_sink = *sink; g_has_sink = true; }
    else { memset(&g_sink, 0, sizeof(g_sink)); g_has_sink = false; }
}

void sc_input_set_text_capture(bool enabled)
{
    if (enabled == g_text_capture) return;
    g_text_capture = enabled;
    g_state.text_input_active = enabled;
    /* Release everything held so movement doesn't stick while typing. */
    if (enabled) sc_input__reset_all();
    sc_platform__text_input(enabled);
}

/* ------------------------------------------------------------------ per tick -------- */
static bool binding_down(sc_action a)
{
    for (int s = 0; s < SC_INPUT_SLOTS; ++s) {
        const binding *b = &g_bind[a][s];
        if (b->dev < 0) continue;
        if (b->dev == SC_DEV_MOUSE && (b->code == MOUSE_WHEEL_UP || b->code == MOUSE_WHEEL_DOWN)) continue;
        bool *raw = raw_slot(b->dev, b->code);
        if (raw && *raw) return true;
    }
    return false;
}

static void playback_step(void)
{
    /* Releases scheduled by "tap" on the previous tick. */
    for (int a = 0; a < SC_ACT_COUNT; ++a) {
        if (g_pb_tap_release[a]) { g_pb_down[a] = false; g_pb_tap_release[a] = false; }
    }
    while (g_pb_next < g_pb_count && g_pb[g_pb_next].tick <= g_pb_tick) {
        pb_event *e = &g_pb[g_pb_next++];
        switch (e->op) {
        case PB_PRESS:   g_pb_down[e->action] = true; break;
        case PB_RELEASE: g_pb_down[e->action] = false; break;
        case PB_TAP:     g_pb_down[e->action] = true; g_pb_tap_release[e->action] = true; break;
        case PB_LOOK:    g_pb_look.x += e->x; g_pb_look.y += e->y; break;
        case PB_MOVE:
            g_pb_move = (sc_vec2){ e->x, e->y };
            g_pb_move_set = (e->x != 0.0f || e->y != 0.0f);
            break;
        case PB_CONSOLE:
            if (g_console_hook) g_console_hook(e->text);
            else sc_console_exec(e->text);
            break;
        case PB_QUIT:    g_pb_quit = true; break;
        }
    }
    g_pb_tick++;
    if (g_pb_next >= g_pb_count && !g_pb_quit) {
        bool any = false;
        for (int a = 0; a < SC_ACT_COUNT; ++a) any |= g_pb_down[a] | g_pb_tap_release[a];
        if (!any && g_pb_active) {
            sc_log(SC_LOG_INFO, "input", "script playback finished after %u ticks", g_pb_tick);
            g_pb_active = false;
        }
    }
}

void sc_input_tick_begin(void)
{
    if (g_pb_active) playback_step();
    for (int a = 0; a < SC_ACT_COUNT; ++a) {
        bool down = binding_down((sc_action)a) || g_pb_down[a];
        bool pressed = (down && !g_prev_down[a]) || g_latched[a];
        g_state.pressed[a] = pressed;
        g_state.released[a] = !down && g_prev_down[a];
        g_state.down[a] = down || g_latched[a];   /* a tap within one frame is down for 1 tick */
        g_prev_down[a] = down;
        g_latched[a] = false;
    }
    float sens = g_cv_sens ? sc_cvar_float(g_cv_sens) : 0.0025f;
    float inv = (g_cv_invert && sc_cvar_bool(g_cv_invert)) ? -1.0f : 1.0f;
    float pad_rate = (g_cv_pad_look ? sc_cvar_float(g_cv_pad_look) : 3.0f) * SC_TICK_DT;
    float dz = g_cv_deadzone ? sc_cvar_float(g_cv_deadzone) : 0.2f;
    float rx = (g_axis[2] > dz || g_axis[2] < -dz) ? g_axis[2] : 0.0f;
    float ry = (g_axis[3] > dz || g_axis[3] < -dz) ? g_axis[3] : 0.0f;
    g_state.look_delta.x += g_mouse_accum.x * sens + rx * pad_rate + g_pb_look.x;
    g_state.look_delta.y += (g_mouse_accum.y * sens + ry * pad_rate) * inv + g_pb_look.y;
    g_mouse_accum = (sc_vec2){ 0, 0 };
    g_pb_look = (sc_vec2){ 0, 0 };
    g_state.scroll += g_scroll_accum;
    g_scroll_accum = 0.0f;

    float mx = (g_state.down[SC_ACT_MOVE_RIGHT] ? 1.0f : 0.0f) - (g_state.down[SC_ACT_MOVE_LEFT] ? 1.0f : 0.0f);
    float my = (g_state.down[SC_ACT_MOVE_FWD] ? 1.0f : 0.0f) - (g_state.down[SC_ACT_MOVE_BACK] ? 1.0f : 0.0f);
    float lx = (g_axis[0] > dz || g_axis[0] < -dz) ? g_axis[0] : 0.0f;
    float ly = (g_axis[1] > dz || g_axis[1] < -dz) ? -g_axis[1] : 0.0f;   /* stick up = forward */
    if (lx != 0.0f || ly != 0.0f) { mx = lx; my = ly; }
    if (g_pb_move_set) { mx = g_pb_move.x; my = g_pb_move.y; }
    g_state.move_axis = (sc_vec2){ SC_CLAMP(mx, -1.0f, 1.0f), SC_CLAMP(my, -1.0f, 1.0f) };
    g_state.text_input_active = g_text_capture;
}

const sc_input_state *sc_input_get(void) { return &g_state; }

void sc_input_tick_consume(void)
{
    memset(g_state.pressed, 0, sizeof(g_state.pressed));
    memset(g_state.released, 0, sizeof(g_state.released));
    g_state.look_delta = (sc_vec2){ 0, 0 };
    g_state.scroll = 0.0f;
}

/* ------------------------------------------------------------------ playback -------- */
static void playback_clear(void)
{
    for (uint32_t i = 0; i < g_pb_count; ++i) SC_FREE(g_pb[i].text);
    SC_FREE(g_pb);
    g_pb = NULL;
    g_pb_count = g_pb_cap = g_pb_next = g_pb_tick = 0;
    g_pb_active = g_pb_quit = false;
    memset(g_pb_down, 0, sizeof(g_pb_down));
    memset(g_pb_tap_release, 0, sizeof(g_pb_tap_release));
    g_pb_move_set = false;
    g_pb_look = (sc_vec2){ 0, 0 };
}

static bool pb_push(const pb_event *e)
{
    if (g_pb_count == g_pb_cap) {
        uint32_t ncap = g_pb_cap ? g_pb_cap * 2 : 64;
        pb_event *n = (pb_event *)SC_REALLOC(g_pb, sizeof(pb_event) * ncap, SC_MEM_CORE);
        if (!n) return false;
        g_pb = n;
        g_pb_cap = ncap;
    }
    g_pb[g_pb_count++] = *e;
    return true;
}

/* Parses script text (exposed for tests through sc_input_playback_begin on a file). */
static bool playback_parse(char *text, const char *name)
{
    int lineno = 0;
    char *save = text;
    while (save && *save) {
        char *line = save;
        char *eol = strchr(line, '\n');
        if (eol) { *eol = '\0'; save = eol + 1; } else save = NULL;
        lineno++;
        char *hash = strchr(line, '#');
        if (hash) *hash = '\0';
        while (*line == ' ' || *line == '\t') line++;
        size_t ln = strlen(line);
        while (ln && (line[ln - 1] == ' ' || line[ln - 1] == '\t' || line[ln - 1] == '\r')) line[--ln] = '\0';
        if (!*line) continue;

        char *end;
        unsigned long tick = strtoul(line, &end, 10);
        if (end == line) goto bad;
        char *p = end;
        while (*p == ' ' || *p == '\t') p++;
        char verb[16];
        size_t vl = 0;
        while (*p && *p != ' ' && *p != '\t' && vl < sizeof(verb) - 1) verb[vl++] = *p++;
        verb[vl] = '\0';
        while (*p == ' ' || *p == '\t') p++;

        pb_event e;
        memset(&e, 0, sizeof(e));
        e.tick = (uint32_t)tick;
        if (ieq(verb, "press") || ieq(verb, "release") || ieq(verb, "tap")) {
            e.op = ieq(verb, "press") ? PB_PRESS : ieq(verb, "release") ? PB_RELEASE : PB_TAP;
            if (!sc_action_from_name(p, &e.action)) goto bad;
        } else if (ieq(verb, "look") || ieq(verb, "move")) {
            e.op = ieq(verb, "look") ? PB_LOOK : PB_MOVE;
            char *q;
            e.x = strtof(p, &q);
            if (q == p) goto bad;
            p = q;
            e.y = strtof(p, &q);
            if (q == p) goto bad;
        } else if (ieq(verb, "console")) {
            e.op = PB_CONSOLE;
            size_t n = strlen(p);
            if (!n) goto bad;
            e.text = (char *)SC_ALLOC(n + 1, SC_MEM_CORE);
            if (!e.text) return false;
            memcpy(e.text, p, n + 1);
        } else if (ieq(verb, "quit")) {
            e.op = PB_QUIT;
        } else {
            goto bad;
        }
        if (!pb_push(&e)) { SC_FREE(e.text); return false; }
        continue;
    bad:
        sc_log(SC_LOG_ERROR, "input", "%s:%d: bad script line", name, lineno);
        return false;
    }
    /* Stable sort by tick (insertion sort; scripts are small). */
    for (uint32_t i = 1; i < g_pb_count; ++i) {
        pb_event k = g_pb[i];
        uint32_t j = i;
        while (j > 0 && g_pb[j - 1].tick > k.tick) { g_pb[j] = g_pb[j - 1]; j--; }
        g_pb[j] = k;
    }
    return true;
}

bool sc_input_playback_begin(const char *script_path)
{
    playback_clear();
    void *data = NULL;
    size_t size = 0;
    if (!sc_file_read_all(SC_ROOT_ABSOLUTE, script_path, &data, &size, SC_MEM_TEMP)) {
        sc_log(SC_LOG_ERROR, "input", "cannot read input script '%s'", script_path);
        return false;
    }
    bool ok = playback_parse((char *)data, script_path);
    SC_FREE(data);
    if (!ok) { playback_clear(); return false; }
    g_pb_active = true;
    sc_log(SC_LOG_INFO, "input", "playing input script %s (%u events)", script_path, g_pb_count);
    return true;
}

bool sc_input_playback_active(void) { return g_pb_active; }
bool sc_input_playback_quit_requested(void) { return g_pb_quit; }
void sc_input_set_console_hook(sc_input_console_fn fn) { g_console_hook = fn; }

/* ------------------------------------------------------------------ lifecycle ------- */
void sc_input_init(void)
{
    memset(&g_state, 0, sizeof(g_state));
    sc_input__reset_all();
    memset(g_prev_down, 0, sizeof(g_prev_down));
    g_text_capture = false;
    sc_input_reset_default_bindings();
    g_cv_sens = sc_cvar_register("m_sensitivity", SC_CVAR_FLOAT, "0.0025", 0.0001f, 0.05f, SC_CVAR_ARCHIVE,
                                 "mouse look, radians per pixel");
    g_cv_invert = sc_cvar_register("m_invert_y", SC_CVAR_BOOL, "0", 0.0f, 0.0f, SC_CVAR_ARCHIVE, "invert mouse/stick Y");
    g_cv_pad_look = sc_cvar_register("pad_look_speed", SC_CVAR_FLOAT, "3.0", 0.1f, 20.0f, SC_CVAR_ARCHIVE,
                                     "gamepad look speed, radians per second at full deflection");
    g_cv_deadzone = sc_cvar_register("pad_deadzone", SC_CVAR_FLOAT, "0.2", 0.0f, 0.9f, SC_CVAR_ARCHIVE,
                                     "gamepad stick deadzone");
}

void sc_input_shutdown(void)
{
    playback_clear();
    sc_input_set_text_sink(NULL);
    g_console_hook = NULL;
    g_cv_sens = g_cv_invert = g_cv_pad_look = g_cv_deadzone = NULL;
}
