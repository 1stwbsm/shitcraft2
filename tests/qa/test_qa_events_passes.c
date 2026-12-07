/*
 * test_qa_events_passes.c — Event bus: events emitted while dispatching, the 4-pass cap and
 *                           deferral, fan-out growth, self-re-emitting events, worker emits
 *                           during dispatch, subscribe/unsubscribe/emit_now re-entrancy.
 *
 * Owner: qa-tester (tests/qa/).
 * Thread-safety: dispatch and callbacks on main; one test emits from jobs during dispatch.
 * Contract: sc_events.h / ARCHITECTURE §8 — "Events emitted during dispatch are dispatched in
 * the same phase (up to 4 passes), then deferred to next tick with a warning."
 */
#include "sc_qa_engine.h"

typedef struct ev_rec { uint16_t type; uint32_t seq; int32_t depth, id; } ev_rec;
static ev_rec   g_rec[20000];
static uint32_t g_nrec;

static void emit_g(sc_event_type t, int32_t depth, int32_t id)
{
    sc_evt_generic e;
    memset(&e, 0, sizeof(e));
    SC_EVENT_INIT(e, t);
    e.i[0] = depth;
    e.i[1] = id;
    sc_event_emit(&e.h);
}
static void record(const sc_event_header *h)
{
    const sc_evt_generic *g = (const sc_evt_generic *)h;
    if (g_nrec < QA_COUNT(g_rec)) g_rec[g_nrec++] = (ev_rec){ h->type, h->seq, g->i[0], g->i[1] };
}

static bool log_contains(const char *needle, uint64_t since_total)
{
    static sc_log_line lines[256];
    uint64_t total = sc_log_total_lines();
    uint32_t want = (uint32_t)SC_MIN((uint64_t)256, total - since_total);
    uint32_t n = sc_log_read_recent(lines, want);
    for (uint32_t i = 0; i < n; ++i) if (strstr(lines[i].text, needle)) return true;
    return false;
}

/* Chain: an event at depth d < max re-emits depth d+1. */
static int32_t g_chain_max;
static void chain_cb(const sc_event_header *h, void *u)
{
    (void)u;
    record(h);
    const sc_evt_generic *g = (const sc_evt_generic *)h;
    if (g->i[0] < g_chain_max) emit_g(SC_EVT_UI_NOTIFY, g->i[0] + 1, g->i[1]);
}

static void t_chain_depths(void)
{
    qa_engine_begin_ex(QA_EVENTS, 0, SC_LOG_INFO);
    uint32_t sub = sc_event_subscribe(SC_EVT_UI_NOTIFY, chain_cb, NULL, 0);
    for (int32_t depth = 0; depth <= 9; ++depth) {
        g_chain_max = depth;          /* the chain has depth+1 events (depths 0..depth) */
        g_nrec = 0;
        uint64_t lt = sc_log_total_lines();
        emit_g(SC_EVT_UI_NOTIFY, 0, depth);
        sc_events_dispatch();
        uint32_t first = g_nrec;
        uint32_t expect_first = (uint32_t)SC_MIN(depth + 1, 4);
        QA_CHECK_MSG(first == expect_first, "chain depth %d: %u delivered in first dispatch, want %u", depth, first, expect_first);
        bool warned = log_contains("still pending after 4 passes", lt);
        QA_CHECK_MSG(warned == (depth + 1 > 4), "chain depth %d: deferral warning %s", depth, warned ? "logged" : "missing");
        QA_CHECK_EQ(sc_events_pending(), depth + 1 > 4 ? 1 : 0);
        /* drain the rest over further dispatches ("next tick") */
        for (int k = 0; k < 5 && sc_events_pending(); ++k) sc_events_dispatch();
        QA_CHECK_MSG(g_nrec == (uint32_t)depth + 1, "chain depth %d: %u delivered in total", depth, g_nrec);
        for (uint32_t i = 0; i < g_nrec; ++i) {
            QA_CHECK_EQ(g_rec[i].depth, (int32_t)i);          /* order preserved across passes/ticks */
            if (i) QA_CHECK(g_rec[i].seq > g_rec[i - 1].seq); /* seq monotonic */
        }
    }
    sc_event_unsubscribe(sub);
    qa_engine_end();
}

/* Fan-out: every event emits two children until depth 6. Pass k delivers 2^k events. */
static void fan_cb(const sc_event_header *h, void *u)
{
    (void)u;
    record(h);
    const sc_evt_generic *g = (const sc_evt_generic *)h;
    if (g->i[0] < 6) { emit_g(SC_EVT_MUSIC_STATE, g->i[0] + 1, 0); emit_g(SC_EVT_MUSIC_STATE, g->i[0] + 1, 1); }
}

static void t_fanout(void)
{
    qa_engine_begin(QA_EVENTS);
    uint32_t sub = sc_event_subscribe(SC_EVT_MUSIC_STATE, fan_cb, NULL, 0);
    g_nrec = 0;
    emit_g(SC_EVT_MUSIC_STATE, 0, 0);
    sc_events_dispatch();
    QA_CHECK_EQ(g_nrec, 1 + 2 + 4 + 8);         /* 4 passes */
    QA_CHECK_EQ(sc_events_pending(), 16);
    sc_events_dispatch();                        /* depths 4,5,6: 16+32+64 */
    QA_CHECK_EQ(g_nrec, 15 + 16 + 32 + 64);
    QA_CHECK_EQ(sc_events_pending(), 0);
    /* breadth-first: depths never decrease in delivery order */
    for (uint32_t i = 1; i < g_nrec; ++i) QA_CHECK(g_rec[i].depth >= g_rec[i - 1].depth);
    sc_event_unsubscribe(sub);
    qa_engine_end();
}

/* A callback that always re-emits: dispatch must terminate after 4 passes every time. */
static uint32_t g_forever_hits;
static void forever_cb(const sc_event_header *h, void *u)
{
    (void)h; (void)u;
    g_forever_hits++;
    emit_g(SC_EVT_UI_NOTIFY, 0, 0);
}

static void t_self_reemit_bounded(void)
{
    qa_engine_begin(QA_EVENTS);
    uint32_t sub = sc_event_subscribe(SC_EVT_UI_NOTIFY, forever_cb, NULL, 0);
    emit_g(SC_EVT_UI_NOTIFY, 0, 0);
    for (int tick = 1; tick <= 200; ++tick) {
        sc_events_dispatch();
        if (g_forever_hits != (uint32_t)tick * 4) { QA__FAIL("tick %d: %u hits, want %d", tick, g_forever_hits, tick * 4); break; }
        if (sc_events_pending() != 1) { QA__FAIL("tick %d: %u pending, want 1", tick, sc_events_pending()); break; }
    }
    sc_event_unsubscribe(sub);
    sc_events_dispatch();   /* the leftover event has no subscriber now */
    QA_CHECK_EQ(sc_events_pending(), 0);
    qa_engine_end();
}

/* Worker emits during dispatch: a callback runs a job batch that emits from workers; those
 * events must arrive in the next pass of the same dispatch. */
static void worker_emit_job(void *d) { emit_g(SC_EVT_FOOTSTEP, 1, (int32_t)(intptr_t)d); }
static void worker_parent_cb(const sc_event_header *h, void *u)
{
    (void)u;
    record(h);
    const sc_evt_generic *g = (const sc_evt_generic *)h;
    if (g->i[0] == 0) {
        sc_job_desc d[32];
        for (int i = 0; i < 32; ++i) d[i] = (sc_job_desc){ worker_emit_job, (void *)(intptr_t)i, SC_JOB_HIGH, "qa.emit" };
        sc_job_counter *c = sc_job_counter_create();
        sc_jobs_submit(d, 32, c);
        sc_jobs_wait(c);
        sc_job_counter_destroy(c);
    }
}

static void t_worker_emit_during_dispatch(void)
{
    qa_engine_begin(QA_EVENTS);
    uint32_t sub = sc_event_subscribe(SC_EVT_FOOTSTEP, worker_parent_cb, NULL, 0);
    for (int round = 0; round < 200; ++round) {
        g_nrec = 0;
        emit_g(SC_EVT_FOOTSTEP, 0, -1);
        sc_events_dispatch();
        if (g_nrec != 33 || sc_events_pending() != 0) {
            QA__FAIL("round %d: delivered %u (want 33), pending %u", round, g_nrec, sc_events_pending());
            break;
        }
        uint64_t seen = 0;
        for (uint32_t i = 1; i < g_nrec; ++i) seen |= 1ull << g_rec[i].id;
        QA_CHECK(seen == 0xFFFFFFFFull);
    }
    sc_event_unsubscribe(sub);
    qa_engine_end();
}

/* Re-entrancy: subscribe/unsubscribe/emit_now from inside callbacks. */
static uint32_t g_sub_b, g_sub_late, g_hits_a, g_hits_b, g_hits_late, g_hits_now;
static void now_cb(const sc_event_header *h, void *u) { (void)h; (void)u; g_hits_now++; }
static void late_cb(const sc_event_header *h, void *u) { (void)h; (void)u; g_hits_late++; }
static void b_cb(const sc_event_header *h, void *u) { (void)h; (void)u; g_hits_b++; }
static void a_cb(const sc_event_header *h, void *u)
{
    (void)h; (void)u;
    g_hits_a++;
    if (g_hits_a == 1) {
        sc_event_unsubscribe(g_sub_b);                                     /* b must not see this event */
        g_sub_late = sc_event_subscribe(SC_EVT_UI_NOTIFY, late_cb, NULL, -100); /* lower prio than a */
        sc_evt_generic e;
        memset(&e, 0, sizeof(e));
        SC_EVENT_INIT(e, SC_EVT_SETTINGS_CHANGED);
        sc_event_emit_now(&e.h);                                           /* synchronous */
        QA_CHECK_EQ(g_hits_now, 1);
    }
}

static uint32_t g_order[8], g_norder;
static void ord_cb(const sc_event_header *h, void *u) { (void)h; if (g_norder < 8) g_order[g_norder++] = (uint32_t)(uintptr_t)u; }

static void t_reentrancy(void)
{
    qa_engine_begin(QA_EVENTS);
    uint32_t sa = sc_event_subscribe(SC_EVT_UI_NOTIFY, a_cb, NULL, 0);
    g_sub_b = sc_event_subscribe(SC_EVT_UI_NOTIFY, b_cb, NULL, 10);
    uint32_t sn = sc_event_subscribe(SC_EVT_SETTINGS_CHANGED, now_cb, NULL, 0);
    emit_g(SC_EVT_UI_NOTIFY, 0, 0);
    sc_events_dispatch();
    QA_CHECK_EQ(g_hits_a, 1);
    QA_CHECK_EQ(g_hits_b, 0);
    /* late subscriber added mid-dispatch: whether it sees the in-flight event is unspecified;
     * it must see the next one, and before a (priority -100 < 0) */
    uint32_t late_before = g_hits_late;
    emit_g(SC_EVT_UI_NOTIFY, 0, 0);
    sc_events_dispatch();
    QA_CHECK_EQ(g_hits_late, late_before + 1);
    QA_CHECK_EQ(g_hits_a, 2);
    QA_CHECK_EQ(g_hits_b, 0);
    sc_event_unsubscribe(sa);
    sc_event_unsubscribe(sn);
    sc_event_unsubscribe(g_sub_late);

    /* order after mid-dispatch subscription + compaction is (priority, subscription order) */
    uint32_t s1 = sc_event_subscribe(SC_EVT_EMP, ord_cb, (void *)1, 5);
    uint32_t s2 = sc_event_subscribe(SC_EVT_EMP, ord_cb, (void *)2, 5);
    uint32_t s3 = sc_event_subscribe(SC_EVT_EMP, ord_cb, (void *)3, -5);
    g_norder = 0;
    sc_evt_generic e;
    memset(&e, 0, sizeof(e));
    SC_EVENT_INIT(e, SC_EVT_EMP);
    sc_event_emit(&e.h);
    sc_events_dispatch();
    QA_CHECK_EQ(g_norder, 3);
    QA_CHECK_EQ(g_order[0], 3); QA_CHECK_EQ(g_order[1], 1); QA_CHECK_EQ(g_order[2], 2);
    sc_event_unsubscribe(s1); sc_event_unsubscribe(s2); sc_event_unsubscribe(s3);

    /* malformed events are rejected, not buffered */
    sc_event_header bad = { SC_EVT_UI_NOTIFY, 4, 0, 0 };
    sc_event_emit(&bad);
    bad.size = SC_EVENT_MAX_SIZE + 8;
    sc_event_emit(&bad);
    bad.size = sizeof(sc_event_header); bad.type = SC_EVT_TYPE_MAX;
    sc_event_emit(&bad);
    bad.type = SC_EVT_NONE;
    sc_event_emit(&bad);
    sc_event_emit(NULL);
    QA_CHECK_EQ(sc_events_pending(), 0);
    QA_CHECK_EQ(sc_event_subscribe(SC_EVT_NONE, now_cb, NULL, 0), 0);
    QA_CHECK_EQ(sc_event_subscribe((sc_event_type)5000, now_cb, NULL, 0), 0);
    qa_engine_end();
}

int main(int argc, char **argv)
{
    qa_init(argc, argv);
    static const qa_test k_tests[] = {
        QA_TEST(t_chain_depths), QA_TEST(t_fanout), QA_TEST(t_self_reemit_bounded),
        QA_TEST(t_worker_emit_during_dispatch), QA_TEST(t_reentrancy),
    };
    return qa_run(k_tests, QA_COUNT(k_tests));
}
