/*
 * events.c — Event bus (sc_events.h): per-thread append buffers, deterministic merge order,
 *            priority-ordered subscribers, multi-pass dispatch in SC_PHASE_EVENTS.
 *
 * Owner: engine-core (src/core/).
 *
 * Design
 *   - One append buffer per job-system thread slot (0 = main, 1..N = workers) plus one shared
 *     buffer for foreign threads (IO, audio, tests). Events are copied in as raw bytes (each
 *     record padded to 8 bytes), stamped with the emitting sim tick.
 *   - Each buffer has its own spinlock. It is uncontended in steady state (only its owner
 *     appends); dispatch takes it just long enough to swap the buffer with an empty spare, so
 *     async jobs may keep emitting while main dispatches.
 *   - Dispatch order (deterministic for a given job schedule): main buffer, then worker
 *     buffers by index, then the foreign buffer; inside a buffer, emit order. `h.seq` is
 *     assigned in that order. Events emitted by callbacks are handled in a further pass in the
 *     same dispatch (max 4 passes); anything left after that stays queued for the next tick
 *     and a warning is logged.
 *   - Subscribers: per-type arrays sorted by (priority asc, subscription order). Unsubscribe
 *     during dispatch only marks the entry; arrays are compacted after dispatch.
 *
 * Thread-safety: sc_event_emit any thread. Everything else main thread only.
 * Shutdown rule: every producer must have stopped emitting before sc_events_shutdown —
 *   job-system threads are joined by sc_jobs_shutdown (called first), and foreign threads
 *   (audio, tools, tests) must be joined/stopped by their owners before that. An emit racing
 *   shutdown is a use-after-free; emits after shutdown are dropped (not initialised).
 * Locks: per-buffer `lock` (leaf spinlocks, never nested). `g_foreign_lock` is the same kind,
 *   embedded in the foreign buffer.
 */
#include "core_private.h"
#include "atomic.h"
#include "sc/sc_events.h"
#include "sc/sc_jobs.h"

#include <string.h>

#define EVT_MAX_PASSES   4
#define EVT_ALIGN        8u
#define EVT_MAX_BUFFERS  65u   /* 64 job threads + foreign */

typedef struct evt_buffer {
    atomic_flag lock;
    uint8_t    *data;
    uint32_t    size, cap;
    uint32_t    count;
    uint8_t     pad[SC_CACHE_LINE - 32];
} evt_buffer;

typedef struct evt_sub {
    sc_event_fn fn;
    void       *user;
    int32_t     priority;
    uint32_t    id;
    bool        active;
} evt_sub;

typedef struct evt_sub_list { evt_sub *subs; uint32_t count, cap; } evt_sub_list;

static evt_buffer   g_bufs[EVT_MAX_BUFFERS];
static uint32_t     g_buf_count;                /* thread slots + 1 (foreign is last) */
static evt_sub_list g_subs[SC_EVT_TYPE_MAX];
static uint32_t     g_next_sub_id = 1;
static uint32_t     g_seq;
static bool         g_dispatching;
static bool         g_needs_compact;
static uint64_t     g_dispatched_total;
static SC_ATOMIC(bool) g_running;
/* Scratch for one dispatch pass (main only): swapped-out buffer contents. */
static uint8_t     *g_scratch[EVT_MAX_BUFFERS];
static uint32_t     g_scratch_cap[EVT_MAX_BUFFERS];

static void buf_lock(evt_buffer *b)
{
    /* acquire: pairs with buf_unlock's release; buffer bytes written by the previous holder
     * are visible to the next. */
    while (atomic_flag_test_and_set_explicit(&b->lock, memory_order_acquire)) sc_cpu_pause();
}
static void buf_unlock(evt_buffer *b) { atomic_flag_clear_explicit(&b->lock, memory_order_release); }

bool sc_events__running(void) { return atomic_load_explicit(&g_running, memory_order_acquire); }
uint64_t sc_events_dispatched_total(void) { return g_dispatched_total; }

bool sc_events_init(void)
{
    SC_ASSERT(sc_core_is_main_thread());
    if (sc_events__running()) return true;
    uint32_t slots = sc_jobs_thread_slots();
    if (slots > EVT_MAX_BUFFERS - 1) slots = EVT_MAX_BUFFERS - 1;
    g_buf_count = slots + 1;
    for (uint32_t i = 0; i < EVT_MAX_BUFFERS; ++i) {
        memset(&g_bufs[i], 0, sizeof(g_bufs[i]));
        atomic_flag_clear(&g_bufs[i].lock);
    }
    g_seq = 0;
    g_dispatched_total = 0;
    /* release: buffers initialised before any thread sees running == true. */
    atomic_store_explicit(&g_running, true, memory_order_release);
    return true;
}

void sc_events_shutdown(void)
{
    SC_ASSERT(sc_core_is_main_thread());
    if (!sc_events__running()) return;
    atomic_store_explicit(&g_running, false, memory_order_release);
    uint32_t dropped = 0;
    for (uint32_t i = 0; i < EVT_MAX_BUFFERS; ++i) {
        dropped += g_bufs[i].count;
        SC_FREE(g_bufs[i].data);
        memset(&g_bufs[i], 0, sizeof(g_bufs[i]));
        SC_FREE(g_scratch[i]);
        g_scratch[i] = NULL;
        g_scratch_cap[i] = 0;
    }
    for (uint32_t t = 0; t < SC_EVT_TYPE_MAX; ++t) {
        SC_FREE(g_subs[t].subs);
        memset(&g_subs[t], 0, sizeof(g_subs[t]));
    }
    if (dropped) sc_log(SC_LOG_DEBUG, "events", "shutdown dropped %u undispatched events", dropped);
    g_buf_count = 0;
    g_next_sub_id = 1;
}

static bool validate(const sc_event_header *evt)
{
    if (!evt) return false;
    if (evt->type == SC_EVT_NONE || evt->type >= SC_EVT_TYPE_MAX ||
        evt->size < sizeof(sc_event_header) || evt->size > SC_EVENT_MAX_SIZE) {
        sc_log(SC_LOG_ERROR, "events", "rejected malformed event (type %u, size %u)",
               (unsigned)evt->type, (unsigned)evt->size);
        return false;
    }
    return true;
}

void sc_event_emit(const sc_event_header *evt)
{
    if (!validate(evt)) return;
    if (!sc_events__running()) {
        sc_log(SC_LOG_WARN, "events", "emit before sc_events_init (type %u) dropped", (unsigned)evt->type);
        return;
    }
    int32_t idx = sc_jobs_thread_index();
    evt_buffer *b = (idx >= 0 && (uint32_t)idx < g_buf_count - 1) ? &g_bufs[idx] : &g_bufs[g_buf_count - 1];
    uint32_t rec = ((uint32_t)evt->size + (EVT_ALIGN - 1)) & ~(EVT_ALIGN - 1);
    uint64_t tick = sc_sim_tick_index();
    buf_lock(b);
    if (b->size + rec > b->cap) {
        uint32_t ncap = b->cap ? b->cap * 2 : 4096;
        while (ncap < b->size + rec) ncap *= 2;
        uint8_t *n = (uint8_t *)SC_REALLOC(b->data, ncap, SC_MEM_CORE);
        if (!n) {
            buf_unlock(b);
            sc_log(SC_LOG_ERROR, "events", "event buffer OOM; event type %u dropped", (unsigned)evt->type);
            return;
        }
        b->data = n;
        b->cap = ncap;
    }
    sc_event_header *dst = (sc_event_header *)(b->data + b->size);
    memcpy(dst, evt, evt->size);
    dst->tick = tick;
    dst->seq = 0;
    b->size += rec;
    b->count++;
    buf_unlock(b);
}

static void compact_all(void);

static void deliver(sc_event_header *evt)
{
    evt_sub_list *l = &g_subs[evt->type];
    /* Index loop: callbacks may subscribe (realloc) — re-read the array each iteration. */
    for (uint32_t i = 0; i < l->count; ++i) {
        evt_sub s = l->subs[i];
        if (s.active) s.fn(evt, s.user);
    }
}

void sc_event_emit_now(const sc_event_header *evt)
{
    SC_ASSERT(sc_core_is_main_thread());
    if (!validate(evt)) return;
    _Alignas(16) uint8_t copy[SC_EVENT_MAX_SIZE];
    memcpy(copy, evt, evt->size);
    sc_event_header *h = (sc_event_header *)copy;
    h->tick = sc_sim_tick_index();
    h->seq = g_seq++;
    bool was = g_dispatching;
    g_dispatching = true;
    deliver(h);
    g_dispatching = was;
    if (!g_dispatching && g_needs_compact) compact_all();
}

uint32_t sc_event_subscribe(sc_event_type type, sc_event_fn fn, void *user, int32_t priority)
{
    SC_ASSERT(sc_core_is_main_thread());
    if (!fn || (unsigned)type == SC_EVT_NONE || (unsigned)type >= SC_EVT_TYPE_MAX) return 0;
    evt_sub_list *l = &g_subs[type];
    if (l->count == l->cap) {
        uint32_t ncap = l->cap ? l->cap * 2 : 8;
        evt_sub *n = (evt_sub *)SC_REALLOC(l->subs, sizeof(evt_sub) * ncap, SC_MEM_CORE);
        if (!n) return 0;
        l->subs = n;
        l->cap = ncap;
    }
    /* Stable insertion after every entry with priority <= ours (ties: subscription order).
     * During dispatch this may shift entries under an active loop; deliver() iterates by
     * index, so a subscriber added at a lower index than the cursor only means one existing
     * subscriber is visited twice in that pass. Avoid it: during dispatch append instead and
     * sort at compaction. */
    uint32_t at = l->count;
    if (!g_dispatching) {
        at = 0;
        while (at < l->count && l->subs[at].priority <= priority) at++;
        memmove(&l->subs[at + 1], &l->subs[at], sizeof(evt_sub) * (l->count - at));
    } else {
        g_needs_compact = true;
    }
    uint32_t id = g_next_sub_id++;
    l->subs[at] = (evt_sub){ fn, user, priority, id, true };
    l->count++;
    return id;
}

static void compact_all(void)
{
    for (uint32_t t = 0; t < SC_EVT_TYPE_MAX; ++t) {
        evt_sub_list *l = &g_subs[t];
        if (!l->count) continue;
        uint32_t j = 0;
        for (uint32_t i = 0; i < l->count; ++i) if (l->subs[i].active) l->subs[j++] = l->subs[i];
        l->count = j;
        /* insertion sort by (priority, id): ids are monotonic so this restores stable order */
        for (uint32_t i = 1; i < l->count; ++i) {
            evt_sub k = l->subs[i];
            uint32_t m = i;
            while (m > 0 && (l->subs[m - 1].priority > k.priority ||
                             (l->subs[m - 1].priority == k.priority && l->subs[m - 1].id > k.id))) {
                l->subs[m] = l->subs[m - 1];
                m--;
            }
            l->subs[m] = k;
        }
    }
    g_needs_compact = false;
}

void sc_event_unsubscribe(uint32_t sub_id)
{
    SC_ASSERT(sc_core_is_main_thread());
    if (!sub_id) return;
    for (uint32_t t = 0; t < SC_EVT_TYPE_MAX; ++t) {
        evt_sub_list *l = &g_subs[t];
        for (uint32_t i = 0; i < l->count; ++i) {
            if (l->subs[i].id == sub_id && l->subs[i].active) {
                l->subs[i].active = false;
                if (g_dispatching) g_needs_compact = true;
                else compact_all();
                return;
            }
        }
    }
}

uint32_t sc_events_pending(void)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < g_buf_count; ++i) {
        buf_lock(&g_bufs[i]);
        n += g_bufs[i].count;
        buf_unlock(&g_bufs[i]);
    }
    return n;
}

/* One pass: swap every buffer out (in deterministic order) and deliver. Returns #events. */
static uint32_t dispatch_pass(void)
{
    uint32_t sizes[EVT_MAX_BUFFERS];
    uint32_t total = 0;
    for (uint32_t i = 0; i < g_buf_count; ++i) {
        evt_buffer *b = &g_bufs[i];
        buf_lock(b);
        /* swap with the scratch spare: O(1) under the lock */
        uint8_t *data = b->data;
        uint32_t cap = b->cap;
        sizes[i] = b->size;
        total += b->count;
        b->data = g_scratch[i];
        b->cap = g_scratch_cap[i];
        b->size = 0;
        b->count = 0;
        buf_unlock(b);
        g_scratch[i] = data;
        g_scratch_cap[i] = cap;
    }
    if (!total) return 0;
    for (uint32_t i = 0; i < g_buf_count; ++i) {
        uint32_t off = 0;
        while (off < sizes[i]) {
            sc_event_header *h = (sc_event_header *)(g_scratch[i] + off);
            off += ((uint32_t)h->size + (EVT_ALIGN - 1)) & ~(EVT_ALIGN - 1);
            h->seq = g_seq++;
            deliver(h);
            g_dispatched_total++;
        }
    }
    return total;
}

void sc_events_dispatch(void)
{
    SC_ASSERT(sc_core_is_main_thread());
    if (!sc_events__running()) return;
    SC_PROFILE_SCOPE_BEGIN(prof_dispatch, "events.dispatch");
    g_dispatching = true;
    int pass = 0;
    while (pass < EVT_MAX_PASSES && dispatch_pass()) pass++;
    g_dispatching = false;
    if (pass == EVT_MAX_PASSES) {
        uint32_t left = sc_events_pending();
        if (left)
            sc_log(SC_LOG_WARN, "events", "%u events still pending after %d passes; deferred to next tick",
                   left, EVT_MAX_PASSES);
    }
    if (g_needs_compact) compact_all();
    SC_PROFILE_SCOPE_END(prof_dispatch);
}
