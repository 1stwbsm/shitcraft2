/*
 * test_ecs.c — ECS tests: registration, create/get/has/add/remove, deferred destroy and
 *              generation checks, 1M-entity create/destroy churn against a reference model,
 *              add/remove churn across archetypes, query correctness (all/none, cached
 *              incremental matching, chunk views), command buffers from jobs and a foreign
 *              thread, system ordering by phase+priority, parallel iteration, large and
 *              zero-size components.
 *
 * Owner: engine-core (tests/ecs/).
 * Thread-safety: main thread except the parallel/command-buffer tests (jobs + raw thread).
 */
#include "sc_test.h"
#include "ecs/ecs_private.h"
#include "sc/sc_ecs.h"
#include "sc/sc_jobs.h"
#include "sc/sc_platform.h"

#if defined(SC_SANITIZED)
#  define CHURN_TOTAL 300000u
#else
#  define CHURN_TOTAL 1000000u
#endif

typedef struct c_a { uint32_t v; } c_a;
typedef struct c_b { double d[3]; } c_b;
typedef struct c_tag { char unused[1]; } c_tag;   /* used as a tag-like small component */
typedef struct c_big { uint8_t bytes[70000]; } c_big;   /* larger than a 64 KiB chunk */
static sc_component_id A, B, TAG, BIG;

static void test_register(void)
{
    A = SC_ECS_REGISTER(c_a);
    B = SC_ECS_REGISTER(c_b);
    TAG = SC_ECS_REGISTER(c_tag);
    BIG = SC_ECS_REGISTER(c_big);
    CHECK(A != SC_COMPONENT_INVALID && B != SC_COMPONENT_INVALID);
    CHECK(sc_ecs_component_id("c_a") == A);
    CHECK(SC_ECS_REGISTER(c_a) == A);   /* idempotent */
    CHECK(sc_ecs_component_id("nope") == SC_COMPONENT_INVALID);
    CHECK(SC_CC.transform != SC_COMPONENT_INVALID && SC_CC.health != SC_COMPONENT_INVALID);
    CHECK(sc_ecs_register_component("bad_align", 4, 3) == SC_COMPONENT_INVALID);
}

static void test_basic_entity(void)
{
    sc_component_id ab[2] = { B, A };   /* order and duplicates do not matter */
    sc_entity e = sc_ecs_create(ab, 2);
    CHECK(e != SC_ENTITY_NULL && sc_ecs_alive(e));
    CHECK(sc_ecs_has(e, A) && sc_ecs_has(e, B) && !sc_ecs_has(e, TAG));
    c_a *a = (c_a *)sc_ecs_get(e, A);
    CHECK(a && a->v == 0);
    a->v = 42;
    c_b *b = (c_b *)sc_ecs_get(e, B);
    CHECK(((uintptr_t)b & 7u) == 0);
    b->d[2] = 3.5;
    CHECK(sc_ecs_add(e, TAG) != NULL);       /* archetype move keeps data */
    CHECK(((c_a *)sc_ecs_get(e, A))->v == 42);
    CHECK(((c_b *)sc_ecs_get(e, B))->d[2] == 3.5);
    sc_ecs_remove(e, B);
    CHECK(!sc_ecs_has(e, B) && sc_ecs_get(e, B) == NULL);
    CHECK(((c_a *)sc_ecs_get(e, A))->v == 42);
    c_a *again = (c_a *)sc_ecs_add(e, A);    /* add existing: returns zeroed component */
    CHECK(again && again->v == 0);

    uint32_t before = sc_ecs_entity_count();
    sc_ecs_destroy(e);
    CHECK(!sc_ecs_alive(e));                 /* dead immediately to queries of liveness */
    CHECK_EQ_INT(sc_ecs_entity_count(), before);   /* storage freed at POST_SIM flush */
    sc_ecs_flush_destroyed();
    CHECK_EQ_INT(sc_ecs_entity_count(), before - 1);
    sc_entity e2 = sc_ecs_create(ab, 2);     /* recycles the index with a new generation */
    CHECK(SC_ENTITY_INDEX(e2) == SC_ENTITY_INDEX(e));
    CHECK(SC_ENTITY_GEN(e2) != SC_ENTITY_GEN(e));
    CHECK(!sc_ecs_alive(e) && sc_ecs_get(e, A) == NULL);
    CHECK(sc_ecs_alive(e2));
    sc_ecs_destroy(e2);
    sc_ecs_flush_destroyed();
    CHECK(!sc_ecs_alive(SC_ENTITY_NULL));
    sc_entity empty = sc_ecs_create(NULL, 0);   /* entity with no components */
    CHECK(sc_ecs_alive(empty));
    sc_ecs_destroy(empty);
    sc_ecs_flush_destroyed();
}

static void test_big_component(void)
{
    sc_entity e[3];
    for (int i = 0; i < 3; ++i) {
        e[i] = sc_ecs_create(&BIG, 1);
        c_big *p = (c_big *)sc_ecs_get(e[i], BIG);
        CHECK(p != NULL);
        memset(p->bytes, i + 1, sizeof(p->bytes));
    }
    sc_ecs_destroy(e[0]);
    sc_ecs_flush_destroyed();
    CHECK(((c_big *)sc_ecs_get(e[2], BIG))->bytes[sizeof(((c_big *)0)->bytes) - 1] == 3);
    sc_ecs_destroy(e[1]);
    sc_ecs_destroy(e[2]);
    sc_ecs_flush_destroyed();
}

/* Churn: random create/destroy against a reference array; ~1M operations. */
static void test_churn(void)
{
    enum { LIVE_MAX = 50000 };
    static sc_entity live[LIVE_MAX];
    static uint32_t val[LIVE_MAX];
    uint32_t n = 0;
    sc_rng r;
    sc_rng_seed(&r, 42, 1);
    sc_component_id sets[3][2] = { { A, 0 }, { A, B }, { A, TAG } };
    uint32_t set_n[3] = { 1, 2, 2 };
    uint64_t t0 = sc_time_ticks();
    uint32_t creates = 0, destroys = 0, mismatches = 0;
    for (uint32_t op = 0; op < CHURN_TOTAL; ++op) {
        bool create = n == 0 || (n < LIVE_MAX && (sc_rng_u32(&r) & 1u));
        if (create) {
            uint32_t s = sc_rng_u32(&r) % 3u;
            sc_entity e = sc_ecs_create(sets[s], set_n[s]);
            uint32_t v = sc_rng_u32(&r);
            ((c_a *)sc_ecs_get(e, A))->v = v;
            live[n] = e;
            val[n] = v;
            n++;
            creates++;
        } else {
            uint32_t k = sc_rng_u32(&r) % n;
            if (((c_a *)sc_ecs_get(live[k], A))->v != val[k]) mismatches++;
            sc_ecs_destroy(live[k]);
            live[k] = live[n - 1];
            val[k] = val[n - 1];
            n--;
            destroys++;
        }
        if ((op & 1023u) == 1023u) sc_ecs_flush_destroyed();   /* like POST_SIM */
    }
    sc_ecs_flush_destroyed();
    double ms = sc_time_ticks_to_sec(sc_time_ticks() - t0) * 1000.0;
    CHECK_EQ_INT(mismatches, 0);
    CHECK_EQ_INT(sc_ecs_entity_count(), n);
    for (uint32_t i = 0; i < n; ++i) {
        if (!sc_ecs_alive(live[i]) || ((c_a *)sc_ecs_get(live[i], A))->v != val[i]) mismatches++;
    }
    CHECK_EQ_INT(mismatches, 0);
    printf("  %u creates + %u destroys in %.1f ms (%.0f ns/op), %u alive\n", creates, destroys, ms,
           ms * 1e6 / (double)CHURN_TOTAL, n);

    /* Component add/remove churn across archetypes on the survivors. */
    for (uint32_t round = 0; round < 4; ++round) {
        for (uint32_t i = 0; i < n; ++i) {
            if ((i + round) & 1u) { if (!sc_ecs_has(live[i], TAG)) sc_ecs_add(live[i], TAG); }
            else sc_ecs_remove(live[i], TAG);
        }
    }
    for (uint32_t i = 0; i < n; ++i) if (((c_a *)sc_ecs_get(live[i], A))->v != val[i]) mismatches++;
    CHECK_EQ_INT(mismatches, 0);
    for (uint32_t i = 0; i < n; ++i) sc_ecs_destroy(live[i]);
    sc_ecs_flush_destroyed();
    CHECK_EQ_INT(sc_ecs_entity_count(), 0);
    sc_ecs_stats st;
    sc_ecs_get_stats(&st);
    printf("  after churn: %u archetypes, %u chunks retained (%zu KiB)\n", st.archetypes, st.chunks, st.chunk_bytes / 1024);
    CHECK(st.chunks <= st.archetypes);   /* at most one spare chunk per empty archetype */
}

typedef struct qsum { uint64_t sum; uint32_t n; uint32_t bad; } qsum;
static void sum_chunk(const sc_ecs_chunk_view *v, void *user)
{
    qsum *q = (qsum *)user;
    const c_a *a = (const c_a *)v->columns[0];
    for (uint32_t i = 0; i < v->count; ++i) {
        q->sum += a[i].v;
        c_a *direct = (c_a *)sc_ecs_get(v->entities[i], A);
        if (direct != &a[i]) q->bad++;   /* view rows line up with entity ids */
    }
    q->n += v->count;
}

static void test_queries(void)
{
    sc_query_desc d;
    memset(&d, 0, sizeof(d));
    d.all[0] = A;
    d.all_count = 1;
    d.none[0] = TAG;
    d.none_count = 1;
    sc_query *q = sc_ecs_query_create(&d);   /* created before matching archetypes exist */
    CHECK(q != NULL);
    sc_component_id s1[1] = { A }, s2[2] = { A, B }, s3[2] = { A, TAG }, s4[1] = { B };
    uint64_t expect = 0;
    sc_entity es[4000];
    for (uint32_t i = 0; i < 4000; ++i) {
        sc_component_id *s = (i % 4 == 0) ? s1 : (i % 4 == 1) ? s2 : (i % 4 == 2) ? s3 : s4;
        uint32_t cnt = (i % 4 == 0 || i % 4 == 3) ? 1u : 2u;
        es[i] = sc_ecs_create(s, cnt);
        if (i % 4 != 3) ((c_a *)sc_ecs_get(es[i], A))->v = i;
        if (i % 4 == 0 || i % 4 == 1) expect += i;
    }
    CHECK_EQ_INT(sc_ecs_query_count(q), 2000);
    qsum qs = { 0, 0, 0 };
    sc_ecs_query_each_chunk(q, sum_chunk, &qs);
    CHECK_EQ_INT(qs.n, 2000);
    CHECK(qs.sum == expect);
    CHECK_EQ_INT(qs.bad, 0);

    /* Archetype created after the query exists is picked up (incremental match). */
    sc_component_id s5[3] = { A, B, SC_CC.health };
    sc_entity late = sc_ecs_create(s5, 3);
    ((c_a *)sc_ecs_get(late, A))->v = 7;
    CHECK_EQ_INT(sc_ecs_query_count(q), 2001);
    /* Removing the excluded tag makes entities match. */
    sc_ecs_remove(es[2], TAG);
    CHECK_EQ_INT(sc_ecs_query_count(q), 2002);

    sc_query_desc d2;
    memset(&d2, 0, sizeof(d2));
    d2.all[0] = B;
    d2.all[1] = A;   /* columns follow desc order, not id order */
    d2.all_count = 2;
    sc_query *q2 = sc_ecs_query_create(&d2);
    CHECK_EQ_INT(sc_ecs_query_count(q2), 1001);   /* 1000 {A,B} + late */
    sc_ecs_query_destroy(q2);

    for (uint32_t i = 0; i < 4000; ++i) sc_ecs_destroy(es[i]);
    sc_ecs_destroy(late);
    sc_ecs_flush_destroyed();
    CHECK_EQ_INT(sc_ecs_query_count(q), 0);
    sc_ecs_query_destroy(q);
}

/* ---------------------------------------------------------------- cmd buffers ------- */
typedef struct cmd_job_arg { sc_entity target; uint32_t i; } cmd_job_arg;
static void cmd_job(void *d)
{
    cmd_job_arg *a = (cmd_job_arg *)d;
    sc_ecs_cmd *cb = sc_ecs_cmd_get();
    sc_component_id comps[1] = { A };
    sc_entity e = sc_ecs_cmd_create(cb, comps, 1);
    c_a v = { 1000u + a->i };
    sc_ecs_cmd_set(cb, e, A, &v);
    c_b b = { { (double)a->i, 0, 0 } };
    sc_ecs_cmd_set(cb, e, B, &b);         /* set on a missing component adds it */
    sc_ecs_cmd_set(cb, a->target, TAG, NULL);
    sc_ecs_cmd_remove(cb, a->target, B);
    if (a->i % 2) sc_ecs_cmd_destroy(cb, e);
}

static int foreign_cmd(void *user)
{
    (void)user;
    sc_ecs_cmd *cb = sc_ecs_cmd_get();     /* foreign thread -> shared, locked buffer */
    for (int i = 0; i < 100; ++i) {
        sc_component_id comps[1] = { TAG };
        sc_ecs_cmd_create(cb, comps, 1);
    }
    return 0;
}

static void count_chunk(const sc_ecs_chunk_view *v, void *user) { *(uint32_t *)user += v->count; }

static void test_command_buffers(void)
{
    enum { N = 512 };
    static cmd_job_arg args[N];
    static sc_job_desc descs[N];
    sc_component_id ab[2] = { A, B };
    uint32_t base = sc_ecs_entity_count();
    for (uint32_t i = 0; i < N; ++i) {
        args[i].target = sc_ecs_create(ab, 2);
        args[i].i = i;
        descs[i] = (sc_job_desc){ cmd_job, &args[i], SC_JOB_NORMAL, "cmd" };
    }
    sc_thread *t = sc_thread_create(foreign_cmd, NULL, "foreign_cmd");
    sc_job_counter *c = sc_job_counter_create();
    sc_jobs_submit(descs, N, c);
    sc_jobs_wait(c);
    sc_job_counter_destroy(c);
    sc_thread_join(t);
    CHECK_EQ_INT(sc_ecs_entity_count(), base + N);   /* nothing applied yet */
    sc_ecs_cmd_flush();
    sc_ecs_flush_destroyed();
    CHECK_EQ_INT(sc_ecs_entity_count(), base + N + N / 2 + 100);
    uint32_t ok = 0;
    for (uint32_t i = 0; i < N; ++i)
        ok += sc_ecs_has(args[i].target, TAG) && !sc_ecs_has(args[i].target, B) && sc_ecs_has(args[i].target, A);
    CHECK_EQ_INT(ok, N);
    sc_query_desc d;
    memset(&d, 0, sizeof(d));
    d.all[0] = A;
    d.all[1] = B;
    d.all_count = 2;
    d.none[0] = TAG;
    d.none_count = 1;
    sc_query *q = sc_ecs_query_create(&d);
    uint32_t created_alive = 0;
    sc_ecs_query_each_chunk(q, count_chunk, &created_alive);
    CHECK_EQ_INT(created_alive, N / 2);   /* even i survive with {A,B} */
    sc_ecs_query_destroy(q);
}

/* ---------------------------------------------------------------- systems ----------- */
static char g_order[64];
static void sys_rec(float dt, void *user) { (void)dt; strncat(g_order, (const char *)user, sizeof(g_order) - strlen(g_order) - 1); }

static void test_systems(void)
{
    g_order[0] = '\0';
    sc_ecs_register_system("e", SC_PHASE_POST_SIM, 0, sys_rec, (void *)"e");
    sc_ecs_register_system("b", SC_PHASE_INPUT, 5, sys_rec, (void *)"b");
    sc_ecs_register_system("a", SC_PHASE_INPUT, -5, sys_rec, (void *)"a");
    sc_ecs_register_system("d", SC_PHASE_EVENTS, 0, sys_rec, (void *)"d");
    sc_ecs_register_system("c", SC_PHASE_INPUT, 5, sys_rec, (void *)"c");   /* tie: registration order */
    sc_ecs_run_tick(SC_TICK_DT);
    CHECK_STR(g_order, "abcde");
    sc_ecs_run_tick(SC_TICK_DT);
    CHECK_STR(g_order, "abcdeabcde");
}

/* ---------------------------------------------------------------- parallel ---------- */
static void inc_chunk(const sc_ecs_chunk_view *v, void *user)
{
    (void)user;
    c_a *a = (c_a *)v->columns[0];
    for (uint32_t i = 0; i < v->count; ++i) a[i].v += 1;
}

static void test_parallel_iteration(void)
{
    enum { N = 100000 };
    sc_component_id ab[2] = { A, SC_CC.velocity };
    static sc_entity es[N];
    for (uint32_t i = 0; i < N; ++i) { es[i] = sc_ecs_create(ab, 2); ((c_a *)sc_ecs_get(es[i], A))->v = i; }
    sc_query_desc d;
    memset(&d, 0, sizeof(d));
    d.all[0] = A;
    d.all[1] = SC_CC.velocity;
    d.all_count = 2;
    sc_query *q = sc_ecs_query_create(&d);
    for (int r = 0; r < 10; ++r) sc_ecs_query_each_chunk_parallel(q, inc_chunk, NULL);
    uint32_t bad = 0;
    for (uint32_t i = 0; i < N; ++i) bad += ((c_a *)sc_ecs_get(es[i], A))->v != i + 10;
    CHECK_EQ_INT(bad, 0);
    sc_ecs_query_destroy(q);
    for (uint32_t i = 0; i < N; ++i) sc_ecs_destroy(es[i]);
    sc_ecs_flush_destroyed();
}

int main(int argc, char **argv)
{
    test_init(argc, argv);
    CHECK(sc_jobs_init(0));
    CHECK(sc_ecs_init());
    RUN(test_register);
    RUN(test_basic_entity);
    RUN(test_big_component);
    RUN(test_churn);
    RUN(test_queries);
    RUN(test_command_buffers);
    RUN(test_systems);
    RUN(test_parallel_iteration);
    sc_ecs_shutdown();
    sc_jobs_shutdown();
    return test_finish();
}
