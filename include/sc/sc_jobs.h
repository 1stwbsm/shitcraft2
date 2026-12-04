/*
 * sc_jobs.h — Work-stealing job system.
 *
 * Owner: Lead (contract) / engine-core (src/core/jobs*).
 * Model: lightweight tasks (no fibers in v1). Each worker owns a Chase–Lev deque per priority;
 * idle workers steal. Dependencies via atomic counters. A thread that waits on a counter
 * executes other jobs while it waits (help-while-waiting), so waiting never deadlocks as long
 * as jobs do not block on locks held by the waiter.
 * Thread-safety: every function is callable from any thread unless stated.
 */
#ifndef SC_JOBS_H
#define SC_JOBS_H

#include "sc_types.h"

#define SC_JOBS_API_VERSION 1

typedef enum sc_job_priority {
    SC_JOB_HIGH = 0,     /* frame-critical: physics islands, animation, culling */
    SC_JOB_NORMAL,       /* meshing, pathfinding, lighting */
    SC_JOB_LOW,          /* world gen, nuke carving, compression, asset decode */
    SC_JOB_PRIORITY_COUNT
} sc_job_priority;

typedef void (*sc_job_fn)(void *data);

/* Opaque completion counter. Allocate with sc_job_counter_create or embed via handle. */
typedef struct sc_job_counter sc_job_counter;

typedef struct sc_job_desc {
    sc_job_fn       fn;
    void           *data;
    sc_job_priority priority;
    const char     *name;     /* static string for profiler */
} sc_job_desc;

bool     sc_jobs_init(uint32_t worker_count);   /* 0 = auto (cores-1, min 2). main thread */
void     sc_jobs_shutdown(void);                /* drains, joins. main thread */
uint32_t sc_jobs_worker_count(void);
int32_t  sc_jobs_thread_index(void);            /* 0 = main, 1..N workers, -1 foreign */

sc_job_counter *sc_job_counter_create(void);
void            sc_job_counter_destroy(sc_job_counter *c);
bool            sc_job_counter_done(const sc_job_counter *c);

/* Submit n jobs; counter (may be NULL) is incremented by n and decremented as each finishes. */
void sc_jobs_submit(const sc_job_desc *jobs, uint32_t n, sc_job_counter *counter);
/* Wait until counter reaches zero, running other jobs meanwhile. */
void sc_jobs_wait(sc_job_counter *counter);

/* Data-parallel helper: calls fn(begin, end, user) over [0,count) split into batches. Blocks. */
typedef void (*sc_parallel_for_fn)(uint32_t begin, uint32_t end, void *user);
void sc_jobs_parallel_for(uint32_t count, uint32_t batch, sc_parallel_for_fn fn, void *user,
                          sc_job_priority priority);

/* Main-thread completion queue: workers post closures that run in PRE_SIM on main. */
void sc_jobs_post_main(sc_job_fn fn, void *data);
void sc_jobs_drain_main(uint32_t max_items);   /* main thread */

/* Blocking IO thread (single). */
void sc_io_submit(sc_job_fn fn, void *data);

#endif /* SC_JOBS_H */
