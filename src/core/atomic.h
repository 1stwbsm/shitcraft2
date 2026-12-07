/*
 * atomic.h — Thin portability layer over C11 <stdatomic.h> plus CPU pause / TLS macros.
 *
 * Owner: engine-core (src/core/). Referenced by sc_platform.h as "SC_ATOMIC macros".
 * Thread-safety: these are the primitives; every use site must justify any non-seq_cst
 *                memory order in a comment.
 * MSVC note: requires /experimental:c11atomics (set in cmake/SCCompilerFlags.cmake).
 */
#ifndef SC_CORE_ATOMIC_H
#define SC_CORE_ATOMIC_H

#include <stdatomic.h>
#include <stdint.h>
#if defined(_MSC_VER)
#  include <intrin.h>
#endif

#define SC_ATOMIC(T) _Atomic(T)

#define sc_atomic_load_relaxed(p)       atomic_load_explicit((p), memory_order_relaxed)
#define sc_atomic_load_acquire(p)       atomic_load_explicit((p), memory_order_acquire)
#define sc_atomic_store_relaxed(p, v)   atomic_store_explicit((p), (v), memory_order_relaxed)
#define sc_atomic_store_release(p, v)   atomic_store_explicit((p), (v), memory_order_release)
#define sc_atomic_add_relaxed(p, v)     atomic_fetch_add_explicit((p), (v), memory_order_relaxed)
#define sc_atomic_sub_relaxed(p, v)     atomic_fetch_sub_explicit((p), (v), memory_order_relaxed)

#if defined(_MSC_VER)
#  define SC_THREAD_LOCAL __declspec(thread)
#else
#  define SC_THREAD_LOCAL _Thread_local
#endif

/* Spin-wait hint for busy loops. */
static inline void sc_cpu_pause(void)
{
#if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#elif defined(__aarch64__) || defined(__arm__)
    __asm__ __volatile__("yield");
#elif defined(_MSC_VER) && (defined(_M_ARM64) || defined(_M_ARM))
    __yield();
#elif defined(_MSC_VER)
    _mm_pause();
#endif
}

/* Cache line size used for padding hot atomics to avoid false sharing. */
#define SC_CACHE_LINE 64

#endif /* SC_CORE_ATOMIC_H */
