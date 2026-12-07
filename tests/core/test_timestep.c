/*
 * test_timestep.c — Fixed-timestep accumulator tests (exact tick counts, alpha range,
 *                   spiral-of-death clamp, timescale) and end-to-end simulation determinism:
 *                   the same seed + scripted inputs give bit-identical ECS state regardless of
 *                   frame-time jitter and worker count (jobs + parallel queries + cmd buffers).
 *
 * Owner: engine-core (tests/core/).
 * Thread-safety: main thread drives; simulation fans out to job workers.
 */
#include "sc_test.h"
#include "ecs/ecs_private.h"
#include "sc/sc_ecs.h"
#include "sc/sc_jobs.h"

static void test_exact_ticks(void)
{
    sc_timestep ts;
    sc_timestep_init(&ts, 1.0 / 60.0, 5);
    uint32_t total = 0;
    for (int i = 0; i < 600; ++i) {
        uint32_t n = sc_timestep_advance(&ts, 1.0 / 60.0, 1.0);
        CHECK_EQ_INT(n, 1);
        total += n;
        float a = sc_timestep_alpha(&ts);
        CHECK(a >= 0.0f && a < 1.0f);
    }
    CHECK_EQ_INT(total, 600);
    /* 144 Hz display: 600 ticks need 1440 frames of 1/144 s. */
    sc_timestep_init(&ts, 1.0 / 60.0, 5);
    total = 0;
    float amin = 1, amax = 0;
    for (int i = 0; i < 1440; ++i) {
        total += sc_timestep_advance(&ts, 1.0 / 144.0, 1.0);
        float a = sc_timestep_alpha(&ts);
        amin = SC_MIN(amin, a);
        amax = SC_MAX(amax, a);
    }
    CHECK(total == 600 || total == 599);
    CHECK(amin >= 0.0f && amax < 1.0f && amax > 0.5f);   /* alpha sweeps the interval */
    /* 30 Hz: two ticks per frame. */
    sc_timestep_init(&ts, 1.0 / 60.0, 5);
    CHECK_EQ_INT(sc_timestep_advance(&ts, 1.0 / 30.0, 1.0), 2);
}

static void test_clamp_and_timescale(void)
{
    sc_timestep ts;
    sc_timestep_init(&ts, 1.0 / 60.0, 5);
    uint32_t n = sc_timestep_advance(&ts, 1.0, 1.0);   /* 1 s hitch */
    CHECK_EQ_INT(n, 5);                                /* spiral-of-death clamp */
    CHECK(ts.dropped_sec > 0.85);                      /* 1 - 5/60 s dropped */
    CHECK_EQ_INT(ts.clamp_events, 1);
    CHECK(sc_timestep_alpha(&ts) < 1.0f);
    CHECK_EQ_INT(sc_timestep_advance(&ts, 1.0 / 60.0, 1.0), 1);   /* recovers immediately */
    CHECK_EQ_INT(sc_timestep_advance(&ts, 1.0 / 60.0, 0.0), 0);   /* paused */
    CHECK_EQ_INT(sc_timestep_advance(&ts, 1.0 / 60.0, 2.0), 2);   /* double speed */
    CHECK_EQ_INT(sc_timestep_advance(&ts, -1.0, 1.0), 0);         /* bogus input ignored */
}

/* ---------------------------------------------------------------- determinism ------- */
typedef struct sim { sc_query *q; sc_rng rng; uint32_t spawned; } sim;

static void integrate_chunk(const sc_ecs_chunk_view *v, void *user)
{
    (void)user;
    sc_c_transform *t = (sc_c_transform *)v->columns[0];
    sc_c_velocity *vel = (sc_c_velocity *)v->columns[1];
    sc_c_lifetime *life = (sc_c_lifetime *)v->columns[2];
    sc_ecs_cmd *cb = sc_ecs_cmd_get();
    for (uint32_t i = 0; i < v->count; ++i) {
        vel[i].linear.y -= 9.81f * SC_TICK_DT;
        t[i].xf.pos.x += vel[i].linear.x * SC_TICK_DT;
        t[i].xf.pos.y += vel[i].linear.y * SC_TICK_DT;
        if (t[i].xf.pos.y < 0) { t[i].xf.pos.y = -t[i].xf.pos.y; vel[i].linear.y *= -0.9f; }
        life[i].remaining -= SC_TICK_DT;
        if (life[i].remaining <= 0.0f) sc_ecs_cmd_destroy(cb, v->entities[i]);   /* from jobs */
    }
}

static void sim_system(float dt, void *user)
{
    (void)dt;
    sim *s = (sim *)user;
    /* Spawn on main using the seeded RNG + a scripted "input": deterministic. */
    uint32_t spawn = 20u + (uint32_t)(sc_sim_tick_index() % 7u);
    sc_component_id comps[3] = { SC_CC.transform, SC_CC.velocity, SC_CC.lifetime };
    for (uint32_t i = 0; i < spawn; ++i) {
        sc_entity e = sc_ecs_create(comps, 3);
        ((sc_c_transform *)sc_ecs_get(e, SC_CC.transform))->xf.pos =
            (sc_vec3){ sc_rng_range(&s->rng, -10, 10), sc_rng_range(&s->rng, 0, 20), 0 };
        ((sc_c_velocity *)sc_ecs_get(e, SC_CC.velocity))->linear =
            (sc_vec3){ sc_rng_range(&s->rng, -3, 3), sc_rng_range(&s->rng, 0, 5), 0 };
        ((sc_c_lifetime *)sc_ecs_get(e, SC_CC.lifetime))->remaining = sc_rng_range(&s->rng, 0.2f, 3.0f);
        s->spawned++;
    }
    sc_ecs_query_each_chunk_parallel(s->q, integrate_chunk, NULL);
}

typedef struct hctx { uint64_t h; uint32_t n; } hctx;
static void hash_chunk(const sc_ecs_chunk_view *v, void *user)
{
    hctx *hc = (hctx *)user;
    const sc_c_transform *t = (const sc_c_transform *)v->columns[0];
    for (uint32_t i = 0; i < v->count; ++i) {
        uint32_t b[2];
        memcpy(&b[0], &t[i].xf.pos.x, 4);
        memcpy(&b[1], &t[i].xf.pos.y, 4);
        hc->h = sc_hash64(hc->h ^ b[0] ^ ((uint64_t)b[1] << 32) ^ v->entities[i]);
        hc->n++;
    }
}

/* Runs `ticks` simulation ticks driven by a jittered frame clock; returns the state hash. */
static uint64_t run_sim(uint32_t workers, uint32_t ticks, uint64_t jitter_seed, uint32_t *out_entities)
{
    CHECK(sc_jobs_init(workers));
    CHECK(sc_ecs_init());
    sim s;
    memset(&s, 0, sizeof(s));
    sc_rng_seed(&s.rng, 1234u, 7u);
    sc_query_desc qd;
    memset(&qd, 0, sizeof(qd));
    qd.all[0] = SC_CC.transform;
    qd.all[1] = SC_CC.velocity;
    qd.all[2] = SC_CC.lifetime;
    qd.all_count = 3;
    s.q = sc_ecs_query_create(&qd);
    sc_ecs_register_system("test.sim", SC_PHASE_PHYSICS, 0, sim_system, &s);

    sc_timestep ts;
    sc_timestep_init(&ts, (double)SC_TICK_DT, 5);
    sc_rng jitter;
    sc_rng_seed(&jitter, jitter_seed, 3u);
    uint64_t start_tick = sc_sim_tick_index();
    uint32_t done = 0;
    while (done < ticks) {
        double frame = (double)sc_rng_range(&jitter, 0.002f, 0.05f);   /* 20..500 Hz */
        uint32_t n = sc_timestep_advance(&ts, frame, 1.0);
        for (uint32_t i = 0; i < n && done < ticks; ++i, ++done) {
            sc_core_tick_begin();
            sc_ecs_run_tick(SC_TICK_DT);
            sc_core_tick_end();
        }
    }
    (void)start_tick;
    hctx hc = { 0x1234u, 0 };
    sc_ecs_query_each_chunk(s.q, hash_chunk, &hc);
    *out_entities = sc_ecs_entity_count();
    CHECK_EQ_INT(hc.n, *out_entities);
    sc_ecs_query_destroy(s.q);
    sc_ecs_shutdown();
    sc_jobs_shutdown();
    return hc.h;
}

static void test_determinism(void)
{
    /* sc_sim_tick_index is global and monotonic; the sim's spawn pattern depends on it, so
     * each run starts at a tick index ≡ 0 (mod 7) to make the runs comparable. */
    uint32_t e1, e2, e3;
    while (sc_sim_tick_index() % 7u) sc_core_tick_end();
    uint64_t h1 = run_sim(2, 300, 111, &e1);
    while (sc_sim_tick_index() % 7u) sc_core_tick_end();
    uint64_t h2 = run_sim(7, 300, 999, &e2);   /* different worker count + frame jitter */
    while (sc_sim_tick_index() % 7u) sc_core_tick_end();
    uint64_t h3 = run_sim(4, 300, 5, &e3);
    printf("  hashes %016llx %016llx %016llx, entities %u %u %u\n", (unsigned long long)h1,
           (unsigned long long)h2, (unsigned long long)h3, e1, e2, e3);
    CHECK(h1 == h2 && h2 == h3);
    CHECK(e1 == e2 && e2 == e3);
    CHECK(e1 > 100);
}

int main(int argc, char **argv)
{
    test_init(argc, argv);
    RUN(test_exact_ticks);
    RUN(test_clamp_and_timescale);
    RUN(test_determinism);
    return test_finish();
}
