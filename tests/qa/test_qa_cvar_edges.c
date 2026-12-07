/*
 * test_qa_cvar_edges.c — Cvar edge cases: integer/float overflow, negative values on
 *                        non-negative ("unsigned") cvars, very long names, values and
 *                        defaults, archive round-trips of awkward strings, change detection.
 *
 * Owner: qa-tester (tests/qa/).
 * Thread-safety: main thread only.
 * Expected behaviour is taken from the sc_core.h contract ("validates & clamps", "bumps on
 * every change", ARCHIVE cvars persist) and cvar.c's header comment. Checks that currently
 * fail are tagged with the bug id they were filed under (docs/qa/bugs/).
 */
#include "sc_qa_engine.h"

#include <limits.h>
#include <math.h>

static sc_cvar *reg(const char *name, sc_cvar_type t, const char *def, float lo, float hi, uint32_t flags)
{
    sc_cvar *cv = sc_cvar_register(name, t, def, lo, hi, flags, "qa");
    QA_CHECK_MSG(cv != NULL, "register '%s'", name);
    return cv;
}

/* ---------------------------------------------------------------- integer overflow -- */
static void t_int_overflow(void)
{
    qa_engine_begin(QA_EVENTS);
    sc_cvar *cv = reg("qa_i", SC_CVAR_INT, "0", 0.0f, 0.0f, SC_CVAR_NONE);   /* unclamped */
    QA_CHECK(sc_cvar_set(cv, "2147483647"));
    QA_CHECK_EQ(sc_cvar_int(cv), INT32_MAX);
    QA_CHECK(sc_cvar_set(cv, "2147483648"));
    QA_CHECK_EQ(sc_cvar_int(cv), INT32_MAX);
    QA_CHECK(sc_cvar_set(cv, "99999999999999999999999"));
    QA_CHECK_EQ(sc_cvar_int(cv), INT32_MAX);
    QA_CHECK(sc_cvar_set(cv, "-2147483648"));
    QA_CHECK_EQ(sc_cvar_int(cv), INT32_MIN);
    QA_CHECK(sc_cvar_set(cv, "-99999999999999999999999"));
    QA_CHECK_EQ(sc_cvar_int(cv), INT32_MIN);
    QA_CHECK(sc_cvar_set(cv, "1e400"));          /* strtod -> HUGE_VAL */
    QA_CHECK_EQ(sc_cvar_int(cv), INT32_MAX);
    QA_CHECK(sc_cvar_set(cv, "-inf"));
    QA_CHECK_EQ(sc_cvar_int(cv), INT32_MIN);
    QA_CHECK_STR(sc_cvar_string(cv), "-2147483648");
    QA_CHECK(!sc_cvar_set(cv, "nan"));           /* rejected; value unchanged */
    QA_CHECK_EQ(sc_cvar_int(cv), INT32_MIN);
    QA_CHECK(!sc_cvar_set(cv, ""));
    QA_CHECK(!sc_cvar_set(cv, "abc"));
    QA_CHECK(!sc_cvar_set(cv, NULL));
    QA_CHECK(sc_cvar_set(cv, "3.99"));           /* ints accept decimals, truncate toward 0 */
    QA_CHECK_EQ(sc_cvar_int(cv), 3);
    QA_CHECK(sc_cvar_set(cv, "-3.99"));
    QA_CHECK_EQ(sc_cvar_int(cv), -3);
    QA_CHECK(sc_cvar_set(cv, "0x10"));
    QA_CHECK_EQ(sc_cvar_int(cv), 16);
    QA_CHECK_NEAR(sc_cvar_float(cv), 16.0, 0.0);

    /* Range limits given as floats: INT32_MAX is not representable (rounds to 2^31). */
    sc_cvar *big = reg("qa_i_big", SC_CVAR_INT, "0", 0.0f, 2147483647.0f, SC_CVAR_NONE);
    QA_CHECK(sc_cvar_set(big, "4000000000"));
    QA_CHECK_EQ(sc_cvar_int(big), INT32_MAX);
    QA_CHECK(sc_cvar_set(big, "-4000000000"));
    QA_CHECK_EQ(sc_cvar_int(big), 0);
    qa_engine_end();
}

/* Trailing garbage: the contract says values are validated. "5abc" is not a number.
 * Filed as M1-003 (lenient parse). */
static void t_trailing_garbage(void)
{
    qa_engine_begin(0);
    sc_cvar *i = reg("qa_i", SC_CVAR_INT, "1", 0.0f, 10.0f, SC_CVAR_NONE);
    sc_cvar *f = reg("qa_f", SC_CVAR_FLOAT, "1", 0.0f, 10.0f, SC_CVAR_NONE);
    QA_CHECK_MSG(!sc_cvar_set(i, "5abc"), "M1-003: int cvar accepted '5abc' -> %d", sc_cvar_int(i));
    QA_CHECK_MSG(!sc_cvar_set(f, "2.5xyz"), "M1-003: float cvar accepted '2.5xyz' -> %g", (double)sc_cvar_float(f));
    qa_engine_end();
}

/* ---------------------------------------------------------------- float overflow ---- */
static void t_float_overflow(void)
{
    qa_engine_begin(0);
    sc_cvar *cv = reg("qa_f", SC_CVAR_FLOAT, "0", 0.0f, 0.0f, SC_CVAR_NONE);   /* unclamped */
    QA_CHECK(sc_cvar_set(cv, "3.4e38"));
    QA_CHECK(isfinite(sc_cvar_float(cv)));
    QA_CHECK(!sc_cvar_set(cv, "nan"));
    QA_CHECK(!sc_cvar_set(cv, "-nan"));
    /* 1e39 overflows float -> inf. The int mirror is (int32_t)inf: undefined behaviour in C
     * (C17 6.3.1.4p1). Expected: saturate (or reject). Filed as M1-002. */
    bool ok = sc_cvar_set(cv, "1e39");
    if (ok) {
        QA_CHECK_MSG(sc_cvar_int(cv) == INT32_MAX,
                     "M1-002: float cvar 1e39 -> int mirror %d (UB float->int conversion)", sc_cvar_int(cv));
    }
    QA_CHECK(sc_cvar_set(cv, "3e9"));   /* finite but > INT32_MAX: same UB on the mirror */
    QA_CHECK_MSG(sc_cvar_int(cv) == INT32_MAX, "M1-002: float cvar 3e9 -> int mirror %d", sc_cvar_int(cv));
    QA_CHECK(sc_cvar_set(cv, "-3e9"));
    QA_CHECK_MSG(sc_cvar_int(cv) == INT32_MIN, "M1-002: float cvar -3e9 -> int mirror %d", sc_cvar_int(cv));

    /* Clamped float: inf clamps to the bound. */
    sc_cvar *c = reg("qa_fc", SC_CVAR_FLOAT, "0.5", 0.0f, 1.0f, SC_CVAR_NONE);
    QA_CHECK(sc_cvar_set(c, "inf"));
    QA_CHECK_NEAR(sc_cvar_float(c), 1.0, 0.0);
    QA_CHECK(sc_cvar_set(c, "-inf"));
    QA_CHECK_NEAR(sc_cvar_float(c), 0.0, 0.0);
    QA_CHECK(sc_cvar_set(c, "1e-45"));   /* denormal */
    QA_CHECK(sc_cvar_float(c) >= 0.0f && sc_cvar_float(c) < 1e-30f);
    qa_engine_end();
}

/* ---------------------------------------------------------------- negative on "unsigned" */
static void t_negative_on_unsigned(void)
{
    qa_engine_begin(0);
    /* The cvar system has no unsigned type: "unsigned" cvars are INT/FLOAT with min 0. */
    sc_cvar *vd = reg("qa_view_distance", SC_CVAR_INT, "12", 0.0f, 64.0f, SC_CVAR_ARCHIVE);
    sc_cvar *vol = reg("qa_volume", SC_CVAR_FLOAT, "0.8", 0.0f, 1.0f, SC_CVAR_ARCHIVE);
    sc_cvar *gore = sc_cvar_find("gore_level");
    QA_REQUIRE(gore);
    const char *negs[] = { "-1", "-0", "-2147483648", "-99999999999", "-1e30", "-inf", " -5", "-0.4" };
    for (size_t i = 0; i < QA_COUNT(negs); ++i) {
        QA_CHECK_MSG(sc_cvar_set(vd, negs[i]), "set '%s'", negs[i]);
        QA_CHECK_MSG(sc_cvar_int(vd) == 0, "view_distance after '%s' = %d", negs[i], sc_cvar_int(vd));
        QA_CHECK_STR(sc_cvar_string(vd), "0");
        QA_CHECK(sc_cvar_set(vol, negs[i]));
        QA_CHECK_MSG(sc_cvar_float(vol) == 0.0f, "volume after '%s' = %g", negs[i], (double)sc_cvar_float(vol));
        sc_cvar_set(gore, negs[i]);
        QA_CHECK_EQ(sc_cvar_int(gore), 0);
    }
    /* "-0" on a float [0,1] should read back as "0", not "-0" (cosmetic; the console shows it). */
    QA_CHECK(sc_cvar_set(vol, "-0"));
    QA_CHECK_MSG(strcmp(sc_cvar_string(vol), "0") == 0, "'-0' displays as '%s'", sc_cvar_string(vol));
    /* via the console too */
    sc_console_exec_now("/set qa_view_distance -7");
    QA_CHECK_EQ(sc_cvar_int(vd), 0);
    sc_console_exec_now("qa_view_distance 100000");
    QA_CHECK_EQ(sc_cvar_int(vd), 64);
    sc_console_exec_now("/gore -1");      /* /gore validates and refuses */
    QA_CHECK_EQ(sc_cvar_int(gore), 0);
    qa_engine_end();
}

/* ---------------------------------------------------------------- long names -------- */
static void t_long_names(void)
{
    qa_engine_begin(0);
    char n63[64], n64[65], n200a[201], n200b[201];
    memset(n63, 'a', 63); n63[63] = '\0';
    memset(n64, 'b', 64); n64[64] = '\0';
    memset(n200a, 'c', 200); n200a[200] = '\0';
    memcpy(n200b, n200a, sizeof(n200a)); n200b[199] = 'd';   /* differs only past char 63 */

    sc_cvar *a = reg(n63, SC_CVAR_INT, "1", 0, 0, SC_CVAR_NONE);
    QA_CHECK(sc_cvar_find(n63) == a);
    QA_CHECK(sc_cvar_register(n63, SC_CVAR_INT, "2", 0, 0, SC_CVAR_NONE, "") == a);

    uint32_t before = sc_cvar_count();
    sc_cvar *b = reg(n64, SC_CVAR_INT, "1", 0, 0, SC_CVAR_NONE);
    /* Expected: either rejected (NULL) or findable under the name it was registered with. */
    if (b) {
        QA_CHECK_MSG(sc_cvar_find(n64) == b, "M1-001: 64-char cvar name registered but sc_cvar_find() returns %p",
                     (void *)sc_cvar_find(n64));
        sc_cvar *b2 = sc_cvar_register(n64, SC_CVAR_INT, "1", 0, 0, SC_CVAR_NONE, "");
        QA_CHECK_MSG(b2 == b, "M1-001: re-registering a 64-char name created a duplicate cvar");
        QA_CHECK_MSG(sc_cvar_count() == before + 1, "M1-001: cvar count grew by %u for one name",
                     sc_cvar_count() - before);
    }
    sc_cvar *c1 = sc_cvar_register(n200a, SC_CVAR_INT, "1", 0, 0, SC_CVAR_NONE, "");
    sc_cvar *c2 = sc_cvar_register(n200b, SC_CVAR_INT, "2", 0, 0, SC_CVAR_NONE, "");
    if (c1 && c2) {
        /* Two distinct registered names must not collapse onto one displayed/saved name. */
        QA_CHECK_MSG(strcmp(sc_cvar_name(c1), sc_cvar_name(c2)) != 0,
                     "M1-001: two distinct long names share the stored name '%.20s...'", sc_cvar_name(c1));
    }
    /* Console with absurd tokens must not crash. */
    char line[2100];
    snprintf(line, sizeof(line), "/set %s %s", n200a, n200a);
    sc_console_exec_now(line);
    memset(line, 'x', sizeof(line) - 1); line[sizeof(line) - 1] = '\0';
    sc_console_exec_now(line);
    QA_CHECK(sc_cvar_register("", SC_CVAR_INT, "0", 0, 0, 0, "") == NULL);
    QA_CHECK(sc_cvar_register(NULL, SC_CVAR_INT, "0", 0, 0, 0, "") == NULL);
    QA_CHECK(sc_cvar_find(NULL) == NULL);
    qa_engine_end();
}

/* ---------------------------------------------------------------- long values ------- */
static void t_long_values(void)
{
    qa_engine_begin(QA_EVENTS);
    static char big[20001];
    memset(big, 'v', sizeof(big) - 1); big[sizeof(big) - 1] = '\0';
    sc_cvar *s = reg("qa_s", SC_CVAR_STRING, "x", 0, 0, SC_CVAR_ARCHIVE);
    QA_CHECK(sc_cvar_set(s, big));
    QA_CHECK_EQ(strlen(sc_cvar_string(s)), sizeof(big) - 1);

    /* Change detection: a change after byte 255 is still a change. */
    uint32_t m0 = sc_cvar_modified_count(s);
    big[300] = 'w';
    QA_CHECK(sc_cvar_set(s, big));
    QA_CHECK_MSG(sc_cvar_modified_count(s) == m0 + 1,
                 "M1-004: change at byte 300 not detected (modified %u -> %u)", m0, sc_cvar_modified_count(s));
    /* ...and setting the identical long value again is NOT a change (no counter bump, no
     * SETTINGS_CHANGED event). cvar.c compares against a 256-byte copy of the old value. */
    uint32_t m1 = sc_cvar_modified_count(s);
    uint32_t pend0 = sc_events_pending();
    QA_CHECK(sc_cvar_set(s, big));
    QA_CHECK_MSG(sc_cvar_modified_count(s) == m1,
                 "M1-004: identical 20000-char value counted as a change (modified %u -> %u)", m1,
                 sc_cvar_modified_count(s));
    QA_CHECK_MSG(sc_events_pending() == pend0, "M1-004: identical value emitted SETTINGS_CHANGED");

    /* Long default values must be kept (no silent truncation). */
    static char def[301];
    memset(def, 'd', 300); def[300] = '\0';
    sc_cvar *d = reg("qa_long_default", SC_CVAR_STRING, def, 0, 0, SC_CVAR_NONE);
    QA_CHECK_MSG(strlen(sc_cvar_string(d)) == 300, "M1-004: 300-char default stored as %zu chars",
                 strlen(sc_cvar_string(d)));

    /* Long numeric strings */
    sc_cvar *i = reg("qa_i", SC_CVAR_INT, "0", 0, 100, SC_CVAR_NONE);
    char num[4001];
    memset(num, '9', 4000); num[4000] = '\0';
    QA_CHECK(sc_cvar_set(i, num));
    QA_CHECK_EQ(sc_cvar_int(i), 100);
    num[0] = '-';
    QA_CHECK(sc_cvar_set(i, num));
    QA_CHECK_EQ(sc_cvar_int(i), 0);
    memset(num, '0', 4000); num[3999] = '7';
    QA_CHECK(sc_cvar_set(i, num));
    QA_CHECK_EQ(sc_cvar_int(i), 7);

    /* Event bus carries the name (text[96]) — long names are truncated, not overflowed. */
    sc_events_dispatch();
    qa_engine_end();
}

/* ---------------------------------------------------------------- archive round-trip  */
static const char *const k_awkward[] = {
    "plain", "", " leading and trailing ", "semi ; colon", "hash # tag", "quote \" inside",
    "back\\slash", "\\\"", "=equals=", "[section]", "tab\there", "line1\nline2 = injected",
    "cr\rlf", "\xC3\xA9t\xC3\xA9 utf8",
};

static void t_archive_roundtrip_strings(void)
{
    qa_engine_begin(0);
    char path[600];
    sc_file_resolve(SC_ROOT_USER, "config/rt.ini", path, sizeof(path));
    sc_file_mkdirs_for(path);
    sc_cvar *cvs[QA_COUNT(k_awkward)];
    for (size_t i = 0; i < QA_COUNT(k_awkward); ++i) {
        char name[32];
        snprintf(name, sizeof(name), "qa_rt%zu", i);
        cvs[i] = reg(name, SC_CVAR_STRING, "", 0, 0, SC_CVAR_ARCHIVE);
        QA_CHECK(sc_cvar_set(cvs[i], k_awkward[i]));
    }
    QA_REQUIRE(sc_cvar_save_archive(path));
    for (size_t i = 0; i < QA_COUNT(k_awkward); ++i) sc_cvar_set(cvs[i], "CLOBBERED");
    QA_REQUIRE(sc_cvar_load_archive(path));
    for (size_t i = 0; i < QA_COUNT(k_awkward); ++i) {
        QA_CHECK_MSG(strcmp(sc_cvar_string(cvs[i]), k_awkward[i]) == 0,
                     "M1-005: archive round-trip of %s cvar qa_rt%zu: wrote \"%s\", read back \"%s\"",
                     strchr(k_awkward[i], '\n') || strchr(k_awkward[i], '\r') ? "newline" : "string", i,
                     k_awkward[i], sc_cvar_string(cvs[i]));
    }
    /* A value must never be able to create another cvar entry in the file. */
    QA_CHECK_MSG(sc_cvar_find("line2") == NULL, "M1-005: newline in a value injected a cvar");
    qa_engine_end();
}

/* Values for cvars that were not registered this session ("pending") must survive save. */
static void t_archive_pending_roundtrip(void)
{
    qa_engine_begin(0);
    char path[600];
    sc_file_resolve(SC_ROOT_USER, "config/pending.ini", path, sizeof(path));
    sc_file_mkdirs_for(path);
    const char *ini = "[cvars]\nqa_later = \"a ; b # c\"\nqa_later_long = \"";
    char body[1200];
    size_t n = (size_t)snprintf(body, sizeof(body), "%s", ini);
    memset(body + n, 'L', 400); n += 400;
    n += (size_t)snprintf(body + n, sizeof(body) - n, "\"\n");
    QA_REQUIRE(sc_file_write_all(SC_ROOT_ABSOLUTE, path, body, n));
    QA_REQUIRE(sc_cvar_load_archive(path));
    QA_REQUIRE(sc_cvar_save_archive(path));   /* owners never registered: values pending */
    /* new session */
    sc_cvars_shutdown();
    sc_cvars_init();
    QA_REQUIRE(sc_cvar_load_archive(path));
    sc_cvar *a = reg("qa_later", SC_CVAR_STRING, "", 0, 0, SC_CVAR_ARCHIVE);
    sc_cvar *b = reg("qa_later_long", SC_CVAR_STRING, "", 0, 0, SC_CVAR_ARCHIVE);
    QA_CHECK_MSG(strcmp(sc_cvar_string(a), "a ; b # c") == 0,
                 "M1-005: pending value re-saved unquoted: got \"%s\"", sc_cvar_string(a));
    QA_CHECK_MSG(strlen(sc_cvar_string(b)) == 400, "M1-004: pending 400-char value came back as %zu chars",
                 strlen(sc_cvar_string(b)));
    qa_engine_end();
}

/* ---------------------------------------------------------------- misc ------------- */
static void t_bool_and_cheat(void)
{
    qa_engine_begin(0);
    sc_cvar *b = reg("qa_b", SC_CVAR_BOOL, "0", 0, 0, SC_CVAR_NONE);
    const char *yes[] = { "1", "true", "TRUE", "On", "yes" }, *no[] = { "0", "false", "OFF", "No" };
    for (size_t i = 0; i < QA_COUNT(yes); ++i) { QA_CHECK(sc_cvar_set(b, yes[i])); QA_CHECK(sc_cvar_bool(b)); }
    for (size_t i = 0; i < QA_COUNT(no); ++i) { QA_CHECK(sc_cvar_set(b, no[i])); QA_CHECK(!sc_cvar_bool(b)); }
    QA_CHECK(!sc_cvar_set(b, "2"));
    QA_CHECK(!sc_cvar_set(b, "-1"));
    QA_CHECK(!sc_cvar_set(b, "truee"));
    QA_CHECK(!sc_cvar_bool(b));

    sc_cvar *c = reg("qa_c", SC_CVAR_INT, "0", 0, 0, SC_CVAR_CHEAT);
    QA_CHECK(!sc_cvar_set(c, "5"));
    QA_CHECK_EQ(sc_cvar_int(c), 0);
    sc_console_exec_now("/cheats 1");
    QA_CHECK(sc_cvar_set(c, "5"));
    QA_CHECK_EQ(sc_cvar_int(c), 5);
    sc_console_exec_now("/cheats 0");
    QA_CHECK(!sc_cvar_set(c, "6"));

    /* Re-registration with a different type returns the original (logged), never a 2nd cvar. */
    uint32_t n = sc_cvar_count();
    QA_CHECK(sc_cvar_register("QA_B", SC_CVAR_FLOAT, "1", 0, 0, 0, "") == b);   /* case-insensitive */
    QA_CHECK_EQ(sc_cvar_count(), n);
    /* bad default falls back to 0 */
    sc_cvar *bd = reg("qa_bad_default", SC_CVAR_INT, "zzz", 0, 0, 0);
    QA_CHECK_EQ(sc_cvar_int(bd), 0);
    /* NULL-safe readers */
    QA_CHECK_EQ(sc_cvar_int(NULL), 0);
    QA_CHECK_STR(sc_cvar_string(NULL), "");
    qa_engine_end();
}

int main(int argc, char **argv)
{
    qa_init(argc, argv);
    static const qa_test k_tests[] = {
        QA_TEST(t_int_overflow), QA_TEST(t_trailing_garbage), QA_TEST(t_float_overflow),
        QA_TEST(t_negative_on_unsigned), QA_TEST(t_long_names), QA_TEST(t_long_values),
        QA_TEST(t_archive_roundtrip_strings), QA_TEST(t_archive_pending_roundtrip),
        QA_TEST(t_bool_and_cheat),
    };
    return qa_run(k_tests, QA_COUNT(k_tests));
}
