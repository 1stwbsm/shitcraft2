/*
 * core_shim.c — Minimal stand-in for the sc_core symbols physics uses. Built ONLY when the real
 *   core library is absent (tests/physics/CMakeLists.txt: if(NOT TARGET sc_core)); with the real
 *   core the tests link sc_core and use its allocator / leak report instead.
 *
 * Owner: physics (tests/physics/). Test-only; plays the role of src/core/alloc*, so libc
 *   malloc is used here on purpose. Portable C17 (no aligned_alloc / POSIX clocks: MSVC-safe).
 * Thread-safety: allocation counters are plain globals; the physics tests are single-threaded.
 */
#include "sc/sc_core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Test-only helpers (declared again in test_util.c, which links against this shim). */
size_t core_shim_live_bytes(void);
int    core_shim_log_count(void);

/* ---------------------------------- memory ----------------------------------------- */
/* Every block carries a header just below the user pointer: size, tag and the raw pointer, so
 * any alignment works with plain malloc and per-tag live bytes can be reported. */
typedef struct shim_hdr {
    void    *raw;
    size_t   size;
    uint32_t tag;
    uint32_t magic;
} shim_hdr;

#define SHIM_MAGIC 0x50485953u   /* "PHYS" */

static size_t g_tag_bytes[SC_MEM_TAG_COUNT];
static size_t g_live_blocks;

void *sc_mem_alloc(size_t size, size_t align, sc_mem_tag tag, const char *file, int line)
{
    (void)file; (void)line;
    if (align < 16) align = 16;
    size_t total = size + align + sizeof(shim_hdr);
    uint8_t *raw = (uint8_t *)malloc(total);
    if (!raw) return NULL;
    uintptr_t p = ((uintptr_t)(raw + sizeof(shim_hdr)) + (align - 1)) & ~(uintptr_t)(align - 1);
    shim_hdr *h = (shim_hdr *)(p - sizeof(shim_hdr));
    h->raw = raw;
    h->size = size;
    h->tag = (uint32_t)tag;
    h->magic = SHIM_MAGIC;
    g_tag_bytes[tag] += size;
    ++g_live_blocks;
    return (void *)p;
}

static shim_hdr *hdr_of(void *p)
{
    shim_hdr *h = (shim_hdr *)((uint8_t *)p - sizeof(shim_hdr));
    if (h->magic != SHIM_MAGIC) {
        fprintf(stderr, "core_shim: bad free/realloc of %p\n", p);
        abort();
    }
    return h;
}

void sc_mem_free(void *p)
{
    if (!p) return;
    shim_hdr *h = hdr_of(p);
    g_tag_bytes[h->tag] -= h->size;
    --g_live_blocks;
    h->magic = 0;
    free(h->raw);
}

void *sc_mem_realloc(void *p, size_t size, size_t align, sc_mem_tag tag, const char *file, int line)
{
    if (!p) return sc_mem_alloc(size, align, tag, file, line);
    shim_hdr *h = hdr_of(p);
    void *n = sc_mem_alloc(size, align, (sc_mem_tag)h->tag, file, line);
    if (!n) return NULL;
    memcpy(n, p, h->size < size ? h->size : size);
    sc_mem_free(p);
    return n;
}

size_t sc_mem_tag_bytes(sc_mem_tag tag) { return g_tag_bytes[tag]; }

const char *sc_mem_tag_name(sc_mem_tag tag)
{
    static const char *names[SC_MEM_TAG_COUNT] = { "core", "ecs", "world", "mesh", "render", "physics", "anim",
                                                   "ai", "game", "gore", "nuke", "audio", "ui", "assets", "temp" };
    return (unsigned)tag < SC_MEM_TAG_COUNT ? names[tag] : "?";
}

void sc_mem_report_leaks(void)
{
    for (int t = 0; t < SC_MEM_TAG_COUNT; ++t)
        if (g_tag_bytes[t]) fprintf(stderr, "core_shim leak: %zu bytes tagged %s\n", g_tag_bytes[t], sc_mem_tag_name((sc_mem_tag)t));
}

size_t core_shim_live_bytes(void)
{
    size_t total = 0;
    for (int t = 0; t < SC_MEM_TAG_COUNT; ++t) total += g_tag_bytes[t];
    return total;
}

/* ---------------------------------- misc core -------------------------------------- */
void sc_assert_fail(const char *expr, const char *file, int line, const char *msg)
{
    fprintf(stderr, "ASSERT %s at %s:%d %s\n", expr, file, line, msg ? msg : "");
    abort();
}

static int g_log_count;
void sc_log(sc_log_level lvl, const char *channel, const char *fmt, ...)
{
    (void)lvl; (void)channel; (void)fmt;
    ++g_log_count;
}
int core_shim_log_count(void) { return g_log_count; }

uint32_t sc_prof_register(const char *name) { (void)name; return 1; }
sc_prof_scope sc_prof_begin(uint32_t id) { sc_prof_scope s = { id, 0 }; return s; }
sc_prof_scope sc_prof_begin_site(sc_prof_site *site) { (void)site; return sc_prof_begin(1); }
void sc_prof_end(sc_prof_scope s) { (void)s; }

void sc_rng_seed(sc_rng *r, uint64_t seed, uint64_t stream)
{
    r->state = 0u;
    r->inc = (stream << 1u) | 1u;
    (void)sc_rng_u32(r);
    r->state += seed;
    (void)sc_rng_u32(r);
}

uint32_t sc_rng_u32(sc_rng *r)   /* PCG32 (O'Neill 2014) */
{
    uint64_t old = r->state;
    r->state = old * 6364136223846793005ull + r->inc;
    uint32_t xs = (uint32_t)(((old >> 18u) ^ old) >> 27u);
    uint32_t rot = (uint32_t)(old >> 59u);
    return (xs >> rot) | (xs << ((32u - rot) & 31u));
}

float sc_rng_f01(sc_rng *r) { return (float)(sc_rng_u32(r) >> 8) * (1.0f / 16777216.0f); }
float sc_rng_range(sc_rng *r, float lo, float hi) { return lo + (hi - lo) * sc_rng_f01(r); }
