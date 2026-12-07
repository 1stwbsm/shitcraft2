/*
 * repro_ecs_review.c — Regressions for Lead review findings (M1 engine-core):
 *   - repro_ecs_oob: a failed sc_ecs_create on a fresh index must not put that index on the
 *     free list (the next create read its record out of bounds).
 *   - repro_query_stale: a query iterated from a worker job must see archetypes created on
 *     main after the query was created (queries are now updated eagerly in arch_create).
 *
 * Owner: engine-core (tests/ecs/).
 * Thread-safety: main thread + one job.
 */
#include "sc_test.h"
#include "ecs/ecs_private.h"
#include "sc/sc_ecs.h"
#include "sc/sc_jobs.h"

typedef struct q_a { uint32_t v; } q_a;
typedef struct q_b { float f; } q_b;
typedef struct q_c { double d; } q_c;
static sc_component_id QA, QB, QC;

static void test_failed_create_no_oob(void)
{
    sc_component_id bad = (sc_component_id)(SC_MAX_COMPONENTS - 1);   /* never registered */
    /* Fill indices up to the end of the initial record array (1024 records), so the next fresh
     * index has no record yet; the failed create then used to put it on the free list and the
     * following create read g_records[1024] out of bounds (ASan heap-buffer-overflow). */
    {   /* allocate the free list (the old bug only pushed when it had capacity) */
        sc_entity t = sc_ecs_create(&QA, 1);
        sc_ecs_destroy(t);
        sc_ecs_flush_destroyed();
    }
    static sc_entity fill[1100];
    uint32_t nfill = 0;
    while (nfill < 1100) {
        fill[nfill] = sc_ecs_create(&QA, 1);
        CHECK(fill[nfill] != SC_ENTITY_NULL);
        if (SC_ENTITY_INDEX(fill[nfill++]) >= 1023u) break;
    }
    for (int i = 0; i < 4; ++i) CHECK(sc_ecs_create(&bad, 1) == SC_ENTITY_NULL);
    /* The debug heap's guard bytes hide the OOB read from ASan, but the generation read from
     * past the array end shows up: a never-used index must come back with generation 1. */
    {
        sc_entity f = sc_ecs_create(&QA, 1);
        CHECK(f != SC_ENTITY_NULL);
        CHECK_EQ_INT(SC_ENTITY_GEN(f), 1);
        sc_ecs_destroy(f);
    }
    /* Next creates must succeed and be valid. */
    for (int i = 0; i < 4; ++i) {
        sc_entity e = sc_ecs_create(&QA, 1);
        CHECK(e != SC_ENTITY_NULL && sc_ecs_alive(e) && SC_ENTITY_GEN(e) >= 1);
        sc_ecs_destroy(e);
    }
    for (uint32_t i = 0; i < nfill; ++i) sc_ecs_destroy(fill[i]);
    sc_ecs_flush_destroyed();
    /* A failed create on a recycled index gives the index back (no leak of reusable ids). */
    CHECK(sc_ecs_create(&bad, 1) == SC_ENTITY_NULL);
    sc_entity e = sc_ecs_create(&QA, 1);
    CHECK(e != SC_ENTITY_NULL);
    sc_ecs_destroy(e);
    sc_ecs_flush_destroyed();
}

typedef struct iter_job { sc_query *q; uint32_t seen; } iter_job;
static void count_chunk(const sc_ecs_chunk_view *v, void *user) { ((iter_job *)user)->seen += v->count; }
static void iter_in_job(void *user) { iter_job *j = (iter_job *)user; sc_ecs_query_each_chunk(j->q, count_chunk, j); }

static void test_query_sees_new_archetype_from_worker(void)
{
    sc_query_desc d = { .all = { QA }, .all_count = 1 };
    sc_query *q = sc_ecs_query_create(&d);
    CHECK(q != NULL);
    /* New archetypes after the query exists, never touched by a main-thread iteration. */
    sc_component_id ab[2] = { QA, QB }, ac[2] = { QA, QC };
    sc_entity e1 = sc_ecs_create(ab, 2), e2 = sc_ecs_create(ac, 2), e3 = sc_ecs_create(&QB, 1);
    CHECK(e1 && e2 && e3);
    iter_job ij = { q, 0 };
    sc_job_counter *c = sc_job_counter_create();
    sc_job_desc jd = { iter_in_job, &ij, SC_JOB_HIGH, "repro.iter" };
    /* Usually runs on a worker; if help-while-waiting runs it on main the result must be the
     * same, so the check holds either way. */
    sc_jobs_submit(&jd, 1, c);
    sc_jobs_wait(c);
    sc_job_counter_destroy(c);
    CHECK(ij.seen == 2);
    sc_ecs_destroy(e1); sc_ecs_destroy(e2); sc_ecs_destroy(e3);
    sc_ecs_flush_destroyed();
    sc_ecs_query_destroy(q);
}

int main(int argc, char **argv)
{
    test_init(argc, argv);
    CHECK(sc_jobs_init(0));
    CHECK(sc_ecs_init());
    QA = SC_ECS_REGISTER(q_a);
    QB = SC_ECS_REGISTER(q_b);
    QC = SC_ECS_REGISTER(q_c);
    RUN(test_failed_create_no_oob);
    RUN(test_query_sees_new_archetype_from_worker);
    sc_ecs_shutdown();
    sc_jobs_shutdown();
    return test_finish();
}
