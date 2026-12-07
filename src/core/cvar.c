/*
 * cvar.c — Typed configuration variables with clamping, flags and config/user.ini archiving.
 *
 * Owner: engine-core (src/core/).
 * Thread-safety:
 *   - Value reads (sc_cvar_int/float/bool/string, modified_count) are lock-free from any
 *     thread: numeric values live in relaxed atomics (each value is self-contained; nothing
 *     else is published through them). String values are immutable heap strings published
 *     with a release store and read with acquire; replaced strings are retired (kept alive)
 *     until shutdown so a concurrent reader never sees freed memory.
 *   - Registration, find, set, iteration, archive load/save: main thread only.
 * Changing a cvar emits SC_EVT_SETTINGS_CHANGED (sc_evt_generic, text = cvar name) when the
 * event bus is running.
 */
#include "core_private.h"
#include "atomic.h"
#include "sc/sc_events.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct sc_cvar {
    char                name[64];
    char                help[160];
    char                def[128];
    sc_cvar_type        type;
    uint32_t            flags;
    float               minv, maxv;   /* clamp when minv < maxv */
    SC_ATOMIC(int32_t)  ival;         /* INT, BOOL */
    SC_ATOMIC(uint32_t) fbits;        /* FLOAT (bit pattern); INT/BOOL mirror */
    SC_ATOMIC(char *)   str;          /* current value as a string (all types) */
    SC_ATOMIC(uint32_t) modified;
};

typedef struct retired { char *s; struct retired *next; } retired;
typedef struct pending { char name[64]; char value[256]; } pending;

static sc_cvar **g_cvars;
static uint32_t  g_count, g_cap;
static retired  *g_retired;
static pending  *g_pending;
static uint32_t  g_pending_count, g_pending_cap;
static bool      g_cheats;
static bool      g_inited;


static int ci_cmp(const char *a, const char *b)
{
    for (;; ++a, ++b) {
        int ca = tolower((unsigned char)*a), cb = tolower((unsigned char)*b);
        if (ca != cb || !ca) return ca - cb;
    }
}

static char *dup_str(const char *s)
{
    size_t n = strlen(s);
    char *d = (char *)SC_ALLOC(n + 1, SC_MEM_CORE);
    if (d) memcpy(d, s, n + 1);
    return d;
}

static uint32_t f2bits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float bits2f(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }

void sc_cvars_init(void) { g_inited = true; }

void sc_cvars_shutdown(void)
{
    for (uint32_t i = 0; i < g_count; ++i) {
        SC_FREE(atomic_load_explicit(&g_cvars[i]->str, memory_order_relaxed));
        SC_FREE(g_cvars[i]);
    }
    SC_FREE(g_cvars);
    g_cvars = NULL;
    g_count = g_cap = 0;
    while (g_retired) { retired *n = g_retired->next; SC_FREE(g_retired->s); SC_FREE(g_retired); g_retired = n; }
    SC_FREE(g_pending);
    g_pending = NULL;
    g_pending_count = g_pending_cap = 0;
    g_cheats = false;
    g_inited = false;
}

static bool parse_bool(const char *v, bool *out)
{
    if (!ci_cmp(v, "1") || !ci_cmp(v, "true") || !ci_cmp(v, "on") || !ci_cmp(v, "yes")) { *out = true; return true; }
    if (!ci_cmp(v, "0") || !ci_cmp(v, "false") || !ci_cmp(v, "off") || !ci_cmp(v, "no")) { *out = false; return true; }
    return false;
}

static void publish_string(sc_cvar *cv, const char *s)
{
    char *n = dup_str(s);
    if (!n) return;
    /* release: the string bytes are visible before the pointer (readers use acquire). */
    char *old = atomic_exchange_explicit(&cv->str, n, memory_order_acq_rel);
    if (old) {
        retired *r = SC_NEW(retired, SC_MEM_CORE);
        if (r) { r->s = old; r->next = g_retired; g_retired = r; }
        else SC_FREE(old);   /* OOM: best effort */
    }
}

/* Validates, clamps and stores. Returns false when the value does not parse. */
static bool apply_value(sc_cvar *cv, const char *value)
{
    char buf[64];
    switch (cv->type) {
    case SC_CVAR_INT: {
        char *end;
        double d = strtod(value, &end);   /* accept "3.0" for ints */
        if (end == value || d != d) return false;   /* NaN -> int conversion would be UB */
        if (cv->minv < cv->maxv) d = SC_CLAMP(d, (double)cv->minv, (double)cv->maxv);
        if (d > 2147483647.0) d = 2147483647.0;
        if (d < -2147483648.0) d = -2147483648.0;
        int32_t i = (int32_t)d;
        atomic_store_explicit(&cv->ival, i, memory_order_relaxed);
        atomic_store_explicit(&cv->fbits, f2bits((float)i), memory_order_relaxed);
        snprintf(buf, sizeof(buf), "%d", (int)i);
        publish_string(cv, buf);
        return true;
    }
    case SC_CVAR_FLOAT: {
        char *end;
        float f = strtof(value, &end);
        if (end == value || f != f) return false;
        if (cv->minv < cv->maxv) f = SC_CLAMP(f, cv->minv, cv->maxv);
        atomic_store_explicit(&cv->fbits, f2bits(f), memory_order_relaxed);
        atomic_store_explicit(&cv->ival, (int32_t)f, memory_order_relaxed);
        snprintf(buf, sizeof(buf), "%g", (double)f);
        publish_string(cv, buf);
        return true;
    }
    case SC_CVAR_BOOL: {
        bool b;
        if (!parse_bool(value, &b)) return false;
        atomic_store_explicit(&cv->ival, b ? 1 : 0, memory_order_relaxed);
        atomic_store_explicit(&cv->fbits, f2bits(b ? 1.0f : 0.0f), memory_order_relaxed);
        publish_string(cv, b ? "1" : "0");
        return true;
    }
    case SC_CVAR_STRING:
        publish_string(cv, value);
        return true;
    }
    return false;
}

sc_cvar *sc_cvar_find(const char *name)
{
    if (!name) return NULL;
    for (uint32_t i = 0; i < g_count; ++i)
        if (ci_cmp(g_cvars[i]->name, name) == 0) return g_cvars[i];
    return NULL;
}

sc_cvar *sc_cvar_register(const char *name, sc_cvar_type type, const char *default_value,
                          float min_value, float max_value, uint32_t flags, const char *help)
{
    SC_ASSERT(sc_core_is_main_thread());
    if (!name || !*name) return NULL;
    sc_cvar *existing = sc_cvar_find(name);
    if (existing) {
        if (existing->type != type)
            sc_log(SC_LOG_WARN, "cvar", "'%s' re-registered with a different type", name);
        return existing;
    }
    if (g_count == g_cap) {
        uint32_t ncap = g_cap ? g_cap * 2 : 64;
        sc_cvar **n = (sc_cvar **)SC_REALLOC(g_cvars, sizeof(sc_cvar *) * ncap, SC_MEM_CORE);
        if (!n) return NULL;
        g_cvars = n;
        g_cap = ncap;
    }
    sc_cvar *cv = SC_NEW(sc_cvar, SC_MEM_CORE);
    if (!cv) return NULL;
    memset(cv, 0, sizeof(*cv));
    snprintf(cv->name, sizeof(cv->name), "%s", name);
    snprintf(cv->help, sizeof(cv->help), "%s", help ? help : "");
    snprintf(cv->def, sizeof(cv->def), "%s", default_value ? default_value : "");
    cv->type = type;
    cv->flags = flags;
    cv->minv = min_value;
    cv->maxv = max_value;
    if (!apply_value(cv, cv->def)) {
        sc_log(SC_LOG_WARN, "cvar", "'%s': bad default '%s'", name, cv->def);
        apply_value(cv, type == SC_CVAR_STRING ? "" : "0");
    }
    g_cvars[g_count++] = cv;

    /* Apply a value loaded from the archive before this cvar existed. */
    for (uint32_t i = 0; i < g_pending_count; ++i) {
        if (ci_cmp(g_pending[i].name, name) == 0) {
            if (!apply_value(cv, g_pending[i].value))
                sc_log(SC_LOG_WARN, "cvar", "'%s': ignoring bad saved value '%s'", name, g_pending[i].value);
            g_pending[i] = g_pending[--g_pending_count];
            break;
        }
    }
    return cv;
}

int32_t sc_cvar_int(const sc_cvar *cv)
{
    return cv ? atomic_load_explicit(&((sc_cvar *)cv)->ival, memory_order_relaxed) : 0;
}
float sc_cvar_float(const sc_cvar *cv)
{
    return cv ? bits2f(atomic_load_explicit(&((sc_cvar *)cv)->fbits, memory_order_relaxed)) : 0.0f;
}
bool sc_cvar_bool(const sc_cvar *cv) { return sc_cvar_int(cv) != 0; }
const char *sc_cvar_string(const sc_cvar *cv)
{
    if (!cv) return "";
    const char *s = atomic_load_explicit(&((sc_cvar *)cv)->str, memory_order_acquire);
    return s ? s : "";
}
uint32_t sc_cvar_modified_count(const sc_cvar *cv)
{
    return cv ? atomic_load_explicit(&((sc_cvar *)cv)->modified, memory_order_relaxed) : 0;
}

/* Shared by sc_cvar_set and archive (re)loads: validates/clamps, bumps the modified counter
 * and emits SC_EVT_SETTINGS_CHANGED when the value actually changed. */
static bool cvar_set_internal(sc_cvar *cv, const char *value, bool check_cheat)
{
    if (!cv || !value) return false;
    if (check_cheat && (cv->flags & SC_CVAR_CHEAT) && !g_cheats) {
        sc_log(SC_LOG_WARN, "cvar", "'%s' is a cheat cvar (enable cheats first)", cv->name);
        return false;
    }
    char before[256];
    snprintf(before, sizeof(before), "%s", sc_cvar_string(cv));
    if (!apply_value(cv, value)) {
        sc_log(SC_LOG_WARN, "cvar", "'%s': invalid value '%s'", cv->name, value);
        return false;
    }
    if (strcmp(before, sc_cvar_string(cv)) != 0) {
        atomic_fetch_add_explicit(&cv->modified, 1u, memory_order_relaxed);
        if (cv->flags & SC_CVAR_RESTART)
            sc_log(SC_LOG_INFO, "cvar", "'%s' takes effect after restart", cv->name);
        if (sc_events__running()) {
            sc_evt_generic e;
            memset(&e, 0, sizeof(e));
            SC_EVENT_INIT(e, SC_EVT_SETTINGS_CHANGED);
            snprintf(e.text, sizeof(e.text), "%s", cv->name);
            sc_event_emit(&e.h);
        }
    }
    return true;
}

bool sc_cvar_set(sc_cvar *cv, const char *value)
{
    SC_ASSERT(sc_core_is_main_thread());
    return cvar_set_internal(cv, value, true);
}

uint32_t     sc_cvar_count(void)                   { return g_count; }
sc_cvar     *sc_cvar_at(uint32_t i)                { return i < g_count ? g_cvars[i] : NULL; }
const char  *sc_cvar_name(const sc_cvar *cv)       { return cv->name; }
const char  *sc_cvar_help(const sc_cvar *cv)       { return cv->help; }
sc_cvar_type sc_cvar_get_type(const sc_cvar *cv)   { return cv->type; }
uint32_t     sc_cvar_flags_of(const sc_cvar *cv)   { return cv->flags; }
void         sc_cvar_set_cheats(bool enabled)      { g_cheats = enabled; }
bool         sc_cvar_cheats(void)                  { return g_cheats; }

const char *sc_cvar_to_string(const sc_cvar *cv, char *buf, size_t n)
{
    snprintf(buf, n, "%s", sc_cvar_string(cv));
    return buf;
}

static void add_pending(const char *name, const char *value)
{
    for (uint32_t i = 0; i < g_pending_count; ++i) {
        if (ci_cmp(g_pending[i].name, name) == 0) {
            snprintf(g_pending[i].value, sizeof(g_pending[i].value), "%s", value);
            return;
        }
    }
    if (g_pending_count == g_pending_cap) {
        uint32_t ncap = g_pending_cap ? g_pending_cap * 2 : 16;
        pending *n = (pending *)SC_REALLOC(g_pending, sizeof(pending) * ncap, SC_MEM_CORE);
        if (!n) return;
        g_pending = n;
        g_pending_cap = ncap;
    }
    pending *p = &g_pending[g_pending_count++];
    snprintf(p->name, sizeof(p->name), "%s", name);
    snprintf(p->value, sizeof(p->value), "%s", value);
}

bool sc_cvar_load_archive(const char *abs_path)
{
    sc_config *cfg = NULL;
    void *data = NULL;
    size_t size = 0;
    if (!sc_file_read_all(SC_ROOT_ABSOLUTE, abs_path, &data, &size, SC_MEM_CORE)) return false;
    cfg = sc_config_parse((const char *)data, size, abs_path);
    SC_FREE(data);
    if (!cfg) return false;
    uint32_t applied = 0;
    for (uint32_t i = 0; i < sc_config_count(cfg); ++i) {
        const char *sec, *key, *val;
        sc_config_entry(cfg, i, &sec, &key, &val);
        if (ci_cmp(sec, "cvars") != 0) continue;
        sc_cvar *cv = sc_cvar_find(key);
        if (cv) {
            /* Archive load bypasses the cheat check but still validates/clamps. */
            if (cvar_set_internal(cv, val, false)) applied++;
        } else {
            add_pending(key, val);
        }
    }
    sc_config_free(cfg);
    sc_log(SC_LOG_INFO, "cvar", "loaded %s (%u applied, %u pending)", abs_path, applied, g_pending_count);
    return true;
}

bool sc_cvar_save_archive(const char *abs_path)
{
    size_t cap = 4096, len = 0;
    char *out = (char *)SC_ALLOC(cap, SC_MEM_TEMP);
    if (!out) return false;
#define APPEND(...) do { \
        int need_ = snprintf(NULL, 0, __VA_ARGS__); \
        if (need_ < 0) break; \
        if (len + (size_t)need_ + 1 > cap) { \
            while (len + (size_t)need_ + 1 > cap) cap *= 2; \
            char *n_ = (char *)SC_REALLOC(out, cap, SC_MEM_TEMP); \
            if (!n_) { SC_FREE(out); return false; } \
            out = n_; \
        } \
        len += (size_t)snprintf(out + len, cap - len, __VA_ARGS__); \
    } while (0)

#define APPEND_QUOTED(name_, value_) do { \
        APPEND("%s = \"", (name_)); \
        for (const char *s_ = (value_); *s_; ++s_) { \
            if (*s_ == '"' || *s_ == '\\') APPEND("\\%c", *s_); \
            else APPEND("%c", *s_); \
        } \
        APPEND("\"\n"); \
    } while (0)

    APPEND("; Shitcraft 2.0 user configuration (archived cvars). Written by the engine.\n[cvars]\n");
    for (uint32_t i = 0; i < g_count; ++i) {
        const sc_cvar *cv = g_cvars[i];
        if (!(cv->flags & SC_CVAR_ARCHIVE)) continue;
        if (cv->type == SC_CVAR_STRING) {
            APPEND_QUOTED(cv->name, sc_cvar_string(cv));
        } else {
            APPEND("%s = %s\n", cv->name, sc_cvar_string(cv));
        }
    }
    /* Keep values of cvars whose owners were not loaded this session. Their type is unknown,
     * so always write them quoted+escaped (round-trips spaces, ';', '#', quotes). */
    for (uint32_t i = 0; i < g_pending_count; ++i) APPEND_QUOTED(g_pending[i].name, g_pending[i].value);
#undef APPEND_QUOTED
#undef APPEND
    bool ok = sc_file_write_all(SC_ROOT_ABSOLUTE, abs_path, out, len);
    SC_FREE(out);
    return ok;
}
