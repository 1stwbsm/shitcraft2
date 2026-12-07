/*
 * test_input.c — Input tests (headless backend): default bindings, raw events -> action
 *                down/pressed/released edges, in-frame tap latching, mouse look scaling,
 *                text capture + sink (console toggle passes through), bindings save/load,
 *                scripted playback (press/tap/look/move/console/quit, tick accuracy) and
 *                malformed scripts.
 *
 * Owner: engine-core (tests/core/).
 * Thread-safety: main thread only.
 */
#include "sc_test.h"
#include "platform/platform_private.h"

#include <stdio.h>

enum { K_W = 26, K_GRAVE = 53, K_RETURN = 40, K_A = 4 };

static void tick(void) { sc_input_tick_begin(); }

static void test_actions_and_edges(void)
{
    sc_input_state const *s = sc_input_get();
    sc_input__key(K_W, true, false);
    tick();
    CHECK(s->down[SC_ACT_MOVE_FWD] && s->pressed[SC_ACT_MOVE_FWD]);
    CHECK(s->move_axis.y == 1.0f);
    sc_input_tick_consume();
    tick();
    CHECK(s->down[SC_ACT_MOVE_FWD] && !s->pressed[SC_ACT_MOVE_FWD]);
    sc_input_tick_consume();
    sc_input__key(K_W, false, false);
    tick();
    CHECK(!s->down[SC_ACT_MOVE_FWD] && s->released[SC_ACT_MOVE_FWD]);
    sc_input_tick_consume();

    /* Press + release within one frame (before the tick) is still seen for one tick. */
    sc_input__mouse_button(1, true);
    sc_input__mouse_button(1, false);
    tick();
    CHECK(s->pressed[SC_ACT_PRIMARY] && s->down[SC_ACT_PRIMARY]);
    sc_input_tick_consume();
    tick();
    CHECK(!s->down[SC_ACT_PRIMARY]);
    sc_input_tick_consume();

    /* Mouse look is scaled by m_sensitivity; wheel maps to slot next/prev presses. */
    sc_cvar_set(sc_cvar_find("m_sensitivity"), "0.01");
    sc_input__mouse_motion(10.0f, -5.0f);
    sc_input__wheel(-1.0f);
    tick();
    CHECK(s->look_delta.x > 0.0999f && s->look_delta.x < 0.1001f);
    CHECK(s->look_delta.y < -0.0499f && s->look_delta.y > -0.0501f);
    CHECK(s->pressed[SC_ACT_SLOT_NEXT]);
    CHECK(s->scroll == -1.0f);
    sc_input_tick_consume();
    CHECK(s->look_delta.x == 0.0f && s->scroll == 0.0f);

    /* Gamepad: left stick drives move_axis past the deadzone; triggers act as buttons. */
    sc_input__pad_axis(1, -1.0f);
    sc_input__pad_axis(5, 0.9f);
    tick();
    CHECK(s->move_axis.y == 1.0f);
    CHECK(s->pressed[SC_ACT_PRIMARY]);
    CHECK(s->gamepad_active);
    sc_input_tick_consume();
    sc_input__reset_all();
    tick();
    sc_input_tick_consume();
}

static char g_typed[64];
static int  g_keys;
static void on_text(const char *t, void *u) { (void)u; strncat(g_typed, t, sizeof(g_typed) - strlen(g_typed) - 1); }
static void on_key(int32_t sc, bool ctrl, bool shift, void *u) { (void)ctrl; (void)shift; (void)u; if (sc == K_RETURN) g_keys++; }

static void test_text_capture(void)
{
    const sc_input_state *s = sc_input_get();
    sc_input_text_sink sink = { on_text, on_key, NULL };
    sc_input_set_text_sink(&sink);
    sc_input_set_text_capture(true);
    sc_input__key(K_A, true, false);          /* goes to the sink, not to MOVE_LEFT */
    sc_input__text("hi");
    sc_input__key(K_RETURN, true, false);
    tick();
    CHECK(!s->down[SC_ACT_MOVE_LEFT]);
    CHECK(s->text_input_active);
    CHECK_STR(g_typed, "hi");
    CHECK_EQ_INT(g_keys, 1);
    sc_input_tick_consume();
    sc_input__key(K_GRAVE, true, false);      /* console toggle passes through capture */
    tick();
    CHECK(s->pressed[SC_ACT_CONSOLE]);
    sc_input_tick_consume();
    sc_input__key(K_GRAVE, false, false);
    sc_input__key(K_A, false, false);
    sc_input_set_text_capture(false);
    sc_input_set_text_sink(NULL);
    tick();
    sc_input_tick_consume();
}

static void test_bindings_roundtrip(void)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/config/bindings.ini", g_test_dir);
    sc_input_bind(SC_ACT_JUMP, 0, SC_DEV_KEY, 99);
    sc_input_bind(SC_ACT_JUMP, 2, SC_DEV_MOUSE, 5);
    CHECK(sc_input_save_bindings(path));
    sc_input_reset_default_bindings();
    sc_input_device dev;
    int32_t code;
    CHECK(sc_input_get_binding(SC_ACT_JUMP, 0, &dev, &code) && code == 44);   /* default: space */
    CHECK(sc_input_load_bindings(path));
    CHECK(sc_input_get_binding(SC_ACT_JUMP, 0, &dev, &code) && dev == SC_DEV_KEY && code == 99);
    CHECK(sc_input_get_binding(SC_ACT_JUMP, 2, &dev, &code) && dev == SC_DEV_MOUSE && code == 5);
    sc_action a;
    CHECK(sc_action_from_name("fly_toggle", &a) && a == SC_ACT_FLY_TOGGLE);
    CHECK_STR(sc_action_name(SC_ACT_PROFILER), "PROFILER");
    sc_input_reset_default_bindings();
}

static char g_console_lines[4][64];
static int  g_console_n;
static void console_hook(const char *line)
{
    if (g_console_n < 4) snprintf(g_console_lines[g_console_n], 64, "%s", line);
    g_console_n++;
}

static void test_playback(void)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/test.script", g_test_dir);
    const char *script =
        "# test\n"
        "2 press MOVE_FWD\n"
        "4 release MOVE_FWD   # comment\n"
        "1 tap JUMP\n"
        "3 look 0.5 -0.25\n"
        "5 move 0.5 -1\n"
        "6 console /gore 2\n"
        "8 quit\n";
    CHECK(sc_file_write_all(SC_ROOT_ABSOLUTE, path, script, strlen(script)));
    sc_input_set_console_hook(console_hook);
    CHECK(sc_input_playback_begin(path));
    CHECK(sc_input_playback_active());
    const sc_input_state *s = sc_input_get();
    bool fwd[10] = { 0 }, jump[10] = { 0 };
    float lookx[10] = { 0 }, movex[10] = { 0 };
    int quit_tick = -1;
    for (int t = 0; t < 10; ++t) {
        sc_input_tick_begin();
        fwd[t] = s->down[SC_ACT_MOVE_FWD];
        jump[t] = s->pressed[SC_ACT_JUMP];
        lookx[t] = s->look_delta.x;
        movex[t] = s->move_axis.x;
        if (quit_tick < 0 && sc_input_playback_quit_requested()) quit_tick = t;
        sc_input_tick_consume();
    }
    CHECK(!fwd[1] && fwd[2] && fwd[3] && !fwd[4]);
    CHECK(!jump[0] && jump[1] && !jump[2]);
    CHECK(lookx[3] == 0.5f && lookx[4] == 0.0f);
    CHECK(movex[5] == 0.5f);
    CHECK_EQ_INT(g_console_n, 1);
    CHECK_STR(g_console_lines[0], "/gore 2");
    CHECK_EQ_INT(quit_tick, 8);

    const char *bad = "0 press NOT_AN_ACTION\n";
    CHECK(sc_file_write_all(SC_ROOT_ABSOLUTE, path, bad, strlen(bad)));
    CHECK(!sc_input_playback_begin(path));
    CHECK(!sc_input_playback_active());
    CHECK(!sc_input_playback_begin("/nonexistent/file.script"));
    sc_input_set_console_hook(NULL);
}

int main(int argc, char **argv)
{
    test_init(argc, argv);
    sc_window_desc wd = { "test", 320, 200, false, false, 4, 6, false };
    CHECK(sc_platform_init_ex(&wd, true));
    CHECK(sc_platform_is_headless());
    CHECK(sc_platform_pump_events());
    RUN(test_actions_and_edges);
    RUN(test_text_capture);
    RUN(test_bindings_roundtrip);
    RUN(test_playback);
    sc_platform_shutdown();
    return test_finish();
}
