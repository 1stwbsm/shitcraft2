/*
 * repro_cmd_race.c — Regression for the Lead review BLOCKING finding: an unjoined (async) LOW
 *                    job keeps appending to its thread's ECS command buffer while main runs
 *                    sc_ecs_cmd_flush. Before the per-buffer lock + detach-swap this was a
 *                    heap use-after-free under ASan and a data race under TSan.
 *                    Also checks that command-buffer creates recycle destroyed indices
 *                    (bounded index space under create/destroy churn).
 *
 * Owner: engine-core (tests/ecs/).
 * Thread-safety: main thread + job workers (async producers).
 */
#include "sc_test.h"
#include "ecs/ecs_private.h"
#include "sc/sc_ecs.h"
#include "sc/sc_jobs.h"
#include "core/atomic.h"
#include "platform/platform_private.h"

typedef struct r_val { uint32_t v; } r_val;
static sc_component_id VAL;
static SC_ATOMIC(int) g_stop;
static SC_ATOMIC(uint32_t) g_recorded;
static SC_ATOMIC(uint32_t) g_epoch;   /* bumped by main after each flush */

static void producer(void *user)
{
    (void)user;
    /* Bounded so a slow (sanitized) main thread cannot be buried under commands. */
    for (int batch = 0; batch < 2000 && !atomic_load_explicit(&g_stop, memory_order_acquire); ++batch) {
        sc_ecs_cmd *cb = sc_ecs_cmd_get();
        for (int i = 0; i < 8; ++i) {
            sc_entity e = sc_ecs_cmd_create(cb, &VAL, 1);
            if (e) {
                r_val v = { (uint32_t)i };
                sc_ecs_cmd_set(cb, e, VAL, &v);
                sc_ecs_cmd_destroy(cb, e);
                atomic_fetch_add_explicit(&g_recorded, 1u, memory_order_relaxed);
            }
        }
        /* Pace to main: wait for the next flush so every flush races fresh appends. */
        uint32_t ep = atomic_load_explicit(&g_epoch, memory_order_relaxed);
        while (atomic_load_explicit(&g_epoch, memory_order_relaxed) == ep &&
               !atomic_load_explicit(&g_stop, memory_order_relaxed)) sc_cpu_pause();
    }
}

static void test_async_producers_vs_flush(void)
{
    enum { PRODUCERS = 4 };
    sc_job_counter *c = sc_job_counter_create();
    sc_job_desc d[PRODUCERS];
    for (int i = 0; i < PRODUCERS; ++i) d[i] = (sc_job_desc){ producer, NULL, SC_JOB_LOW, "repro.producer" };
    sc_jobs_submit(d, PRODUCERS, c);
    /* Flush repeatedly while the producers are still running (never joined in between). */
    uint32_t flushes = 0;
    /* On a loaded machine main can finish every flush before a worker wakes, which would test
     * nothing: count flushes only once a producer is appending (ctest TIMEOUT bounds this). */
    while (!atomic_load_explicit(&g_recorded, memory_order_relaxed)) sc_thread_yield();
    while (!sc_job_counter_done(c) && flushes < 500) {
        sc_ecs_cmd_flush();
        sc_ecs_flush_destroyed();
        flushes++;
        atomic_fetch_add_explicit(&g_epoch, 1u, memory_order_relaxed);
    }
    atomic_store_explicit(&g_stop, 1, memory_order_release);
    sc_jobs_wait(c);
    printf("  %u flushes overlapped the async producers\n", flushes);
    sc_job_counter_destroy(c);
    sc_ecs_cmd_flush();
    sc_ecs_flush_destroyed();
    sc_ecs_stats st;
    sc_ecs_get_stats(&st);
    CHECK(st.entities == 0);
    CHECK(atomic_load(&g_recorded) > 0);
}

static void test_cmd_create_recycles(void)
{
    /* Main-thread command buffer: create+destroy churn must reuse indices instead of growing
     * the index space forever. */
    sc_ecs_cmd *cb = sc_ecs_cmd_get();
    uint32_t max_idx = 0, max_early = 0;
    for (int round = 0; round < 2000; ++round) {
        if (round == 10) max_early = max_idx;
        for (int i = 0; i < 16; ++i) {
            sc_entity e = sc_ecs_cmd_create(cb, &VAL, 1);
            CHECK(e != SC_ENTITY_NULL);
            if (SC_ENTITY_INDEX(e) > max_idx) max_idx = SC_ENTITY_INDEX(e);
            sc_ecs_cmd_destroy(cb, e);
        }
        sc_ecs_cmd_flush();
        sc_ecs_flush_destroyed();
    }
    sc_ecs_cmd_flush();   /* refill reserves once more; nothing pending */
    /* 32000 creates; with recycling the index space stops growing after the first rounds
     * (without it, every create took a fresh index: +16 per round). */
    CHECK(max_idx == max_early);
    printf("  max index after 10 rounds %u, after 2000 rounds (32000 cmd creates) %u\n", max_early, max_idx);
}

int main(int argc, char **argv)
{
    test_init(argc, argv);
    CHECK(sc_jobs_init(0));
    CHECK(sc_ecs_init());
    VAL = SC_ECS_REGISTER(r_val);
    RUN(test_async_producers_vs_flush);
    RUN(test_cmd_create_recycles);
    sc_ecs_shutdown();
    sc_jobs_shutdown();
    return test_finish();
}
