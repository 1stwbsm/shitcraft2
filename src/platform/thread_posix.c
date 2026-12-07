/*
 * thread_posix.c — sc_thread / sc_mutex / sc_cond wrappers over pthreads (Linux, macOS, BSD).
 *
 * Owner: engine-core (src/platform/).
 * Thread-safety: every function callable from any thread; objects follow pthread rules.
 * Memory: these OS-primitive wrappers sit *below* the tagged allocator (which itself needs a
 *         mutex), so they use calloc/free directly — the one documented exception to the
 *         "no naked malloc outside core/alloc" rule. They are few and long-lived.
 */
#if !defined(_WIN32)

#if !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1   /* pthread_setname_np, CLOCK_MONOTONIC for condattr */
#endif

#include "platform_private.h"

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

struct sc_thread {
    pthread_t    tid;
    sc_thread_fn fn;
    void        *user;
    int          result;
    char         name[32];
};

struct sc_mutex { pthread_mutex_t m; };
struct sc_cond  { pthread_cond_t c; };

void sc_thread_set_current_name(const char *name)
{
    if (!name) return;
    char buf[16];
    strncpy(buf, name, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';
#if defined(__APPLE__)
    pthread_setname_np(buf);
#elif defined(__linux__)
    pthread_setname_np(pthread_self(), buf);
#endif
}

static void *thread_trampoline(void *arg)
{
    sc_thread *t = (sc_thread *)arg;
    sc_thread_set_current_name(t->name);
    t->result = t->fn(t->user);
    return NULL;
}

sc_thread *sc_thread_create(sc_thread_fn fn, void *user, const char *name)
{
    sc_thread *t = (sc_thread *)calloc(1, sizeof(*t));
    if (!t) return NULL;
    t->fn = fn;
    t->user = user;
    if (name) strncpy(t->name, name, sizeof(t->name) - 1);
    if (pthread_create(&t->tid, NULL, thread_trampoline, t) != 0) {
        free(t);
        return NULL;
    }
    return t;
}

int sc_thread_join(sc_thread *t)
{
    if (!t) return -1;
    pthread_join(t->tid, NULL);
    int r = t->result;
    free(t);
    return r;
}

sc_mutex *sc_mutex_create(void)
{
    sc_mutex *m = (sc_mutex *)calloc(1, sizeof(*m));
    if (!m) return NULL;
    pthread_mutex_init(&m->m, NULL);
    return m;
}

void sc_mutex_destroy(sc_mutex *m)
{
    if (!m) return;
    pthread_mutex_destroy(&m->m);
    free(m);
}

void sc_mutex_lock(sc_mutex *m)   { pthread_mutex_lock(&m->m); }
void sc_mutex_unlock(sc_mutex *m) { pthread_mutex_unlock(&m->m); }

sc_cond *sc_cond_create(void)
{
    sc_cond *c = (sc_cond *)calloc(1, sizeof(*c));
    if (!c) return NULL;
#if defined(__APPLE__)
    pthread_cond_init(&c->c, NULL);
#else
    pthread_condattr_t attr;
    pthread_condattr_init(&attr);
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    pthread_cond_init(&c->c, &attr);
    pthread_condattr_destroy(&attr);
#endif
    return c;
}

void sc_cond_destroy(sc_cond *c)
{
    if (!c) return;
    pthread_cond_destroy(&c->c);
    free(c);
}

void sc_cond_wait(sc_cond *c, sc_mutex *m) { pthread_cond_wait(&c->c, &m->m); }
void sc_cond_signal(sc_cond *c)            { pthread_cond_signal(&c->c); }
void sc_cond_broadcast(sc_cond *c)         { pthread_cond_broadcast(&c->c); }

bool sc_cond_wait_timeout(sc_cond *c, sc_mutex *m, uint32_t timeout_ms)
{
    struct timespec ts;
#if defined(__APPLE__)
    clock_gettime(CLOCK_REALTIME, &ts);
#else
    clock_gettime(CLOCK_MONOTONIC, &ts);
#endif
    ts.tv_sec += (time_t)(timeout_ms / 1000u);
    ts.tv_nsec += (long)(timeout_ms % 1000u) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec += 1; ts.tv_nsec -= 1000000000L; }
    return pthread_cond_timedwait(&c->c, &m->m, &ts) != ETIMEDOUT;
}

uint32_t sc_cpu_count(void)
{
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (uint32_t)n : 1u;
}

void sc_thread_yield(void) { sched_yield(); }

void sc_sleep_ms(uint32_t ms)
{
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) { }
}

#else
typedef int sc_thread_posix_unused_tu;   /* ISO C forbids an empty translation unit */
#endif /* !_WIN32 */
