/*
 * sdl3_input.c — SDL3 event pump: translates SDL events into the backend-independent input
 *                hooks (input.c): keyboard scancodes, mouse buttons/motion/wheel, gamepads
 *                (hot-plug, buttons, axes), text input, focus and quit.
 *
 * Owner: engine-core (src/platform/).
 * Thread-safety: main thread only.
 * Mouse buttons map 1:1 to SDL (1 left, 2 middle, 3 right, 4/5 extra). Gamepad axes map to
 *   0 LX, 1 LY, 2 RX, 3 RY, 4 LT, 5 RT (SDL_GamepadAxis order) normalised to -1..1 / 0..1.
 */
#include "sdl3_internal.h"
#include "core/core_private.h"

#define MAX_PADS 4

static SDL_Gamepad *g_pads[MAX_PADS];

static void pad_open(SDL_JoystickID id)
{
    for (int i = 0; i < MAX_PADS; ++i) {
        if (g_pads[i]) continue;
        g_pads[i] = SDL_OpenGamepad(id);
        if (g_pads[i]) sc_log(SC_LOG_INFO, "input", "gamepad connected: %s", SDL_GetGamepadName(g_pads[i]));
        return;
    }
}

static void pad_close(SDL_JoystickID id)
{
    for (int i = 0; i < MAX_PADS; ++i) {
        if (g_pads[i] && SDL_GetGamepadID(g_pads[i]) == id) {
            sc_log(SC_LOG_INFO, "input", "gamepad disconnected");
            SDL_CloseGamepad(g_pads[i]);
            g_pads[i] = NULL;
            sc_input__reset_all();
        }
    }
}

void sc_sdl3_input_init(void)
{
    int n = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&n);
    for (int i = 0; ids && i < n; ++i) pad_open(ids[i]);
    SDL_free(ids);
}

void sc_sdl3_input_shutdown(void)
{
    for (int i = 0; i < MAX_PADS; ++i) {
        if (g_pads[i]) { SDL_CloseGamepad(g_pads[i]); g_pads[i] = NULL; }
    }
}

bool sc_platform_pump_events(void)
{
    if (g_sdl_headless || !g_sdl_window) return !sc_core_quit_requested();
    SDL_Event ev;
    bool quit = false;
    while (SDL_PollEvent(&ev)) {
        switch (ev.type) {
        case SDL_EVENT_QUIT:
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            quit = true;
            break;
        case SDL_EVENT_WINDOW_FOCUS_LOST:
            g_sdl_focused = false;
            sc_input__focus_lost();
            break;
        case SDL_EVENT_WINDOW_FOCUS_GAINED:
            g_sdl_focused = true;
            break;
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP:
            sc_input__key((int32_t)ev.key.scancode, ev.type == SDL_EVENT_KEY_DOWN, ev.key.repeat);
            break;
        case SDL_EVENT_TEXT_INPUT:
            sc_input__text(ev.text.text);
            break;
        case SDL_EVENT_MOUSE_MOTION:
            sc_input__mouse_motion(ev.motion.xrel, ev.motion.yrel);
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
            sc_input__mouse_button((int32_t)ev.button.button, ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN);
            break;
        case SDL_EVENT_MOUSE_WHEEL: {
            float dy = ev.wheel.y;
            if (ev.wheel.direction == SDL_MOUSEWHEEL_FLIPPED) dy = -dy;
            sc_input__wheel(dy);
            break;
        }
        case SDL_EVENT_GAMEPAD_ADDED:
            pad_open(ev.gdevice.which);
            break;
        case SDL_EVENT_GAMEPAD_REMOVED:
            pad_close(ev.gdevice.which);
            break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        case SDL_EVENT_GAMEPAD_BUTTON_UP:
            sc_input__pad_button((int32_t)ev.gbutton.button, ev.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN);
            break;
        case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
            float v = (float)ev.gaxis.value / 32767.0f;
            if (v < -1.0f) v = -1.0f;
            sc_input__pad_axis((int32_t)ev.gaxis.axis, v);
            break;
        }
        default:
            break;
        }
    }
    if (quit) sc_core_request_quit();
    return !sc_core_quit_requested();
}

void sc_platform_inject_key(int32_t scancode, bool down)
{
    if (!g_sdl_window) { sc_input__key(scancode, down, false); return; }
    SDL_Event ev;
    SDL_zero(ev);
    ev.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    ev.key.timestamp = SDL_GetTicksNS();
    ev.key.windowID = SDL_GetWindowID(g_sdl_window);
    ev.key.scancode = (SDL_Scancode)scancode;
    ev.key.key = SDL_GetKeyFromScancode((SDL_Scancode)scancode, SDL_KMOD_NONE, false);
    ev.key.down = down;
    ev.key.repeat = false;
    if (!SDL_PushEvent(&ev)) sc_log(SC_LOG_WARN, "input", "SDL_PushEvent failed: %s", SDL_GetError());
}

void sc_platform_inject_text(const char *text)
{
    if (!g_sdl_window) { sc_input__text(text); return; }
    SDL_Event ev;
    SDL_zero(ev);
    ev.type = SDL_EVENT_TEXT_INPUT;
    ev.text.timestamp = SDL_GetTicksNS();
    ev.text.windowID = SDL_GetWindowID(g_sdl_window);
    ev.text.text = text;
    if (!SDL_PushEvent(&ev)) sc_log(SC_LOG_WARN, "input", "SDL_PushEvent failed: %s", SDL_GetError());
}
