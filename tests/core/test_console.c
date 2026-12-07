/*
 * test_console.c — Unit tests: tokenizer (quotes, escapes, slash, limits), command registry
 *                  and replacement, deferred exec queue (incl. from another thread), built-ins
 *                  (/gore clamp, /set, /get, /echo, /quit, cvar shorthand, stubs), tab
 *                  completion, line editor history, log ring buffer.
 *
 * Owner: engine-core (tests/core/).
 * Thread-safety: one test queues commands from a raw thread; the rest is main thread.
 */
#include "sc_test.h"
#include "sc/sc_platform.h"

static int  g_calls;
static int  g_last_argc;
static char g_last_args[4][64];

static void cmd_probe(int argc, const char **argv, void *user)
{
    g_calls += (int)(intptr_t)user;
    g_last_argc = argc;
    for (int i = 0; i < argc && i < 4; ++i) snprintf(g_last_args[i], sizeof(g_last_args[i]), "%s", argv[i]);
}

static void test_tokenize(void)
{
    char st[256];
    const char *av[8];
    int n = sc_console_tokenize("  /give  \"iron ingot\" 12 \"say \\\"hi\\\"\"", st, sizeof(st), av, 8);
    CHECK_EQ_INT(n, 4);
    CHECK_STR(av[0], "give");
    CHECK_STR(av[1], "iron ingot");
    CHECK_STR(av[2], "12");
    CHECK_STR(av[3], "say \"hi\"");
    CHECK_EQ_INT(sc_console_tokenize("", st, sizeof(st), av, 8), 0);
    CHECK_EQ_INT(sc_console_tokenize("a b c d e", st, sizeof(st), av, 3), 3);   /* max args */
    char tiny[6];
    n = sc_console_tokenize("abcdefgh ij", tiny, sizeof(tiny), av, 8);          /* truncates safely */
    CHECK(n >= 1);
    CHECK(strlen(av[0]) < sizeof(tiny));
}

static void test_registry_and_exec(void)
{
    sc_console_register("probe", cmd_probe, (void *)(intptr_t)1, "<args>");
    CHECK(sc_console_exec_now("/probe one \"two three\""));
    CHECK_EQ_INT(g_calls, 1);
    CHECK_EQ_INT(g_last_argc, 3);
    CHECK_STR(g_last_args[2], "two three");
    CHECK(sc_console_exec_now("PROBE x"));       /* case-insensitive */
    CHECK_EQ_INT(g_calls, 2);
    sc_console_register("/probe", cmd_probe, (void *)(intptr_t)10, "");   /* replaces */
    sc_console_exec_now("probe");
    CHECK_EQ_INT(g_calls, 12);
    CHECK(!sc_console_exec_now("/definitely_not_a_command"));

    /* Deferred queue: nothing runs until update. */
    sc_console_exec("/probe queued");
    CHECK_EQ_INT(g_calls, 12);
    sc_console_update();
    CHECK_EQ_INT(g_calls, 22);
}

static int exec_thread(void *user)
{
    (void)user;
    for (int i = 0; i < 100; ++i) sc_console_exec("/probe fromthread");
    return 0;
}

static void test_exec_from_thread(void)
{
    int before = g_calls;
    sc_thread *t = sc_thread_create(exec_thread, NULL, "contest");
    sc_thread_join(t);
    sc_console_update();
    CHECK_EQ_INT(g_calls, before + 1000);   /* weight 10 per call, 100 calls */
}

static void test_builtins(void)
{
    sc_cvar *gore = sc_cvar_find("gore_level");
    CHECK(gore && sc_cvar_int(gore) == 1);   /* default 1 */
    sc_console_exec_now("/gore 3");
    CHECK_EQ_INT(sc_cvar_int(gore), 3);
    sc_console_exec_now("/gore 7");          /* out of range: rejected, unchanged */
    CHECK_EQ_INT(sc_cvar_int(gore), 3);
    sc_console_exec_now("/gore abc");
    CHECK_EQ_INT(sc_cvar_int(gore), 3);
    sc_console_exec_now("/gore 0");
    CHECK_EQ_INT(sc_cvar_int(gore), 0);
    sc_console_exec_now("/set gore_level 2");
    CHECK_EQ_INT(sc_cvar_int(gore), 2);
    sc_console_exec_now("gore_level 1");     /* cvar shorthand */
    CHECK_EQ_INT(sc_cvar_int(gore), 1);
    sc_console_exec_now("/timescale 0.5");
    CHECK(sc_console_timescale() == 0.5f);
    sc_console_exec_now("/timescale 1");
    CHECK(sc_console_exec_now("/help"));
    CHECK(sc_console_exec_now("/help gore"));
    CHECK(sc_console_exec_now("/time"));
    CHECK(sc_console_exec_now("/nuke tsar"));   /* stub prints owner, still "known" */
    CHECK(sc_console_exec_now("/echo hello   world"));
    sc_log_line lines[4];
    uint32_t n = sc_log_read_recent(lines, 4);
    bool found = false;
    for (uint32_t i = 0; i < n; ++i) found |= strcmp(lines[i].text, "hello world") == 0;
    CHECK(found);
    CHECK(!sc_core_quit_requested());
    sc_console_exec_now("/quit");
    CHECK(sc_core_quit_requested());
}

static void test_completion_and_editor(void)
{
    char out[128];
    uint32_t m = sc_console_complete("/gor", out, sizeof(out));
    CHECK(m >= 2);                     /* /gore and gore_level */
    CHECK_STR(out, "/gore");           /* common prefix */
    m = sc_console_complete("/timesc", out, sizeof(out));
    CHECK(m >= 1);
    CHECK(strncmp(out, "/timescale", 10) == 0);
    m = sc_console_complete("/zzzz", out, sizeof(out));
    CHECK_EQ_INT(m, 0);

    sc_console_ui_set_open(true);
    sc_console_ui_text("/probe a`~");   /* toggle chars are filtered */
    uint32_t cur;
    CHECK_STR(sc_console_ui_line(&cur), "/probe a");
    sc_console_ui_key(SC_CONKEY_LEFT, false);
    sc_console_ui_key(SC_CONKEY_BACKSPACE, false);   /* removes the space */
    CHECK_STR(sc_console_ui_line(NULL), "/probea");
    sc_console_ui_key(SC_CONKEY_END, false);
    sc_console_ui_key(SC_CONKEY_ENTER, false);
    CHECK_STR(sc_console_ui_line(NULL), "");
    sc_console_ui_text("/echo second");
    sc_console_ui_key(SC_CONKEY_ENTER, false);
    sc_console_ui_key(SC_CONKEY_UP, false);
    CHECK_STR(sc_console_ui_line(NULL), "/echo second");
    sc_console_ui_key(SC_CONKEY_UP, false);
    CHECK_STR(sc_console_ui_line(NULL), "/probea");
    sc_console_ui_key(SC_CONKEY_DOWN, false);
    CHECK_STR(sc_console_ui_line(NULL), "/echo second");
    sc_console_ui_key(SC_CONKEY_ESCAPE, false);
    CHECK(!sc_console_ui_open());
    sc_console_update();   /* run the two queued lines */
}

int main(int argc, char **argv)
{
    test_init(argc, argv);
    RUN(test_tokenize);
    RUN(test_registry_and_exec);
    RUN(test_exec_from_thread);
    RUN(test_builtins);
    RUN(test_completion_and_editor);
    return test_finish();
}
