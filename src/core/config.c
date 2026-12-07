/*
 * config.c — Minimal INI parser: "[section]", "key = value", ';' / '#' full-line comments,
 *            " ;" inline comments (whitespace + ';' starts a comment), "quoted values" kept
 *            verbatim (\" and \\ escapes). Keys before any section belong to section "".
 *            Section and key lookups are case-insensitive; the last duplicate wins.
 *
 * Owner: engine-core (src/core/).
 * Thread-safety: a parsed sc_config is immutable and may be read from any thread, EXCEPT that
 *   configs created by sc_config_load() are hot-reloaded in place on the main thread when the
 *   file changes (sc_hotreload_poll) — read those on the main thread only.
 */
#include "core_private.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct cfg_entry { const char *section, *key, *value; } cfg_entry;

struct sc_config {
    char      *text;       /* owned copy, mutated in place into NUL-terminated tokens */
    cfg_entry *entries;
    uint32_t   count, cap;
    char       path[512];  /* non-empty for file-backed configs (hot reload) */
};

static char *trim(char *s)
{
    while (*s == ' ' || *s == '\t') s++;
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r')) s[--n] = '\0';
    return s;
}

static bool push_entry(sc_config *c, const char *sec, const char *key, const char *val)
{
    if (c->count == c->cap) {
        uint32_t ncap = c->cap ? c->cap * 2 : 32;
        cfg_entry *n = (cfg_entry *)SC_REALLOC(c->entries, sizeof(cfg_entry) * ncap, SC_MEM_CORE);
        if (!n) return false;
        c->entries = n;
        c->cap = ncap;
    }
    c->entries[c->count++] = (cfg_entry){ sec, key, val };
    return true;
}

/* Parses c->text in place. */
static void parse_into(sc_config *c, const char *debug_name)
{
    const char *section = "";
    char *p = c->text;
    int lineno = 0;
    while (p && *p) {
        char *eol = strchr(p, '\n');
        if (eol) *eol = '\0';
        lineno++;
        char *line = trim(p);
        p = eol ? eol + 1 : NULL;

        if (!*line || *line == ';' || *line == '#') continue;
        if (*line == '[') {
            char *end = strchr(line, ']');
            if (!end) {
                sc_log(SC_LOG_WARN, "config", "%s:%d: unterminated section header", debug_name, lineno);
                continue;
            }
            *end = '\0';
            section = trim(line + 1);
            continue;
        }
        char *eq = strchr(line, '=');
        if (!eq) {
            sc_log(SC_LOG_WARN, "config", "%s:%d: expected 'key = value'", debug_name, lineno);
            continue;
        }
        *eq = '\0';
        char *key = trim(line);
        char *val = trim(eq + 1);
        if (!*key) {
            sc_log(SC_LOG_WARN, "config", "%s:%d: empty key", debug_name, lineno);
            continue;
        }
        if (*val == '"') {
            /* Quoted: unescape in place up to the closing quote; ignore the rest. */
            char *r = val + 1, *w = val;
            while (*r && *r != '"') {
                if (*r == '\\' && (r[1] == '"' || r[1] == '\\')) r++;
                *w++ = *r++;
            }
            if (*r != '"') sc_log(SC_LOG_WARN, "config", "%s:%d: unterminated quote", debug_name, lineno);
            *w = '\0';
        } else {
            for (char *q = val; *q; ++q) {
                if ((*q == ';' || *q == '#') && q > val && (q[-1] == ' ' || q[-1] == '\t')) {
                    *q = '\0';
                    val = trim(val);
                    break;
                }
            }
        }
        push_entry(c, section, key, val);
    }
}

sc_config *sc_config_parse(const char *text, size_t len, const char *debug_name)
{
    sc_config *c = SC_NEW(sc_config, SC_MEM_CORE);
    if (!c) return NULL;
    memset(c, 0, sizeof(*c));
    c->text = (char *)SC_ALLOC(len + 1, SC_MEM_CORE);
    if (!c->text) { SC_FREE(c); return NULL; }
    memcpy(c->text, text, len);
    c->text[len] = '\0';
    parse_into(c, debug_name ? debug_name : "<memory>");
    return c;
}

static bool reload_from_file(sc_config *c)
{
    void *data = NULL;
    size_t size = 0;
    if (!sc_file_read_all(SC_ROOT_ABSOLUTE, c->path, &data, &size, SC_MEM_CORE)) return false;
    SC_FREE(c->text);
    c->text = (char *)data;      /* read_all NUL-terminates */
    c->count = 0;
    parse_into(c, c->path);
    return true;
}

static void on_config_changed(const char *path, void *user)
{
    sc_config *c = (sc_config *)user;
    if (reload_from_file(c)) sc_log(SC_LOG_INFO, "config", "reloaded '%s' (%u keys)", path, c->count);
}

sc_config *sc_config_load(const char *path)
{
    void *data = NULL;
    size_t size = 0;
    if (!sc_file_read_all(SC_ROOT_ABSOLUTE, path, &data, &size, SC_MEM_CORE)) return NULL;
    sc_config *c = SC_NEW(sc_config, SC_MEM_CORE);
    if (!c) { SC_FREE(data); return NULL; }
    memset(c, 0, sizeof(*c));
    c->text = (char *)data;
    snprintf(c->path, sizeof(c->path), "%s", path);
    parse_into(c, path);
    if (sc_core_is_main_thread()) sc_hotreload_watch(path, on_config_changed, c);
    return c;
}

void sc_config_free(sc_config *cfg)
{
    if (!cfg) return;
    if (cfg->path[0] && sc_core_is_main_thread()) sc_hotreload_unwatch(cfg->path, on_config_changed, cfg);
    SC_FREE(cfg->entries);
    SC_FREE(cfg->text);
    SC_FREE(cfg);
}

static int ci_cmp(const char *a, const char *b)
{
    for (;; ++a, ++b) {
        int ca = tolower((unsigned char)*a), cb = tolower((unsigned char)*b);
        if (ca != cb || !ca) return ca - cb;
    }
}

const char *sc_config_get(const sc_config *cfg, const char *section, const char *key, const char *def)
{
    if (!cfg || !key) return def;
    if (!section) section = "";
    for (uint32_t i = cfg->count; i-- > 0;) {
        const cfg_entry *e = &cfg->entries[i];
        if (ci_cmp(e->key, key) == 0 && ci_cmp(e->section, section) == 0) return e->value;
    }
    return def;
}

float sc_config_get_float(const sc_config *cfg, const char *section, const char *key, float def)
{
    const char *v = sc_config_get(cfg, section, key, NULL);
    if (!v || !*v) return def;
    char *end;
    float f = strtof(v, &end);
    return (end == v) ? def : f;
}

int32_t sc_config_get_int(const sc_config *cfg, const char *section, const char *key, int32_t def)
{
    const char *v = sc_config_get(cfg, section, key, NULL);
    if (!v || !*v) return def;
    char *end;
    long l = strtol(v, &end, 10);   /* base 10: "010" is ten, not octal eight */
    if (end == v) return def;
    while (*end == ' ' || *end == '\t') ++end;
    if (*end) return def;           /* trailing garbage (e.g. "0x10", "12abc") -> default */
    if (l > INT32_MAX) l = INT32_MAX;
    if (l < INT32_MIN) l = INT32_MIN;
    return (int32_t)l;
}

uint32_t sc_config_count(const sc_config *cfg) { return cfg ? cfg->count : 0; }

bool sc_config_entry(const sc_config *cfg, uint32_t i, const char **section, const char **key,
                     const char **value)
{
    if (!cfg || i >= cfg->count) return false;
    if (section) *section = cfg->entries[i].section;
    if (key) *key = cfg->entries[i].key;
    if (value) *value = cfg->entries[i].value;
    return true;
}
