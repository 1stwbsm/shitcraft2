/*
 * alloc.c — Tagged, leak-tracking general heap (SC_ALLOC / SC_FREE / SC_REALLOC).
 *
 * Owner: engine-core (src/core/). The only place in the engine allowed to call malloc/free
 *        (besides the OS-primitive wrappers in src/platform/thread_*.c).
 * Design: every block carries a header just before the user pointer {tag, size, file, line,
 *         magic, alignment offset}. Per-tag live/peak byte counters are relaxed atomics (they
 *         are statistics; no other memory is published through them). In tracked builds
 *         (SC_DEBUG or SC_MEM_TRACK) blocks are also linked into a global intrusive list for the
 *         leak report, a 16-byte guard pattern is appended and verified on free, new memory is
 *         filled with 0xCD and freed memory with 0xDD.
 * Page blocks (sc_mem_alloc_pages): mmap/VirtualAlloc, 2 MiB aligned (over-map + trim on
 *         POSIX) with MADV_HUGEPAGE so THP can back them; tag-accounted, not leak-listed.
 * Thread-safety: all functions callable from any thread. The tracked list is protected by a
 *         spinlock (`g_list_lock`, leaf lock — nothing else is acquired while holding it).
 */
#if !defined(_WIN32) && !defined(_DEFAULT_SOURCE)
#  define _DEFAULT_SOURCE 1   /* MAP_ANONYMOUS, madvise */
#endif
#include "core_private.h"
#include "atomic.h"

#if defined(_WIN32)
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#else
#  include <sys/mman.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(SC_DEBUG) || defined(SC_MEM_TRACK)
#  define MEM_TRACKED 1
#else
#  define MEM_TRACKED 0
#endif

#define MEM_MAGIC_LIVE 0x5C0FFEE5u
#define MEM_MAGIC_DEAD 0xDEADB10Cu
#define MEM_GUARD_SIZE (MEM_TRACKED ? 16u : 0u)
#define MEM_GUARD_BYTE 0xFD

typedef struct mem_hdr {
    struct mem_hdr *prev, *next;   /* tracked list (unused in untracked builds) */
    const char     *file;
    uint64_t        size;
    int32_t         line;
    uint16_t        tag;
    uint16_t        offset;        /* user pointer - raw malloc pointer */
    uint32_t        magic;
    uint32_t        serial;        /* allocation sequence number (debugging) */
} mem_hdr;
SC_STATIC_ASSERT(sizeof(mem_hdr) % 16 == 0, "header must keep 16-byte alignment");

static const char *const k_tag_names[SC_MEM_TAG_COUNT] = {
    "CORE", "ECS", "WORLD", "MESH", "RENDER", "PHYSICS", "ANIM", "AI", "GAME", "GORE",
    "NUKE", "AUDIO", "UI", "ASSETS", "TEMP"
};

/* Statistics only: relaxed is sufficient because no reader infers anything about other
 * memory from these values. */
static SC_ATOMIC(size_t)   g_tag_bytes[SC_MEM_TAG_COUNT];
static SC_ATOMIC(size_t)   g_tag_peak[SC_MEM_TAG_COUNT];
static SC_ATOMIC(uint32_t) g_serial;

#if MEM_TRACKED
static atomic_flag g_list_lock = ATOMIC_FLAG_INIT;
static mem_hdr    *g_list_head;
static size_t      g_list_count;

static void list_lock(void)
{
    /* acquire: pairs with the release in list_unlock so list mutations are visible. */
    while (atomic_flag_test_and_set_explicit(&g_list_lock, memory_order_acquire)) sc_cpu_pause();
}
static void list_unlock(void) { atomic_flag_clear_explicit(&g_list_lock, memory_order_release); }
#endif

static void tag_add(sc_mem_tag tag, size_t bytes)
{
    size_t now = sc_atomic_add_relaxed(&g_tag_bytes[tag], bytes) + bytes;
    size_t peak = sc_atomic_load_relaxed(&g_tag_peak[tag]);
    while (now > peak &&
           !atomic_compare_exchange_weak_explicit(&g_tag_peak[tag], &peak, now,
                                                  memory_order_relaxed, memory_order_relaxed)) { }
}

void *sc_mem_alloc(size_t size, size_t align, sc_mem_tag tag, const char *file, int line)
{
    if ((unsigned)tag >= SC_MEM_TAG_COUNT) tag = SC_MEM_CORE;
    if (align < 16) align = 16;
    SC_ASSERT_ALWAYS((align & (align - 1)) == 0, "alignment must be a power of two");
    SC_ASSERT_ALWAYS(align <= 4096, "alignment too large");
    if (size > ((size_t)1 << 46)) return NULL;

    size_t total = sizeof(mem_hdr) + (align - 1) + size + MEM_GUARD_SIZE;
    uint8_t *raw = (uint8_t *)malloc(total);
    if (!raw) {
        sc_log(SC_LOG_ERROR, "mem", "out of memory: %zu bytes (tag %s) at %s:%d", size,
               k_tag_names[tag], file ? file : "?", line);
        return NULL;
    }
    uintptr_t user = ((uintptr_t)raw + sizeof(mem_hdr) + (align - 1)) & ~(uintptr_t)(align - 1);
    mem_hdr *h = (mem_hdr *)(user - sizeof(mem_hdr));
    h->file = file;
    h->line = line;
    h->size = size;
    h->tag = (uint16_t)tag;
    h->offset = (uint16_t)(user - (uintptr_t)raw);
    h->magic = MEM_MAGIC_LIVE;
    h->serial = sc_atomic_add_relaxed(&g_serial, 1u);
    h->prev = h->next = NULL;
    tag_add(tag, size);

#if MEM_TRACKED
    memset((void *)user, 0xCD, size);
    memset((uint8_t *)user + size, MEM_GUARD_BYTE, MEM_GUARD_SIZE);
    list_lock();
    h->next = g_list_head;
    if (g_list_head) g_list_head->prev = h;
    g_list_head = h;
    g_list_count++;
    list_unlock();
#endif
    return (void *)user;
}

static mem_hdr *hdr_of(void *p)
{
    mem_hdr *h = (mem_hdr *)((uint8_t *)p - sizeof(mem_hdr));
    if (h->magic != MEM_MAGIC_LIVE) {
        sc_assert_fail("h->magic == MEM_MAGIC_LIVE", __FILE__, __LINE__,
                       h->magic == MEM_MAGIC_DEAD ? "double free" : "invalid pointer passed to SC_FREE");
    }
    return h;
}

void sc_mem_free(void *p)
{
    if (!p) return;
    mem_hdr *h = hdr_of(p);
#if MEM_TRACKED
    const uint8_t *guard = (const uint8_t *)p + h->size;
    for (uint32_t i = 0; i < MEM_GUARD_SIZE; ++i) {
        if (guard[i] != MEM_GUARD_BYTE) {
            sc_log(SC_LOG_FATAL, "mem", "heap overrun past %llu-byte block allocated at %s:%d",
                   (unsigned long long)h->size, h->file ? h->file : "?", h->line);
            sc_assert_fail("guard intact", __FILE__, __LINE__, "heap buffer overrun");
        }
    }
    list_lock();
    if (h->prev) h->prev->next = h->next; else g_list_head = h->next;
    if (h->next) h->next->prev = h->prev;
    g_list_count--;
    list_unlock();
    memset(p, 0xDD, h->size);
#endif
    sc_atomic_sub_relaxed(&g_tag_bytes[h->tag], (size_t)h->size);
    h->magic = MEM_MAGIC_DEAD;
    free((uint8_t *)p - h->offset);
}

void *sc_mem_realloc(void *p, size_t size, size_t align, sc_mem_tag tag, const char *file, int line)
{
    if (!p) return sc_mem_alloc(size, align, tag, file, line);
    if (size == 0) { sc_mem_free(p); return NULL; }
    mem_hdr *h = hdr_of(p);
    void *n = sc_mem_alloc(size, align, tag, file, line);
    if (!n) return NULL;   /* original block untouched, like realloc */
    memcpy(n, p, (size_t)SC_MIN(h->size, (uint64_t)size));
    sc_mem_free(p);
    return n;
}

size_t sc_mem_tag_bytes(sc_mem_tag tag)
{
    return (unsigned)tag < SC_MEM_TAG_COUNT ? sc_atomic_load_relaxed(&g_tag_bytes[tag]) : 0;
}

size_t sc_mem_tag_peak(sc_mem_tag tag)
{
    return (unsigned)tag < SC_MEM_TAG_COUNT ? sc_atomic_load_relaxed(&g_tag_peak[tag]) : 0;
}

size_t sc_mem_total_bytes(void)
{
    size_t t = 0;
    for (int i = 0; i < SC_MEM_TAG_COUNT; ++i) t += sc_atomic_load_relaxed(&g_tag_bytes[i]);
    return t;
}

const char *sc_mem_tag_name(sc_mem_tag tag)
{
    return (unsigned)tag < SC_MEM_TAG_COUNT ? k_tag_names[tag] : "?";
}

bool sc_mem_tracking_enabled(void) { return MEM_TRACKED != 0; }

size_t sc_mem_live_blocks(void)
{
#if MEM_TRACKED
    list_lock();
    size_t n = g_list_count;
    list_unlock();
    return n;
#else
    return 0;
#endif
}

size_t sc_mem_report_leaks_count(void)
{
#if MEM_TRACKED
    enum { MAX_PRINT = 64 };
    /* Copy under the lock, log outside it (logging may not allocate, but keep the lock leaf). */
    struct { const char *file; int32_t line; uint64_t size; uint16_t tag; } rows[MAX_PRINT];
    size_t n = 0, total = 0;
    list_lock();
    for (mem_hdr *h = g_list_head; h; h = h->next) {
        if (n < MAX_PRINT) {
            rows[n].file = h->file; rows[n].line = h->line;
            rows[n].size = h->size; rows[n].tag = h->tag;
            n++;
        }
        total++;
    }
    list_unlock();
    for (size_t i = 0; i < n; ++i) {
        sc_log(SC_LOG_ERROR, "mem", "LEAK %llu bytes [%s] allocated at %s:%d",
               (unsigned long long)rows[i].size, k_tag_names[rows[i].tag],
               rows[i].file ? rows[i].file : "?", rows[i].line);
    }
    if (total > n) sc_log(SC_LOG_ERROR, "mem", "... and %zu more leaked blocks", total - n);
    if (total == 0) sc_log(SC_LOG_INFO, "mem", "no leaks");
    return total;
#else
    size_t total = sc_mem_total_bytes();
    if (total) sc_log(SC_LOG_WARN, "mem", "%zu bytes still allocated (build without tracking)", total);
    return total ? 1u : 0u;
#endif
}

void sc_mem_report_leaks(void) { (void)sc_mem_report_leaks_count(); }

/* ------------------------------------------------------------------ page blocks ----- */
#define PAGE_BLOCK_ALIGN ((size_t)2 << 20)

void *sc_mem_alloc_pages(size_t size, sc_mem_tag tag)
{
    if ((unsigned)tag >= SC_MEM_TAG_COUNT) tag = SC_MEM_CORE;
    size = (size + PAGE_BLOCK_ALIGN - 1) & ~(PAGE_BLOCK_ALIGN - 1);
    if (size == 0) return NULL;
#if defined(_WIN32)
    void *p = VirtualAlloc(NULL, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!p) return NULL;
#else
    /* Over-map by one alignment unit, then trim both ends to a 2 MiB-aligned range. */
    size_t span = size + PAGE_BLOCK_ALIGN;
    uint8_t *raw = (uint8_t *)mmap(NULL, span, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (raw == (uint8_t *)MAP_FAILED) {
        sc_log(SC_LOG_ERROR, "mem", "mmap of %zu bytes failed (tag %s)", size, k_tag_names[tag]);
        return NULL;
    }
    uint8_t *p = (uint8_t *)(((uintptr_t)raw + PAGE_BLOCK_ALIGN - 1) & ~(uintptr_t)(PAGE_BLOCK_ALIGN - 1));
    size_t head = (size_t)(p - raw), tail = span - head - size;
    if (head) munmap(raw, head);
    if (tail) munmap(p + size, tail);
#  if defined(MADV_HUGEPAGE)
    madvise(p, size, MADV_HUGEPAGE);   /* best effort; harmless if THP is off */
#  endif
#endif
    tag_add(tag, size);
    return p;
}

void sc_mem_free_pages(void *p, size_t size, sc_mem_tag tag)
{
    if (!p) return;
    if ((unsigned)tag >= SC_MEM_TAG_COUNT) tag = SC_MEM_CORE;
    size = (size + PAGE_BLOCK_ALIGN - 1) & ~(PAGE_BLOCK_ALIGN - 1);
#if defined(_WIN32)
    VirtualFree(p, 0, MEM_RELEASE);
#else
    munmap(p, size);
#endif
    sc_atomic_sub_relaxed(&g_tag_bytes[tag], size);
}
