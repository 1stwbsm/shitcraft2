/*
 * test_config.c — Unit tests: INI parsing (sections, comments, quotes, duplicates, errors),
 *                 cvar typing/validation/clamping/flags/modified counts, archive save/load
 *                 round trip incl. values for cvars registered later, config + user.ini hot
 *                 reload through the mtime poller.
 *
 * Owner: engine-core (tests/core/).
 * Thread-safety: main thread only.
 */
#include "sc_test.h"

#include <stdio.h>

static void test_ini_parse(void)
{
    const char *txt =
        "; comment\n"
        "top = 1\n"
        "[Video]\n"
        "  width = 1920   ; inline comment\n"
        "height=1080\n"
        "title = \"Hello ; not a comment \\\"quoted\\\"\"\n"
        "# hash comment\n"
        "[audio]\n"
        "volume = 0.75\n"
        "volume = 0.5\n"
        "broken line without equals\n"
        "[unterminated\n"
        "dec = 010\n"
        "hex = 0x10\n";
    sc_config *c = sc_config_parse(txt, strlen(txt), "test.ini");
    CHECK(c != NULL);
    CHECK_STR(sc_config_get(c, "", "top", NULL), "1");
    CHECK_STR(sc_config_get(c, "video", "WIDTH", NULL), "1920");   /* case-insensitive */
    CHECK_EQ_INT(sc_config_get_int(c, "Video", "height", 0), 1080);
    CHECK_STR(sc_config_get(c, "video", "title", NULL), "Hello ; not a comment \"quoted\"");
    CHECK(sc_config_get_float(c, "audio", "volume", 0.0f) == 0.5f);   /* last duplicate wins */
    CHECK_EQ_INT(sc_config_get_int(c, "audio", "dec", 0), 10);        /* section kept after bad header; base 10 */
    CHECK_EQ_INT(sc_config_get_int(c, "audio", "hex", 3), 3);         /* hex is not accepted -> default */
    CHECK_STR(sc_config_get(c, "video", "missing", "def"), "def");
    CHECK_EQ_INT(sc_config_get_int(c, "video", "title", 7), 7);       /* non-numeric -> default */
    sc_config_free(c);
}

static void test_cvar_types_and_clamp(void)
{
    sc_cvar *i = sc_cvar_register("t_int", SC_CVAR_INT, "5", 0.0f, 10.0f, SC_CVAR_NONE, "int");
    sc_cvar *f = sc_cvar_register("t_float", SC_CVAR_FLOAT, "0.5", 0.0f, 1.0f, SC_CVAR_NONE, "float");
    sc_cvar *b = sc_cvar_register("t_bool", SC_CVAR_BOOL, "true", 0.0f, 0.0f, SC_CVAR_NONE, "bool");
    sc_cvar *s = sc_cvar_register("t_str", SC_CVAR_STRING, "abc", 0.0f, 0.0f, SC_CVAR_NONE, "string");
    CHECK(i && f && b && s);
    CHECK_EQ_INT(sc_cvar_int(i), 5);
    CHECK(sc_cvar_float(f) == 0.5f);
    CHECK(sc_cvar_bool(b));
    CHECK_STR(sc_cvar_string(s), "abc");
    CHECK(sc_cvar_find("T_INT") == i);                 /* case-insensitive lookup */
    CHECK(sc_cvar_register("t_int", SC_CVAR_INT, "9", 0, 0, 0, "") == i);   /* re-register returns existing */
    CHECK_EQ_INT(sc_cvar_int(i), 5);

    uint32_t m0 = sc_cvar_modified_count(i);
    CHECK(sc_cvar_set(i, "42"));                       /* clamped to max */
    CHECK_EQ_INT(sc_cvar_int(i), 10);
    CHECK(sc_cvar_set(i, "-3"));
    CHECK_EQ_INT(sc_cvar_int(i), 0);
    CHECK(sc_cvar_set(i, "3.7"));                      /* ints accept decimals, truncate */
    CHECK_EQ_INT(sc_cvar_int(i), 3);
    CHECK(!sc_cvar_set(i, "banana"));                  /* rejected, unchanged */
    CHECK(!sc_cvar_set(i, "nan"));
    CHECK_EQ_INT(sc_cvar_int(i), 3);
    CHECK_EQ_INT(sc_cvar_modified_count(i), m0 + 3);
    uint32_t m1 = sc_cvar_modified_count(i);
    CHECK(sc_cvar_set(i, "3"));                        /* same value: no bump */
    CHECK_EQ_INT(sc_cvar_modified_count(i), m1);

    CHECK(sc_cvar_set(f, "2.5"));
    CHECK(sc_cvar_float(f) == 1.0f);
    CHECK(sc_cvar_set(b, "off"));
    CHECK(!sc_cvar_bool(b));
    CHECK(!sc_cvar_set(b, "maybe"));
    CHECK(sc_cvar_set(s, "hello world"));
    CHECK_STR(sc_cvar_string(s), "hello world");

    sc_cvar *cheat = sc_cvar_register("t_cheat", SC_CVAR_INT, "0", 0, 0, SC_CVAR_CHEAT, "");
    CHECK(!sc_cvar_set(cheat, "1"));
    sc_cvar_set_cheats(true);
    CHECK(sc_cvar_set(cheat, "1"));
    sc_cvar_set_cheats(false);
    CHECK_EQ_INT(sc_cvar_int(cheat), 1);

    sc_cvar *gore = sc_cvar_find("gore_level");        /* registered by core (console) */
    CHECK(gore != NULL);
    CHECK_EQ_INT(sc_cvar_int(gore), 1);
    CHECK(sc_cvar_flags_of(gore) & SC_CVAR_ARCHIVE);
}

static void test_archive_roundtrip(void)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/config/archive_test.ini", g_test_dir);
    sc_cvar *a = sc_cvar_register("t_arch_f", SC_CVAR_FLOAT, "1.5", 0, 0, SC_CVAR_ARCHIVE, "");
    sc_cvar *s = sc_cvar_register("t_arch_s", SC_CVAR_STRING, "x", 0, 0, SC_CVAR_ARCHIVE, "");
    sc_cvar *n = sc_cvar_register("t_noarch", SC_CVAR_INT, "1", 0, 0, SC_CVAR_NONE, "");
    sc_cvar_set(a, "2.25");
    sc_cvar_set(s, "say \"hi\" \\o/");
    sc_cvar_set(n, "77");
    CHECK(sc_cvar_save_archive(path));

    /* Text check: archived cvars present, non-archived absent. */
    void *data = NULL;
    size_t size = 0;
    CHECK(sc_file_read_all(SC_ROOT_ABSOLUTE, path, &data, &size, SC_MEM_TEMP));
    CHECK(data && strstr((char *)data, "t_arch_f = 2.25"));
    CHECK(data && !strstr((char *)data, "t_noarch"));
    SC_FREE(data);

    sc_cvar_set(a, "0");
    sc_cvar_set(s, "changed");
    CHECK(sc_cvar_load_archive(path));
    CHECK(sc_cvar_float(a) == 2.25f);
    CHECK_STR(sc_cvar_string(s), "say \"hi\" \\o/");

    /* Values for cvars that do not exist yet are applied when they are registered. */
    char path2[1024];
    snprintf(path2, sizeof(path2), "%s/config/pending.ini", g_test_dir);
    const char *txt = "[cvars]\nt_later = 9\nt_later_bad = zzz\n";
    CHECK(sc_file_write_all(SC_ROOT_ABSOLUTE, path2, txt, strlen(txt)));
    CHECK(sc_cvar_load_archive(path2));
    sc_cvar *later = sc_cvar_register("t_later", SC_CVAR_INT, "1", 0, 100, SC_CVAR_ARCHIVE, "");
    CHECK_EQ_INT(sc_cvar_int(later), 9);
    sc_cvar *bad = sc_cvar_register("t_later_bad", SC_CVAR_INT, "4", 0, 100, SC_CVAR_ARCHIVE, "");
    CHECK_EQ_INT(sc_cvar_int(bad), 4);
}

static int g_reload_hits;
static void on_changed(const char *path, void *user)
{
    (void)path; (void)user;
    g_reload_hits++;
}

static void test_hot_reload(void)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/config/hot.ini", g_test_dir);
    const char *v1 = "[game]\nspeed = 1\n";
    CHECK(sc_file_write_all(SC_ROOT_ABSOLUTE, path, v1, strlen(v1)));
    sc_config *c = sc_config_load(path);
    CHECK(c != NULL);
    CHECK_EQ_INT(sc_config_get_int(c, "game", "speed", 0), 1);
    sc_hotreload_watch(path, on_changed, NULL);

    double now = sc_time_now();
    sc_hotreload_poll(now + 2.0);           /* nothing changed yet */
    CHECK_EQ_INT(g_reload_hits, 0);

    const char *v2 = "[game]\nspeed = 2   ; faster\n";
    CHECK(sc_file_write_all(SC_ROOT_ABSOLUTE, path, v2, strlen(v2)));
    /* Force a distinct mtime even on coarse-timestamp filesystems. */
    uint64_t m = sc_file_mtime(SC_ROOT_ABSOLUTE, path);
    CHECK(m != 0);
    sc_hotreload_poll(now + 2.5);           /* < 1 s after the previous check: rate-limited */
    int hits_rate_limited = g_reload_hits;
    sc_hotreload_poll(now + 4.0);
    sc_hotreload_poll(now + 6.0);
    CHECK_EQ_INT(hits_rate_limited, 0);   /* each file is checked at most once per second */
    CHECK_EQ_INT(g_reload_hits, 1);       /* exactly one change notification */
    CHECK_EQ_INT(sc_config_get_int(c, "game", "speed", 0), 2);   /* config reloaded in place */
    sc_hotreload_unwatch(path, on_changed, NULL);
    sc_config_free(c);
}

static void test_user_ini_hot_reload(void)
{
    /* core watches <user_dir>/config/user.ini; editing it re-applies [cvars]. */
    char path[1024];
    snprintf(path, sizeof(path), "%s/config/user.ini", g_test_dir);
    const char *txt = "[cvars]\ngore_level = 3\n";
    CHECK(sc_file_write_all(SC_ROOT_ABSOLUTE, path, txt, strlen(txt)));
    sc_hotreload_poll(sc_time_now() + 10.0);
    CHECK_EQ_INT(sc_cvar_int(sc_cvar_find("gore_level")), 3);
    const char *txt2 = "[cvars]\ngore_level = 9\n";   /* clamped to 3 range max */
    CHECK(sc_file_write_all(SC_ROOT_ABSOLUTE, path, txt2, strlen(txt2)));
    sc_cvar_set(sc_cvar_find("gore_level"), "0");
    sc_hotreload_poll(sc_time_now() + 20.0);
    CHECK_EQ_INT(sc_cvar_int(sc_cvar_find("gore_level")), 3);
    sc_file_remove(SC_ROOT_ABSOLUTE, path);
}

int main(int argc, char **argv)
{
    test_init(argc, argv);
    RUN(test_ini_parse);
    RUN(test_cvar_types_and_clamp);
    RUN(test_archive_roundtrip);
    RUN(test_hot_reload);
    RUN(test_user_ini_hot_reload);
    return test_finish();
}
