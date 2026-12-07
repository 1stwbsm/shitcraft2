/*
 * thread_win32.c — sc_thread / sc_mutex / sc_cond wrappers over Win32 (SRWLOCK +
 *                  CONDITION_VARIABLE).
 *
 * Owner: engine-core (src/platform/).
 * Thread-safety: every function callable from any thread.
 * Memory: uses calloc/free directly (sits below the tagged allocator; see thread_posix.c).
 * Status: written for portability; not compiled on the Linux dev box yet (unverified).
 */
#if defined(_WIN32)

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <process.h>
#include <stdlib.h>
#include <string.h>

#include "platform_private.h"

struct sc_thread {
    HANDLE       h;
    sc_thread_fn fn;
    void        *user;
    int          result;
    char         name[32];
};
struct sc_mutex { SRWLOCK lock; };
struct sc_cond  { CONDITION_VARIABLE cv; };

void sc_thread_set_current_name(const char *name)
{
    if (!name) return;
    wchar_t wbuf[64];
    int n = MultiByteToWideChar(CP_UTF8, 0, name, -1, wbuf, 64);
    if (n > 0) SetThreadDescription(GetCurrentThread(), wbuf);
}

static unsigned __stdcall thread_trampoline(void *arg)
{
    sc_thread *t = (sc_thread *)arg;
    sc_thread_set_current_name(t->name);
    t->result = t->fn(t->user);
    return 0;
}

sc_thread *sc_thread_create(sc_thread_fn fn, void *user, const char *name)
{
    sc_thread *t = (sc_thread *)calloc(1, sizeof(*t));
    if (!t) return NULL;
    t->fn = fn;
    t->user = user;
    if (name) strncpy(t->name, name, sizeof(t->name) - 1);
    t->h = (HANDLE)_beginthreadex(NULL, 0, thread_trampoline, t, 0, NULL);
    if (!t->h) { free(t); return NULL; }
    return t;
}

int sc_thread_join(sc_thread *t)
{
    if (!t) return -1;
    WaitForSingleObject(t->h, INFINITE);
    CloseHandle(t->h);
    int r = t->result;
    free(t);
    return r;
}

sc_mutex *sc_mutex_create(void)
{
    sc_mutex *m = (sc_mutex *)calloc(1, sizeof(*m));
    if (m) InitializeSRWLock(&m->lock);
    return m;
}
void sc_mutex_destroy(sc_mutex *m) { free(m); }
void sc_mutex_lock(sc_mutex *m)    { AcquireSRWLockExclusive(&m->lock); }
void sc_mutex_unlock(sc_mutex *m)  { ReleaseSRWLockExclusive(&m->lock); }

sc_cond *sc_cond_create(void)
{
    sc_cond *c = (sc_cond *)calloc(1, sizeof(*c));
    if (c) InitializeConditionVariable(&c->cv);
    return c;
}
void sc_cond_destroy(sc_cond *c)   { free(c); }
void sc_cond_wait(sc_cond *c, sc_mutex *m) { SleepConditionVariableSRW(&c->cv, &m->lock, INFINITE, 0); }
void sc_cond_signal(sc_cond *c)    { WakeConditionVariable(&c->cv); }
void sc_cond_broadcast(sc_cond *c) { WakeAllConditionVariable(&c->cv); }

bool sc_cond_wait_timeout(sc_cond *c, sc_mutex *m, uint32_t timeout_ms)
{
    return SleepConditionVariableSRW(&c->cv, &m->lock, timeout_ms, 0) != 0;
}

uint32_t sc_cpu_count(void)
{
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return si.dwNumberOfProcessors ? (uint32_t)si.dwNumberOfProcessors : 1u;
}

void sc_thread_yield(void) { SwitchToThread(); }
void sc_sleep_ms(uint32_t ms) { Sleep(ms); }

#else
typedef int sc_thread_win32_unused_tu;   /* ISO C forbids an empty translation unit */
#endif /* _WIN32 */
