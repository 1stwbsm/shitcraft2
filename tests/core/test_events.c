/*
 * test_events.c — Event bus tests: subscriber priority order, seq/tick stamping, multi-pass
 *                 dispatch with the 4-pass limit and deferral, multi-thread publish from jobs
 *                 and a foreign thread with the deterministic merge order (main, workers by
 *                 index, foreign; emit order within each), unsubscribe during dispatch,
 *                 emit_now, malformed events, cvar SETTINGS_CHANGED.
 *
 * Owner: engine-core (tests/core/).
 * Thread-safety: emits from workers and a raw thread; dispatch on main.
 */
#include "sc_test.h"
#include "sc/sc_events.h"
#include "sc/sc_jobs.h"
#include "sc/sc_platform.h"

typedef struct rec { uint16_t type; uint32_t seq; int32_t a, b; int32_t sub; } rec;
static rec      g_log[100000];
static uint32_t g_log_n;

static void logger(const sc_event_header *h, void *user)
{
    const sc_evt_generic *g = (const sc_evt_generic *)h;
    if (g_log_n < SC_ARRAY_COUNT(g_log))
        g_log[g_log_n++] = (rec){ h->type, h->seq, g->i[0], g->i[1], (int32_t)(intptr_t)user };
}

static void emit_generic(sc_event_type t, int32_t a, int32_t b)
{
    sc_evt_generic e;
    memset(&e, 0, sizeof(e));
    SC_EVENT_INIT(e, t);
    e.i[0] = a;
    e.i[1] = b;
    sc_event_emit(&e.h);
}

static void test_priority_and_order(void)
{
    g_log_n = 0;
    uint32_t s1 = sc_event_subscribe(SC_EVT_UI_NOTIFY, logger, (void *)(intptr_t)1, 10);
    uint32_t s2 = sc_event_subscribe(SC_EVT_UI_NOTIFY, logger, (void *)(intptr_t)2, -5);
    uint32_t s3 = sc_event_subscribe(SC_EVT_UI_NOTIFY, logger, (void *)(intptr_t)3, 10);
    emit_generic(SC_EVT_UI_NOTIFY, 100, 0);
    emit_generic(SC_EVT_UI_NOTIFY, 200, 0);
    CHECK_EQ_INT(g_log_n, 0);   /* buffered until dispatch */
    sc_events_dispatch();
    CHECK_EQ_INT(g_log_n, 6);
    /* event 100 to subs in priority order (2, 1, 3 — ties by subscription order), then 200 */
    const int32_t want_sub[6] = { 2, 1, 3, 2, 1, 3 };
    const int32_t want_a[6] = { 100, 100, 100, 200, 200, 200 };
    for (int i = 0; i < 6; ++i) {
        CHECK_EQ_INT(g_log[i].sub, want_sub[i]);
        CHECK_EQ_INT(g_log[i].a, want_a[i]);
    }
    CHECK(g_log[3].seq == g_log[0].seq + 1);
    sc_event_unsubscribe(s1);
    sc_event_unsubscribe(s2);
    sc_event_unsubscribe(s3);
    emit_generic(SC_EVT_UI_NOTIFY, 1, 0);
    g_log_n = 0;
    sc_events_dispatch();
    CHECK_EQ_INT(g_log_n, 0);
}

/* Chain: each MUSIC_STATE event with a>0 emits another with a-1 during dispatch. */
static void chainer(const sc_event_header *h, void *user)
{
    (void)user;
    const sc_evt_generic *g = (const sc_evt_generic *)h;
    logger(h, (void *)(intptr_t)9);
    if (g->i[0] > 0) emit_generic(SC_EVT_MUSIC_STATE, g->i[0] - 1, 0);
}

static void test_multipass(void)
{
    uint32_t s = sc_event_subscribe(SC_EVT_MUSIC_STATE, chainer, NULL, 0);
    g_log_n = 0;
    emit_generic(SC_EVT_MUSIC_STATE, 2, 0);   /* 2 -> 1 -> 0 : 3 passes, all in one dispatch */
    sc_events_dispatch();
    CHECK_EQ_INT(g_log_n, 3);
    CHECK_EQ_INT(sc_events_pending(), 0);

    g_log_n = 0;
    emit_generic(SC_EVT_MUSIC_STATE, 5, 0);   /* 6 events: 4 passes now, remainder deferred */
    sc_events_dispatch();
    CHECK_EQ_INT(g_log_n, 4);
    CHECK_EQ_INT(sc_events_pending(), 1);
    sc_events_dispatch();
    CHECK_EQ_INT(g_log_n, 6);
    CHECK_EQ_INT(g_log[5].a, 0);
    sc_event_unsubscribe(s);
}

/* ---------------------------------------------------------------- multi-thread ------ */
#define EMIT_JOBS 64
#define EMITS_PER_JOB 200
static void emitter_job(void *d)
{
    int32_t job = (int32_t)(intptr_t)d;
    int32_t ti = sc_jobs_thread_index();
    for (int32_t k = 0; k < EMITS_PER_JOB; ++k) {
        sc_evt_generic e;
        memset(&e, 0, sizeof(e));
        SC_EVENT_INIT(e, SC_EVT_UI_NOTIFY);
        e.i[0] = ti;                 /* emitting thread slot */
        e.i[1] = job * 100000 + k;   /* per-job emit order */
        e.i[2] = k;
        sc_event_emit(&e.h);
    }
}

static int foreign_emitter(void *user)
{
    (void)user;
    for (int k = 0; k < 100; ++k) emit_generic(SC_EVT_UI_NOTIFY, 1000, k);
    return 0;
}

static void test_multithread_publish(void)
{
    uint32_t s = sc_event_subscribe(SC_EVT_UI_NOTIFY, logger, NULL, 0);
    g_log_n = 0;
    emit_generic(SC_EVT_UI_NOTIFY, 0, -1);   /* main-thread events first */
    emit_generic(SC_EVT_UI_NOTIFY, 0, -2);
    sc_thread *t = sc_thread_create(foreign_emitter, NULL, "foreign_emit");
    sc_job_desc descs[EMIT_JOBS];
    for (int i = 0; i < EMIT_JOBS; ++i) descs[i] = (sc_job_desc){ emitter_job, (void *)(intptr_t)i, SC_JOB_NORMAL, "emit" };
    sc_job_counter *c = sc_job_counter_create();
    sc_jobs_submit(descs, EMIT_JOBS, c);
    sc_jobs_wait(c);
    sc_job_counter_destroy(c);
    sc_thread_join(t);
    sc_events_dispatch();
    uint32_t expect = 2 + EMIT_JOBS * EMITS_PER_JOB + 100;
    CHECK_EQ_INT(g_log_n, expect);

    CHECK_EQ_INT(g_log[0].b, -1);
    CHECK_EQ_INT(g_log[1].b, -2);
    /* Merge order: thread slots non-decreasing (main 0 first ... workers ...), foreign
     * (a = 1000) strictly last; within one job, emit order preserved. */
    uint32_t order_bad = 0, job_order_bad = 0;
    int32_t last_slot = 0;
    int32_t last_k[EMIT_JOBS];
    for (int i = 0; i < EMIT_JOBS; ++i) last_k[i] = -1;
    bool in_foreign = false;
    uint32_t foreign_seen = 0;
    for (uint32_t i = 0; i < g_log_n; ++i) {
        if (g_log[i].a == 1000) { in_foreign = true; foreign_seen++; continue; }
        if (in_foreign) order_bad++;
        if (g_log[i].a < last_slot) order_bad++;
        last_slot = g_log[i].a;
        if (g_log[i].b >= 0) {
            int32_t job = g_log[i].b / 100000, k = g_log[i].b % 100000;
            if (k != last_k[job] + 1) job_order_bad++;
            last_k[job] = k;
        }
        if (i > 0 && g_log[i].seq != g_log[i - 1].seq + 1) order_bad++;
    }
    CHECK_EQ_INT(foreign_seen, 100);
    CHECK_EQ_INT(order_bad, 0);
    CHECK_EQ_INT(job_order_bad, 0);
    sc_event_unsubscribe(s);
}

/* ---------------------------------------------------------------- misc -------------- */
static uint32_t g_self_sub;
static int g_self_calls;
static void self_unsub(const sc_event_header *h, void *user)
{
    (void)h; (void)user;
    g_self_calls++;
    sc_event_unsubscribe(g_self_sub);   /* during dispatch: deferred compaction */
}

static void test_unsubscribe_during_dispatch_and_now(void)
{
    g_self_sub = sc_event_subscribe(SC_EVT_EMP, self_unsub, NULL, 0);
    sc_evt_emp e;
    memset(&e, 0, sizeof(e));
    SC_EVENT_INIT(e, SC_EVT_EMP);
    sc_event_emit(&e.h);
    sc_event_emit(&e.h);
    sc_events_dispatch();
    CHECK_EQ_INT(g_self_calls, 1);   /* second event no longer delivered */

    uint32_t s = sc_event_subscribe(SC_EVT_UI_NOTIFY, logger, (void *)(intptr_t)7, 0);
    g_log_n = 0;
    sc_evt_generic g;
    memset(&g, 0, sizeof(g));
    SC_EVENT_INIT(g, SC_EVT_UI_NOTIFY);
    g.i[0] = 77;
    sc_event_emit_now(&g.h);
    CHECK_EQ_INT(g_log_n, 1);        /* synchronous */
    CHECK_EQ_INT(g_log[0].a, 77);
    sc_event_unsubscribe(s);

    sc_event_header bad = { SC_EVT_UI_NOTIFY, 2, 0, 0 };   /* size smaller than header */
    sc_event_emit(&bad);
    sc_event_header bad2 = { 5000, 16, 0, 0 };             /* type out of range */
    sc_event_emit(&bad2);
    CHECK_EQ_INT(sc_events_pending(), 0);
}

static void test_settings_changed(void)
{
    uint32_t s = sc_event_subscribe(SC_EVT_SETTINGS_CHANGED, logger, NULL, 0);
    g_log_n = 0;
    sc_cvar_set(sc_cvar_find("gore_level"), "2");
    sc_events_dispatch();
    CHECK_EQ_INT(g_log_n, 1);
    sc_event_unsubscribe(s);
}

int main(int argc, char **argv)
{
    test_init(argc, argv);
    CHECK(sc_jobs_init(0));
    CHECK(sc_events_init());
    RUN(test_priority_and_order);
    RUN(test_multipass);
    RUN(test_multithread_publish);
    RUN(test_unsubscribe_during_dispatch_and_now);
    RUN(test_settings_changed);
    sc_events_shutdown();
    sc_jobs_shutdown();
    return test_finish();
}
