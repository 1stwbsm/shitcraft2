/*
 * sc_qa_engine.h — Engine bring-up helpers for QA tests built on sc_qa.h.
 *
 * Owner: qa-tester (tests/common/).
 * Uses engine-internal headers (core_private.h, ecs_private.h): QA tests are white-box and
 * link sc_core / sc_ecs directly. Not for module code.
 * Thread-safety: main thread only.
 *
 *   qa_engine_begin(flags)  core (+ jobs, events, ecs per flags) with a fresh temp user dir.
 *   qa_engine_end()         tears down jobs, events, ECS, core (main.c order); counts leaked heap blocks as a
 *                           failure (debug builds track every SC_ALLOC).
 */
#ifndef SC_QA_ENGINE_H
#define SC_QA_ENGINE_H

#include "sc_qa.h"
#include "core/core_private.h"
#include "ecs/ecs_private.h"
#include "sc/sc_core.h"
#include "sc/sc_ecs.h"
#include "sc/sc_events.h"
#include "sc/sc_jobs.h"

enum { QA_JOBS = 1, QA_EVENTS = 2, QA_ECS = 4, QA_ALL = 7 };

static uint32_t qa__engine_flags;

static inline void qa_engine_begin_ex(uint32_t flags, uint32_t workers, sc_log_level lvl)
{
    sc_core_desc d;
    sc_core_desc_defaults(&d);
    d.user_dir = qa_tempdir();
    d.log_file = "qa.log";
    d.log_level = lvl;
    d.log_stdout = false;
    d.load_user_config = false;
    if (!sc_core_init(&d)) { fprintf(stderr, "qa: sc_core_init failed\n"); exit(2); }
    if ((flags & (QA_JOBS | QA_EVENTS | QA_ECS)) && !sc_jobs_init(workers)) { fprintf(stderr, "qa: jobs init failed\n"); exit(2); }
    if ((flags & (QA_EVENTS | QA_ECS)) && !sc_events_init()) { fprintf(stderr, "qa: events init failed\n"); exit(2); }
    if ((flags & QA_ECS) && !sc_ecs_init()) { fprintf(stderr, "qa: ecs init failed\n"); exit(2); }
    qa__engine_flags = flags;
}

static inline void qa_engine_begin(uint32_t flags) { qa_engine_begin_ex(flags, 0, SC_LOG_WARN); }

static inline void qa_engine_end(void)
{
    uint32_t f = qa__engine_flags;
    /* Same order as src/main.c: stop every producer first (jobs + IO thread join, so no job
     * can still emit events or record ECS commands), then the event bus, then the ECS. */
    if (f & (QA_JOBS | QA_EVENTS | QA_ECS)) sc_jobs_shutdown();
    if (f & (QA_EVENTS | QA_ECS)) sc_events_shutdown();
    if (f & QA_ECS) sc_ecs_shutdown();
    size_t leaks = sc_core_shutdown(false);
    QA_CHECK_MSG(leaks == 0, "%zu heap block(s) leaked (see qa.log in the temp user dir)", leaks);
    qa__engine_flags = 0;
}

#endif /* SC_QA_ENGINE_H */
