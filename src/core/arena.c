/*
 * arena.c — Linear arenas, per-thread frame arenas and the main-thread tick arena.
 *
 * Owner: engine-core (src/core/).
 * Thread-safety:
 *   - sc_arena_*: single owner, no locking.
 *   - sc_frame_arena(): returns the *calling thread's* arena (created lazily, TLS). The main
 *     thread's arena is reset in sc_core_frame_begin(). Job workers and the IO thread call
 *     sc_frame_arena_thread_sync() before every job, which resets their arena if the frame
 *     index advanced (arenas are created lazily on first sc_frame_arena() call and released
 *     by sc_frame_arena_thread_release() when a worker exits) — so memory obtained inside one job stays valid for that whole job and is
 *     recycled at the next frame boundary. Other (foreign) threads are reset lazily on access
 *     when the frame changed. Rule: never keep frame-arena memory across frames, and never
 *     hand it to another thread that outlives the frame.
 *   - The arena registry (`g_reg_lock`, leaf spinlock) is touched only on arena creation and
 *     at shutdown.
 * ASan: unused arena space is poisoned, so use-after-rewind is reported.
 */
#include "core_private.h"
#include "atomic.h"

#include <string.h>

#if defined(__SANITIZE_ADDRESS__)
#  define SC_HAS_ASAN 1
#elif defined(__has_feature)
#  if __has_feature(address_sanitizer)
#    define SC_HAS_ASAN 1
#  endif
#endif
#if defined(SC_HAS_ASAN)
void __asan_poison_memory_region(void const volatile *addr, size_t size);
void __asan_unpoison_memory_region(void const volatile *addr, size_t size);
#  define ARENA_POISON(p, n)   __asan_poison_memory_region((p), (n))
#  define ARENA_UNPOISON(p, n) __asan_unpoison_memory_region((p), (n))
#else
#  define ARENA_POISON(p, n)   ((void)(p), (void)(n))
#  define ARENA_UNPOISON(p, n) ((void)(p), (void)(n))
#endif

/* Sizes: M1 has no heavy users yet; render extract (render-graphics) will raise the main
 * frame arena once its needs are measured (high_water is reported at shutdown). */
#define FRAME_ARENA_MAIN_SIZE   (16u << 20)
#define FRAME_ARENA_WORKER_SIZE (4u << 20)
#define TICK_ARENA_SIZE         (8u << 20)

bool sc_arena_init(sc_arena *a, size_t cap, sc_mem_tag tag)
{
    memset(a, 0, sizeof(*a));
    a->base = (uint8_t *)SC_ALLOC_ALIGNED(cap, 64, tag);
    if (!a->base) return false;
    a->cap = cap;
    a->tag = tag;
    ARENA_POISON(a->base, cap);
    return true;
}

void sc_arena_destroy(sc_arena *a)
{
    if (!a || !a->base) return;
    ARENA_UNPOISON(a->base, a->cap);
    SC_FREE(a->base);
    memset(a, 0, sizeof(*a));
}

void *sc_arena_push(sc_arena *a, size_t size, size_t align)
{
    if (align == 0) align = 1;
    SC_ASSERT((align & (align - 1)) == 0);
    /* Overflow-safe: compute the aligned offset first, then compare size against the space
     * left (never form off + size, which can wrap for huge sizes). */
    if (SC_UNLIKELY(align > a->cap)) align = a->cap ? a->cap : 1;   /* keeps used + pad from wrapping; push then fails cleanly */
    uintptr_t base = (uintptr_t)a->base;
    size_t off = a->used + ((align - ((base + a->used) & (align - 1))) & (align - 1));
    if (SC_UNLIKELY(!a->base || off > a->cap || size > a->cap - off)) {
        sc_log(SC_LOG_ERROR, "mem", "arena overflow: need %zu, used %zu of %zu (tag %s)",
               size, a->used, a->cap, sc_mem_tag_name(a->tag));
        return NULL;
    }
    uintptr_t p = base + off;
    size_t end = off + size;
    a->used = end;
    if (end > a->high_water) a->high_water = end;
    ARENA_UNPOISON((void *)p, size);
    return (void *)p;
}

void *sc_arena_push_zero(sc_arena *a, size_t size, size_t align)
{
    void *p = sc_arena_push(a, size, align);
    if (p) memset(p, 0, size);
    return p;
}

size_t sc_arena_mark(const sc_arena *a) { return a->used; }

void sc_arena_rewind(sc_arena *a, size_t mark)
{
    SC_ASSERT(mark <= a->used);
    if (mark > a->used) return;
    ARENA_POISON(a->base + mark, a->used - mark);
    a->used = mark;
}

void sc_arena_reset(sc_arena *a) { sc_arena_rewind(a, 0); }

/* ---------------------------------------------------------------- frame arenas ------- */

typedef struct frame_arena_rec {
    sc_arena                a;
    uint64_t                frame;      /* frame index of the last reset */
    bool                    synced;     /* thread resets only at sc_frame_arena_thread_sync */
    struct frame_arena_rec *next;
} frame_arena_rec;

static SC_THREAD_LOCAL frame_arena_rec *t_frame_arena;
static SC_THREAD_LOCAL bool             t_synced;   /* thread uses sync points (workers/IO) */
static atomic_flag      g_reg_lock = ATOMIC_FLAG_INIT;
static frame_arena_rec *g_reg_head;

static sc_arena g_tick_arena;

/* Registry spinlock: acquire on lock pairs with release on unlock, so list edits made by one
 * thread are visible to the next holder. Leaf lock. */
static void reg_lock(void)   { while (atomic_flag_test_and_set_explicit(&g_reg_lock, memory_order_acquire)) sc_cpu_pause(); }
static void reg_unlock(void) { atomic_flag_clear_explicit(&g_reg_lock, memory_order_release); }

static frame_arena_rec *frame_arena_create(void)
{
    frame_arena_rec *r = SC_NEW(frame_arena_rec, SC_MEM_CORE);
    if (!r) return NULL;
    memset(r, 0, sizeof(*r));
    size_t cap = sc_core_is_main_thread() ? FRAME_ARENA_MAIN_SIZE : FRAME_ARENA_WORKER_SIZE;
    if (!sc_arena_init(&r->a, cap, SC_MEM_TEMP)) { SC_FREE(r); return NULL; }
    r->frame = sc_core_frame_index();
    r->synced = t_synced || sc_core_is_main_thread();
    reg_lock();
    r->next = g_reg_head;
    g_reg_head = r;
    reg_unlock();
    return r;
}

/* Arenas are created lazily on first use so threads that never need scratch memory
 * (most job workers in M1) cost nothing. */
sc_arena *sc_frame_arena(void)
{
    frame_arena_rec *r = t_frame_arena;
    if (SC_UNLIKELY(!r)) {
        r = t_frame_arena = frame_arena_create();
        if (!r) return NULL;
    }
    if (!r->synced) {
        uint64_t f = sc_core_frame_index();
        if (f != r->frame) { sc_arena_reset(&r->a); r->frame = f; }
    }
    return &r->a;
}

void sc_frame_arena_thread_sync(void)
{
    t_synced = true;
    frame_arena_rec *r = t_frame_arena;
    if (!r) return;
    r->synced = true;
    uint64_t f = sc_core_frame_index();
    if (f != r->frame) { sc_arena_reset(&r->a); r->frame = f; }
}

void sc_frame_arena_thread_release(void)
{
    frame_arena_rec *r = t_frame_arena;
    t_frame_arena = NULL;
    t_synced = false;
    if (!r) return;
    reg_lock();
    for (frame_arena_rec **pp = &g_reg_head; *pp; pp = &(*pp)->next) {
        if (*pp == r) { *pp = r->next; break; }
    }
    reg_unlock();
    sc_arena_destroy(&r->a);
    SC_FREE(r);
}

void sc_frame_arenas_shutdown(void)
{
    reg_lock();
    frame_arena_rec *r = g_reg_head;
    g_reg_head = NULL;
    reg_unlock();
    while (r) {
        frame_arena_rec *n = r->next;
        sc_arena_destroy(&r->a);
        SC_FREE(r);
        r = n;
    }
    t_frame_arena = NULL;   /* main thread; every other thread has exited by now */
    t_synced = false;
    sc_arena_destroy(&g_tick_arena);
}

void sc_tick_arena_init(void)
{
    if (!g_tick_arena.base) sc_arena_init(&g_tick_arena, TICK_ARENA_SIZE, SC_MEM_TEMP);
}

sc_arena *sc_tick_arena(void)
{
    SC_ASSERT(sc_core_is_main_thread());
    return &g_tick_arena;
}
