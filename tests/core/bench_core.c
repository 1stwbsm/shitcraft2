/*
 * bench_core.c — Job system microbenchmarks against docs/perf/BUDGETS.md / engine-core bar:
 *                job submit+execute overhead < 1 µs per job. Budgets are asserted only in
 *                non-sanitized builds (relwithdebinfo/release presets); sanitized builds just
 *                print numbers.
 *
 * Owner: engine-core (tests/core/).
 * Thread-safety: main thread drives the job system.
 */
#include "sc_test.h"
#include "sc/sc_jobs.h"

static _Atomic uint64_t g_sink;
static void empty_job(void *d) { (void)d; }
static void tiny_job(void *d) { atomic_fetch_add_explicit(&g_sink, 1u, memory_order_relaxed); (void)d; }

static double now_ms(void) { return sc_time_now() * 1000.0; }

static double bench_batch(sc_job_fn fn, uint32_t total, uint32_t batch)
{
    sc_job_desc *descs = SC_NEW_ARRAY(sc_job_desc, batch, SC_MEM_TEMP);
    for (uint32_t i = 0; i < batch; ++i) descs[i] = (sc_job_desc){ fn, NULL, SC_JOB_HIGH, "bench" };
    sc_job_counter *c = sc_job_counter_create();
    double best = 1e30;
    for (int rep = 0; rep < 5; ++rep) {
        double t0 = now_ms();
        for (uint32_t done = 0; done < total; done += batch) sc_jobs_submit(descs, batch, c);
        sc_jobs_wait(c);
        double ns = (now_ms() - t0) * 1e6 / (double)total;
        if (ns < best) best = ns;
    }
    sc_job_counter_destroy(c);
    SC_FREE(descs);
    return best;
}

static double bench_submit_only(uint32_t total)
{
    /* Cost on the submitting thread alone: submit in chunks while workers drain. */
    enum { BATCH = 256 };
    sc_job_desc descs[BATCH];
    for (uint32_t i = 0; i < BATCH; ++i) descs[i] = (sc_job_desc){ empty_job, NULL, SC_JOB_NORMAL, "bench" };
    sc_job_counter *c = sc_job_counter_create();
    double submit_ms = 0;
    for (uint32_t done = 0; done < total; done += BATCH) {
        double t0 = now_ms();
        sc_jobs_submit(descs, BATCH, c);
        submit_ms += now_ms() - t0;
        if ((done & 4095u) == 0) sc_jobs_wait(c);   /* keep queues from overflowing */
    }
    sc_jobs_wait(c);
    sc_job_counter_destroy(c);
    return submit_ms * 1e6 / (double)total;
}

static double bench_roundtrip(uint32_t iters)
{
    sc_job_desc d = { empty_job, NULL, SC_JOB_HIGH, "rt" };
    sc_job_counter *c = sc_job_counter_create();
    double t0 = now_ms();
    for (uint32_t i = 0; i < iters; ++i) { sc_jobs_submit(&d, 1, c); sc_jobs_wait(c); }
    double ns = (now_ms() - t0) * 1e6 / (double)iters;
    sc_job_counter_destroy(c);
    return ns;
}

typedef struct pf_ctx { float *a; } pf_ctx;
static void pf_body(uint32_t b, uint32_t e, void *user)
{
    float *a = ((pf_ctx *)user)->a;
    for (uint32_t i = b; i < e; ++i) a[i] = a[i] * 1.0001f + 0.5f;
}

int main(int argc, char **argv)
{
    test_init(argc, argv);
    sc_log_set_level(SC_LOG_WARN);
    CHECK(sc_jobs_init(0));
    uint32_t workers = sc_jobs_worker_count();
    double empty_ns = bench_batch(empty_job, 1000000, 1024);
    double tiny_ns = bench_batch(tiny_job, 1000000, 1024);
    double submit_ns = bench_submit_only(1000000);
    double rt_ns = bench_roundtrip(20000);

    enum { PF_N = 1 << 22 };
    float *arr = SC_NEW_ARRAY(float, PF_N, SC_MEM_TEMP);
    for (uint32_t i = 0; i < PF_N; ++i) arr[i] = (float)i;
    pf_ctx pc = { arr };
    double t0 = now_ms();
    pf_body(0, PF_N, &pc);
    double serial_ms = now_ms() - t0;
    double par_ms = 1e30;
    for (int r = 0; r < 5; ++r) {
        t0 = now_ms();
        sc_jobs_parallel_for(PF_N, 16384, pf_body, &pc, SC_JOB_HIGH);
        double ms = now_ms() - t0;
        if (ms < par_ms) par_ms = ms;
    }
    SC_FREE(arr);

    printf("BENCH jobs: workers=%u\n", workers);
    printf("BENCH jobs: empty job submit+execute (batched 1024, 1M jobs)  %7.1f ns/job\n", empty_ns);
    printf("BENCH jobs: tiny job (atomic add) submit+execute             %7.1f ns/job\n", tiny_ns);
    printf("BENCH jobs: submit cost on submitting thread                 %7.1f ns/job\n", submit_ns);
    printf("BENCH jobs: single job round trip (submit 1 + wait)          %7.1f ns\n", rt_ns);
    printf("BENCH jobs: parallel_for 4M floats: serial %.2f ms, parallel %.2f ms (%.1fx)\n",
           serial_ms, par_ms, serial_ms / par_ms);
#if !defined(SC_SANITIZED) && !defined(SC_DEBUG)
    CHECK(empty_ns < 1000.0);    /* budget: < 1 µs per job */
    CHECK(submit_ns < 1000.0);
    CHECK(rt_ns < 20000.0);
#else
    printf("BENCH jobs: sanitized/debug build: budgets reported, not enforced\n");
#endif
    sc_jobs_shutdown();
    return test_finish();
}
