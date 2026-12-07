/*
 * ecs.c — Archetype ECS (sc_ecs.h): SoA columns in 64 KiB chunks, cached queries,
 *         deferred structural changes through per-thread command buffers, and deterministic
 *         system scheduling by (phase, priority, registration order).
 *
 * Owner: engine-core (src/ecs/).
 *
 * Storage
 *   - An archetype = a sorted set of component ids. Its entities live densely in chunks of
 *     64 KiB (larger only if a single entity does not fit): [entity ids][col 0][col 1]...,
 *     each column aligned to max(16, align). Rows are packed: chunk i holds rows
 *     [i*cap, (i+1)*cap), so per-chunk counts are derived, not stored. Removal swaps the last
 *     row into the hole, keeping every chunk but the last full (iteration never skips holes).
 *   - Entity records: index -> {archetype, row, generation}. Indices come from a main-thread
 *     free list or a fresh atomic counter; command buffers reserve fresh indices from any
 *     thread with the same atomic, so sc_ecs_cmd_create can return a usable id immediately.
 *   - Archetype transitions (add/remove one component) are cached as per-archetype edges.
 *   - Archetypes are never destroyed during a session, so queries match incrementally: each
 *     query remembers how many archetypes it has examined.
 *
 * Thread-safety
 *   - Structural API, queries, systems: main thread (asserted in debug). Iteration callbacks
 *     may run on workers via sc_ecs_query_each_chunk_parallel; structural changes are
 *     rejected (asserted) while any iteration is in progress — use command buffers.
 *   - Command buffers: one per job-system thread slot plus one shared buffer for foreign
 *     threads. Every buffer has its own leaf spinlock (`sc_ecs_cmd.lock`): uncontended in
 *     steady state (one producer), taken by main only to detach the contents (O(1) swap)
 *     and to refill the buffer's parked recycled indices. So async (unjoined) jobs may keep
 *     recording while main plays back.
 *   - Shutdown rule: every producer (async jobs, foreign threads) must have stopped issuing
 *     commands before sc_ecs_shutdown; the engine guarantees this by shutting the job system
 *     down first.
 *   - Besides the buffers, `g_next_index` is the only shared mutable state touched off-main
 *     (relaxed fetch_add: it only has to hand out unique numbers).
 *
 * Determinism: destroys are applied sorted by entity index (see sc_ecs_flush_destroyed).
 *   Entities *created* from worker command buffers get schedule-dependent indices (atomic
 *   reservation order); simulation code that needs bit-exact replays creates on main (or
 *   emits spawn requests that a main-thread system processes in a defined order).
 */
#include "ecs_private.h"
#include "core/core_private.h"
#include "core/atomic.h"
#include "sc/sc_core.h"
#include "sc/sc_jobs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Chunk size: 64 KiB (proposal 0002, approved by the Lead; 16 KiB measured 1.7x of a flat
 * SoA loop vs 1.2x at 64 KiB). Overridable at build time for measurement. */
#if defined(SC_ECS_CHUNK_KB)
#  define ECS_CHUNK_BYTES ((uint32_t)(SC_ECS_CHUNK_KB) * 1024u)
#else
#  define ECS_CHUNK_BYTES 65536u
#endif
#define ECS_MAX_ENTITIES  0xFFFFFFF0u
#define ECS_CMD_MAX_BUFS  65u

sc_core_components SC_CC;

typedef struct ecs_mask { uint64_t w[SC_MAX_COMPONENTS / 64]; } ecs_mask;

typedef struct comp_info {
    char     name[64];
    uint32_t size, align;
} comp_info;

typedef struct archetype {
    ecs_mask          mask;
    sc_component_id  *comps;          /* sorted ascending */
    uint32_t         *col_offset;     /* per column, byte offset inside a chunk */
    uint32_t         *col_size;
    int16_t           col_of[SC_MAX_COMPONENTS];   /* component id -> column, -1 absent */
    uint32_t          comp_count;
    uint32_t          cap;            /* entities per chunk */
    uint32_t          chunk_bytes;
    uint8_t         **chunks;
    uint32_t          chunk_count, chunk_alloc;
    uint32_t          entity_count;
    struct archetype **edge_add, **edge_remove;   /* lazily allocated [SC_MAX_COMPONENTS] */
} archetype;

typedef struct ecs_record {
    archetype *arch;     /* NULL: index free or reserved-but-not-created */
    uint32_t   row;
    uint32_t   gen;
    uint8_t    pending_destroy;
} ecs_record;

struct sc_query {
    sc_query_desc     desc;
    ecs_mask          all, none;
    uint32_t          scanned;        /* archetypes examined so far */
    archetype       **archs;
    uint16_t        (*cols)[SC_QUERY_MAX_TERMS];
    uint32_t          count, cap;
    struct sc_query  *next;
};

typedef struct ecs_system {
    char          name[48];
    sc_tick_phase phase;
    int32_t       priority;
    uint32_t      seq;
    uint32_t      prof_id;
    sc_system_fn  fn;
    void         *user;
} ecs_system;

enum { CMD_CREATE = 1, CMD_DESTROY, CMD_SET, CMD_REMOVE };
typedef struct cmd_hdr {
    uint32_t  op;
    uint32_t  size;      /* total record bytes incl. header, multiple of 8 */
    sc_entity e;
    uint16_t  comp;      /* SET/REMOVE */
    uint16_t  count;     /* CREATE: number of component ids that follow */
    uint32_t  pad;
} cmd_hdr;

#define ECS_CMD_RESERVE 32u   /* recycled entity indices parked per buffer by main */
struct sc_ecs_cmd {
    atomic_flag lock;    /* uncontended in steady state; main takes it to detach/refill */
    uint8_t    *data;
    uint32_t    size, cap;
    uint32_t    count;
    uint32_t    res_count;
    uint32_t    res_used;   /* cmd creates since the last refill (demand-driven refill) */
    uint32_t    res_idx[ECS_CMD_RESERVE];
    uint32_t    res_gen[ECS_CMD_RESERVE];
};

static bool               g_inited;
static comp_info          g_comps[SC_MAX_COMPONENTS];
static uint32_t           g_comp_count;
static archetype        **g_archs;
static uint32_t           g_arch_count, g_arch_cap;
static archetype         *g_empty_arch;
static ecs_record        *g_records;
static uint32_t           g_record_cap;
static SC_ATOMIC(uint32_t) g_next_index;          /* next fresh index; starts at 1 */
static uint32_t          *g_free;
static uint32_t           g_free_count, g_free_cap;
static uint32_t           g_alive;
static sc_entity         *g_pending;
static uint32_t           g_pending_count, g_pending_cap;
static sc_query          *g_queries;
static ecs_system        *g_systems;
static uint32_t           g_system_count, g_system_cap, g_system_seq;
static SC_ATOMIC(int32_t) g_iterating;
static sc_ecs_cmd         g_cmd[ECS_CMD_MAX_BUFS];
static uint32_t           g_cmd_count;           /* thread slots + 1 (foreign last) */

/* Chunk slab allocator (main thread only): standard chunks are carved from 2 MiB page
 * blocks (huge-page eligible; measured ~1 ms per 1M-entity pass saved vs 4 KiB pages) and
 * recycled through a free list, so archetype data is dense and churn never hits malloc.
 * Oversized chunks (single entity > chunk) use the heap directly. */
#define ECS_SLAB_BYTES   (2u << 20)
#define ECS_SLAB_CHUNKS  (ECS_SLAB_BYTES / ECS_CHUNK_BYTES)
static uint8_t          **g_slabs;
static uint32_t           g_slab_count, g_slab_cap;
static void              *g_chunk_free;          /* intrusive singly linked list */

#define ECS_MAIN_ONLY() SC_ASSERT(sc_core_is_main_thread())
#define ECS_NOT_ITERATING() \
    SC_ASSERT(atomic_load_explicit(&g_iterating, memory_order_relaxed) == 0)

/* ================================================================ helpers ============= */

static inline void mask_set(ecs_mask *m, sc_component_id c) { m->w[c >> 6] |= 1ull << (c & 63); }
static inline bool mask_has(const ecs_mask *m, sc_component_id c) { return (m->w[c >> 6] >> (c & 63)) & 1u; }
static inline bool mask_eq(const ecs_mask *a, const ecs_mask *b) { return memcmp(a, b, sizeof(*a)) == 0; }
static inline bool mask_contains(const ecs_mask *a, const ecs_mask *b)
{
    for (size_t i = 0; i < SC_ARRAY_COUNT(a->w); ++i) if ((a->w[i] & b->w[i]) != b->w[i]) return false;
    return true;
}
static inline bool mask_intersects(const ecs_mask *a, const ecs_mask *b)
{
    for (size_t i = 0; i < SC_ARRAY_COUNT(a->w); ++i) if (a->w[i] & b->w[i]) return true;
    return false;
}

static inline uint8_t *chunk_col(const archetype *a, uint32_t row, uint32_t col)
{
    uint8_t *mem = a->chunks[row / a->cap];
    return mem + a->col_offset[col] + (size_t)(row % a->cap) * a->col_size[col];
}
static inline sc_entity *chunk_ent(const archetype *a, uint32_t row)
{
    return (sc_entity *)a->chunks[row / a->cap] + (row % a->cap);
}

static bool comp_valid(sc_component_id c) { return c < g_comp_count; }

/* ================================================================ chunk memory ======== */

static uint8_t *chunk_alloc(uint32_t bytes)
{
    if (bytes != ECS_CHUNK_BYTES) return (uint8_t *)SC_ALLOC_ALIGNED(bytes, 64, SC_MEM_ECS);
    if (!g_chunk_free) {
        if (g_slab_count == g_slab_cap) {
            uint32_t ncap = g_slab_cap ? g_slab_cap * 2 : 16;
            uint8_t **n = (uint8_t **)SC_REALLOC(g_slabs, sizeof(uint8_t *) * ncap, SC_MEM_ECS);
            if (!n) return NULL;
            g_slabs = n;
            g_slab_cap = ncap;
        }
        uint8_t *slab = (uint8_t *)sc_mem_alloc_pages(ECS_SLAB_BYTES, SC_MEM_ECS);
        if (!slab) return NULL;
        g_slabs[g_slab_count++] = slab;
        /* Push in reverse so chunks are handed out in ascending address order. */
        for (uint32_t i = ECS_SLAB_CHUNKS; i-- > 0;) {
            void *c = slab + (size_t)i * ECS_CHUNK_BYTES;
            memcpy(c, &g_chunk_free, sizeof(void *));
            g_chunk_free = c;
        }
    }
    uint8_t *c = (uint8_t *)g_chunk_free;
    memcpy(&g_chunk_free, c, sizeof(void *));
    return c;
}

static void chunk_free(uint8_t *c, uint32_t bytes)
{
    if (!c) return;
    if (bytes != ECS_CHUNK_BYTES) { SC_FREE(c); return; }
    memcpy(c, &g_chunk_free, sizeof(void *));
    g_chunk_free = c;
}

static void chunk_slabs_release(void)
{
    for (uint32_t i = 0; i < g_slab_count; ++i) sc_mem_free_pages(g_slabs[i], ECS_SLAB_BYTES, SC_MEM_ECS);
    SC_FREE(g_slabs);
    g_slabs = NULL;
    g_slab_count = g_slab_cap = 0;
    g_chunk_free = NULL;
}

/* ================================================================ archetypes ========== */

/* Lays out columns for `cap` entities; returns bytes needed.
 * Column starts are staggered by ECS_COL_STAGGER bytes per column: with power-of-two column
 * sizes (e.g. 1024 x 32-byte transforms = 32 KiB) the columns would otherwise start at offsets
 * congruent mod 4 KiB, and the store stream of one column 4K-aliases the load stream of the
 * next (measured on Zen 4 with 16 KiB chunks: 1.9x -> 1.7x of a flat SoA loop). */
#define ECS_COL_STAGGER 192u
static uint32_t layout(archetype *a, uint32_t cap)
{
    size_t off = sizeof(sc_entity) * (size_t)cap;
    for (uint32_t i = 0; i < a->comp_count; ++i) {
        uint32_t al = SC_MAX(16u, a->col_size[i] ? g_comps[a->comps[i]].align : 16u);
        off += ECS_COL_STAGGER;
        off = (off + al - 1) & ~(size_t)(al - 1);
        a->col_offset[i] = (uint32_t)off;
        off += (size_t)a->col_size[i] * cap;
    }
    return (uint32_t)off;
}

static void query_update(sc_query *q);

static archetype *arch_create(const sc_component_id *sorted, uint32_t n)
{
    archetype *a = SC_NEW(archetype, SC_MEM_ECS);
    if (!a) return NULL;
    memset(a, 0, sizeof(*a));
    for (int i = 0; i < SC_MAX_COMPONENTS; ++i) a->col_of[i] = -1;
    a->comp_count = n;
    if (n) {
        a->comps = SC_NEW_ARRAY(sc_component_id, n, SC_MEM_ECS);
        a->col_offset = SC_NEW_ARRAY(uint32_t, n, SC_MEM_ECS);
        a->col_size = SC_NEW_ARRAY(uint32_t, n, SC_MEM_ECS);
        if (!a->comps || !a->col_offset || !a->col_size) {
            SC_FREE(a->comps); SC_FREE(a->col_offset); SC_FREE(a->col_size); SC_FREE(a);
            return NULL;
        }
    }
    size_t per_entity = sizeof(sc_entity);
    for (uint32_t i = 0; i < n; ++i) {
        a->comps[i] = sorted[i];
        a->col_of[sorted[i]] = (int16_t)i;
        a->col_size[i] = g_comps[sorted[i]].size;
        per_entity += a->col_size[i];
        mask_set(&a->mask, sorted[i]);
    }
    uint32_t cap = (uint32_t)(ECS_CHUNK_BYTES / per_entity);
    if (cap == 0) cap = 1;
    while (cap > 1 && layout(a, cap) > ECS_CHUNK_BYTES) cap--;
    uint32_t bytes = layout(a, cap);
    a->cap = cap;
    a->chunk_bytes = bytes > ECS_CHUNK_BYTES ? ((bytes + 63u) & ~63u) : ECS_CHUNK_BYTES;

    if (g_arch_count == g_arch_cap) {
        uint32_t ncap = g_arch_cap ? g_arch_cap * 2 : 64;
        archetype **na = (archetype **)SC_REALLOC(g_archs, sizeof(archetype *) * ncap, SC_MEM_ECS);
        if (!na) { SC_FREE(a->comps); SC_FREE(a->col_offset); SC_FREE(a->col_size); SC_FREE(a); return NULL; }
        g_archs = na;
        g_arch_cap = ncap;
    }
    g_archs[g_arch_count++] = a;
    /* Push the new archetype into every existing query now (main thread), so queries that are
     * iterated from workers (no lazy update off-main) never miss it. */
    for (sc_query *q = g_queries; q; q = q->next) query_update(q);
    return a;
}

static void arch_destroy(archetype *a)
{
    for (uint32_t i = 0; i < a->chunk_count; ++i) chunk_free(a->chunks[i], a->chunk_bytes);
    SC_FREE(a->chunks);
    SC_FREE(a->comps);
    SC_FREE(a->col_offset);
    SC_FREE(a->col_size);
    SC_FREE(a->edge_add);
    SC_FREE(a->edge_remove);
    SC_FREE(a);
}

static archetype *arch_find_or_create(const sc_component_id *sorted, uint32_t n)
{
    ecs_mask m;
    memset(&m, 0, sizeof(m));
    for (uint32_t i = 0; i < n; ++i) mask_set(&m, sorted[i]);
    for (uint32_t i = 0; i < g_arch_count; ++i)
        if (g_archs[i]->comp_count == n && mask_eq(&g_archs[i]->mask, &m)) return g_archs[i];
    return arch_create(sorted, n);
}

/* Sorts + dedupes ids into out (cap SC_MAX_COMPONENTS). Returns count or -1 if invalid. */
static int normalize(const sc_component_id *in, uint32_t n, sc_component_id *out)
{
    ecs_mask m;
    memset(&m, 0, sizeof(m));
    for (uint32_t i = 0; i < n; ++i) {
        if (!comp_valid(in[i])) return -1;
        mask_set(&m, in[i]);
    }
    int k = 0;
    for (uint32_t c = 0; c < g_comp_count; ++c) if (mask_has(&m, (sc_component_id)c)) out[k++] = (sc_component_id)c;
    return k;
}

static archetype *arch_with(archetype *src, sc_component_id c, bool add)
{
    archetype ***edges = add ? &src->edge_add : &src->edge_remove;
    if (*edges && (*edges)[c]) return (*edges)[c];
    sc_component_id ids[SC_MAX_COMPONENTS];
    uint32_t n = 0;
    for (uint32_t i = 0; i < src->comp_count; ++i)
        if (src->comps[i] != c) ids[n++] = src->comps[i];
    if (add) {
        ids[n++] = c;
        for (uint32_t i = n - 1; i > 0 && ids[i - 1] > ids[i]; --i) {   /* keep sorted */
            sc_component_id t = ids[i]; ids[i] = ids[i - 1]; ids[i - 1] = t;
        }
    }
    archetype *dst = arch_find_or_create(ids, n);
    if (!dst) return NULL;
    if (!*edges) {
        *edges = (archetype **)SC_ALLOC(sizeof(archetype *) * SC_MAX_COMPONENTS, SC_MEM_ECS);
        if (*edges) memset(*edges, 0, sizeof(archetype *) * SC_MAX_COMPONENTS);
    }
    if (*edges) (*edges)[c] = dst;
    return dst;
}

/* Appends a zeroed row; returns the row index or UINT32_MAX on OOM. */
static uint32_t arch_push_row(archetype *a, sc_entity e)
{
    uint32_t row = a->entity_count;
    uint32_t chunk = row / a->cap;
    if (chunk >= a->chunk_count) {
        if (a->chunk_count == a->chunk_alloc) {
            uint32_t ncap = a->chunk_alloc ? a->chunk_alloc * 2 : 4;
            uint8_t **n = (uint8_t **)SC_REALLOC(a->chunks, sizeof(uint8_t *) * ncap, SC_MEM_ECS);
            if (!n) return UINT32_MAX;
            a->chunks = n;
            a->chunk_alloc = ncap;
        }
        uint8_t *mem = chunk_alloc(a->chunk_bytes);
        if (!mem) return UINT32_MAX;
        a->chunks[a->chunk_count++] = mem;
    }
    *chunk_ent(a, row) = e;
    for (uint32_t i = 0; i < a->comp_count; ++i)
        if (a->col_size[i]) memset(chunk_col(a, row, i), 0, a->col_size[i]);
    a->entity_count++;
    return row;
}

/* Swap-removes `row`; fixes the moved entity's record. Frees trailing empty chunks beyond
 * one spare (hysteresis against alloc/free thrash at a chunk boundary). */
static void arch_remove_row(archetype *a, uint32_t row)
{
    uint32_t last = a->entity_count - 1;
    if (row != last) {
        sc_entity moved = *chunk_ent(a, last);
        *chunk_ent(a, row) = moved;
        for (uint32_t i = 0; i < a->comp_count; ++i)
            if (a->col_size[i]) memcpy(chunk_col(a, row, i), chunk_col(a, last, i), a->col_size[i]);
        g_records[SC_ENTITY_INDEX(moved)].row = row;
    }
    a->entity_count--;
    uint32_t used = (a->entity_count + a->cap - 1) / a->cap;
    while (a->chunk_count > used + 1) { a->chunk_count--; chunk_free(a->chunks[a->chunk_count], a->chunk_bytes); }
}

/* ================================================================ entities ============ */

static bool records_reserve(uint32_t index)
{
    if (index < g_record_cap) return true;
    uint32_t ncap = g_record_cap ? g_record_cap : 1024;
    while (ncap <= index) ncap = ncap > 0x7FFFFFFFu ? ECS_MAX_ENTITIES : ncap * 2;
    ecs_record *n = (ecs_record *)SC_REALLOC(g_records, sizeof(ecs_record) * ncap, SC_MEM_ECS);
    if (!n) return false;
    for (uint32_t i = g_record_cap; i < ncap; ++i) n[i] = (ecs_record){ NULL, 0, 1, 0 };
    g_records = n;
    g_record_cap = ncap;
    return true;
}

static inline ecs_record *rec_of(sc_entity e)
{
    uint32_t idx = SC_ENTITY_INDEX(e);
    if (idx == 0 || idx >= g_record_cap) return NULL;
    ecs_record *r = &g_records[idx];
    if (r->gen != SC_ENTITY_GEN(e) || !r->arch) return NULL;
    return r;
}

static uint32_t reserve_index(void)
{
    /* relaxed: uniqueness is all that matters; records are created later on main. */
    return atomic_fetch_add_explicit(&g_next_index, 1u, memory_order_relaxed);
}

/* Creates the entity at a specific (reserved or recycled) index. */
static sc_entity create_at(uint32_t idx, uint32_t gen, const sc_component_id *components, uint32_t count)
{
    sc_component_id ids[SC_MAX_COMPONENTS];
    int n = normalize(components, count, ids);
    if (n < 0) {
        sc_log(SC_LOG_ERROR, "ecs", "create: unregistered component id");
        return SC_ENTITY_NULL;
    }
    if (!records_reserve(idx)) return SC_ENTITY_NULL;
    archetype *a = n ? arch_find_or_create(ids, (uint32_t)n) : g_empty_arch;
    if (!a) return SC_ENTITY_NULL;
    sc_entity e = ((sc_entity)gen << 32) | idx;
    uint32_t row = arch_push_row(a, e);
    if (row == UINT32_MAX) return SC_ENTITY_NULL;
    g_records[idx] = (ecs_record){ a, row, gen, 0 };
    g_alive++;
    return e;
}

sc_entity sc_ecs_create(const sc_component_id *components, uint32_t count)
{
    ECS_MAIN_ONLY();
    ECS_NOT_ITERATING();
    if (!g_inited) return SC_ENTITY_NULL;
    if (count && !components) return SC_ENTITY_NULL;
    uint32_t idx, gen;
    bool recycled = g_free_count > 0;
    if (recycled) {
        idx = g_free[--g_free_count];
        gen = g_records[idx].gen;
    } else {
        idx = reserve_index();
        if (idx >= ECS_MAX_ENTITIES) { sc_log(SC_LOG_ERROR, "ecs", "entity index space exhausted"); return SC_ENTITY_NULL; }
        gen = 1;
    }
    sc_entity e = create_at(idx, gen, components, count);
    /* Give back only indices that already had a record; a fresh index whose creation failed
     * is simply abandoned (it may have no record to read the generation from). */
    if (!e && recycled) g_free[g_free_count++] = idx;
    return e;
}

bool sc_ecs_alive(sc_entity e)
{
    ecs_record *r = rec_of(e);
    return r && !r->pending_destroy;
}

void sc_ecs_destroy(sc_entity e)
{
    ECS_MAIN_ONLY();
    ecs_record *r = rec_of(e);
    if (!r || r->pending_destroy) return;
    if (g_pending_count == g_pending_cap) {
        uint32_t ncap = g_pending_cap ? g_pending_cap * 2 : 256;
        sc_entity *n = (sc_entity *)SC_REALLOC(g_pending, sizeof(sc_entity) * ncap, SC_MEM_ECS);
        if (!n) { sc_log(SC_LOG_ERROR, "ecs", "destroy queue OOM"); return; }
        g_pending = n;
        g_pending_cap = ncap;
    }
    r->pending_destroy = 1;
    g_pending[g_pending_count++] = e;
}

static void destroy_now(sc_entity e)
{
    ecs_record *r = rec_of(e);
    if (!r) return;
    uint32_t idx = SC_ENTITY_INDEX(e);
    arch_remove_row(r->arch, r->row);
    r->arch = NULL;
    r->pending_destroy = 0;
    uint32_t g = (r->gen + 1u) & 0xFFFFFFFFu;
    r->gen = g ? g : 1u;
    g_alive--;
    if (g_free_count == g_free_cap) {
        uint32_t ncap = g_free_cap ? g_free_cap * 2 : 1024;
        uint32_t *n = (uint32_t *)SC_REALLOC(g_free, sizeof(uint32_t) * ncap, SC_MEM_ECS);
        if (!n) return;   /* index leaks (never reused); harmless */
        g_free = n;
        g_free_cap = ncap;
    }
    g_free[g_free_count++] = idx;
}

static int cmp_entity_index(const void *a, const void *b)
{
    uint32_t ia = SC_ENTITY_INDEX(*(const sc_entity *)a), ib = SC_ENTITY_INDEX(*(const sc_entity *)b);
    return (ia > ib) - (ia < ib);
}

void sc_ecs_flush_destroyed(void)
{
    ECS_MAIN_ONLY();
    ECS_NOT_ITERATING();
    /* Destroy in entity-index order, not request order: requests from worker command
     * buffers arrive in a schedule-dependent order, and destroy order decides swap-remove
     * row moves and free-list (id reuse) order. Sorting makes the resulting layout a pure
     * function of the *set* of destroyed entities => deterministic simulation. */
    if (g_pending_count > 1) qsort(g_pending, g_pending_count, sizeof(sc_entity), cmp_entity_index);
    for (uint32_t i = 0; i < g_pending_count; ++i) destroy_now(g_pending[i]);
    g_pending_count = 0;
}

static void *move_to(ecs_record *r, archetype *dst, sc_entity e)
{
    archetype *src = r->arch;
    uint32_t src_row = r->row;
    uint32_t row = arch_push_row(dst, e);
    if (row == UINT32_MAX) return NULL;
    for (uint32_t i = 0; i < dst->comp_count; ++i) {
        int sc = src->col_of[dst->comps[i]];
        if (sc >= 0 && dst->col_size[i])
            memcpy(chunk_col(dst, row, i), chunk_col(src, src_row, (uint32_t)sc), dst->col_size[i]);
    }
    arch_remove_row(src, src_row);
    r->arch = dst;
    r->row = row;
    return dst;
}

void *sc_ecs_add(sc_entity e, sc_component_id c)
{
    ECS_MAIN_ONLY();
    ECS_NOT_ITERATING();
    ecs_record *r = rec_of(e);
    if (!r || !comp_valid(c)) return NULL;
    int col = r->arch->col_of[c];
    if (col < 0) {
        archetype *dst = arch_with(r->arch, c, true);
        if (!dst || !move_to(r, dst, e)) return NULL;
        col = dst->col_of[c];
        /* move_to zeroed the new column via arch_push_row */
        return chunk_col(dst, r->row, (uint32_t)col);
    }
    uint8_t *p = chunk_col(r->arch, r->row, (uint32_t)col);
    if (r->arch->col_size[col]) memset(p, 0, r->arch->col_size[col]);   /* contract: zeroed */
    return p;
}

void sc_ecs_remove(sc_entity e, sc_component_id c)
{
    ECS_MAIN_ONLY();
    ECS_NOT_ITERATING();
    ecs_record *r = rec_of(e);
    if (!r || !comp_valid(c) || r->arch->col_of[c] < 0) return;
    archetype *dst = arch_with(r->arch, c, false);
    if (dst) move_to(r, dst, e);
}

void *sc_ecs_get(sc_entity e, sc_component_id c)
{
    ecs_record *r = rec_of(e);
    if (!r || r->pending_destroy || !comp_valid(c)) return NULL;
    int col = r->arch->col_of[c];
    return col < 0 ? NULL : chunk_col(r->arch, r->row, (uint32_t)col);
}

bool sc_ecs_has(sc_entity e, sc_component_id c)
{
    ecs_record *r = rec_of(e);
    return r && !r->pending_destroy && comp_valid(c) && r->arch->col_of[c] >= 0;
}

uint32_t sc_ecs_entity_count(void) { return g_alive; }

/* ================================================================ components ========== */

sc_component_id sc_ecs_register_component(const char *name, uint32_t size, uint32_t align)
{
    ECS_MAIN_ONLY();
    if (!name || !*name) return SC_COMPONENT_INVALID;
    sc_component_id existing = sc_ecs_component_id(name);
    if (existing != SC_COMPONENT_INVALID) {
        if (g_comps[existing].size != size)
            sc_log(SC_LOG_ERROR, "ecs", "component '%s' re-registered with a different size", name);
        return existing;
    }
    if (g_comp_count >= SC_MAX_COMPONENTS) {
        sc_log(SC_LOG_ERROR, "ecs", "too many components (max %d)", SC_MAX_COMPONENTS);
        return SC_COMPONENT_INVALID;
    }
    if (align == 0 || (align & (align - 1)) || align > 64) {
        sc_log(SC_LOG_ERROR, "ecs", "component '%s': bad alignment %u", name, align);
        return SC_COMPONENT_INVALID;
    }
    comp_info *ci = &g_comps[g_comp_count];
    snprintf(ci->name, sizeof(ci->name), "%s", name);
    ci->size = size;
    ci->align = align;
    return (sc_component_id)g_comp_count++;
}

sc_component_id sc_ecs_component_id(const char *name)
{
    if (!name) return SC_COMPONENT_INVALID;
    for (uint32_t i = 0; i < g_comp_count; ++i)
        if (strcmp(g_comps[i].name, name) == 0) return (sc_component_id)i;
    return SC_COMPONENT_INVALID;
}

/* ================================================================ queries ============= */

static void query_update(sc_query *q)
{
    for (; q->scanned < g_arch_count; q->scanned++) {
        archetype *a = g_archs[q->scanned];
        if (!mask_contains(&a->mask, &q->all) || mask_intersects(&a->mask, &q->none)) continue;
        if (q->count == q->cap) {
            uint32_t ncap = q->cap ? q->cap * 2 : 8;
            archetype **na = (archetype **)SC_REALLOC(q->archs, sizeof(archetype *) * ncap, SC_MEM_ECS);
            if (!na) return;
            q->archs = na;
            uint16_t (*nc)[SC_QUERY_MAX_TERMS] =
                (uint16_t (*)[SC_QUERY_MAX_TERMS])SC_REALLOC(q->cols, sizeof(*q->cols) * ncap, SC_MEM_ECS);
            if (!nc) return;
            q->cols = nc;
            q->cap = ncap;
        }
        q->archs[q->count] = a;
        for (uint32_t t = 0; t < q->desc.all_count; ++t) q->cols[q->count][t] = (uint16_t)a->col_of[q->desc.all[t]];
        q->count++;
    }
}

sc_query *sc_ecs_query_create(const sc_query_desc *desc)
{
    ECS_MAIN_ONLY();
    if (!desc || desc->all_count > SC_QUERY_MAX_TERMS || desc->none_count > SC_QUERY_MAX_TERMS) return NULL;
    for (uint32_t i = 0; i < desc->all_count; ++i) if (!comp_valid(desc->all[i])) return NULL;
    for (uint32_t i = 0; i < desc->none_count; ++i) if (!comp_valid(desc->none[i])) return NULL;
    sc_query *q = SC_NEW(sc_query, SC_MEM_ECS);
    if (!q) return NULL;
    memset(q, 0, sizeof(*q));
    q->desc = *desc;
    for (uint32_t i = 0; i < desc->all_count; ++i) mask_set(&q->all, desc->all[i]);
    for (uint32_t i = 0; i < desc->none_count; ++i) mask_set(&q->none, desc->none[i]);
    q->next = g_queries;
    g_queries = q;
    query_update(q);
    return q;
}

static void query_free(sc_query *q)
{
    SC_FREE(q->archs);
    SC_FREE(q->cols);
    SC_FREE(q);
}

void sc_ecs_query_destroy(sc_query *q)
{
    ECS_MAIN_ONLY();
    if (!q) return;
    for (sc_query **pp = &g_queries; *pp; pp = &(*pp)->next) {
        if (*pp == q) { *pp = q->next; break; }
    }
    query_free(q);
}

#if defined(__GNUC__) || defined(__clang__)
#  define ECS_PREFETCH(p) __builtin_prefetch((p), 1, 3)
#else
#  define ECS_PREFETCH(p) ((void)(p))
#endif

/* Touch the first lines of every queried column of the next chunk: each chunk starts fresh
 * hardware-prefetch streams, and priming them hides part of that ramp-up. */
static inline void prefetch_chunk(const sc_query *q, uint32_t ai, uint32_t chunk)
{
    const archetype *a = q->archs[ai];
    const uint8_t *mem = a->chunks[chunk];
    for (uint32_t t = 0; t < q->desc.all_count; ++t) {
        const uint8_t *col = mem + a->col_offset[q->cols[ai][t]];
        ECS_PREFETCH(col);
        ECS_PREFETCH(col + 64);
        ECS_PREFETCH(col + 128);
        ECS_PREFETCH(col + 192);
    }
}

static inline void fill_view(const sc_query *q, uint32_t ai, uint32_t chunk, sc_ecs_chunk_view *v)
{
    const archetype *a = q->archs[ai];
    uint32_t first = chunk * a->cap;
    uint32_t left = a->entity_count - first;
    uint8_t *mem = a->chunks[chunk];
    v->count = left < a->cap ? left : a->cap;
    v->entities = (const sc_entity *)mem;
    for (uint32_t t = 0; t < q->desc.all_count; ++t) v->columns[t] = mem + a->col_offset[q->cols[ai][t]];
}

void sc_ecs_query_each_chunk(sc_query *q, sc_ecs_chunk_fn fn, void *user)
{
    if (!q || !fn) return;
    if (sc_core_is_main_thread()) query_update(q);
    /* relaxed: debug bookkeeping for the "no structural change while iterating" assert. */
    atomic_fetch_add_explicit(&g_iterating, 1, memory_order_relaxed);
    sc_ecs_chunk_view v;
    memset(&v, 0, sizeof(v));
    for (uint32_t ai = 0; ai < q->count; ++ai) {
        const archetype *a = q->archs[ai];
        uint32_t chunks = (a->entity_count + a->cap - 1) / a->cap;
        for (uint32_t c = 0; c < chunks; ++c) {
            if (c + 1 < chunks) prefetch_chunk(q, ai, c + 1);
            fill_view(q, ai, c, &v);
            fn(&v, user);
        }
    }
    atomic_fetch_sub_explicit(&g_iterating, 1, memory_order_relaxed);
}

typedef struct par_item { uint32_t arch, chunk; } par_item;
typedef struct par_ctx {
    sc_query       *q;
    const par_item *items;
    sc_ecs_chunk_fn fn;
    void           *user;
} par_ctx;

static void par_range(uint32_t begin, uint32_t end, void *user)
{
    par_ctx *pc = (par_ctx *)user;
    sc_ecs_chunk_view v;
    memset(&v, 0, sizeof(v));
    for (uint32_t i = begin; i < end; ++i) {
        if (i + 1 < end) prefetch_chunk(pc->q, pc->items[i + 1].arch, pc->items[i + 1].chunk);
        fill_view(pc->q, pc->items[i].arch, pc->items[i].chunk, &v);
        pc->fn(&v, pc->user);
    }
}

void sc_ecs_query_each_chunk_parallel(sc_query *q, sc_ecs_chunk_fn fn, void *user)
{
    if (!q || !fn) return;
    if (sc_core_is_main_thread()) query_update(q);
    uint32_t total = 0;
    for (uint32_t ai = 0; ai < q->count; ++ai)
        total += (q->archs[ai]->entity_count + q->archs[ai]->cap - 1) / q->archs[ai]->cap;
    if (total <= 1) { sc_ecs_query_each_chunk(q, fn, user); return; }
    /* Scratch list from the calling thread's frame arena (8 bytes per chunk; reclaimed at the
     * frame boundary). Not rewound: jobs this thread runs while waiting below may make their
     * own frame-lifetime allocations above it. Heap fallback if no arena / arena full. */
    sc_arena *fa = sc_frame_arena();
    par_item *items = fa ? SC_ARENA_PUSH(fa, par_item, total) : NULL;
    bool heap = false;
    if (!items) {
        items = SC_NEW_ARRAY(par_item, total, SC_MEM_ECS);
        heap = true;
        if (!items) { sc_ecs_query_each_chunk(q, fn, user); return; }
    }
    uint32_t k = 0;
    for (uint32_t ai = 0; ai < q->count; ++ai) {
        uint32_t chunks = (q->archs[ai]->entity_count + q->archs[ai]->cap - 1) / q->archs[ai]->cap;
        for (uint32_t c = 0; c < chunks; ++c) items[k++] = (par_item){ ai, c };
    }
    par_ctx pc = { q, items, fn, user };
    atomic_fetch_add_explicit(&g_iterating, 1, memory_order_relaxed);
    /* batch: a few chunks per job keeps per-job overhead well under 1% of chunk work. */
    uint32_t threads = sc_jobs_thread_slots();
    uint32_t batch = total / (threads * 4u);
    sc_jobs_parallel_for(total, batch ? batch : 1u, par_range, &pc, SC_JOB_HIGH);
    atomic_fetch_sub_explicit(&g_iterating, 1, memory_order_relaxed);
    if (heap) SC_FREE(items);
}

uint32_t sc_ecs_query_count(sc_query *q)
{
    if (!q) return 0;
    if (sc_core_is_main_thread()) query_update(q);
    uint32_t n = 0;
    for (uint32_t ai = 0; ai < q->count; ++ai) n += q->archs[ai]->entity_count;
    return n;
}

/* ================================================================ command buffers ===== */

static void cmd_lock(sc_ecs_cmd *cb)
{
    /* acquire: pairs with cmd_unlock's release, so the previous holder's appends/detach are
     * visible. Leaf lock. */
    while (atomic_flag_test_and_set_explicit(&cb->lock, memory_order_acquire)) sc_cpu_pause();
}
static void cmd_unlock(sc_ecs_cmd *cb) { atomic_flag_clear_explicit(&cb->lock, memory_order_release); }

sc_ecs_cmd *sc_ecs_cmd_get(void)
{
    if (!g_inited) return NULL;
    int32_t idx = sc_jobs_thread_index();
    if (idx >= 0 && (uint32_t)idx < g_cmd_count - 1) return &g_cmd[idx];
    return &g_cmd[g_cmd_count - 1];
}

/* Reserves `bytes` (multiple of 8) at the end of the buffer; caller holds the lock. */
static cmd_hdr *cmd_alloc(sc_ecs_cmd *cb, uint32_t bytes)
{
    if (cb->size + bytes > cb->cap) {
        uint32_t ncap = cb->cap ? cb->cap * 2 : 4096;
        while (ncap < cb->size + bytes) ncap *= 2;
        uint8_t *n = (uint8_t *)SC_REALLOC(cb->data, ncap, SC_MEM_ECS);
        if (!n) { sc_log(SC_LOG_ERROR, "ecs", "command buffer OOM; command dropped"); return NULL; }
        cb->data = n;
        cb->cap = ncap;
    }
    cmd_hdr *h = (cmd_hdr *)(cb->data + cb->size);
    memset(h, 0, sizeof(*h));
    h->size = bytes;
    cb->size += bytes;
    cb->count++;
    return h;
}

static inline uint32_t round8(uint32_t n) { return (n + 7u) & ~7u; }

sc_entity sc_ecs_cmd_create(sc_ecs_cmd *cb, const sc_component_id *components, uint32_t count)
{
    if (!cb || (count && !components) || count > SC_MAX_COMPONENTS) return SC_ENTITY_NULL;
    cmd_lock(cb);
    uint32_t idx, gen;
    if (cb->res_used < ECS_CMD_RESERVE) cb->res_used++;
    if (cb->res_count) {          /* recycled index parked by main (keeps the index space bounded) */
        cb->res_count--;
        idx = cb->res_idx[cb->res_count];
        gen = cb->res_gen[cb->res_count];
    } else {                      /* fresh index; fresh indices always start at generation 1 */
        idx = reserve_index();
        gen = 1;
        if (idx >= ECS_MAX_ENTITIES) { cmd_unlock(cb); return SC_ENTITY_NULL; }
    }
    sc_entity e = ((sc_entity)gen << 32) | idx;
    cmd_hdr *h = cmd_alloc(cb, (uint32_t)sizeof(cmd_hdr) + round8(count * (uint32_t)sizeof(sc_component_id)));
    if (h) {
        h->op = CMD_CREATE;
        h->e = e;
        h->count = (uint16_t)count;
        if (count) memcpy(h + 1, components, count * sizeof(sc_component_id));
    }
    cmd_unlock(cb);
    return h ? e : SC_ENTITY_NULL;
}

void sc_ecs_cmd_destroy(sc_ecs_cmd *cb, sc_entity e)
{
    if (!cb || !e) return;
    cmd_lock(cb);
    cmd_hdr *h = cmd_alloc(cb, (uint32_t)sizeof(cmd_hdr));
    if (h) { h->op = CMD_DESTROY; h->e = e; }
    cmd_unlock(cb);
}

void sc_ecs_cmd_set(sc_ecs_cmd *cb, sc_entity e, sc_component_id c, const void *data)
{
    /* g_comps[c].size is immutable after registration (startup, main), so reading it here
     * from a worker is race-free. */
    if (!cb || !e || !comp_valid(c)) return;
    uint32_t sz = g_comps[c].size;
    cmd_lock(cb);
    cmd_hdr *h = cmd_alloc(cb, (uint32_t)sizeof(cmd_hdr) + round8(sz));
    if (h) {
        h->op = CMD_SET;
        h->e = e;
        h->comp = c;
        if (sz) {
            if (data) memcpy(h + 1, data, sz);
            else memset(h + 1, 0, sz);
        }
    }
    cmd_unlock(cb);
}

void sc_ecs_cmd_remove(sc_ecs_cmd *cb, sc_entity e, sc_component_id c)
{
    if (!cb || !e || !comp_valid(c)) return;
    cmd_lock(cb);
    cmd_hdr *h = cmd_alloc(cb, (uint32_t)sizeof(cmd_hdr));
    if (h) { h->op = CMD_REMOVE; h->e = e; h->comp = c; }
    cmd_unlock(cb);
}

static void cmd_playback(sc_ecs_cmd *cb)
{
    /* Detach under the lock so a foreign thread may keep appending into a fresh buffer while
     * main replays; playback itself may also append (e.g. nothing today, but cheap safety). */
    cmd_lock(cb);
    uint8_t *data = cb->data;
    uint32_t size = cb->size, cap = cb->cap;
    cb->data = NULL;
    cb->size = cb->cap = cb->count = 0;
    cmd_unlock(cb);
    uint32_t off = 0;
    while (off < size) {
        const cmd_hdr *h = (const cmd_hdr *)(data + off);
        off += h->size;
        switch (h->op) {
        case CMD_CREATE:
            if (!create_at(SC_ENTITY_INDEX(h->e), SC_ENTITY_GEN(h->e), (const sc_component_id *)(h + 1), h->count))
                sc_log(SC_LOG_ERROR, "ecs", "cmd create failed");
            break;
        case CMD_DESTROY:
            sc_ecs_destroy(h->e);
            break;
        case CMD_SET: {
            if (!sc_ecs_alive(h->e)) { sc_log(SC_LOG_WARN, "ecs", "cmd set on dead entity"); break; }
            void *p = sc_ecs_has(h->e, h->comp) ? sc_ecs_get(h->e, h->comp) : sc_ecs_add(h->e, h->comp);
            if (p && g_comps[h->comp].size) memcpy(p, h + 1, g_comps[h->comp].size);
            break;
        }
        case CMD_REMOVE:
            sc_ecs_remove(h->e, h->comp);
            break;
        default:
            sc_log(SC_LOG_ERROR, "ecs", "corrupt command buffer");
            off = size;
            break;
        }
    }
    /* Give the storage back for reuse unless something was appended meanwhile. */
    cmd_lock(cb);
    bool reattach = (cb->data == NULL);
    if (reattach) { cb->data = data; cb->cap = cap; }
    cmd_unlock(cb);
    if (!reattach) SC_FREE(data);
}

void sc_ecs_cmd_flush(void)
{
    ECS_MAIN_ONLY();
    ECS_NOT_ITERATING();
    for (uint32_t i = 0; i < g_cmd_count; ++i) {
        sc_ecs_cmd *cb = &g_cmd[i];
        cmd_playback(cb);   /* detach under the buffer lock; cheap when empty */
        /* Top up the parked recycled indices, demand-driven: a buffer only gets back as many
         * as it consumed since the last refill. Buffers that never create (the common case,
         * e.g. destroy-only jobs) never take indices, so main-thread sc_ecs_create keeps
         * getting the same indices regardless of worker count (determinism). */
        cmd_lock(cb);
        uint32_t want = cb->res_used;
        cb->res_used = 0;
        while (want && cb->res_count < ECS_CMD_RESERVE && g_free_count) {
            want--;
            uint32_t idx = g_free[--g_free_count];
            cb->res_idx[cb->res_count] = idx;
            cb->res_gen[cb->res_count] = g_records[idx].gen;
            cb->res_count++;
        }
        cmd_unlock(cb);
    }
}

/* ================================================================ systems ============= */

void sc_ecs_register_system(const char *name, sc_tick_phase phase, int32_t priority,
                            sc_system_fn fn, void *user)
{
    ECS_MAIN_ONLY();
    if (!fn || (unsigned)phase >= SC_PHASE_COUNT) return;
    if (g_system_count == g_system_cap) {
        uint32_t ncap = g_system_cap ? g_system_cap * 2 : 32;
        ecs_system *n = (ecs_system *)SC_REALLOC(g_systems, sizeof(ecs_system) * ncap, SC_MEM_ECS);
        if (!n) return;
        g_systems = n;
        g_system_cap = ncap;
    }
    ecs_system s;
    memset(&s, 0, sizeof(s));
    snprintf(s.name, sizeof(s.name), "%s", name ? name : "system");
    s.phase = phase;
    s.priority = priority;
    s.seq = g_system_seq++;
    s.fn = fn;
    s.user = user;
    /* Profiler names must have static storage: use the caller's string when given. */
    s.prof_id = name ? sc_prof_register(name) : 0;
    /* Insert keeping (phase, priority, seq) order. */
    uint32_t at = g_system_count;
    while (at > 0) {
        const ecs_system *p = &g_systems[at - 1];
        if (p->phase < phase || (p->phase == phase && p->priority <= priority)) break;
        at--;
    }
    memmove(&g_systems[at + 1], &g_systems[at], sizeof(ecs_system) * (g_system_count - at));
    g_systems[at] = s;
    g_system_count++;
}

void sc_ecs_run_tick(float dt)
{
    ECS_MAIN_ONLY();
    uint32_t i = 0;
    for (int phase = 0; phase < SC_PHASE_COUNT; ++phase) {
        for (; i < g_system_count && g_systems[i].phase == (sc_tick_phase)phase; ++i) {
            sc_prof_scope ps = sc_prof_begin(g_systems[i].prof_id);
            g_systems[i].fn(dt, g_systems[i].user);
            sc_prof_end(ps);
        }
        sc_ecs_cmd_flush();
        if (phase == SC_PHASE_POST_SIM) sc_ecs_flush_destroyed();
    }
}

/* ================================================================ lifecycle =========== */

bool sc_ecs_init(void)
{
    ECS_MAIN_ONLY();
    if (g_inited) return true;
    atomic_store_explicit(&g_next_index, 1u, memory_order_relaxed);   /* index 0 = null */
    g_comp_count = 0;
    g_empty_arch = arch_create(NULL, 0);
    if (!g_empty_arch) return false;
    g_cmd_count = sc_jobs_thread_slots() + 1;
    if (g_cmd_count > ECS_CMD_MAX_BUFS) g_cmd_count = ECS_CMD_MAX_BUFS;
    for (uint32_t i = 0; i < ECS_CMD_MAX_BUFS; ++i) {
        memset(&g_cmd[i], 0, sizeof(g_cmd[i]));
        atomic_flag_clear(&g_cmd[i].lock);
    }
    g_inited = true;
    SC_CC.transform      = SC_ECS_REGISTER(sc_c_transform);
    SC_CC.prev_transform = SC_ECS_REGISTER(sc_c_prev_transform);
    SC_CC.velocity       = SC_ECS_REGISTER(sc_c_velocity);
    SC_CC.lifetime       = SC_ECS_REGISTER(sc_c_lifetime);
    SC_CC.health         = SC_ECS_REGISTER(sc_c_health);
    SC_CC.faction        = SC_ECS_REGISTER(sc_c_faction);
    return true;
}

void sc_ecs_shutdown(void)
{
    ECS_MAIN_ONLY();
    if (!g_inited) return;
    uint32_t leaked_queries = 0;
    while (g_queries) { sc_query *n = g_queries->next; query_free(g_queries); g_queries = n; leaked_queries++; }
    if (leaked_queries) sc_log(SC_LOG_DEBUG, "ecs", "shutdown freed %u queries still alive", leaked_queries);
    for (uint32_t i = 0; i < g_arch_count; ++i) arch_destroy(g_archs[i]);
    SC_FREE(g_archs); g_archs = NULL; g_arch_count = g_arch_cap = 0; g_empty_arch = NULL;
    chunk_slabs_release();
    SC_FREE(g_records); g_records = NULL; g_record_cap = 0;
    SC_FREE(g_free); g_free = NULL; g_free_count = g_free_cap = 0;
    SC_FREE(g_pending); g_pending = NULL; g_pending_count = g_pending_cap = 0;
    SC_FREE(g_systems); g_systems = NULL; g_system_count = g_system_cap = 0; g_system_seq = 0;
    for (uint32_t i = 0; i < ECS_CMD_MAX_BUFS; ++i) {
        SC_FREE(g_cmd[i].data);
        memset(&g_cmd[i], 0, sizeof(g_cmd[i]));
        atomic_flag_clear(&g_cmd[i].lock);
    }
    g_cmd_count = 0;
    g_alive = 0;
    g_comp_count = 0;
    memset(&SC_CC, 0, sizeof(SC_CC));
    g_inited = false;
}

void sc_ecs_get_stats(sc_ecs_stats *out)
{
    memset(out, 0, sizeof(*out));
    out->entities = g_alive;
    out->archetypes = g_arch_count;
    for (uint32_t i = 0; i < g_arch_count; ++i) {
        out->chunks += g_archs[i]->chunk_count;
        out->chunk_bytes += (size_t)g_archs[i]->chunk_count * g_archs[i]->chunk_bytes;
    }
    for (sc_query *q = g_queries; q; q = q->next) out->queries++;
    out->systems = g_system_count;
    out->pending_destroy = g_pending_count;
}
