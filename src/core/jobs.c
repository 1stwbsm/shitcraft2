/*
 * jobs.c — Work-stealing job system (sc_jobs.h): per-thread Chase–Lev deques per priority,
 *          atomic completion counters, help-while-waiting, parallel_for, a main-thread post
 *          queue and one dedicated blocking-IO thread.
 *
 * Owner: engine-core (src/core/).
 *
 * Design
 *   - Threads: context 0 = the thread that called sc_jobs_init (main), 1..N = workers.
 *     Any other thread is "foreign" (index -1): it submits through a locked injection queue
 *     and may help while waiting by popping that queue and stealing.
 *   - Deques: Chase–Lev with fixed capacity, implemented after Lê, Pop, Cohen, Zappa Nardelli,
 *     "Correct and Efficient Work-Stealing for Weak Memory Models" (PPoPP 2013), Fig. 1.
 *     Elements are job pointers (atomics), so a thief never reads a half-written element.
 *     Capacity is fixed (no growth => no buffer reclamation problem); a push to a full deque
 *     runs the job inline (counted in stats.inline_overflow).
 *   - Job records live in a per-thread ring of slots owned by the submitting thread. A slot is
 *     reusable once its `busy` flag is cleared (release) by whichever thread executed it; the
 *     owner checks it with acquire. No cross-thread free lists => no ABA, no locks, no malloc.
 *   - Counters: fetch_add (relaxed; published to executors by the deque push) on submit,
 *     fetch_sub (release) after each job; waiters load with acquire, so a waiter that sees 0
 *     also sees every write the jobs made.
 *   - Sleeping: idle workers spin briefly, then sleep on `g_sleep_cond`. Submitters execute a
 *     seq_cst fence after publishing work and signal only when `g_sleepers > 0`; sleepers bump
 *     `g_sleepers` then fence then re-check for work (Dekker handshake: one side always sees
 *     the other). Sleeps also time out after 2 ms as a safety net.
 *
 * Thread-safety: every public function may be called from any thread, except init/shutdown/
 *   drain_main (main thread). Locks (all leaf locks, never nested, never held while a job runs):
 *   `g_inject_lock` (injection queue), `g_sleep_lock` (sleep/wake), `g_main_lock` (main post
 *   queue), `g_io_lock` (IO queue).
 * Rule: jobs must not block on locks held by a thread that waits on them (see sc_jobs.h).
 */
#include "core_private.h"
#include "atomic.h"
#include "sc/sc_jobs.h"
#include "sc/sc_platform.h"
#include "platform/platform_private.h"

#include <stdio.h>
#include <string.h>

#define JOB_DEQUE_CAP   4096u            /* per priority per thread; power of two */
#define JOB_SLOT_COUNT  16384u           /* per thread; power of two, >= 3 * deque cap */
#define JOB_MAX_THREADS 64u
#define JOB_SPIN_TRIES  64
#define JOB_YIELD_TRIES 256

SC_STATIC_ASSERT((JOB_DEQUE_CAP & (JOB_DEQUE_CAP - 1)) == 0, "deque cap must be pow2");
SC_STATIC_ASSERT((JOB_SLOT_COUNT & (JOB_SLOT_COUNT - 1)) == 0, "slot count must be pow2");

/* seq_cst fence. GCC's ThreadSanitizer does not model atomic_thread_fence (and -Wtsan warns
 * about it), so TSan builds use a seq_cst RMW on one shared location instead: every thread
 * that would fence performs an RMW on the same variable, which totally orders them — at least
 * as strong as the fence for the Dekker-style patterns below. */
#if defined(SC_TSAN)
static SC_ATOMIC(uint32_t) g_fence_dummy;
#  define JOB_FENCE_SEQ_CST() ((void)atomic_fetch_add_explicit(&g_fence_dummy, 0u, memory_order_seq_cst))
#else
#  define JOB_FENCE_SEQ_CST() atomic_thread_fence(memory_order_seq_cst)
#endif

struct sc_job_counter {
    SC_ATOMIC(int64_t) value;
};

/* Alignment via C11 _Alignas on the first member (portable: MSVC rejects a postfix
 * __declspec(align) after the closing brace). Pads each job to its own cache line. */
typedef struct job {
    _Alignas(64) sc_job_fn fn;
    void               *data;
    sc_job_counter     *counter;
    const char         *name;
    SC_ATOMIC(uint32_t) busy;    /* 1 from allocation until execution finished */
} job;

typedef struct deque {
    _Alignas(64) SC_ATOMIC(int64_t) top;      /* thieves CAS this */
    _Alignas(64) SC_ATOMIC(int64_t) bottom;   /* owner only writes this */
    _Alignas(64) SC_ATOMIC(job *)   buf[JOB_DEQUE_CAP];
} deque;

typedef struct thread_ctx {
    deque               dq[SC_JOB_PRIORITY_COUNT];
    job                *slots;           /* JOB_SLOT_COUNT, owner allocates */
    uint32_t            slot_head;       /* owner only */
    uint32_t            rng;             /* owner only (victim selection) */
    sc_thread          *thread;
    /* statistics: relaxed, nothing is published through them */
    SC_ATOMIC(uint64_t) executed, stolen, inline_overflow, sleeps;
} thread_ctx;

typedef struct inject_item { sc_job_desc desc; sc_job_counter *counter; } inject_item;
typedef struct inject_queue { inject_item *items; uint32_t head, count, cap; } inject_queue;
typedef struct closure { sc_job_fn fn; void *data; } closure;

static thread_ctx        *g_ctx[JOB_MAX_THREADS];
static uint32_t           g_thread_slots;              /* 1 + workers; set before threads start */
static SC_ATOMIC(bool)    g_running;
static SC_ATOMIC(bool)    g_stop;

static sc_mutex          *g_inject_lock;
static inject_queue       g_inject[SC_JOB_PRIORITY_COUNT];
static SC_ATOMIC(uint32_t) g_inject_count;             /* hint; authoritative under lock */

static sc_mutex          *g_sleep_lock;
static sc_cond           *g_sleep_cond;
static SC_ATOMIC(uint32_t) g_sleepers;

static sc_mutex          *g_main_lock;
static closure           *g_main_q;
static uint32_t           g_main_count, g_main_cap;

static sc_mutex          *g_io_lock;
static sc_cond           *g_io_cond;
static closure           *g_io_q;
static uint32_t           g_io_head, g_io_count, g_io_cap;
static bool               g_io_stop;                  /* guarded by g_io_lock */
static sc_thread         *g_io_thread;

static SC_THREAD_LOCAL int32_t  t_index = -1;
static SC_THREAD_LOCAL bool     t_index_set;
static SC_THREAD_LOCAL uint32_t t_foreign_rng = 0x9E3779B9u;

/* ================================================================ Chase–Lev deque ===== */

/* Owner only. Returns false when full. */
static bool dq_push(deque *d, job *j)
{
    /* relaxed: only the owner writes bottom. */
    int64_t b = atomic_load_explicit(&d->bottom, memory_order_relaxed);
    /* acquire: pairs with thieves' CAS on top so slot reuse below happens after their read. */
    int64_t t = atomic_load_explicit(&d->top, memory_order_acquire);
    if (b - t >= (int64_t)JOB_DEQUE_CAP) return false;
    /* release (paper: relaxed + release fence before the bottom store): makes the job record's
     * fields visible to a thief that acquire-loads this element; TSan-visible. */
    atomic_store_explicit(&d->buf[b & (JOB_DEQUE_CAP - 1)], j, memory_order_release);
    /* release: publishes the element (and job fields) to thieves that acquire-load bottom. */
    atomic_store_explicit(&d->bottom, b + 1, memory_order_release);
    return true;
}

/* Owner only (LIFO end). */
static job *dq_take(deque *d)
{
    int64_t b = atomic_load_explicit(&d->bottom, memory_order_relaxed) - 1;
    /* relaxed store + seq_cst fence: the paper's protocol; the fence orders this store
     * before the load of top against thieves' fence between their top and bottom loads. */
    atomic_store_explicit(&d->bottom, b, memory_order_relaxed);
    JOB_FENCE_SEQ_CST();
    int64_t t = atomic_load_explicit(&d->top, memory_order_relaxed);
    job *x = NULL;
    if (t <= b) {
        /* acquire: harmless for the owner (it wrote the element) but keeps TSan precise. */
        x = atomic_load_explicit(&d->buf[b & (JOB_DEQUE_CAP - 1)], memory_order_acquire);
        if (t == b) {
            /* Last element: race thieves for it. seq_cst per the paper; relaxed on failure. */
            if (!atomic_compare_exchange_strong_explicit(&d->top, &t, t + 1,
                                                         memory_order_seq_cst, memory_order_relaxed))
                x = NULL;
            atomic_store_explicit(&d->bottom, b + 1, memory_order_relaxed);
        }
    } else {
        atomic_store_explicit(&d->bottom, b + 1, memory_order_relaxed);   /* empty: restore */
    }
    return x;
}

/* Any thread (FIFO end). *contended is set when a CAS race was lost (deque non-empty). */
static job *dq_steal(deque *d, bool *contended)
{
    /* acquire: see paper; pairs with the CAS release sequence on top. */
    int64_t t = atomic_load_explicit(&d->top, memory_order_acquire);
    JOB_FENCE_SEQ_CST();
    /* acquire: pairs with the release store of bottom in dq_push (element is published). */
    int64_t b = atomic_load_explicit(&d->bottom, memory_order_acquire);
    if (t >= b) return NULL;
    /* acquire: pairs with the release element store in dq_push => job fields visible. */
    job *x = atomic_load_explicit(&d->buf[t & (JOB_DEQUE_CAP - 1)], memory_order_acquire);
    if (!atomic_compare_exchange_strong_explicit(&d->top, &t, t + 1,
                                                 memory_order_seq_cst, memory_order_relaxed)) {
        *contended = true;
        return NULL;
    }
    return x;
}

static bool dq_maybe_nonempty(deque *d)
{
    /* relaxed: a hint used only after a seq_cst fence by the sleep path (see header). */
    return atomic_load_explicit(&d->bottom, memory_order_relaxed) >
           atomic_load_explicit(&d->top, memory_order_relaxed);
}

/* ================================================================ execution =========== */

static inline void counter_done(sc_job_counter *c, int64_t n)
{
    /* release: the job's writes happen-before a waiter's acquire load observing 0. */
    if (c) atomic_fetch_sub_explicit(&c->value, n, memory_order_release);
}

static void run_job(thread_ctx *self, job *j)
{
    sc_job_fn fn = j->fn;
    void *data = j->data;
    sc_job_counter *c = j->counter;
    fn(data);
    /* release: our reads of the slot are done before the owner (acquire) reuses it. */
    atomic_store_explicit(&j->busy, 0u, memory_order_release);
    counter_done(c, 1);
    if (self) atomic_fetch_add_explicit(&self->executed, 1u, memory_order_relaxed);
}

static bool inject_pop(sc_job_priority p, inject_item *out)
{
    /* relaxed hint: a stale 0 only delays pickup; submitters also wake sleepers. */
    if (atomic_load_explicit(&g_inject_count, memory_order_relaxed) == 0) return false;
    bool got = false;
    sc_mutex_lock(g_inject_lock);
    inject_queue *q = &g_inject[p];
    if (q->count) {
        *out = q->items[q->head];
        q->head = (q->head + 1) % q->cap;
        q->count--;
        atomic_fetch_sub_explicit(&g_inject_count, 1u, memory_order_relaxed);
        got = true;
    }
    sc_mutex_unlock(g_inject_lock);
    return got;
}

static uint32_t xorshift32(uint32_t *s)
{
    uint32_t x = *s;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    return *s = x;
}

/* Runs at most one job. self_idx may be -1 (foreign thread). */
static bool try_run_one(int32_t self_idx)
{
    thread_ctx *self = self_idx >= 0 ? g_ctx[self_idx] : NULL;
    uint32_t n = g_thread_slots;
    for (int p = 0; p < SC_JOB_PRIORITY_COUNT; ++p) {
        if (self) {
            job *j = dq_take(&self->dq[p]);
            if (j) { run_job(self, j); return true; }
        }
        inject_item it;
        if (inject_pop((sc_job_priority)p, &it)) {
            it.desc.fn(it.desc.data);
            counter_done(it.counter, 1);
            if (self) atomic_fetch_add_explicit(&self->executed, 1u, memory_order_relaxed);
            return true;
        }
        uint32_t r = xorshift32(self ? &self->rng : &t_foreign_rng);
        for (int attempt = 0; attempt < 2; ++attempt) {
            bool contended = false;
            for (uint32_t k = 0; k < n; ++k) {
                uint32_t v = (r + k) % n;
                if ((int32_t)v == self_idx) continue;
                job *j = dq_steal(&g_ctx[v]->dq[p], &contended);
                if (j) {
                    if (self) atomic_fetch_add_explicit(&self->stolen, 1u, memory_order_relaxed);
                    run_job(self, j);
                    return true;
                }
            }
            if (!contended) break;   /* everything empty at this priority */
        }
    }
    return false;
}

static bool work_maybe_available(void)
{
    if (atomic_load_explicit(&g_inject_count, memory_order_relaxed)) return true;
    for (uint32_t i = 0; i < g_thread_slots; ++i)
        for (int p = 0; p < SC_JOB_PRIORITY_COUNT; ++p)
            if (dq_maybe_nonempty(&g_ctx[i]->dq[p])) return true;
    return false;
}

static void wake_workers(uint32_t n)
{
    /* Dekker handshake with the sleep path: our deque/inject publication is ordered before
     * the sleeper-count load (see header). */
    JOB_FENCE_SEQ_CST();
    if (atomic_load_explicit(&g_sleepers, memory_order_relaxed) == 0) return;
    sc_mutex_lock(g_sleep_lock);
    if (n > 1) sc_cond_broadcast(g_sleep_cond);
    else sc_cond_signal(g_sleep_cond);
    sc_mutex_unlock(g_sleep_lock);
}

static int worker_main(void *user)
{
    int32_t idx = (int32_t)(intptr_t)user;
    t_index = idx;
    t_index_set = true;
    thread_ctx *self = g_ctx[idx];
    char name[24];
    snprintf(name, sizeof(name), "worker%d", (int)idx);
    sc_prof_thread_begin(name);
    sc_frame_arena_thread_sync();
    int idle = 0;
    for (;;) {
        sc_frame_arena_thread_sync();
        if (try_run_one(idx)) { idle = 0; continue; }
        /* acquire: pairs with the release store in shutdown (everything before stop visible). */
        if (atomic_load_explicit(&g_stop, memory_order_acquire)) break;
        if (++idle < JOB_SPIN_TRIES) { sc_cpu_pause(); continue; }
        if (idle < JOB_YIELD_TRIES) { sc_thread_yield(); continue; }
        sc_mutex_lock(g_sleep_lock);
        atomic_fetch_add_explicit(&g_sleepers, 1u, memory_order_relaxed);
        JOB_FENCE_SEQ_CST();   /* Dekker: sleeper count before the work re-check */
        if (!atomic_load_explicit(&g_stop, memory_order_acquire) && !work_maybe_available()) {
            atomic_fetch_add_explicit(&self->sleeps, 1u, memory_order_relaxed);
            sc_cond_wait_timeout(g_sleep_cond, g_sleep_lock, 2);
        }
        atomic_fetch_sub_explicit(&g_sleepers, 1u, memory_order_relaxed);
        sc_mutex_unlock(g_sleep_lock);
        idle = 0;
    }
    sc_frame_arena_thread_release();
    return 0;
}

/* ================================================================ IO thread =========== */

static int io_main(void *user)
{
    (void)user;
    sc_prof_thread_begin("io");
    for (;;) {
        sc_mutex_lock(g_io_lock);
        while (g_io_count == 0 && !g_io_stop) sc_cond_wait(g_io_cond, g_io_lock);
        if (g_io_count == 0 && g_io_stop) { sc_mutex_unlock(g_io_lock); break; }
        closure c = g_io_q[g_io_head];
        g_io_head = (g_io_head + 1) % g_io_cap;
        g_io_count--;
        sc_mutex_unlock(g_io_lock);
        sc_frame_arena_thread_sync();
        c.fn(c.data);
    }
    sc_frame_arena_thread_release();
    return 0;
}

/* Ring push with growth; caller holds the queue's lock. */
static bool ring_push(void **items, uint32_t elem, uint32_t *head, uint32_t *count, uint32_t *cap,
                      const void *value)
{
    if (*count == *cap) {
        uint32_t ncap = *cap ? *cap * 2 : 64;
        uint8_t *n = (uint8_t *)SC_ALLOC((size_t)elem * ncap, SC_MEM_CORE);
        if (!n) return false;
        for (uint32_t i = 0; i < *count; ++i)
            memcpy(n + (size_t)i * elem, (uint8_t *)*items + (size_t)((*head + i) % *cap) * elem, elem);
        SC_FREE(*items);
        *items = n;
        *head = 0;
        *cap = ncap;
    }
    memcpy((uint8_t *)*items + (size_t)((*head + *count) % *cap) * elem, value, elem);
    (*count)++;
    return true;
}

void sc_io_submit(sc_job_fn fn, void *data)
{
    if (!fn) return;
    if (!atomic_load_explicit(&g_running, memory_order_acquire)) { fn(data); return; }
    closure c = { fn, data };
    sc_mutex_lock(g_io_lock);
    bool ok = ring_push((void **)&g_io_q, sizeof(closure), &g_io_head, &g_io_count, &g_io_cap, &c);
    sc_cond_signal(g_io_cond);
    sc_mutex_unlock(g_io_lock);
    if (!ok) { sc_log(SC_LOG_ERROR, "jobs", "IO queue OOM; running inline"); fn(data); }
}

/* ================================================================ public API ========== */

int32_t sc_jobs_thread_index(void)
{
    if (t_index_set) return t_index;
    return sc_core_is_main_thread() ? 0 : -1;
}

uint32_t sc_jobs_worker_count(void) { return g_thread_slots ? g_thread_slots - 1 : 0; }
uint32_t sc_jobs_thread_slots(void) { return g_thread_slots ? g_thread_slots : 1; }
bool     sc_jobs_running(void)      { return atomic_load_explicit(&g_running, memory_order_acquire); }

bool sc_jobs_init(uint32_t worker_count)
{
    SC_ASSERT(sc_core_is_main_thread());
    if (atomic_load_explicit(&g_running, memory_order_relaxed)) return true;
    if (worker_count == 0) {
        uint32_t cores = sc_cpu_count();
        worker_count = cores > 1 ? cores - 1 : 1;
        if (worker_count < 2) worker_count = 2;
    }
    if (worker_count > JOB_MAX_THREADS - 1) worker_count = JOB_MAX_THREADS - 1;

    g_inject_lock = sc_mutex_create();
    g_sleep_lock = sc_mutex_create();
    g_sleep_cond = sc_cond_create();
    g_main_lock = sc_mutex_create();
    g_io_lock = sc_mutex_create();
    g_io_cond = sc_cond_create();
    if (!g_inject_lock || !g_sleep_lock || !g_sleep_cond || !g_main_lock || !g_io_lock || !g_io_cond) {
        sc_log(SC_LOG_ERROR, "jobs", "failed to create sync primitives");
        return false;
    }
    g_thread_slots = worker_count + 1;
    for (uint32_t i = 0; i < g_thread_slots; ++i) {
        thread_ctx *c = (thread_ctx *)SC_ALLOC_ALIGNED(sizeof(thread_ctx), 64, SC_MEM_CORE);
        job *slots = (job *)SC_ALLOC_ALIGNED(sizeof(job) * JOB_SLOT_COUNT, 64, SC_MEM_CORE);
        if (!c || !slots) { SC_FREE(c); SC_FREE(slots); return false; }
        memset(c, 0, sizeof(*c));
        memset(slots, 0, sizeof(job) * JOB_SLOT_COUNT);
        c->slots = slots;
        c->rng = 0x2545F491u * (i + 1u);
        g_ctx[i] = c;
    }
    atomic_store_explicit(&g_stop, false, memory_order_relaxed);
    t_index = 0;
    t_index_set = true;
    g_io_stop = false;
    /* release: all contexts initialised before workers/foreign threads observe running. */
    atomic_store_explicit(&g_running, true, memory_order_release);
    for (uint32_t i = 1; i < g_thread_slots; ++i) {
        char name[24];   /* OS truncates thread names to 15 chars */
        snprintf(name, sizeof(name), "sc-worker%u", i);
        g_ctx[i]->thread = sc_thread_create(worker_main, (void *)(intptr_t)i, name);
        if (!g_ctx[i]->thread) {
            sc_log(SC_LOG_ERROR, "jobs", "failed to start worker %u", i);
            return false;
        }
    }
    g_io_thread = sc_thread_create(io_main, NULL, "sc-io");
    sc_log(SC_LOG_INFO, "jobs", "job system: %u workers + main + IO thread", worker_count);
    return true;
}

void sc_jobs_shutdown(void)
{
    SC_ASSERT(sc_core_is_main_thread());
    if (!atomic_load_explicit(&g_running, memory_order_relaxed)) return;
    /* Drain: main helps until no work is visible, then workers finish what they hold. */
    while (try_run_one(0)) { }
    /* release: everything main did is visible to workers that acquire g_stop. */
    atomic_store_explicit(&g_stop, true, memory_order_release);
    sc_mutex_lock(g_sleep_lock);
    sc_cond_broadcast(g_sleep_cond);
    sc_mutex_unlock(g_sleep_lock);
    for (uint32_t i = 1; i < g_thread_slots; ++i) sc_thread_join(g_ctx[i]->thread);
    while (try_run_one(0)) { }   /* anything submitted by the last jobs */

    sc_mutex_lock(g_io_lock);
    g_io_stop = true;
    sc_cond_signal(g_io_cond);
    sc_mutex_unlock(g_io_lock);
    if (g_io_thread) sc_thread_join(g_io_thread);   /* IO thread drains its queue first */
    g_io_thread = NULL;

    sc_jobs_drain_main(0);
    atomic_store_explicit(&g_running, false, memory_order_release);

    sc_jobs_stats st;
    sc_jobs_get_stats(&st);
    sc_log(SC_LOG_INFO, "jobs", "shutdown: %llu jobs executed (%llu stolen, %llu inline overflow, %llu sleeps)",
           (unsigned long long)st.executed, (unsigned long long)st.stolen,
           (unsigned long long)st.inline_overflow, (unsigned long long)st.sleeps);

    for (uint32_t i = 0; i < g_thread_slots; ++i) {
        SC_FREE(g_ctx[i]->slots);
        SC_FREE(g_ctx[i]);
        g_ctx[i] = NULL;
    }
    g_thread_slots = 0;
    for (int p = 0; p < SC_JOB_PRIORITY_COUNT; ++p) {
        SC_FREE(g_inject[p].items);
        memset(&g_inject[p], 0, sizeof(g_inject[p]));
    }
    atomic_store_explicit(&g_inject_count, 0u, memory_order_relaxed);
    SC_FREE(g_main_q); g_main_q = NULL; g_main_count = g_main_cap = 0;
    SC_FREE(g_io_q); g_io_q = NULL; g_io_head = g_io_count = g_io_cap = 0;
    sc_mutex_destroy(g_inject_lock); g_inject_lock = NULL;
    sc_cond_destroy(g_sleep_cond); g_sleep_cond = NULL;
    sc_mutex_destroy(g_sleep_lock); g_sleep_lock = NULL;
    sc_mutex_destroy(g_main_lock); g_main_lock = NULL;
    sc_cond_destroy(g_io_cond); g_io_cond = NULL;
    sc_mutex_destroy(g_io_lock); g_io_lock = NULL;
    t_index_set = false;
    t_index = -1;
}

void sc_jobs_get_stats(sc_jobs_stats *out)
{
    memset(out, 0, sizeof(*out));
    for (uint32_t i = 0; i < g_thread_slots; ++i) {
        out->executed += atomic_load_explicit(&g_ctx[i]->executed, memory_order_relaxed);
        out->stolen += atomic_load_explicit(&g_ctx[i]->stolen, memory_order_relaxed);
        out->inline_overflow += atomic_load_explicit(&g_ctx[i]->inline_overflow, memory_order_relaxed);
        out->sleeps += atomic_load_explicit(&g_ctx[i]->sleeps, memory_order_relaxed);
    }
}

sc_job_counter *sc_job_counter_create(void)
{
    sc_job_counter *c = SC_NEW(sc_job_counter, SC_MEM_CORE);
    if (c) atomic_init(&c->value, 0);
    return c;
}

void sc_job_counter_destroy(sc_job_counter *c)
{
    if (!c) return;
    SC_ASSERT(atomic_load_explicit(&c->value, memory_order_acquire) == 0);
    SC_FREE(c);
}

bool sc_job_counter_done(const sc_job_counter *c)
{
    /* acquire: a caller that sees "done" also sees the jobs' results. */
    return !c || atomic_load_explicit(&((sc_job_counter *)c)->value, memory_order_acquire) == 0;
}

/* Owner only: finds a free slot in the calling thread's ring, helping while all are busy. */
static job *alloc_slot(int32_t self_idx)
{
    thread_ctx *self = g_ctx[self_idx];
    for (;;) {
        for (int k = 0; k < 64; ++k) {
            job *j = &self->slots[self->slot_head & (JOB_SLOT_COUNT - 1)];
            self->slot_head++;
            /* acquire: pairs with the executor's release clear; its reads are complete. */
            if (atomic_load_explicit(&j->busy, memory_order_acquire) == 0) {
                /* relaxed: only this owner thread reads busy before the job is published. */
                atomic_store_explicit(&j->busy, 1u, memory_order_relaxed);
                return j;
            }
        }
        if (!try_run_one(self_idx)) sc_cpu_pause();
    }
}

void sc_jobs_submit(const sc_job_desc *jobs, uint32_t n, sc_job_counter *counter)
{
    if (!jobs || n == 0) return;
    if (!atomic_load_explicit(&g_running, memory_order_acquire)) {
        /* Not initialised (tools, early init): run synchronously, same observable result. */
        for (uint32_t i = 0; i < n; ++i) if (jobs[i].fn) jobs[i].fn(jobs[i].data);
        return;
    }
    /* relaxed: the increment is published to executors by the deque/inject publication
     * that follows (release), and it precedes their decrements in happens-before. */
    if (counter) atomic_fetch_add_explicit(&counter->value, (int64_t)n, memory_order_relaxed);

    int32_t self_idx = sc_jobs_thread_index();
    if (self_idx >= 0 && (uint32_t)self_idx < g_thread_slots) {
        thread_ctx *self = g_ctx[self_idx];
        for (uint32_t i = 0; i < n; ++i) {
            const sc_job_desc *d = &jobs[i];
            int p = (unsigned)d->priority < SC_JOB_PRIORITY_COUNT ? (int)d->priority : SC_JOB_NORMAL;
            job *j = alloc_slot(self_idx);
            j->fn = d->fn;
            j->data = d->data;
            j->counter = counter;
            j->name = d->name;
            if (!dq_push(&self->dq[p], j)) {
                atomic_fetch_add_explicit(&self->inline_overflow, 1u, memory_order_relaxed);
                run_job(self, j);
            }
            /* Wake early in long batches so workers start stealing while we keep pushing. */
            if (i == 0 || (i & 255u) == 255u) wake_workers(n - i);
        }
        /* Final wake: workers that went back to sleep during a long batch must see the tail
         * (cheap when nobody sleeps: wake_workers checks the sleeper count first). */
        if (n > 1) wake_workers(n < g_thread_slots ? n : g_thread_slots);
        return;
    }
    /* Foreign thread: locked injection queue. */
    sc_mutex_lock(g_inject_lock);
    for (uint32_t i = 0; i < n; ++i) {
        inject_item it = { jobs[i], counter };
        int p = (unsigned)it.desc.priority < SC_JOB_PRIORITY_COUNT ? (int)it.desc.priority : SC_JOB_NORMAL;
        inject_queue *q = &g_inject[p];
        if (!ring_push((void **)&q->items, sizeof(inject_item), &q->head, &q->count, &q->cap, &it)) {
            sc_mutex_unlock(g_inject_lock);
            it.desc.fn(it.desc.data);   /* OOM fallback: inline */
            counter_done(counter, 1);
            sc_mutex_lock(g_inject_lock);
            continue;
        }
        atomic_fetch_add_explicit(&g_inject_count, 1u, memory_order_relaxed);
    }
    sc_mutex_unlock(g_inject_lock);
    wake_workers(n);
}

void sc_jobs_wait(sc_job_counter *counter)
{
    if (!counter) return;
    int32_t self_idx = sc_jobs_thread_index();
    if (self_idx >= (int32_t)g_thread_slots) self_idx = -1;
    int idle = 0;
    /* acquire: see sc_job_counter_done. */
    while (atomic_load_explicit(&counter->value, memory_order_acquire) != 0) {
        if (atomic_load_explicit(&g_running, memory_order_acquire) && try_run_one(self_idx)) {
            idle = 0;
            continue;
        }
        if (++idle < JOB_SPIN_TRIES) sc_cpu_pause();
        else sc_thread_yield();
    }
}

/* ---------------------------------------------------------------- parallel_for ------- */
typedef struct pf_range {
    sc_parallel_for_fn fn;
    void              *user;
    uint32_t           begin, end;
} pf_range;

static void pf_job(void *data)
{
    pf_range *r = (pf_range *)data;
    r->fn(r->begin, r->end, r->user);
}

void sc_jobs_parallel_for(uint32_t count, uint32_t batch, sc_parallel_for_fn fn, void *user,
                          sc_job_priority priority)
{
    if (!fn || count == 0) return;
    if (batch == 0) {
        uint32_t threads = sc_jobs_thread_slots();
        batch = count / (threads * 4u);
        if (batch == 0) batch = 1;
    }
    uint32_t njobs = (count + batch - 1) / batch;
    if (njobs == 1 || !atomic_load_explicit(&g_running, memory_order_acquire)) {
        fn(0, count, user);
        return;
    }
    enum { STACK_JOBS = 64 };
    pf_range ranges_local[STACK_JOBS];
    sc_job_desc descs_local[STACK_JOBS];
    pf_range *ranges = ranges_local;
    sc_job_desc *descs = descs_local;
    if (njobs > STACK_JOBS) {
        ranges = SC_NEW_ARRAY(pf_range, njobs, SC_MEM_CORE);
        descs = SC_NEW_ARRAY(sc_job_desc, njobs, SC_MEM_CORE);
        if (!ranges || !descs) {
            SC_FREE(ranges); SC_FREE(descs);
            fn(0, count, user);
            return;
        }
    }
    /* The calling thread runs range 0 itself; the rest go to the pool. */
    for (uint32_t i = 0; i < njobs; ++i) {
        uint32_t b = i * batch;
        uint32_t e = (count - b) < batch ? count : b + batch;
        ranges[i] = (pf_range){ fn, user, b, e };
        descs[i] = (sc_job_desc){ pf_job, &ranges[i], priority, "parallel_for" };
    }
    sc_job_counter counter;
    atomic_init(&counter.value, 0);
    sc_jobs_submit(descs + 1, njobs - 1, &counter);
    pf_job(&ranges[0]);
    sc_jobs_wait(&counter);
    if (ranges != ranges_local) { SC_FREE(ranges); SC_FREE(descs); }
}

/* ---------------------------------------------------------------- main post queue ---- */
void sc_jobs_post_main(sc_job_fn fn, void *data)
{
    if (!fn) return;
    if (!g_main_lock) {
        if (sc_core_is_main_thread()) fn(data);
        else sc_log(SC_LOG_ERROR, "jobs", "post_main before init from a non-main thread; dropped");
        return;
    }
    closure c = { fn, data };
    uint32_t head = 0;
    sc_mutex_lock(g_main_lock);
    bool ok = ring_push((void **)&g_main_q, sizeof(closure), &head, &g_main_count, &g_main_cap, &c);
    sc_mutex_unlock(g_main_lock);
    if (!ok) sc_log(SC_LOG_ERROR, "jobs", "main post queue OOM; closure dropped");
}

void sc_jobs_drain_main(uint32_t max_items)
{
    SC_ASSERT(sc_core_is_main_thread());
    if (!g_main_lock) return;
    uint32_t done = 0;
    while (max_items == 0 || done < max_items) {
        enum { BATCH = 64 };
        closure local[BATCH];
        uint32_t want = BATCH;
        if (max_items && max_items - done < want) want = max_items - done;
        sc_mutex_lock(g_main_lock);
        uint32_t n = g_main_count < want ? g_main_count : want;
        if (n == 0) { sc_mutex_unlock(g_main_lock); break; }   /* queue may be NULL */
        memcpy(local, g_main_q, sizeof(closure) * n);
        memmove(g_main_q, g_main_q + n, sizeof(closure) * (g_main_count - n));
        g_main_count -= n;
        sc_mutex_unlock(g_main_lock);
        for (uint32_t i = 0; i < n; ++i) local[i].fn(local[i].data);   /* FIFO */
        done += n;
    }
}
