/*
 * sc_types.h — Fundamental types, macros and math PODs shared by every module.
 *
 * Owner: Lead Architect (contract). Implementation: none (header-only).
 * Thread-safety: pure definitions; no state.
 */
#ifndef SC_TYPES_H
#define SC_TYPES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SC_TYPES_API_VERSION 1

/* ---- compiler portability ---------------------------------------------------------- */
#if defined(_MSC_VER)
#  define SC_INLINE      static __forceinline
#  define SC_NOINLINE    __declspec(noinline)
#  define SC_ALIGN(n)    __declspec(align(n))
#  define SC_LIKELY(x)   (x)
#  define SC_UNLIKELY(x) (x)
#  define SC_DEBUGBREAK() __debugbreak()
#else
#  define SC_INLINE      static inline __attribute__((always_inline))
#  define SC_NOINLINE    __attribute__((noinline))
#  define SC_ALIGN(n)    __attribute__((aligned(n)))
#  define SC_LIKELY(x)   __builtin_expect(!!(x), 1)
#  define SC_UNLIKELY(x) __builtin_expect(!!(x), 0)
#  define SC_DEBUGBREAK() __builtin_trap()
#endif

#define SC_ARRAY_COUNT(a) (sizeof(a) / sizeof((a)[0]))
#define SC_MIN(a, b) ((a) < (b) ? (a) : (b))
#define SC_MAX(a, b) ((a) > (b) ? (a) : (b))
#define SC_CLAMP(x, lo, hi) SC_MIN(SC_MAX((x), (lo)), (hi))
#define SC_UNUSED(x) ((void)(x))
#define SC_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)

/* Assertions: SC_ASSERT compiled out in release; SC_ASSERT_ALWAYS never. */
void sc_assert_fail(const char *expr, const char *file, int line, const char *msg);
#define SC_ASSERT_ALWAYS(c, msg) \
    do { if (SC_UNLIKELY(!(c))) sc_assert_fail(#c, __FILE__, __LINE__, (msg)); } while (0)
#if defined(SC_DEBUG)
#  define SC_ASSERT(c) SC_ASSERT_ALWAYS(c, NULL)
#else
#  define SC_ASSERT(c) ((void)0)
#endif

/* ---- math PODs (implementation lives in src/core/math; cglm interop is layout-compatible) */
typedef struct sc_vec2  { float x, y; } sc_vec2;
typedef struct sc_vec3  { float x, y, z; } sc_vec3;
typedef struct sc_vec4  { float x, y, z, w; } sc_vec4;
typedef struct sc_quat  { float x, y, z, w; } sc_quat;      /* unit quaternion, w = scalar */
typedef struct sc_mat4  { float m[16]; } sc_mat4;           /* column-major, GL convention */
typedef struct sc_ivec3 { int32_t x, y, z; } sc_ivec3;
typedef struct sc_aabb  { sc_vec3 min, max; } sc_aabb;
typedef struct sc_ray   { sc_vec3 origin, dir; } sc_ray;    /* dir normalised */

/* Rigid transform: position + rotation + uniform scale. */
typedef struct sc_xform {
    sc_vec3 pos;
    float   scale;
    sc_quat rot;
} sc_xform;

/* World positions inside a 2^30 block range fit float with <1/16 block error up to ~250k
 * blocks from origin. Beyond that, systems use camera-relative coordinates for rendering. */

/* ---- generic handle ---------------------------------------------------------------- */
/* 32-bit generational handle: low 20 bits index, high 12 bits generation. 0 = invalid. */
typedef uint32_t sc_handle;
#define SC_HANDLE_NULL 0u
#define SC_HANDLE_INDEX(h) ((h) & 0xFFFFFu)
#define SC_HANDLE_GEN(h)   ((h) >> 20)

typedef enum sc_result {
    SC_OK = 0,
    SC_ERR_GENERIC,
    SC_ERR_OUT_OF_MEMORY,
    SC_ERR_IO,
    SC_ERR_PARSE,
    SC_ERR_NOT_FOUND,
    SC_ERR_INVALID_ARG,
    SC_ERR_BUSY,
    SC_ERR_UNSUPPORTED
} sc_result;

/* Fixed simulation rate. */
#define SC_TICK_HZ 60
#define SC_TICK_DT (1.0f / (float)SC_TICK_HZ)

#endif /* SC_TYPES_H */
