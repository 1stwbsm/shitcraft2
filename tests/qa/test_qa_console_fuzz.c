/*
 * test_qa_console_fuzz.c — Random-input robustness for the console tokenizer/executor, the
 *                          console line editor and the INI config / cvar archive parsers.
 *
 * Owner: qa-tester (tests/qa/).
 * Thread-safety: main thread only.
 * Run under ASan+UBSan (debug preset): the pass criterion is "no crash, no sanitizer report,
 * invariants hold". Inputs are generated from a logged seed (see sc_qa.h) so any failure is
 * replayable with --seed. Iterations: 100k per target (env SC_QA_FUZZ_ITERS overrides).
 * Test buffers use plain malloc with exact sizes on purpose: ASan redzones then catch
 * off-by-one writes that the engine's tracked heap (16-byte rounding) would hide.
 */
#include "sc_qa_engine.h"
#include "sc/sc_platform.h"

static uint32_t g_iters = 100000;

/* Random byte string, NUL-terminated, length in [0, maxlen]. Mixes three regimes: uniform
 * bytes, a syntax-heavy alphabet and dictionary words, so the parsers reach deep states. */
static const char *const k_words[] = {
    "help", "set", "get", "cvars", "timescale", "cheats", "echo", "time", "gore", "give", "tp",
    "spawn", "nuke", "ragdoll_debug", "gore_level", "qa_int", "qa_float", "qa_bool", "qa_str",
    "qa_cheat", "[cvars]", "[", "]", "=", " = ", "\"", "\\\"", "\\\\", "\\", ";", " ;", "#", " #",
    "\n", "\r\n", "\t", " ", "/", "//", "1", "0", "-1", "3", "1e309", "-1e309", "nan", "inf",
    "0x7fffffff", "99999999999999999999", "true", "off", "\xC3\xA9", "\xFF\xFE", "~", "`",
};

static size_t gen_string(qa_rng *r, char *out, size_t maxlen, bool allow_nul)
{
    size_t len = qa_rng_below(r, (uint32_t)maxlen + 1);
    uint32_t mode = qa_rng_below(r, 3);
    size_t n = 0;
    while (n < len) {
        if (mode == 0) {
            int c = (int)qa_rng_below(r, allow_nul ? 256 : 255) + (allow_nul ? 0 : 1);
            out[n++] = (char)c;
        } else if (mode == 1) {
            static const char k_syn[] = "[]=;#\"\\ \t\r\n/abcXYZ019_-.";
            out[n++] = k_syn[qa_rng_below(r, (uint32_t)sizeof(k_syn) - 1)];
        } else {
            const char *w = k_words[qa_rng_below(r, (uint32_t)QA_COUNT(k_words))];
            size_t wl = strlen(w);
            if (n + wl > len) wl = len - n;
            memcpy(out + n, w, wl);
            n += wl;
            if (n < len && qa_rng_chance(r, 60)) out[n++] = ' ';
        }
    }
    out[n] = '\0';
    return n;
}

static void probe_cmd(int argc, const char **argv, void *user)
{
    /* Touch every argument byte: ASan flags any argv that is not a valid C string. */
    size_t total = 0;
    for (int i = 0; i < argc; ++i) total += strlen(argv[i]);
    *(size_t *)user += total + 1;
}

/* ---------------------------------------------------------------- tokenizer ------- */
static void t_tokenize_fuzz(void)
{
    qa_engine_begin(0);
    qa_rng r;
    qa_rng_for(&r, "tokenize");
    char line[1200];
    const char *argv[64];
    uint32_t bad = 0;
    for (uint32_t it = 0; it < g_iters; ++it) {
        gen_string(&r, line, sizeof(line) - 1, false);
        size_t storage_size = 1 + qa_rng_below(&r, 700);
        int max_args = 1 + (int)qa_rng_below(&r, 64);
        char *storage = (char *)malloc(storage_size);   /* exact size: ASan catches overflow */
        QA_REQUIRE(storage);
        int argc = sc_console_tokenize(line, storage, storage_size, argv, max_args);
        if (argc < 0 || argc > max_args) bad++;
        for (int i = 0; i < argc; ++i) {
            const char *a = argv[i];
            if (a < storage || a >= storage + storage_size) { bad++; continue; }
            /* each argument must be NUL-terminated inside storage */
            if (!memchr(a, '\0', (size_t)(storage + storage_size - a))) bad++;
        }
        free(storage);
    }
    QA_CHECK_EQ(bad, 0);
    /* Degenerate parameters. */
    char s1[1];
    QA_CHECK_EQ(sc_console_tokenize(NULL, s1, 1, argv, 4), 0);
    QA_CHECK_EQ(sc_console_tokenize("a b", NULL, 1, argv, 4), 0);
    QA_CHECK_EQ(sc_console_tokenize("a b", s1, 0, argv, 4), 0);
    QA_CHECK_EQ(sc_console_tokenize("a b", s1, 1, argv, 0), 0);
    QA_CHECK_EQ(sc_console_tokenize("a b", s1, 1, argv, 4), 0);   /* no room for a token + NUL */
    qa_engine_end();
}

/* ---------------------------------------------------------------- exec ------------ */
static void t_exec_fuzz(void)
{
    qa_engine_begin(0);
    size_t touched = 0;
    sc_console_register("qa_probe", probe_cmd, &touched, "<anything>");
    sc_cvar_register("qa_int", SC_CVAR_INT, "5", 0.0f, 10.0f, SC_CVAR_NONE, "");
    sc_cvar_register("qa_float", SC_CVAR_FLOAT, "0.5", -1.0f, 1.0f, SC_CVAR_ARCHIVE, "");
    sc_cvar_register("qa_bool", SC_CVAR_BOOL, "1", 0.0f, 0.0f, SC_CVAR_NONE, "");
    sc_cvar_register("qa_str", SC_CVAR_STRING, "hello", 0.0f, 0.0f, SC_CVAR_ARCHIVE, "");
    sc_cvar_register("qa_cheat", SC_CVAR_INT, "0", 0.0f, 0.0f, SC_CVAR_CHEAT, "");
    qa_rng r;
    qa_rng_for(&r, "exec");
    char line[1200];
    for (uint32_t it = 0; it < g_iters; ++it) {
        gen_string(&r, line + 9, sizeof(line) - 10, false);
        const char *p = line + 9;
        if (qa_rng_chance(&r, 20)) { memcpy(line, "qa_probe ", 9); p = line; }
        if (qa_rng_chance(&r, 50)) sc_console_exec_now(p);
        else {
            sc_console_exec(p);
            if (qa_rng_chance(&r, 30)) sc_console_update();
        }
        /* Invariants: clamped cvars stay in range whatever the console did. */
        int32_t qi = sc_cvar_int(sc_cvar_find("qa_int"));
        float qf = sc_cvar_float(sc_cvar_find("qa_float"));
        float ts = sc_console_timescale();
        int32_t gore = sc_cvar_int(sc_cvar_find("gore_level"));
        if (qi < 0 || qi > 10 || !(qf >= -1.0f && qf <= 1.0f) || !(ts >= 0.0f && ts <= 16.0f) ||
            gore < 0 || gore > 3) {
            QA__FAIL("cvar out of range after '%s': qa_int %d qa_float %g timescale %g gore %d", p, qi,
                     (double)qf, (double)ts, gore);
            break;
        }
    }
    sc_console_update();
    QA_CHECK(touched > 0);
    qa_engine_end();
}

/* ---------------------------------------------------------------- line editor ----- */
static void t_editor_fuzz(void)
{
    qa_engine_begin(0);
    qa_rng r;
    qa_rng_for(&r, "editor");
    char text[64];
    uint32_t bad = 0;
    sc_console_ui_set_open(true);
    for (uint32_t it = 0; it < g_iters; ++it) {
        uint32_t op = qa_rng_below(&r, 10);
        if (op < 4) {
            gen_string(&r, text, sizeof(text) - 1, false);
            sc_console_ui_text(text);
        } else if (op < 9) {
            int key = 1 + (int)qa_rng_below(&r, SC_CONKEY_ESCAPE + 2);   /* includes an unknown key */
            if (key == SC_CONKEY_ESCAPE && qa_rng_chance(&r, 80)) key = SC_CONKEY_TAB;
            sc_console_ui_key(key, qa_rng_chance(&r, 20));
        } else {
            sc_console_ui_set_open(true);
        }
        if (!sc_console_ui_open()) sc_console_ui_set_open(true);
        uint32_t cur = 0;
        const char *l = sc_console_ui_line(&cur);
        size_t len = strlen(l);
        if (len >= 256 || cur > len) bad++;
        if ((it & 1023u) == 0) sc_console_update();   /* executes the Enter'ed lines */
    }
    sc_console_update();
    QA_CHECK_EQ(bad, 0);
    qa_engine_end();
}

/* ---------------------------------------------------------------- INI parser ------ */
static void t_ini_fuzz(void)
{
    qa_engine_begin(0);
    qa_rng r;
    qa_rng_for(&r, "ini");
    char buf[2048];
    uint32_t bad = 0;
    for (uint32_t it = 0; it < g_iters; ++it) {
        size_t len = gen_string(&r, buf, sizeof(buf) - 1, true);
        /* Exact-size, NOT NUL-terminated copy: the parser must honour `len`. */
        char *exact = (char *)malloc(len ? len : 1);
        QA_REQUIRE(exact);
        memcpy(exact, buf, len);
        sc_config *cfg = sc_config_parse(exact, len, "fuzz");
        free(exact);
        if (!cfg) { bad++; continue; }
        uint32_t n = sc_config_count(cfg);
        for (uint32_t i = 0; i < n; ++i) {
            const char *sec = NULL, *key = NULL, *val = NULL;
            if (!sc_config_entry(cfg, i, &sec, &key, &val) || !sec || !key || !val || !*key) { bad++; continue; }
            /* lookup must find *some* value for every key (last duplicate wins) */
            if (!sc_config_get(cfg, sec, key, NULL)) bad++;
            (void)sc_config_get_int(cfg, sec, key, 7);
            (void)sc_config_get_float(cfg, sec, key, 7.0f);
            if (strchr(key, '\n') || strchr(sec, '\n') || strchr(val, '\n')) bad++;
        }
        QA_CHECK(!sc_config_entry(cfg, n, NULL, NULL, NULL));
        (void)sc_config_get(cfg, NULL, "x", NULL);
        sc_config_free(cfg);
    }
    QA_CHECK_EQ(bad, 0);
    QA_CHECK(sc_config_get(NULL, "a", "b", "def") != NULL);
    sc_config_free(NULL);
    qa_engine_end();
}

/* ---------------------------------------------------------------- archive load ---- */
static void t_archive_fuzz(void)
{
    qa_engine_begin(0);
    sc_cvar_register("qa_int", SC_CVAR_INT, "5", 0.0f, 10.0f, SC_CVAR_ARCHIVE, "");
    sc_cvar_register("qa_float", SC_CVAR_FLOAT, "0.5", -1.0f, 1.0f, SC_CVAR_ARCHIVE, "");
    sc_cvar_register("qa_str", SC_CVAR_STRING, "hello", 0.0f, 0.0f, SC_CVAR_ARCHIVE, "");
    qa_rng r;
    qa_rng_for(&r, "archive");
    char path[600];
    sc_file_resolve(SC_ROOT_USER, "config/fuzz.ini", path, sizeof(path));
    sc_file_mkdirs_for(path);
    char body[1500];
    uint32_t iters = g_iters / 20;   /* file IO per iteration */
    for (uint32_t it = 0; it < iters; ++it) {
        size_t len = gen_string(&r, body + 8, sizeof(body) - 9, true);
        memcpy(body, "[cvars]\n", 8);
        QA_REQUIRE(sc_file_write_all(SC_ROOT_ABSOLUTE, path, body, len + 8));
        QA_CHECK(sc_cvar_load_archive(path));
        int32_t qi = sc_cvar_int(sc_cvar_find("qa_int"));
        float qf = sc_cvar_float(sc_cvar_find("qa_float"));
        if (qi < 0 || qi > 10 || !(qf >= -1.0f && qf <= 1.0f)) { QA__FAIL("archive load broke clamping"); break; }
        if ((it & 63u) == 0) QA_CHECK(sc_cvar_save_archive(path));
    }
    qa_engine_end();
}

int main(int argc, char **argv)
{
    qa_init(argc, argv);
    const char *e = getenv("SC_QA_FUZZ_ITERS");
    if (e && *e) g_iters = (uint32_t)strtoul(e, NULL, 10);
    printf("fuzz iterations per target: %u\n", g_iters);
    static const qa_test k_tests[] = {
        QA_TEST(t_tokenize_fuzz), QA_TEST(t_exec_fuzz), QA_TEST(t_editor_fuzz),
        QA_TEST(t_ini_fuzz), QA_TEST(t_archive_fuzz),
    };
    return qa_run(k_tests, QA_COUNT(k_tests));
}
