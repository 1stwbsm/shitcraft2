/*
 * test_qa_jobs_soak.c — Job-system soak: random job graphs for a fixed wall-clock duration.
 *
 * Owner: qa-tester (tests/qa/).
 * Thread-safety: graphs are built on main; jobs run on workers, main (help-while-waiting)
 *   and a foreign submitter thread. All shared test state is atomic.
 *
 * Each round (seeded, logged) mixes:
 *   - staged DAGs: S stages of W jobs; stage s is submitted only after stage s-1's counter
 *     drained; every job checks that the whole previous stage had finished (dependency order)
 *     and marks its own "ran" counter (exactly-once execution);
 *   - nested fan-out with waits from inside jobs (help-while-waiting), depth <= 4;
 *   - mixed priorities, including out-of-range priority values (contract: clamp to NORMAL);
 *   - full deques: single submits of 6000 jobs (> 4096-entry deque => inline overflow path)
 *     and > 16384 outstanding jobs from one thread (slot ring exhaustion => alloc helps);
 *   - parallel_for from inside jobs;
 *   - a foreign thread submitting/waiting concurrently through the injection queue;
 *   - post_main closures drained by main.
 * Duration: 60 s default (ctest label "soak"); SC_QA_SOAK_SECONDS overrides (the "threads"
 * stress variant runs 5 s under TSan).
 */
#include "sc_qa_engine.h"
#include "sc/sc_platform.h"

#define MAX_NODES 40000u

static _Atomic uint32_t g_ran[MAX_NODES];      /* executions per node this round */
static _Atomic uint32_t g_stage_done[64];      /* completed jobs per stage */
static uint32_t         g_stage_width[64];
static _Atomic uint32_t g_order_errors;
static _Atomic uint64_t g_work_sink;
static _Atomic uint64_t g_total_jobs;
static _Atomic uint32_t g_post_main_ran;

static inline void spin_work(uint32_t n)
{
    uint64_t x = n * 0x9E3779B97F4A7C15ull;
    for (uint32_t i = 0; i < n; ++i) x = x * 6364136223846793005ull + 1442695040888963407ull;
    atomic_fetch_add_explicit(&g_work_sink, x, memory_order_relaxed);
}

static sc_job_priority rand_prio(qa_rng *r)
{
    uint32_t k = qa_rng_below(r, 20);
    if (k == 0) return (sc_job_priority)(SC_JOB_PRIORITY_COUNT + 3);   /* out of range */
    return (sc_job_priority)(k % SC_JOB_PRIORITY_COUNT);
}

/* ---------------------------------------------------------------- staged DAG ------- */
typedef struct stage_job { uint32_t node, stage, work; } stage_job;

static void stage_fn(void *d)
{
    stage_job *j = (stage_job *)d;
    if (j->stage > 0) {
        uint32_t prev = atomic_load_explicit(&g_stage_done[j->stage - 1], memory_order_acquire);
        if (prev != g_stage_width[j->stage - 1]) atomic_fetch_add(&g_order_errors, 1u);
    }
    spin_work(j->work);
    atomic_fetch_add_explicit(&g_ran[j->node], 1u, memory_order_relaxed);
    atomic_fetch_add_explicit(&g_stage_done[j->stage], 1u, memory_order_release);
    atomic_fetch_add_explicit(&g_total_jobs, 1u, memory_order_relaxed);
}

/* ---------------------------------------------------------------- nested ----------- */
typedef struct nest_job {
    uint32_t node;
    uint32_t depth, fan;
    uint32_t first_child;          /* node index of first child, children contiguous */
    sc_job_priority prio;
    struct nest_job *children;     /* fan entries */
} nest_job;

static void nest_fn(void *d)
{
    nest_job *j = (nest_job *)d;
    if (j->fan) {
        sc_job_counter *c = sc_job_counter_create();
        sc_job_desc descs[8];
        for (uint32_t i = 0; i < j->fan; ++i)
            descs[i] = (sc_job_desc){ nest_fn, &j->children[i], j->children[i].prio, "qa.nest" };
        sc_jobs_submit(descs, j->fan, c);
        sc_jobs_wait(c);   /* wait from inside a job: must help, never deadlock */
        for (uint32_t i = 0; i < j->fan; ++i)
            if (atomic_load_explicit(&g_ran[j->children[i].node], memory_order_relaxed) != 1)
                atomic_fetch_add(&g_order_errors, 1u);
        sc_job_counter_destroy(c);
    } else {
        spin_work(50);
    }
    atomic_fetch_add_explicit(&g_ran[j->node], 1u, memory_order_relaxed);
    atomic_fetch_add_explicit(&g_total_jobs, 1u, memory_order_relaxed);
}

/* ---------------------------------------------------------------- flood ------------ */
typedef struct flood_ctx { uint32_t base, count; } flood_ctx;
static void flood_leaf(void *d)
{
    uint32_t node = (uint32_t)(uintptr_t)d;
    atomic_fetch_add_explicit(&g_ran[node], 1u, memory_order_relaxed);
    atomic_fetch_add_explicit(&g_total_jobs, 1u, memory_order_relaxed);
}
/* Submits `count` leaf jobs in one call from a worker (deque overflow), then waits. */
static void flood_fn(void *d)
{
    flood_ctx *f = (flood_ctx *)d;
    sc_job_desc *descs = SC_NEW_ARRAY(sc_job_desc, f->count, SC_MEM_TEMP);
    if (!descs) { atomic_fetch_add(&g_order_errors, 1u); return; }
    for (uint32_t i = 0; i < f->count; ++i)
        descs[i] = (sc_job_desc){ flood_leaf, (void *)(uintptr_t)(f->base + i), (sc_job_priority)(i % 3), "qa.flood" };
    sc_job_counter *c = sc_job_counter_create();
    sc_jobs_submit(descs, f->count, c);
    sc_jobs_wait(c);
    sc_job_counter_destroy(c);
    SC_FREE(descs);
}

/* ---------------------------------------------------------------- parallel_for ----- */
typedef struct pf_ctx { _Atomic uint32_t *hits; } pf_ctx;
static void pf_body(uint32_t b, uint32_t e, void *user)
{
    pf_ctx *p = (pf_ctx *)user;
    for (uint32_t i = b; i < e; ++i) atomic_fetch_add_explicit(&p->hits[i], 1u, memory_order_relaxed);
}
typedef struct pf_job { uint32_t base, count, batch; } pf_job;
static void pf_fn(void *d)
{
    pf_job *p = (pf_job *)d;
    pf_ctx ctx = { &g_ran[p->base] };
    sc_jobs_parallel_for(p->count, p->batch, pf_body, &ctx, SC_JOB_HIGH);
}

/* ---------------------------------------------------------------- foreign ---------- */
typedef struct foreign_ctx { _Atomic bool stop; _Atomic uint64_t jobs; _Atomic uint32_t errors; } foreign_ctx;
static _Atomic uint32_t g_foreign_hits;
static void foreign_leaf(void *d) { (void)d; atomic_fetch_add_explicit(&g_foreign_hits, 1u, memory_order_relaxed); spin_work(20); }
static int foreign_main(void *user)
{
    foreign_ctx *f = (foreign_ctx *)user;
    qa_rng r;
    qa_rng_for(&r, "foreign");
    sc_job_desc descs[64];
    while (!atomic_load(&f->stop)) {
        uint32_t n = 1 + qa_rng_below(&r, 64);
        for (uint32_t i = 0; i < n; ++i) descs[i] = (sc_job_desc){ foreign_leaf, NULL, rand_prio(&r), "qa.foreign" };
        sc_job_counter *c = sc_job_counter_create();
        uint32_t before = atomic_load(&g_foreign_hits);
        sc_jobs_submit(descs, n, c);
        sc_jobs_wait(c);
        if (atomic_load(&g_foreign_hits) - before < n) atomic_fetch_add(&f->errors, 1u);
        sc_job_counter_destroy(c);
        atomic_fetch_add(&f->jobs, n);
    }
    return 0;
}

static void post_main_fn(void *d) { (void)d; atomic_fetch_add(&g_post_main_ran, 1u); }
static void post_main_job(void *d) { sc_jobs_post_main(post_main_fn, d); }

/* ---------------------------------------------------------------- driver ----------- */
static stage_job  g_stage_jobs[MAX_NODES];
static nest_job   g_nest_pool[MAX_NODES];

/* Builds a random nested tree into g_nest_pool starting at *next. Returns the root. */
static nest_job *build_tree(qa_rng *r, uint32_t depth, uint32_t *next, uint32_t limit)
{
    if (*next >= limit) return NULL;
    nest_job *n = &g_nest_pool[*next];
    n->node = (*next)++;
    n->depth = depth;
    n->prio = rand_prio(r);
    n->fan = 0;
    n->children = NULL;
    if (depth < 4) {
        uint32_t fan = qa_rng_below(r, 6);
        if (*next + fan > limit) fan = 0;
        if (fan) {
            n->children = &g_nest_pool[*next];
            n->first_child = *next;
            /* reserve contiguous child slots, then fill them recursively */
            uint32_t first = *next;
            *next += fan;
            for (uint32_t i = 0; i < fan; ++i) {
                nest_job *c = &g_nest_pool[first + i];
                c->node = first + i;
                c->depth = depth + 1;
                c->prio = rand_prio(r);
                c->fan = 0;
                c->children = NULL;
                if (depth + 1 < 4 && qa_rng_chance(r, 50)) {
                    uint32_t f2 = qa_rng_below(r, 5);
                    if (*next + f2 <= limit && f2) {
                        c->children = &g_nest_pool[*next];
                        uint32_t first2 = *next;
                        *next += f2;
                        for (uint32_t k = 0; k < f2; ++k) {
                            nest_job *g = &g_nest_pool[first2 + k];
                            *g = (nest_job){ first2 + k, depth + 2, 0, 0, rand_prio(r), NULL };
                        }
                        c->fan = f2;
                    }
                }
            }
            n->fan = fan;
        }
    }
    return n;
}

static void t_jobs_soak(void)
{
    double secs = qa_soak_seconds(60.0);
    qa_engine_begin(QA_JOBS);
    printf("workers: %u, duration %.0f s\n", sc_jobs_worker_count(), secs);
    qa_rng r;
    qa_rng_for(&r, "jobs_soak");

    foreign_ctx fc;
    atomic_init(&fc.stop, false);
    atomic_init(&fc.jobs, 0);
    atomic_init(&fc.errors, 0);
    sc_thread *ft = sc_thread_create(foreign_main, &fc, "qa-foreign");
    QA_REQUIRE(ft);

    double t0 = qa_now_sec(), last_print = t0;
    uint64_t rounds = 0;
    uint32_t missing = 0, dup = 0, post_expected = 0;
    while (qa_now_sec() - t0 < secs) {
        for (uint32_t i = 0; i < MAX_NODES; ++i) atomic_store_explicit(&g_ran[i], 0u, memory_order_relaxed);
        uint32_t kind = qa_rng_below(&r, 10);
        uint32_t used = 0;
        if (kind < 4) {
            /* staged DAG */
            uint32_t stages = 2 + qa_rng_below(&r, 12);
            sc_job_counter *c = sc_job_counter_create();
            for (uint32_t s = 0; s < stages; ++s) {
                uint32_t w = 1 + qa_rng_below(&r, 400);
                if (used + w > MAX_NODES) w = MAX_NODES - used;
                g_stage_width[s] = w;
                atomic_store(&g_stage_done[s], 0u);
                sc_job_desc descs[400];
                for (uint32_t k = 0; k < w; ++k) {
                    g_stage_jobs[used + k] = (stage_job){ used + k, s, qa_rng_below(&r, 300) };
                    descs[k] = (sc_job_desc){ stage_fn, &g_stage_jobs[used + k], rand_prio(&r), "qa.stage" };
                }
                used += w;
                sc_jobs_submit(descs, w, c);
                sc_jobs_wait(c);
                if (!sc_job_counter_done(c)) atomic_fetch_add(&g_order_errors, 1u);
            }
            sc_job_counter_destroy(c);
        } else if (kind < 7) {
            /* forest of nested trees submitted from main */
            uint32_t trees = 1 + qa_rng_below(&r, 32);
            sc_job_desc descs[32];
            uint32_t nt = 0;
            for (uint32_t t = 0; t < trees; ++t) {
                nest_job *root = build_tree(&r, 0, &used, MAX_NODES);
                if (!root) break;
                descs[nt++] = (sc_job_desc){ nest_fn, root, root->prio, "qa.nest_root" };
            }
            sc_job_counter *c = sc_job_counter_create();
            sc_jobs_submit(descs, nt, c);
            sc_jobs_wait(c);
            sc_job_counter_destroy(c);
        } else if (kind < 8) {
            /* full deques: a worker floods its own deque past capacity (6000 > 4096) while
             * main pushes > 16384 outstanding jobs (slot ring exhaustion). */
            static flood_ctx f;
            f.base = 0;
            f.count = 6000;
            used = 6000 + 20000;
            sc_job_counter *c = sc_job_counter_create();
            sc_job_desc fd = { flood_fn, &f, SC_JOB_HIGH, "qa.flood" };
            sc_jobs_submit(&fd, 1, c);
            static sc_job_desc big[20000];
            for (uint32_t i = 0; i < 20000; ++i)
                big[i] = (sc_job_desc){ flood_leaf, (void *)(uintptr_t)(6000 + i), rand_prio(&r), "qa.big" };
            sc_jobs_submit(big, 20000, c);
            sc_jobs_wait(c);
            sc_job_counter_destroy(c);
        } else if (kind < 9) {
            /* parallel_for nested in jobs, writing disjoint g_ran ranges */
            static pf_job pj[8];
            sc_job_desc descs[8];
            uint32_t n = 1 + qa_rng_below(&r, 8);
            for (uint32_t i = 0; i < n; ++i) {
                uint32_t cnt = 1 + qa_rng_below(&r, 4000);
                pj[i] = (pf_job){ used, cnt, qa_rng_below(&r, 64) };
                used += cnt;
                descs[i] = (sc_job_desc){ pf_fn, &pj[i], rand_prio(&r), "qa.pf" };
            }
            sc_job_counter *c = sc_job_counter_create();
            sc_jobs_submit(descs, n, c);
            sc_jobs_wait(c);
            sc_job_counter_destroy(c);
        } else {
            /* post_main from workers, drained on main */
            uint32_t n = 1 + qa_rng_below(&r, 200);
            sc_job_desc descs[200];
            for (uint32_t i = 0; i < n; ++i) descs[i] = (sc_job_desc){ post_main_job, NULL, rand_prio(&r), "qa.post" };
            sc_job_counter *c = sc_job_counter_create();
            sc_jobs_submit(descs, n, c);
            sc_jobs_wait(c);
            sc_job_counter_destroy(c);
            post_expected += n;
            sc_jobs_drain_main(0);
            if (atomic_load(&g_post_main_ran) != post_expected) {
                QA__FAIL("post_main: %u ran, %u expected", atomic_load(&g_post_main_ran), post_expected);
                post_expected = atomic_load(&g_post_main_ran);
            }
        }
        for (uint32_t i = 0; i < used; ++i) {
            uint32_t v = atomic_load_explicit(&g_ran[i], memory_order_relaxed);
            if (v == 0) missing++;
            else if (v > 1) dup++;
        }
        if (missing || dup) {
            QA__FAIL("round %llu (kind %u, %u nodes): %u jobs never ran, %u ran more than once",
                     (unsigned long long)rounds, kind, used, missing, dup);
            break;
        }
        rounds++;
        if (qa_now_sec() - last_print > 10.0) {
            last_print = qa_now_sec();
            printf("  t=%.0fs rounds %llu, jobs %llu, foreign jobs %llu\n", last_print - t0,
                   (unsigned long long)rounds, (unsigned long long)atomic_load(&g_total_jobs),
                   (unsigned long long)atomic_load(&fc.jobs));
            fflush(stdout);
        }
    }
    atomic_store(&fc.stop, true);
    sc_thread_join(ft);

    sc_jobs_stats st;
    sc_jobs_get_stats(&st);
    printf("rounds %llu, test jobs %llu, foreign jobs %llu; engine: executed %llu, stolen %llu, "
           "inline_overflow %llu, sleeps %llu\n",
           (unsigned long long)rounds, (unsigned long long)atomic_load(&g_total_jobs),
           (unsigned long long)atomic_load(&fc.jobs), (unsigned long long)st.executed,
           (unsigned long long)st.stolen, (unsigned long long)st.inline_overflow, (unsigned long long)st.sleeps);
    QA_CHECK_EQ(atomic_load(&g_order_errors), 0);
    QA_CHECK_EQ(atomic_load(&fc.errors), 0);
    QA_CHECK(rounds > 0);
    QA_CHECK(atomic_load(&fc.jobs) > 0);
    qa_engine_end();
}

int main(int argc, char **argv)
{
    qa_init(argc, argv);
    static const qa_test k_tests[] = { QA_TEST(t_jobs_soak) };
    return qa_run(k_tests, QA_COUNT(k_tests));
}
