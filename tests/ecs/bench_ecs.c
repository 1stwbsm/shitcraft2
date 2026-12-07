/*
 * bench_ecs.c — ECS iteration benchmark vs. a hand-written SoA loop (engine-core bar: ECS
 *               iteration within 1.5x of hand-written SoA), plus create/destroy throughput.
 *               Budgets asserted only in non-sanitized, non-debug builds.
 *
 * Owner: engine-core (tests/ecs/).
 * Thread-safety: main thread (plus the parallel variant on job workers).
 */
#include "sc_test.h"
#include "ecs/ecs_private.h"
#include "sc/sc_ecs.h"
#include "sc/sc_jobs.h"

#define N 1000000u

static void integrate(sc_c_transform *restrict t, const sc_c_velocity *restrict v, uint32_t n, float dt)
{
    for (uint32_t i = 0; i < n; ++i) {
        t[i].xf.pos.x += v[i].linear.x * dt;
        t[i].xf.pos.y += v[i].linear.y * dt;
        t[i].xf.pos.z += v[i].linear.z * dt;
    }
}

static void chunk_fn(const sc_ecs_chunk_view *view, void *user)
{
    (void)user;
    integrate((sc_c_transform *)view->columns[0], (const sc_c_velocity *)view->columns[1], view->count, SC_TICK_DT);
}

static double now_ms(void) { return sc_time_now() * 1000.0; }

int main(int argc, char **argv)
{
    test_init(argc, argv);
    sc_log_set_level(SC_LOG_WARN);
    CHECK(sc_jobs_init(0));
    CHECK(sc_ecs_init());

    sc_c_transform *ht = SC_NEW_ARRAY(sc_c_transform, N, SC_MEM_TEMP);
    sc_c_velocity *hv = SC_NEW_ARRAY(sc_c_velocity, N, SC_MEM_TEMP);
    sc_component_id comps[2] = { SC_CC.transform, SC_CC.velocity };
    double t0 = now_ms();
    for (uint32_t i = 0; i < N; ++i) {
        sc_entity e = sc_ecs_create(comps, 2);
        sc_c_velocity *v = (sc_c_velocity *)sc_ecs_get(e, SC_CC.velocity);
        v->linear = (sc_vec3){ 1.0f, (float)(i & 7), -1.0f };
        memset(&ht[i], 0, sizeof(ht[i]));
        hv[i] = *v;
    }
    double create_ms = now_ms() - t0;

    sc_query_desc d;
    memset(&d, 0, sizeof(d));
    d.all[0] = SC_CC.transform;
    d.all[1] = SC_CC.velocity;
    d.all_count = 2;
    sc_query *q = sc_ecs_query_create(&d);

    /* Each variant is timed in its own loop (best of 15) so one variant's cache state
     * (e.g. lines left dirty in other cores by the parallel pass) does not skew another. */
    double best_soa = 1e30, best_ecs = 1e30, best_par = 1e30;
    for (int rep = 0; rep < 15; ++rep) {
        t0 = now_ms();
        integrate(ht, hv, N, SC_TICK_DT);
        double ms = now_ms() - t0;
        if (ms < best_soa) best_soa = ms;
    }
    for (int rep = 0; rep < 15; ++rep) {
        t0 = now_ms();
        sc_ecs_query_each_chunk(q, chunk_fn, NULL);
        double ms = now_ms() - t0;
        if (ms < best_ecs) best_ecs = ms;
    }
    for (int rep = 0; rep < 15; ++rep) {
        t0 = now_ms();
        sc_ecs_query_each_chunk_parallel(q, chunk_fn, NULL);
        double ms = now_ms() - t0;
        if (ms < best_par) best_par = ms;
    }
    /* keep results observable */
    volatile float sinkf = ht[N - 1].xf.pos.x;
    (void)sinkf;

    sc_ecs_stats st;
    sc_ecs_get_stats(&st);
    t0 = now_ms();
    sc_ecs_query_destroy(q);
    sc_ecs_shutdown();   /* bulk teardown */
    double teardown_ms = now_ms() - t0;
    SC_FREE(ht);
    SC_FREE(hv);

    double ratio = best_ecs / best_soa;
    printf("BENCH ecs: %u entities (Transform+Velocity), %u chunks of 16 KiB\n", N, st.chunks);
    printf("BENCH ecs: create %.1f ms (%.0f ns/entity), teardown %.1f ms\n", create_ms, create_ms * 1e6 / N, teardown_ms);
    printf("BENCH ecs: hand SoA loop      %.3f ms\n", best_soa);
    printf("BENCH ecs: ECS chunk query    %.3f ms  (%.2fx of hand SoA; budget <= 1.5x)\n", best_ecs, ratio);
    printf("BENCH ecs: ECS parallel query %.3f ms  (%.1fx faster than serial ECS, %u workers)\n",
           best_par, best_ecs / best_par, sc_jobs_worker_count());
#if !defined(SC_SANITIZED) && !defined(SC_DEBUG)
    CHECK(ratio <= 1.5);
#else
    printf("BENCH ecs: sanitized/debug build: budgets reported, not enforced\n");
#endif
    sc_jobs_shutdown();
    return test_finish();
}
