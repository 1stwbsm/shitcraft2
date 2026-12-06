/*
 * sc_engine.h — Engine lifecycle: core init/shutdown for the executable and test harnesses.
 *
 * Owner: Lead (contract) / engine-core (src/core/).
 * Users: src/main.c and tests/ ONLY. Game/engine modules must never call these.
 * Thread-safety: main thread only. sc_core_init marks the calling thread as the main thread;
 * sc_jobs_init and every other subsystem require it to have run first.
 * Proposal 0007 (split out of 0001 so module tests can start the real core).
 */
#ifndef SC_ENGINE_H
#define SC_ENGINE_H

#include "sc_core.h"

#define SC_ENGINE_API_VERSION 1

typedef struct sc_core_desc {
    const char  *user_dir;          /* root for SC_ROOT_USER (config/, logs/, saves/); default "." */
    const char  *assets_dir;        /* root for SC_ROOT_ASSETS; default "assets" */
    const char  *log_file;          /* relative to user_dir; NULL = "logs/shitcraft2.log", "" = none */
    sc_log_level log_level;         /* minimum level recorded (default INFO) */
    bool         log_stdout;        /* echo to stdout/stderr */
    bool         load_user_config;  /* read config/user.ini cvar values at init */
} sc_core_desc;

void   sc_core_desc_defaults(sc_core_desc *d);
bool   sc_core_init(const sc_core_desc *desc);   /* main thread; marks it as the main thread */
size_t sc_core_shutdown(bool save_user_config);  /* returns leaked byte count (debug builds) */

#endif /* SC_ENGINE_H */
