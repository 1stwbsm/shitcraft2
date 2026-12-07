/*
 * test_qa_ecs_model.c — ECS model-based random testing: random create/add/remove/destroy/
 *                       command-buffer sequences across many archetypes, checked against a
 *                       naive reference model (per-entity component mask + data stamp).
 *
 * Owner: qa-tester (tests/qa/).
 * Thread-safety: main thread (structural API); one phase uses command buffers filled from
 *   jobs and played back on main.
 *
 * Every component's bytes are a pure function of (entity index, component, stamp), so data
 * that is moved between archetypes, swap-removed or overwritten can be verified bit-exactly.
 * Component sizes cover tags (0 bytes), odd sizes, 64-byte alignment and a component larger
 * than a 16 KiB chunk. Seeds: the global seed (logged) derives one stream per round; a
 * failing round prints its round index and op number.
 * Rounds/ops: env SC_QA_ECS_ROUNDS (default 12) x SC_QA_ECS_OPS (default 30000).
 */
#include "sc_qa_engine.h"

#define NCOMP     14
#define MAX_ENT   4096

typedef struct model_ent {
    sc_entity e;
    uint32_t  mask;               /* bit i = has component i */
    uint32_t  stamp[NCOMP];       /* data generation per component */
    bool      pending;            /* destroy requested, not yet flushed */
} model_ent;

static sc_component_id g_cid[NCOMP];
static uint32_t        g_size[NCOMP];
static model_ent       g_m[MAX_ENT];
static uint32_t        g_mcount;
static uint32_t        g_round, g_op;
static uint32_t        g_fail_budget = 20;   /* stop printing after this many failures */

#define MFAIL(...) do { if (g_fail_budget) { g_fail_budget--; \
        QA__FAIL("round %u op %u: ", g_round, g_op); fprintf(stderr, "    "); \
        fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } else atomic_fetch_add(&qa__failures, 1); } while (0)

static inline uint8_t pat(sc_entity e, uint32_t c, uint32_t stamp, uint32_t i)
{
    uint64_t h = (uint64_t)SC_ENTITY_INDEX(e) * 0x9E3779B97F4A7C15ull ^ ((uint64_t)c << 40) ^ ((uint64_t)stamp << 20) ^ i;
    h ^= h >> 29; h *= 0xBF58476D1CE4E5B9ull; h ^= h >> 32;
    return (uint8_t)h;
}
static void fill(void *p, sc_entity e, uint32_t c, uint32_t stamp)
{
    uint8_t *b = (uint8_t *)p;
    for (uint32_t i = 0; i < g_size[c]; ++i) b[i] = pat(e, c, stamp, i);
}
static bool verify(const void *p, sc_entity e, uint32_t c, uint32_t stamp)
{
    const uint8_t *b = (const uint8_t *)p;
    for (uint32_t i = 0; i < g_size[c]; ++i) if (b[i] != pat(e, c, stamp, i)) return false;
    return true;
}
static bool is_zero(const void *p, uint32_t c)
{
    const uint8_t *b = (const uint8_t *)p;
    for (uint32_t i = 0; i < g_size[c]; ++i) if (b[i]) return false;
    return true;
}

static void register_components(void)
{
    static const uint32_t sizes[NCOMP]  = { 0, 1, 4, 8, 12, 16, 24, 64, 100, 200, 1000, 3000, 9000, 20000 };
    static const uint32_t aligns[NCOMP] = { 1, 1, 4, 8, 4, 16, 8, 64, 4, 8, 16, 8, 32, 16 };
    for (uint32_t i = 0; i < NCOMP; ++i) {
        char name[32];
        snprintf(name, sizeof(name), "qa_comp_%u", i);
        g_size[i] = sizes[i];
        g_cid[i] = sc_ecs_register_component(name, sizes[i], aligns[i]);
        QA_CHECK(g_cid[i] != SC_COMPONENT_INVALID);
    }
}

static uint32_t rand_mask(qa_rng *r)
{
    /* Bias to small sets (many distinct archetypes, cheap), occasionally large ones. */
    uint32_t m = 0;
    uint32_t n = qa_rng_chance(r, 10) ? qa_rng_below(r, NCOMP + 1) : qa_rng_below(r, 5);
    for (uint32_t k = 0; k < n; ++k) m |= 1u << qa_rng_below(r, NCOMP);
    /* the 20000-byte component makes every chunk ~20 KiB: keep it rarer */
    if ((m & (1u << 13)) && qa_rng_chance(r, 70)) m &= ~(1u << 13);
    return m;
}

static uint32_t ids_of(uint32_t mask, sc_component_id *out)
{
    uint32_t n = 0;
    for (uint32_t c = 0; c < NCOMP; ++c) if (mask & (1u << c)) out[n++] = g_cid[c];
    return n;
}

/* --------------------------------------------------------------- full check ------ */
typedef struct qctx { uint32_t all, none; uint32_t seen; uint32_t terms[NCOMP]; uint32_t nterms; } qctx;

static model_ent *find_model(sc_entity e)
{
    for (uint32_t i = 0; i < g_mcount; ++i) if (g_m[i].e == e) return &g_m[i];
    return NULL;
}

static void q_chunk(const sc_ecs_chunk_view *v, void *user)
{
    qctx *q = (qctx *)user;
    for (uint32_t i = 0; i < v->count; ++i) {
        sc_entity e = v->entities[i];
        model_ent *m = find_model(e);
        q->seen++;
        if (!m) { MFAIL("query returned entity %llx unknown to the model", (unsigned long long)e); continue; }
        if ((m->mask & q->all) != q->all || (m->mask & q->none)) {
            MFAIL("query all=%x none=%x returned entity with mask %x", q->all, q->none, m->mask);
            continue;
        }
        for (uint32_t t = 0; t < q->nterms; ++t) {
            uint32_t c = q->terms[t];
            const uint8_t *col = (const uint8_t *)v->columns[t] + (size_t)i * g_size[c];
            if (g_size[c] && !verify(col, e, c, m->stamp[c])) MFAIL("query column data mismatch (comp %u)", c);
        }
    }
}

static void full_check(qa_rng *r)
{
    uint32_t alive = 0;
    for (uint32_t i = 0; i < g_mcount; ++i) {
        model_ent *m = &g_m[i];
        bool a = sc_ecs_alive(m->e);
        if (a == m->pending) MFAIL("alive(%llx) = %d, model pending = %d", (unsigned long long)m->e, a, m->pending);
        alive++;
        for (uint32_t c = 0; c < NCOMP; ++c) {
            bool want = !m->pending && (m->mask & (1u << c));
            bool has = sc_ecs_has(m->e, g_cid[c]);
            if (has != want) { MFAIL("has(ent %u, comp %u) = %d, want %d", SC_ENTITY_INDEX(m->e), c, has, want); continue; }
            void *p = sc_ecs_get(m->e, g_cid[c]);
            if (want && !p) MFAIL("get(ent, comp %u) NULL but has", c);
            if (!want && p) MFAIL("get(ent, comp %u) non-NULL but absent", c);
            if (want && p && !verify(p, m->e, c, m->stamp[c])) MFAIL("data mismatch ent %u comp %u", SC_ENTITY_INDEX(m->e), c);
        }
    }
    /* entity_count counts entities until their destroy is flushed */
    if (sc_ecs_entity_count() != alive) MFAIL("entity_count %u, model %u", sc_ecs_entity_count(), alive);

    /* a few random queries, iterated and counted */
    for (int k = 0; k < 3; ++k) {
        qctx q;
        memset(&q, 0, sizeof(q));
        sc_query_desc d;
        memset(&d, 0, sizeof(d));
        uint32_t all = rand_mask(r) & 0x7FFu, none = rand_mask(r) & ~all & 0x3FFFu;
        for (uint32_t c = 0; c < NCOMP; ++c) {
            if (all & (1u << c)) { d.all[d.all_count++] = g_cid[c]; q.terms[q.nterms++] = c; }
            if (none & (1u << c)) d.none[d.none_count++] = g_cid[c];
        }
        q.all = all;
        q.none = none;
        sc_query *qq = sc_ecs_query_create(&d);
        if (!qq) { MFAIL("query_create failed"); continue; }
        uint32_t want = 0;
        for (uint32_t i = 0; i < g_mcount; ++i)
            if ((g_m[i].mask & all) == all && !(g_m[i].mask & none)) want++;
        /* pending-destroy entities still live in their archetype until the flush */
        uint32_t got = sc_ecs_query_count(qq);
        if (got != want) MFAIL("query count all=%x none=%x: %u, model %u", all, none, got, want);
        sc_ecs_query_each_chunk(qq, q_chunk, &q);
        if (q.seen != want) MFAIL("query iteration saw %u, model %u", q.seen, want);
        sc_ecs_query_destroy(qq);
    }
}

/* --------------------------------------------------------------- command buffers from jobs */
typedef struct cmd_job { sc_entity e; uint32_t comp; uint32_t stamp; int op; } cmd_job;
static void cmd_job_fn(void *d)
{
    cmd_job *j = (cmd_job *)d;
    sc_ecs_cmd *cb = sc_ecs_cmd_get();
    if (j->op == 0) {
        uint8_t buf[20000];
        fill(buf, j->e, j->comp, j->stamp);
        sc_ecs_cmd_set(cb, j->e, g_cid[j->comp], buf);
    } else {
        sc_ecs_cmd_remove(cb, j->e, g_cid[j->comp]);
    }
}

/* --------------------------------------------------------------- one round -------- */
static void run_round(uint32_t round, uint32_t ops)
{
    qa_rng r;
    char stream[32];
    snprintf(stream, sizeof(stream), "ecs_round_%u", round);
    qa_rng_for(&r, stream);
    g_round = round;
    g_mcount = 0;
    uint32_t stamp = 1;
    sc_component_id ids[NCOMP];

    for (g_op = 0; g_op < ops; ++g_op) {
        uint32_t k = qa_rng_below(&r, 100);
        model_ent *m = g_mcount ? &g_m[qa_rng_below(&r, g_mcount)] : NULL;
        if (k < 18 || !m) {                                         /* create */
            if (g_mcount >= MAX_ENT) continue;
            uint32_t mask = rand_mask(&r);
            uint32_t n = ids_of(mask, ids);
            /* duplicate ids in the input must be tolerated */
            if (n && qa_rng_chance(&r, 10)) ids[n++ % NCOMP] = ids[0];
            sc_entity e = sc_ecs_create(ids, n);
            if (!e) { MFAIL("create failed"); continue; }
            if (find_model(e)) MFAIL("create returned an id that is still live: %llx", (unsigned long long)e);
            model_ent *nm = &g_m[g_mcount++];
            memset(nm, 0, sizeof(*nm));
            nm->e = e;
            nm->mask = mask;
            for (uint32_t c = 0; c < NCOMP; ++c) {
                if (!(mask & (1u << c))) continue;
                void *p = sc_ecs_get(e, g_cid[c]);
                if (!p) { MFAIL("new entity lacks comp %u", c); continue; }
                if (!is_zero(p, c)) MFAIL("new component %u not zeroed", c);
                nm->stamp[c] = stamp++;
                fill(p, e, c, nm->stamp[c]);
            }
        } else if (k < 45) {                                         /* add */
            if (m->pending) continue;
            uint32_t c = qa_rng_below(&r, NCOMP);
            if (c == 13 && qa_rng_chance(&r, 70)) c = 12;
            void *p = sc_ecs_add(m->e, g_cid[c]);
            if (!p) { MFAIL("add comp %u failed", c); continue; }
            if (!is_zero(p, c)) MFAIL("add comp %u: returned memory not zeroed", c);
            m->mask |= 1u << c;
            m->stamp[c] = stamp++;
            fill(p, m->e, c, m->stamp[c]);
        } else if (k < 70) {                                         /* remove */
            if (m->pending) continue;
            uint32_t c = qa_rng_below(&r, NCOMP);
            sc_ecs_remove(m->e, g_cid[c]);
            m->mask &= ~(1u << c);
        } else if (k < 80) {                                         /* destroy (deferred) */
            if (qa_rng_chance(&r, 15)) sc_ecs_destroy(m->e);         /* double destroy is a no-op */
            sc_ecs_destroy(m->e);
            m->pending = true;
        } else if (k < 84) {                                         /* flush destroys */
            sc_ecs_flush_destroyed();
            uint32_t w = 0;
            for (uint32_t i = 0; i < g_mcount; ++i) {
                if (g_m[i].pending) {
                    if (sc_ecs_alive(g_m[i].e)) MFAIL("destroyed entity still alive");
                    continue;
                }
                g_m[w++] = g_m[i];
            }
            g_mcount = w;
        } else if (k < 90) {                                         /* overwrite via get */
            if (m->pending) continue;
            for (uint32_t c = 0; c < NCOMP; ++c) {
                if (!(m->mask & (1u << c))) continue;
                void *p = sc_ecs_get(m->e, g_cid[c]);
                if (!p) { MFAIL("get comp %u NULL", c); break; }
                m->stamp[c] = stamp++;
                fill(p, m->e, c, m->stamp[c]);
                break;
            }
        } else if (k < 95) {                                         /* main-thread command buffer */
            sc_ecs_cmd *cb = sc_ecs_cmd_get();
            uint32_t nc = 1 + qa_rng_below(&r, 6);
            model_ent *targets[6];
            uint32_t comps[6], stamps[6];
            int opk[6];
            uint32_t created = 0;
            for (uint32_t i = 0; i < nc; ++i) {
                model_ent *t = &g_m[qa_rng_below(&r, g_mcount)];
                targets[i] = t;
                comps[i] = qa_rng_below(&r, NCOMP - 1);
                opk[i] = (int)qa_rng_below(&r, 3);
                stamps[i] = stamp++;
                if (t->pending) { opk[i] = -1; continue; }
                if (opk[i] == 0) {
                    uint8_t buf[9000];
                    fill(buf, t->e, comps[i], stamps[i]);
                    sc_ecs_cmd_set(cb, t->e, g_cid[comps[i]], buf);
                } else if (opk[i] == 1) {
                    sc_ecs_cmd_remove(cb, t->e, g_cid[comps[i]]);
                } else if (g_mcount + created < MAX_ENT - 8) {
                    uint32_t mask = rand_mask(&r) & 0x1FFFu;
                    uint32_t n = ids_of(mask, ids);
                    sc_entity e = sc_ecs_cmd_create(cb, ids, n);
                    if (!e) { MFAIL("cmd_create failed"); opk[i] = -1; continue; }
                    if (sc_ecs_alive(e)) MFAIL("cmd_create entity alive before playback");
                    model_ent *nm = &g_m[g_mcount + created++];
                    memset(nm, 0, sizeof(*nm));
                    nm->e = e;
                    nm->mask = mask;   /* created zeroed: stamp 0 means "expect zeros" below */
                    targets[i] = nm;
                } else opk[i] = -1;
            }
            sc_ecs_cmd_flush();
            g_mcount += created;
            for (uint32_t i = 0; i < nc; ++i) {
                model_ent *t = targets[i];
                if (opk[i] == 0) { t->mask |= 1u << comps[i]; t->stamp[comps[i]] = stamps[i]; }
                else if (opk[i] == 1) t->mask &= ~(1u << comps[i]);
                else if (opk[i] == 2) {
                    /* fresh entity: components are zero; give them stamps by writing now */
                    for (uint32_t c = 0; c < NCOMP; ++c) {
                        if (!(t->mask & (1u << c))) continue;
                        void *p = sc_ecs_get(t->e, g_cid[c]);
                        if (!p) { MFAIL("cmd-created entity lacks comp %u", c); continue; }
                        if (!is_zero(p, c)) MFAIL("cmd-created comp %u not zeroed", c);
                        t->stamp[c] = stamp++;
                        fill(p, t->e, c, t->stamp[c]);
                    }
                }
            }
        } else if (k < 97) {                                         /* command buffers from jobs */
            static cmd_job jobs[64];
            sc_job_desc descs[64];
            uint32_t n = 1 + qa_rng_below(&r, 64), used = 0;
            uint32_t touched[64];
            for (uint32_t i = 0; i < n; ++i) {
                uint32_t ti = qa_rng_below(&r, g_mcount);
                if (g_m[ti].pending) continue;
                bool dupe = false;   /* one op per entity per batch: job order is schedule-dependent */
                for (uint32_t q = 0; q < used; ++q) if (touched[q] == ti) dupe = true;
                if (dupe) continue;
                touched[used] = ti;
                jobs[used] = (cmd_job){ g_m[ti].e, qa_rng_below(&r, NCOMP), stamp++, (int)qa_rng_below(&r, 2) };
                descs[used] = (sc_job_desc){ cmd_job_fn, &jobs[used], SC_JOB_NORMAL, "qa.ecs_cmd" };
                used++;
            }
            sc_job_counter *c = sc_job_counter_create();
            sc_jobs_submit(descs, used, c);
            sc_jobs_wait(c);
            sc_job_counter_destroy(c);
            sc_ecs_cmd_flush();
            for (uint32_t i = 0; i < used; ++i) {
                model_ent *t = &g_m[touched[i]];
                if (jobs[i].op == 0) { t->mask |= 1u << jobs[i].comp; t->stamp[jobs[i].comp] = jobs[i].stamp; }
                else t->mask &= ~(1u << jobs[i].comp);
            }
        } else {                                                     /* stale handle probes */
            sc_entity stale = m->e + ((sc_entity)7 << 32);   /* wrong generation */
            if (sc_ecs_alive(stale) || sc_ecs_get(stale, g_cid[1]) || sc_ecs_add(stale, g_cid[1]))
                MFAIL("stale handle accepted");
            sc_ecs_remove(stale, g_cid[1]);
            sc_ecs_destroy(stale);
        }
        if ((g_op % 997u) == 0) full_check(&r);
        if (g_fail_budget == 0) break;
    }
    full_check(&r);
    /* clean up every entity so the next round starts empty */
    for (uint32_t i = 0; i < g_mcount; ++i) sc_ecs_destroy(g_m[i].e);
    sc_ecs_flush_destroyed();
    g_mcount = 0;
    if (sc_ecs_entity_count() != 0) MFAIL("entities left after cleanup: %u", sc_ecs_entity_count());
}

static void t_ecs_model(void)
{
    uint32_t rounds = 12, ops = 30000;
    const char *e1 = getenv("SC_QA_ECS_ROUNDS"), *e2 = getenv("SC_QA_ECS_OPS");
    if (e1 && *e1) rounds = (uint32_t)strtoul(e1, NULL, 10);
    if (e2 && *e2) ops = (uint32_t)strtoul(e2, NULL, 10);
    qa_engine_begin(QA_ALL);
    register_components();
    for (uint32_t i = 0; i < rounds && g_fail_budget; ++i) {
        double t0 = qa_now_sec();
        run_round(i, ops);
        sc_ecs_stats st;
        sc_ecs_get_stats(&st);
        printf("  round %u: %u ops, archetypes %u, chunks %u (%zu KiB), %.2f s\n", i, ops, st.archetypes, st.chunks,
               st.chunk_bytes / 1024, qa_now_sec() - t0);
        fflush(stdout);
    }
    qa_engine_end();
}

int main(int argc, char **argv)
{
    qa_init(argc, argv);
    static const qa_test k_tests[] = { QA_TEST(t_ecs_model) };
    return qa_run(k_tests, QA_COUNT(k_tests));
}
