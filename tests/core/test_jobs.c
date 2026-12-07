/*
 * test_jobs.c — Job system tests: 10k jobs with dependencies (staged + nested fan-out with
 *               waits inside jobs), 1M tiny jobs, parallel_for exact coverage, main-thread
 *               post queue, IO thread, foreign-thread submit/wait, re-initialisation.
 *               Run under ASan/UBSan (debug preset) and TSan (tsan preset, label "threads").
 *
 * Owner: engine-core (tests/core/).
 * Thread-safety: exercises the job system from main, workers and a raw foreign thread.
 */
#include "sc_test.h"
#include "sc/sc_jobs.h"
#include "sc/sc_platform.h"
#include "platform/platform_private.h"

#if defined(SC_SANITIZED)
#  define TINY_JOBS 200000u    /* sanitizers are ~10-50x slower; keep CI time sane */
#else
#  define TINY_JOBS 1000000u
#endif

/* ---------------------------------------------------------------- staged deps ------- */
#define STAGE_N 5000u
static uint32_t g_stage_a[STAGE_N], g_stage_b[STAGE_N];

static void stage_a_job(void *d)
{
    uint32_t i = (uint32_t)(uintptr_t)d;
    g_stage_a[i] = i * 3u + 1u;
}
static void stage_b_job(void *d)
{
    uint32_t i = (uint32_t)(uintptr_t)d;
    /* depends on A of a *different* index: only safe because A fully completed */
    g_stage_b[i] = g_stage_a[(i * 7u) % STAGE_N] + 1u;
}

static void test_staged_dependencies(void)
{
    static sc_job_desc descs[STAGE_N];
    sc_job_counter *ca = sc_job_counter_create(), *cb = sc_job_counter_create();
    for (uint32_t i = 0; i < STAGE_N; ++i)
        descs[i] = (sc_job_desc){ stage_a_job, (void *)(uintptr_t)i, SC_JOB_NORMAL, "stage_a" };
    sc_jobs_submit(descs, STAGE_N, ca);
    sc_jobs_wait(ca);
    CHECK(sc_job_counter_done(ca));
    for (uint32_t i = 0; i < STAGE_N; ++i)
        descs[i] = (sc_job_desc){ stage_b_job, (void *)(uintptr_t)i, SC_JOB_HIGH, "stage_b" };
    sc_jobs_submit(descs, STAGE_N, cb);
    sc_jobs_wait(cb);
    uint32_t bad = 0;
    for (uint32_t i = 0; i < STAGE_N; ++i) bad += g_stage_b[i] != ((i * 7u) % STAGE_N) * 3u + 2u;
    CHECK_EQ_INT(bad, 0);
    sc_job_counter_destroy(ca);
    sc_job_counter_destroy(cb);
}

/* ---------------------------------------------------------------- nested fan-out ---- */
#define PARENTS 100u
#define CHILDREN 100u   /* 100 parents x 100 children = 10k child jobs + 100 parents */
static _Atomic uint32_t g_child_runs;
static uint32_t g_parent_sum[PARENTS];

typedef struct child_arg { uint32_t *slot; uint32_t value; } child_arg;
static void child_job(void *d)
{
    child_arg *a = (child_arg *)d;
    *a->slot = a->value;
    atomic_fetch_add_explicit(&g_child_runs, 1u, memory_order_relaxed);
}

static void parent_job(void *d)
{
    uint32_t p = (uint32_t)(uintptr_t)d;
    uint32_t results[CHILDREN];
    child_arg args[CHILDREN];
    sc_job_desc descs[CHILDREN];
    for (uint32_t i = 0; i < CHILDREN; ++i) {
        args[i] = (child_arg){ &results[i], p * 1000u + i };
        descs[i] = (sc_job_desc){ child_job, &args[i], (sc_job_priority)(i % 3u), "child" };
    }
    sc_job_counter *c = sc_job_counter_create();
    sc_jobs_submit(descs, CHILDREN, c);
    sc_jobs_wait(c);   /* nested wait inside a job: helps instead of blocking */
    sc_job_counter_destroy(c);
    uint32_t sum = 0;
    for (uint32_t i = 0; i < CHILDREN; ++i) sum += results[i];
    g_parent_sum[p] = sum;
}

static void test_nested_fanout(void)
{
    sc_job_desc descs[PARENTS];
    for (uint32_t p = 0; p < PARENTS; ++p)
        descs[p] = (sc_job_desc){ parent_job, (void *)(uintptr_t)p, SC_JOB_NORMAL, "parent" };
    sc_job_counter *c = sc_job_counter_create();
    sc_jobs_submit(descs, PARENTS, c);
    sc_jobs_wait(c);
    sc_job_counter_destroy(c);
    CHECK_EQ_INT(atomic_load(&g_child_runs), PARENTS * CHILDREN);
    uint32_t bad = 0;
    for (uint32_t p = 0; p < PARENTS; ++p)
        bad += g_parent_sum[p] != p * 1000u * CHILDREN + CHILDREN * (CHILDREN - 1u) / 2u;
    CHECK_EQ_INT(bad, 0);
}

/* ---------------------------------------------------------------- 1M tiny jobs ------ */
static _Atomic uint64_t g_tiny;
static void tiny_job(void *d) { atomic_fetch_add_explicit(&g_tiny, (uint64_t)(uintptr_t)d, memory_order_relaxed); }

static void test_million_tiny(void)
{
    enum { BATCH = 1024 };
    sc_job_desc descs[BATCH];
    for (uint32_t i = 0; i < BATCH; ++i) descs[i] = (sc_job_desc){ tiny_job, (void *)(uintptr_t)1, SC_JOB_HIGH, "tiny" };
    sc_job_counter *c = sc_job_counter_create();
    uint64_t t0 = sc_time_ticks();
    for (uint32_t done = 0; done < TINY_JOBS; done += BATCH) sc_jobs_submit(descs, BATCH, c);
    sc_jobs_wait(c);
    double ms = sc_time_ticks_to_sec(sc_time_ticks() - t0) * 1000.0;
    sc_job_counter_destroy(c);
    uint64_t expect = ((TINY_JOBS + BATCH - 1) / BATCH) * (uint64_t)BATCH;
    CHECK_EQ_INT(atomic_load(&g_tiny), expect);
    printf("  %llu tiny jobs in %.1f ms (%.0f ns/job wall, %u workers)\n", (unsigned long long)expect, ms,
           ms * 1e6 / (double)expect, sc_jobs_worker_count());
}

/* ---------------------------------------------------------------- parallel_for ------ */
static _Atomic uint8_t g_hits[100003];
static void pf_fn(uint32_t b, uint32_t e, void *user)
{
    (void)user;
    for (uint32_t i = b; i < e; ++i) atomic_fetch_add_explicit(&g_hits[i], 1u, memory_order_relaxed);
}

static void test_parallel_for(void)
{
    const uint32_t counts[] = { 1, 7, 64, 1000, 100003 };
    const uint32_t batches[] = { 0, 1, 3, 64, 200000 };
    for (size_t ci = 0; ci < SC_ARRAY_COUNT(counts); ++ci) {
        for (size_t bi = 0; bi < SC_ARRAY_COUNT(batches); ++bi) {
            uint32_t n = counts[ci];
            for (uint32_t i = 0; i < n; ++i) atomic_store(&g_hits[i], 0);
            sc_jobs_parallel_for(n, batches[bi], pf_fn, NULL, SC_JOB_HIGH);
            uint32_t bad = 0;
            for (uint32_t i = 0; i < n; ++i) bad += atomic_load(&g_hits[i]) != 1;
            if (bad) printf("  count %u batch %u: %u indices wrong\n", n, batches[bi], bad);
            CHECK_EQ_INT(bad, 0);
        }
    }
    sc_jobs_parallel_for(0, 4, pf_fn, NULL, SC_JOB_LOW);   /* no-op */
}

/* ---------------------------------------------------------------- main post / IO ---- */
static uint32_t g_main_order[64];
static uint32_t g_main_count;   /* main thread only */
static void on_main(void *d)
{
    CHECK(sc_core_is_main_thread());
    g_main_order[g_main_count++ % 64] = (uint32_t)(uintptr_t)d;
}
static void post_job(void *d) { sc_jobs_post_main(on_main, d); }

static _Atomic uint32_t g_io_runs;
static _Atomic int      g_io_on_main;
static void io_fn(void *d)
{
    (void)d;
    if (sc_core_is_main_thread()) atomic_store(&g_io_on_main, 1);
    sc_sleep_ms(1);   /* blocking is fine on the IO thread */
    atomic_fetch_add(&g_io_runs, 1u);
}

static void test_post_main_and_io(void)
{
    sc_job_desc descs[32];
    for (uint32_t i = 0; i < 32; ++i) descs[i] = (sc_job_desc){ post_job, (void *)(uintptr_t)i, SC_JOB_NORMAL, "post" };
    sc_job_counter *c = sc_job_counter_create();
    sc_jobs_submit(descs, 32, c);
    sc_jobs_wait(c);
    sc_job_counter_destroy(c);
    CHECK_EQ_INT(g_main_count, 0);   /* nothing runs until drained */
    sc_jobs_drain_main(10);
    CHECK_EQ_INT(g_main_count, 10);
    sc_jobs_drain_main(0);
    CHECK_EQ_INT(g_main_count, 32);
    uint32_t seen = 0;
    for (uint32_t i = 0; i < 32; ++i) seen |= 1u << g_main_order[i];
    CHECK(seen == 0xFFFFFFFFu);

    for (int i = 0; i < 20; ++i) sc_io_submit(io_fn, NULL);
    for (int spin = 0; spin < 5000 && atomic_load(&g_io_runs) < 20; ++spin) sc_sleep_ms(1);
    CHECK_EQ_INT(atomic_load(&g_io_runs), 20);
    CHECK_EQ_INT(atomic_load(&g_io_on_main), 0);
}

/* ---------------------------------------------------------------- foreign thread ---- */
static _Atomic uint32_t g_foreign_runs;
static void foreign_job(void *d) { (void)d; atomic_fetch_add(&g_foreign_runs, 1u); }
static int foreign_main(void *user)
{
    (void)user;
    CHECK_EQ_INT(sc_jobs_thread_index(), -1);
    sc_job_desc descs[500];
    for (int i = 0; i < 500; ++i) descs[i] = (sc_job_desc){ foreign_job, NULL, (sc_job_priority)(i % 3), "foreign" };
    sc_job_counter *c = sc_job_counter_create();
    for (int r = 0; r < 4; ++r) sc_jobs_submit(descs, 500, c);
    sc_jobs_wait(c);   /* foreign threads help by popping the inject queue and stealing */
    sc_job_counter_destroy(c);
    return 0;
}

static void test_foreign_thread(void)
{
    sc_thread *t = sc_thread_create(foreign_main, NULL, "foreign");
    sc_thread_join(t);
    CHECK_EQ_INT(atomic_load(&g_foreign_runs), 2000);
}

/* ---------------------------------------------------------------- misc -------------- */
static void test_thread_index_and_reinit(void)
{
    CHECK_EQ_INT(sc_jobs_thread_index(), 0);
    CHECK(sc_jobs_worker_count() >= 2);
    sc_jobs_stats st;
    sc_jobs_get_stats(&st);
    printf("  stats: executed %llu, stolen %llu, inline overflow %llu, sleeps %llu\n",
           (unsigned long long)st.executed, (unsigned long long)st.stolen,
           (unsigned long long)st.inline_overflow, (unsigned long long)st.sleeps);
    sc_jobs_shutdown();
    /* Not running: submit/parallel_for degrade to synchronous execution. */
    atomic_store(&g_tiny, 0);
    sc_job_desc d = { tiny_job, (void *)(uintptr_t)5, SC_JOB_LOW, "sync" };
    sc_jobs_submit(&d, 1, NULL);
    CHECK_EQ_INT(atomic_load(&g_tiny), 5);
    CHECK(sc_jobs_init(3));
    CHECK_EQ_INT(sc_jobs_worker_count(), 3);
    sc_job_counter *c = sc_job_counter_create();
    sc_jobs_submit(&d, 1, c);
    sc_jobs_wait(c);
    sc_job_counter_destroy(c);
    CHECK_EQ_INT(atomic_load(&g_tiny), 10);
}

int main(int argc, char **argv)
{
    test_init(argc, argv);
    CHECK(sc_jobs_init(0));
    RUN(test_staged_dependencies);
    RUN(test_nested_fanout);
    RUN(test_million_tiny);
    RUN(test_parallel_for);
    RUN(test_post_main_and_io);
    RUN(test_foreign_thread);
    RUN(test_thread_index_and_reinit);
    sc_jobs_shutdown();
    return test_finish();
}
