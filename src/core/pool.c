/*
 * pool.c — Fixed-capacity block pool addressed by 32-bit generational handles
 *          (20-bit index, 12-bit generation; see sc_types.h).
 *
 * Owner: engine-core (src/core/).
 * Thread-safety: pools created with thread_safe=false are single-owner. With thread_safe=true,
 *   alloc/free take the pool's spinlock (`lock`, leaf lock). sc_pool_get never locks: it is safe
 *   concurrently with alloc/free of *other* handles; resolving a handle that another thread is
 *   freeing at the same moment is a caller bug (the generation check catches it afterwards).
 * Generations: start at 1, increment on free, skip 0 on wrap (so handle 0 is never valid).
 *   A stale handle fails sc_pool_get after its slot is freed (until 4095 reuses of that slot).
 */
#include "core_private.h"
#include "atomic.h"

#include <string.h>

#define POOL_MAX_CAPACITY (1u << 20)
#define FREE_END 0xFFFFFFFFu

struct sc_pool {
    uint8_t   *data;
    uint16_t  *gen;          /* per-slot generation (12 bits used) */
    uint32_t  *next_free;    /* free-list links */
    uint8_t   *live;         /* 1 if slot allocated */
    uint32_t   elem_size;
    uint32_t   capacity;
    uint32_t   free_head;
    SC_ATOMIC(uint32_t) count;   /* relaxed: statistic readable from any thread */
    uint32_t   untouched;    /* slots never handed out yet: [untouched, capacity) */
    bool       thread_safe;
    atomic_flag lock;
    sc_mem_tag tag;
};

static void pool_lock(sc_pool *p)
{
    if (!p->thread_safe) return;
    /* acquire: makes the previous holder's free-list writes visible. */
    while (atomic_flag_test_and_set_explicit(&p->lock, memory_order_acquire)) sc_cpu_pause();
}
static void pool_unlock(sc_pool *p)
{
    if (p->thread_safe) atomic_flag_clear_explicit(&p->lock, memory_order_release);
}

sc_pool *sc_pool_create(uint32_t elem_size, uint32_t capacity, bool thread_safe, sc_mem_tag tag)
{
    if (elem_size == 0 || capacity == 0 || capacity >= POOL_MAX_CAPACITY) {
        sc_log(SC_LOG_ERROR, "mem", "sc_pool_create: bad params elem=%u cap=%u", elem_size, capacity);
        return NULL;
    }
    sc_pool *p = SC_NEW(sc_pool, tag);
    if (!p) return NULL;
    memset(p, 0, sizeof(*p));
    atomic_flag_clear(&p->lock);
    uint32_t stride = (elem_size + 15u) & ~15u;
    p->elem_size = stride;
    p->capacity = capacity;
    p->tag = tag;
    p->thread_safe = thread_safe;
    p->free_head = FREE_END;
    p->data = (uint8_t *)SC_ALLOC_ALIGNED((size_t)stride * capacity, 64, tag);
    p->gen = SC_NEW_ARRAY(uint16_t, capacity, tag);
    p->next_free = SC_NEW_ARRAY(uint32_t, capacity, tag);
    p->live = SC_NEW_ARRAY(uint8_t, capacity, tag);
    if (!p->data || !p->gen || !p->next_free || !p->live) { sc_pool_destroy(p); return NULL; }
    for (uint32_t i = 0; i < capacity; ++i) p->gen[i] = 1;
    memset(p->live, 0, capacity);
    return p;
}

void sc_pool_destroy(sc_pool *p)
{
    if (!p) return;
    SC_FREE(p->data);
    SC_FREE(p->gen);
    SC_FREE(p->next_free);
    SC_FREE(p->live);
    SC_FREE(p);
}

sc_handle sc_pool_alloc(sc_pool *p)
{
    pool_lock(p);
    uint32_t idx;
    if (p->free_head != FREE_END) {
        idx = p->free_head;
        p->free_head = p->next_free[idx];
    } else if (p->untouched < p->capacity) {
        idx = p->untouched++;
    } else {
        pool_unlock(p);
        return SC_HANDLE_NULL;
    }
    p->live[idx] = 1;
    sc_atomic_add_relaxed(&p->count, 1u);
    sc_handle h = ((uint32_t)p->gen[idx] << 20) | idx;
    pool_unlock(p);
    memset(p->data + (size_t)idx * p->elem_size, 0, p->elem_size);
    return h;
}

void sc_pool_free(sc_pool *p, sc_handle h)
{
    if (h == SC_HANDLE_NULL) return;
    uint32_t idx = SC_HANDLE_INDEX(h);
    pool_lock(p);
    if (idx >= p->untouched || !p->live[idx] || p->gen[idx] != SC_HANDLE_GEN(h)) {
        pool_unlock(p);
        sc_log(SC_LOG_WARN, "mem", "sc_pool_free: stale or invalid handle 0x%08x", h);
        return;
    }
    p->live[idx] = 0;
    uint16_t g = (uint16_t)((p->gen[idx] + 1u) & 0xFFFu);
    p->gen[idx] = g ? g : 1u;
    p->next_free[idx] = p->free_head;
    p->free_head = idx;
    sc_atomic_sub_relaxed(&p->count, 1u);
    pool_unlock(p);
}

void *sc_pool_get(sc_pool *p, sc_handle h)
{
    if (h == SC_HANDLE_NULL) return NULL;
    uint32_t idx = SC_HANDLE_INDEX(h);
    if (idx >= p->capacity || !p->live[idx] || p->gen[idx] != SC_HANDLE_GEN(h)) return NULL;
    return p->data + (size_t)idx * p->elem_size;
}

uint32_t sc_pool_count(const sc_pool *p) { return sc_atomic_load_relaxed(&((sc_pool *)p)->count); }
