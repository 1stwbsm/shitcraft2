/*
 * console.c — Console command registry, thread-safe exec queue, tokenizer, built-in commands
 *             and the in-game console line editor (history, tab completion). The console's
 *             output view is the log ring buffer (sc_log_read_recent).
 *
 * Owner: engine-core (src/core/).
 * Thread-safety:
 *   - sc_console_exec / sc_console_print: any thread. The pending-line queue is protected by
 *     `g_queue_lock` (sc_mutex, leaf lock: never held while running a command).
 *   - Registration, sc_console_update/exec_now, UI functions: main thread only.
 * Built-ins: /help [cmd], /set <cvar> <value>, /get <cvar>, /cvars [filter], /quit,
 *   /timescale [x], /cheats [0|1], /echo <text>, /prof_capture <frames> [file.csv], /time,
 *   /gore <0-3> (gore_level cvar, default 1), and "<cvar>" / "<cvar> <value>" shorthands.
 *   Stubs that name their future owner: /give /tp /spawn /nuke /ragdoll_debug.
 */
#include "core_private.h"
#include "sc/sc_platform.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CON_LINE_MAX     256
#define CON_HISTORY      64

typedef struct con_cmd {
    char              name[48];
    char              usage[128];
    sc_console_cmd_fn fn;
    void             *user;
} con_cmd;

static con_cmd  *g_cmds;
static uint32_t  g_cmd_count, g_cmd_cap;

static sc_mutex *g_queue_lock;
static char    **g_queue;
static uint32_t  g_queue_count, g_queue_cap;

static sc_cvar  *g_cv_timescale;
static sc_cvar  *g_cv_gore;

/* UI state (main thread). */
static bool     g_open;
static char     g_line[CON_LINE_MAX];
static uint32_t g_cursor;
static char     g_history[CON_HISTORY][CON_LINE_MAX];
static uint32_t g_history_count;   /* total ever added */
static int32_t  g_history_pos = -1;
static int      g_scroll;

/* ------------------------------------------------------------------ tokenizer ------- */
int sc_console_tokenize(const char *line, char *storage, size_t storage_size, const char **argv, int max_args)
{
#define CON_IS_SPACE(c) ((c) == ' ' || (c) == '\t' || (c) == '\n' || (c) == '\r')
    if (!line || !storage || storage_size == 0 || max_args <= 0) return 0;
    int argc = 0;
    size_t w = 0;
    const char *p = line;
    while (*p == ' ' || *p == '\t') p++;
    if (*p == '/') p++;
    for (;;) {
        while (CON_IS_SPACE(*p)) p++;
        if (!*p || argc >= max_args || w + 1 >= storage_size) break;
        argv[argc++] = storage + w;
        bool quoted = (*p == '"');
        if (quoted) p++;
        while (*p) {
            if (quoted ? (*p == '"') : CON_IS_SPACE(*p)) { if (quoted) p++; break; }
            if (*p == '\\' && (p[1] == '"' || p[1] == '\\')) p++;
            if (w + 1 < storage_size) storage[w++] = *p;   /* always leave room for the NUL */
            p++;
        }
        storage[w++] = '\0';
    }
#undef CON_IS_SPACE
    return argc;
}

/* ------------------------------------------------------------------ registry -------- */
static int ci_cmp(const char *a, const char *b)
{
    for (;; ++a, ++b) {
        int ca = tolower((unsigned char)*a), cb = tolower((unsigned char)*b);
        if (ca != cb || !ca) return ca - cb;
    }
}
static bool ci_prefix(const char *s, const char *prefix)
{
    for (; *prefix; ++s, ++prefix)
        if (tolower((unsigned char)*s) != tolower((unsigned char)*prefix)) return false;
    return true;
}

static con_cmd *find_cmd(const char *name)
{
    for (uint32_t i = 0; i < g_cmd_count; ++i)
        if (ci_cmp(g_cmds[i].name, name) == 0) return &g_cmds[i];
    return NULL;
}

void sc_console_register(const char *name, sc_console_cmd_fn fn, void *user, const char *usage)
{
    SC_ASSERT(sc_core_is_main_thread());
    if (!name || !fn) return;
    if (*name == '/') name++;
    con_cmd *c = find_cmd(name);
    if (!c) {
        if (g_cmd_count == g_cmd_cap) {
            uint32_t ncap = g_cmd_cap ? g_cmd_cap * 2 : 32;
            con_cmd *n = (con_cmd *)SC_REALLOC(g_cmds, sizeof(con_cmd) * ncap, SC_MEM_CORE);
            if (!n) return;
            g_cmds = n;
            g_cmd_cap = ncap;
        }
        /* keep sorted by name for /help */
        uint32_t at = 0;
        while (at < g_cmd_count && ci_cmp(g_cmds[at].name, name) < 0) at++;
        memmove(&g_cmds[at + 1], &g_cmds[at], sizeof(con_cmd) * (g_cmd_count - at));
        g_cmd_count++;
        c = &g_cmds[at];
    }
    memset(c, 0, sizeof(*c));
    snprintf(c->name, sizeof(c->name), "%s", name);
    snprintf(c->usage, sizeof(c->usage), "%s", usage ? usage : "");
    c->fn = fn;
    c->user = user;
}

void sc_console_print(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    sc_logv(SC_LOG_INFO, "console", fmt, ap);
    va_end(ap);
}

/* ------------------------------------------------------------------ execution ------- */
void sc_console_exec(const char *line)
{
    if (!line || !*line) return;
    if (!g_queue_lock) { sc_log(SC_LOG_WARN, "console", "exec before init: %s", line); return; }
    size_t n = strlen(line);
    char *copy = (char *)SC_ALLOC(n + 1, SC_MEM_CORE);
    if (!copy) return;
    memcpy(copy, line, n + 1);
    sc_mutex_lock(g_queue_lock);
    if (g_queue_count == g_queue_cap) {
        uint32_t ncap = g_queue_cap ? g_queue_cap * 2 : 16;
        char **q = (char **)SC_REALLOC(g_queue, sizeof(char *) * ncap, SC_MEM_CORE);
        if (!q) { sc_mutex_unlock(g_queue_lock); SC_FREE(copy); return; }
        g_queue = q;
        g_queue_cap = ncap;
    }
    g_queue[g_queue_count++] = copy;
    sc_mutex_unlock(g_queue_lock);
}

bool sc_console_exec_now(const char *line)
{
    SC_ASSERT(sc_core_is_main_thread());
    char storage[CON_LINE_MAX * 2];
    const char *argv[SC_CONSOLE_MAX_ARGS];
    int argc = sc_console_tokenize(line, storage, sizeof(storage), argv, SC_CONSOLE_MAX_ARGS);
    if (argc == 0) return true;
    con_cmd *c = find_cmd(argv[0]);
    if (c) { c->fn(argc, argv, c->user); return true; }
    sc_cvar *cv = sc_cvar_find(argv[0]);
    if (cv) {
        if (argc >= 2) sc_cvar_set(cv, argv[1]);
        sc_console_print("%s = %s", sc_cvar_name(cv), sc_cvar_string(cv));
        return true;
    }
    sc_log(SC_LOG_WARN, "console", "unknown command '%s' (try /help)", argv[0]);
    return false;
}

void sc_console_update(void)
{
    SC_ASSERT(sc_core_is_main_thread());
    if (!g_queue_lock) return;
    /* Swap the queue out under the lock, run commands without it (commands may exec more). */
    for (int guard = 0; guard < 8; ++guard) {
        sc_mutex_lock(g_queue_lock);
        char **q = g_queue;
        uint32_t n = g_queue_count;
        g_queue = NULL;
        g_queue_count = g_queue_cap = 0;
        sc_mutex_unlock(g_queue_lock);
        if (n == 0) { SC_FREE(q); return; }
        for (uint32_t i = 0; i < n; ++i) {
            sc_console_exec_now(q[i]);
            SC_FREE(q[i]);
        }
        SC_FREE(q);
    }
}

/* ------------------------------------------------------------------ built-ins ------- */
static void cmd_help(int argc, const char **argv, void *user)
{
    (void)user;
    if (argc >= 2) {
        con_cmd *c = find_cmd(argv[1][0] == '/' ? argv[1] + 1 : argv[1]);
        if (c) { sc_console_print("/%s %s", c->name, c->usage); return; }
        sc_cvar *cv = sc_cvar_find(argv[1]);
        if (cv) { sc_console_print("%s = %s  -- %s", sc_cvar_name(cv), sc_cvar_string(cv), sc_cvar_help(cv)); return; }
        sc_console_print("no such command or cvar: %s", argv[1]);
        return;
    }
    sc_console_print("commands (%u):", g_cmd_count);
    for (uint32_t i = 0; i < g_cmd_count; ++i) sc_console_print("  /%s %s", g_cmds[i].name, g_cmds[i].usage);
}

static void cmd_set(int argc, const char **argv, void *user)
{
    (void)user;
    if (argc < 3) { sc_console_print("usage: /set <cvar> <value>"); return; }
    sc_cvar *cv = sc_cvar_find(argv[1]);
    if (!cv) { sc_console_print("unknown cvar '%s'", argv[1]); return; }
    if (sc_cvar_set(cv, argv[2])) sc_console_print("%s = %s", sc_cvar_name(cv), sc_cvar_string(cv));
}

static void cmd_get(int argc, const char **argv, void *user)
{
    (void)user;
    if (argc < 2) { sc_console_print("usage: /get <cvar>"); return; }
    sc_cvar *cv = sc_cvar_find(argv[1]);
    if (!cv) { sc_console_print("unknown cvar '%s'", argv[1]); return; }
    sc_console_print("%s = %s", sc_cvar_name(cv), sc_cvar_string(cv));
}

static void cmd_cvars(int argc, const char **argv, void *user)
{
    (void)user;
    static const char *const types[] = { "int", "float", "bool", "string" };
    const char *filter = argc >= 2 ? argv[1] : "";
    uint32_t shown = 0;
    for (uint32_t i = 0; i < sc_cvar_count(); ++i) {
        sc_cvar *cv = sc_cvar_at(i);
        if (!ci_prefix(sc_cvar_name(cv), filter)) continue;
        uint32_t f = sc_cvar_flags_of(cv);
        sc_console_print("  %-20s %-6s = %-10s %s%s%s %s", sc_cvar_name(cv), types[sc_cvar_get_type(cv)],
                         sc_cvar_string(cv), (f & SC_CVAR_ARCHIVE) ? "A" : "", (f & SC_CVAR_CHEAT) ? "C" : "",
                         (f & SC_CVAR_WORLD) ? "W" : "", sc_cvar_help(cv));
        shown++;
    }
    sc_console_print("%u cvars", shown);
}

static void cmd_quit(int argc, const char **argv, void *user)
{
    (void)argc; (void)argv; (void)user;
    sc_console_print("quit requested");
    sc_core_request_quit();
}

static void cmd_timescale(int argc, const char **argv, void *user)
{
    (void)user;
    if (argc >= 2) sc_cvar_set(g_cv_timescale, argv[1]);
    sc_console_print("timescale = %s", sc_cvar_string(g_cv_timescale));
}

static void cmd_cheats(int argc, const char **argv, void *user)
{
    (void)user;
    if (argc >= 2) sc_cvar_set_cheats(atoi(argv[1]) != 0);
    sc_console_print("cheats %s", sc_cvar_cheats() ? "enabled" : "disabled");
}

static void cmd_echo(int argc, const char **argv, void *user)
{
    (void)user;
    char buf[CON_LINE_MAX] = "";
    size_t len = 0;
    for (int i = 1; i < argc && len < sizeof(buf) - 1; ++i) {
        int n = snprintf(buf + len, sizeof(buf) - len, "%s%s", i > 1 ? " " : "", argv[i]);
        if (n < 0) break;
        len += (size_t)n;
    }
    sc_console_print("%s", buf);
}

static void cmd_prof_capture(int argc, const char **argv, void *user)
{
    (void)user;
    uint32_t frames = argc >= 2 ? (uint32_t)atoi(argv[1]) : 120u;
    if (frames == 0) frames = 120;
    char path[512];
    sc_file_resolve(SC_ROOT_USER, argc >= 3 ? argv[2] : "logs/profile.csv", path, sizeof(path));
    sc_prof_capture_to_csv(frames, path);
    sc_console_print("capturing %u frames -> %s (written when done)", frames, path);
}

static void cmd_time(int argc, const char **argv, void *user)
{
    (void)user;
    /* World time-of-day belongs to gameplay/world; until they register their own /time
     * (which replaces this one) report engine/simulation time. */
    if (argc >= 2) {
        sc_console_print("/time %s: world time-of-day is not available yet (owner: world-gen)", argv[1]);
        return;
    }
    uint64_t ticks = sc_sim_tick_index();
    sc_console_print("sim tick %llu (%.2f s simulated), uptime %.2f s, frame %llu",
                     (unsigned long long)ticks, (double)ticks * (double)SC_TICK_DT, sc_time_now(),
                     (unsigned long long)sc_core_frame_index());
}

static void cmd_gore(int argc, const char **argv, void *user)
{
    (void)user;
    if (argc >= 2) {
        char *end;
        long v = strtol(argv[1], &end, 10);
        if (end == argv[1] || *end || v < 0 || v > 3) {
            sc_console_print("usage: /gore <0-3>  (0 off, 1 low, 2 high, 3 maximum)");
            return;
        }
        sc_cvar_set(g_cv_gore, argv[1]);
    }
    sc_console_print("gore_level = %s", sc_cvar_string(g_cv_gore));
}

/* Placeholder for commands whose owning module does not exist yet. The owner's own
 * sc_console_register() call replaces the entry. */
static void cmd_unavailable(int argc, const char **argv, void *user)
{
    (void)argc;
    sc_console_print("/%s is not available yet (owner: %s)", argv[0], (const char *)user);
}

void sc_console_init(void)
{
    if (!g_queue_lock) g_queue_lock = sc_mutex_create();
    g_cv_timescale = sc_cvar_register("timescale", SC_CVAR_FLOAT, "1", 0.0f, 16.0f, SC_CVAR_NONE,
                                      "simulation speed multiplier (0 pauses)");
    sc_console_register("help", cmd_help, NULL, "[command|cvar] -- list commands or describe one");
    sc_console_register("set", cmd_set, NULL, "<cvar> <value> -- set a cvar (validated/clamped)");
    sc_console_register("get", cmd_get, NULL, "<cvar> -- print a cvar");
    sc_console_register("cvars", cmd_cvars, NULL, "[prefix] -- list cvars (A=archive C=cheat W=world)");
    sc_console_register("quit", cmd_quit, NULL, "-- exit the game");
    sc_console_register("timescale", cmd_timescale, NULL, "[x] -- get/set simulation speed");
    sc_console_register("cheats", cmd_cheats, NULL, "[0|1] -- allow CHEAT cvars");
    sc_console_register("echo", cmd_echo, NULL, "<text> -- print text");
    sc_console_register("prof_capture", cmd_prof_capture, NULL, "[frames] [file.csv] -- capture CPU scopes to CSV");
    sc_console_register("time", cmd_time, NULL, "-- print simulation/engine time");
    /* gore_level is owned by gore-vfx (sc_core.h); registered here early so /gore and the
     * user.ini value work before that module exists. Re-registration returns this cvar. */
    g_cv_gore = sc_cvar_register("gore_level", SC_CVAR_INT, "1", 0.0f, 3.0f, SC_CVAR_ARCHIVE,
                                 "gore intensity 0 off, 1 low, 2 high, 3 maximum");
    sc_console_register("gore", cmd_gore, NULL, "<0-3> -- set gore_level");
    static const struct { const char *name, *owner, *usage; } k_stubs[] = {
        { "give", "gameplay-systems", "<item> [count]" },
        { "tp", "gameplay-systems", "<x> <y> <z>" },
        { "spawn", "creatures-ai", "<species> [count]" },
        { "nuke", "nuclear-destruction", "<tactical|strategic|tsar> [distance]" },
        { "ragdoll_debug", "ragdoll-animation", "[0|1]" },
    };
    for (size_t i = 0; i < SC_ARRAY_COUNT(k_stubs); ++i)
        sc_console_register(k_stubs[i].name, cmd_unavailable, (void *)k_stubs[i].owner, k_stubs[i].usage);
}

void sc_console_shutdown(void)
{
    if (g_queue_lock) {
        for (uint32_t i = 0; i < g_queue_count; ++i) SC_FREE(g_queue[i]);
        SC_FREE(g_queue);
        g_queue = NULL;
        g_queue_count = g_queue_cap = 0;
        sc_mutex_destroy(g_queue_lock);
        g_queue_lock = NULL;
    }
    SC_FREE(g_cmds);
    g_cmds = NULL;
    g_cmd_count = g_cmd_cap = 0;
    g_cv_timescale = NULL;
    g_cv_gore = NULL;
    g_open = false;
    g_line[0] = '\0';
    g_cursor = 0;
    g_history_count = 0;
    g_history_pos = -1;
}

float sc_console_timescale(void) { return g_cv_timescale ? sc_cvar_float(g_cv_timescale) : 1.0f; }

/* ------------------------------------------------------------------ completion ------ */
uint32_t sc_console_complete(const char *prefix, char *out, size_t out_size)
{
    /* Completes the first token against command and cvar names. */
    const char *p = prefix;
    bool slash = false;
    while (*p == ' ') p++;
    if (*p == '/') { slash = true; p++; }
    if (strchr(p, ' ')) { snprintf(out, out_size, "%s", prefix); return 0; }
    const char *first = NULL;
    size_t common = 0;
    uint32_t matches = 0;
    for (uint32_t i = 0; i < g_cmd_count + sc_cvar_count(); ++i) {
        const char *name = i < g_cmd_count ? g_cmds[i].name : sc_cvar_name(sc_cvar_at(i - g_cmd_count));
        if (!ci_prefix(name, p)) continue;
        if (!first) { first = name; common = strlen(name); }
        else {
            size_t k = 0;
            while (k < common && tolower((unsigned char)first[k]) == tolower((unsigned char)name[k])) k++;
            common = k;
        }
        matches++;
    }
    if (!first) { snprintf(out, out_size, "%s", prefix); return 0; }
    snprintf(out, out_size, "%s%.*s%s", slash ? "/" : "", (int)common, first, matches == 1 ? " " : "");
    return matches;
}

/* ------------------------------------------------------------------ UI -------------- */
bool sc_console_ui_open(void) { return g_open; }
void sc_console_ui_set_open(bool open) { g_open = open; g_scroll = 0; }
void sc_console_ui_toggle(void) { sc_console_ui_set_open(!g_open); }
const char *sc_console_ui_line(uint32_t *cursor) { if (cursor) *cursor = g_cursor; return g_line; }
int sc_console_ui_scroll(void) { return g_scroll; }

void sc_console_ui_text(const char *utf8)
{
    if (!g_open || !utf8) return;
    for (const char *s = utf8; *s; ++s) {
        unsigned char ch = (unsigned char)*s;
        if (ch == '`' || ch == '~' || ch < 32 || ch >= 127) continue;   /* toggle key / non-ASCII */
        size_t len = strlen(g_line);
        if (len + 1 >= CON_LINE_MAX) return;
        memmove(g_line + g_cursor + 1, g_line + g_cursor, len - g_cursor + 1);
        g_line[g_cursor++] = (char)ch;
    }
}

static void set_line(const char *s)
{
    snprintf(g_line, sizeof(g_line), "%s", s);
    g_cursor = (uint32_t)strlen(g_line);
}

void sc_console_ui_key(int key, bool ctrl)
{
    if (!g_open) return;
    size_t len = strlen(g_line);
    switch (key) {
    case SC_CONKEY_ENTER:
        if (len) {
            sc_console_print("> %s", g_line);
            snprintf(g_history[g_history_count % CON_HISTORY], CON_LINE_MAX, "%s", g_line);
            g_history_count++;
            sc_console_exec(g_line);
        }
        set_line("");
        g_history_pos = -1;
        g_scroll = 0;
        break;
    case SC_CONKEY_BACKSPACE:
        if (g_cursor > 0) {
            memmove(g_line + g_cursor - 1, g_line + g_cursor, len - g_cursor + 1);
            g_cursor--;
        }
        break;
    case SC_CONKEY_DELETE:
        if (g_cursor < len) memmove(g_line + g_cursor, g_line + g_cursor + 1, len - g_cursor);
        break;
    case SC_CONKEY_LEFT:  if (g_cursor > 0) g_cursor--; break;
    case SC_CONKEY_RIGHT: if (g_cursor < len) g_cursor++; break;
    case SC_CONKEY_HOME:  g_cursor = 0; break;
    case SC_CONKEY_END:   g_cursor = (uint32_t)len; break;
    case SC_CONKEY_UP: {
        uint32_t avail = g_history_count < CON_HISTORY ? g_history_count : CON_HISTORY;
        if (avail == 0) break;
        if (g_history_pos + 1 < (int32_t)avail) g_history_pos++;
        set_line(g_history[(g_history_count - 1 - (uint32_t)g_history_pos) % CON_HISTORY]);
        break;
    }
    case SC_CONKEY_DOWN:
        if (g_history_pos > 0) {
            g_history_pos--;
            set_line(g_history[(g_history_count - 1 - (uint32_t)g_history_pos) % CON_HISTORY]);
        } else { g_history_pos = -1; set_line(""); }
        break;
    case SC_CONKEY_TAB: {
        char out[CON_LINE_MAX];
        uint32_t m = sc_console_complete(g_line, out, sizeof(out));
        if (m > 1) {
            /* list candidates */
            const char *p = g_line[0] == '/' ? g_line + 1 : g_line;
            for (uint32_t i = 0; i < g_cmd_count; ++i) if (ci_prefix(g_cmds[i].name, p)) sc_console_print("  /%s", g_cmds[i].name);
            for (uint32_t i = 0; i < sc_cvar_count(); ++i) if (ci_prefix(sc_cvar_name(sc_cvar_at(i)), p)) sc_console_print("  %s", sc_cvar_name(sc_cvar_at(i)));
        }
        if (m) set_line(out);
        break;
    }
    case SC_CONKEY_PAGEUP:   g_scroll += ctrl ? 50 : 10; break;
    case SC_CONKEY_PAGEDOWN: g_scroll -= ctrl ? 50 : 10; if (g_scroll < 0) g_scroll = 0; break;
    case SC_CONKEY_ESCAPE:   sc_console_ui_set_open(false); break;
    default: break;
    }
}
