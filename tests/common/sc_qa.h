/*
 * sc_qa.h — Shared QA test framework (header-only, no engine dependency).
 *
 * Owner: qa-tester (tests/common/). Module owners may use it for their own unit tests.
 * Thread-safety: QA_CHECK* may be called from any thread (atomic failure counter, stderr
 *   writes are line-buffered by libc). Registration/runner/RNG/tempdir: main thread.
 *
 * Features
 *   - Assertions with file:line: QA_CHECK, QA_CHECK_EQ (integers), QA_CHECK_STR, QA_CHECK_NEAR,
 *     QA_REQUIRE (aborts the current test case by returning from it).
 *   - Test registration: a static table of QA_TEST(fn) entries run by qa_run(), with an
 *     optional name filter (argv "--only NAME" or env SC_QA_ONLY).
 *   - Seeded RNG (xoshiro256**, independent of the engine's sc_rng so a bug there cannot
 *     hide a bug here). The seed comes from "--seed N", env SC_QA_SEED, or the wall clock,
 *     and is always printed so any failure is reproducible.
 *   - Temp directory helper: qa_tempdir() returns a fresh, unique directory (created under
 *     the scratch dir passed as the first non-option argv, else $TMPDIR or /tmp).
 *   - Soak duration: qa_soak_seconds(default) honours env SC_QA_SOAK_SECONDS.
 *
 * Usage
 *   static void t_foo(void) { QA_CHECK_EQ(1 + 1, 2); }
 *   static const qa_test k_tests[] = { QA_TEST(t_foo) };
 *   int main(int argc, char **argv) { qa_init(argc, argv); return qa_run(k_tests, QA_COUNT(k_tests)); }
 *
 * POSIX-only helpers (mkdtemp, getpid) are guarded; on Windows qa_tempdir falls back to a
 * timestamped name created with _mkdir.
 */
#ifndef SC_QA_H
#define SC_QA_H

#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#  define _POSIX_C_SOURCE 200809L
#endif

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#  include <direct.h>
#  include <process.h>
#else
#  include <sys/stat.h>
#  include <unistd.h>
#endif

/* ------------------------------------------------------------------ state ----------- */
static _Atomic int   qa__failures;
static _Atomic int   qa__checks;
static uint64_t      qa__seed;
static const char   *qa__scratch;           /* base dir for temp dirs */
static const char   *qa__only;              /* run a single test by name */
static uint32_t      qa__tempdir_seq;
static char          qa__tempdirs[16][512];

#define QA_COUNT(a) (sizeof(a) / sizeof((a)[0]))

/* ------------------------------------------------------------------ assertions ------ */
#define QA__FAIL(...) do { fprintf(stderr, "%s:%d: ", __FILE__, __LINE__); \
        fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); fflush(stderr); \
        atomic_fetch_add(&qa__failures, 1); } while (0)

#define QA_CHECK(c) do { atomic_fetch_add_explicit(&qa__checks, 1, memory_order_relaxed); \
        if (!(c)) QA__FAIL("CHECK failed: %s", #c); } while (0)

#define QA_CHECK_MSG(c, ...) do { atomic_fetch_add_explicit(&qa__checks, 1, memory_order_relaxed); \
        if (!(c)) { QA__FAIL("CHECK failed: %s", #c); fprintf(stderr, "    "); \
        fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

#define QA_CHECK_EQ(a, b) do { atomic_fetch_add_explicit(&qa__checks, 1, memory_order_relaxed); \
        long long qa_a_ = (long long)(a), qa_b_ = (long long)(b); \
        if (qa_a_ != qa_b_) QA__FAIL("CHECK_EQ failed: %s (%lld) != %s (%lld)", #a, qa_a_, #b, qa_b_); } while (0)

#define QA_CHECK_STR(a, b) do { atomic_fetch_add_explicit(&qa__checks, 1, memory_order_relaxed); \
        const char *qa_a_ = (a), *qa_b_ = (b); \
        if (!qa_a_ || !qa_b_ || strcmp(qa_a_, qa_b_) != 0) \
            QA__FAIL("CHECK_STR failed: %s ('%s') != %s ('%s')", #a, qa_a_ ? qa_a_ : "(null)", \
                     #b, qa_b_ ? qa_b_ : "(null)"); } while (0)

#define QA_CHECK_NEAR(a, b, eps) do { atomic_fetch_add_explicit(&qa__checks, 1, memory_order_relaxed); \
        double qa_a_ = (double)(a), qa_b_ = (double)(b); \
        if (!(qa_a_ - qa_b_ <= (eps) && qa_b_ - qa_a_ <= (eps))) \
            QA__FAIL("CHECK_NEAR failed: %s (%g) vs %s (%g), eps %g", #a, qa_a_, #b, qa_b_, (double)(eps)); } while (0)

/* Fails and returns from the current (void) test function. */
#define QA_REQUIRE(c) do { atomic_fetch_add_explicit(&qa__checks, 1, memory_order_relaxed); \
        if (!(c)) { QA__FAIL("REQUIRE failed: %s", #c); return; } } while (0)

static inline int qa_failures(void) { return atomic_load(&qa__failures); }

/* ------------------------------------------------------------------ RNG ------------- */
/* xoshiro256** (Blackman & Vigna), seeded through splitmix64. */
typedef struct qa_rng { uint64_t s[4]; } qa_rng;

static inline uint64_t qa_splitmix64(uint64_t *x)
{
    uint64_t z = (*x += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
static inline void qa_rng_seed(qa_rng *r, uint64_t seed)
{
    uint64_t x = seed;
    for (int i = 0; i < 4; ++i) r->s[i] = qa_splitmix64(&x);
}
static inline uint64_t qa_rotl(uint64_t x, int k) { return (x << k) | (x >> (64 - k)); }
static inline uint64_t qa_rng_u64(qa_rng *r)
{
    uint64_t *s = r->s;
    uint64_t res = qa_rotl(s[1] * 5, 7) * 9, t = s[1] << 17;
    s[2] ^= s[0]; s[3] ^= s[1]; s[1] ^= s[2]; s[0] ^= s[3]; s[2] ^= t; s[3] = qa_rotl(s[3], 45);
    return res;
}
static inline uint32_t qa_rng_u32(qa_rng *r) { return (uint32_t)(qa_rng_u64(r) >> 32); }
/* Uniform in [0, n); n > 0. */
static inline uint32_t qa_rng_below(qa_rng *r, uint32_t n) { return (uint32_t)(((uint64_t)qa_rng_u32(r) * n) >> 32); }
static inline bool qa_rng_chance(qa_rng *r, uint32_t percent) { return qa_rng_below(r, 100) < percent; }
static inline double qa_rng_f01(qa_rng *r) { return (double)(qa_rng_u64(r) >> 11) * (1.0 / 9007199254740992.0); }

/* Global test seed (printed by qa_init). Derive per-test streams with qa_rng_for(). */
static inline uint64_t qa_seed(void) { return qa__seed; }
static inline void qa_rng_for(qa_rng *r, const char *stream)
{
    uint64_t h = 1469598103934665603ull;   /* FNV-1a of the stream name, mixed with the seed */
    for (const char *p = stream; *p; ++p) h = (h ^ (uint8_t)*p) * 1099511628211ull;
    qa_rng_seed(r, qa__seed ^ h);
}

/* ------------------------------------------------------------------ temp dirs ------- */
static inline bool qa__mkdir(const char *p)
{
#if defined(_WIN32)
    return _mkdir(p) == 0;
#else
    return mkdir(p, 0755) == 0;
#endif
}

/* mkdir -p */
static inline bool qa_mkdirs(const char *path)
{
    char buf[512];
    size_t n = strlen(path);
    if (n == 0 || n >= sizeof(buf)) return false;
    memcpy(buf, path, n + 1);
    for (size_t i = 1; i < n; ++i) {
        if (buf[i] == '/') { buf[i] = '\0'; qa__mkdir(buf); buf[i] = '/'; }
    }
    qa__mkdir(buf);
#if defined(_WIN32)
    return true;
#else
    struct stat st;
    return stat(buf, &st) == 0 && S_ISDIR(st.st_mode);
#endif
}

/* Returns a fresh unique directory (valid until exit). Aborts the process on failure. */
static inline const char *qa_tempdir(void)
{
    uint32_t i = qa__tempdir_seq++ % 16u;
    const char *base = qa__scratch;
    if (!base) { base = getenv("TMPDIR"); if (!base || !*base) base = "/tmp"; }
    qa_mkdirs(base);
#if defined(_WIN32)
    snprintf(qa__tempdirs[i], sizeof(qa__tempdirs[i]), "%s/qa-%d-%u-%lld", base, _getpid(), qa__tempdir_seq,
             (long long)time(NULL));
    if (!qa_mkdirs(qa__tempdirs[i])) { fprintf(stderr, "qa_tempdir: cannot create %s\n", qa__tempdirs[i]); exit(2); }
#else
    snprintf(qa__tempdirs[i], sizeof(qa__tempdirs[i]), "%s/qa-XXXXXX", base);
    if (!mkdtemp(qa__tempdirs[i])) { fprintf(stderr, "qa_tempdir: mkdtemp failed under %s\n", base); exit(2); }
#endif
    return qa__tempdirs[i];
}

/* ------------------------------------------------------------------ time ------------ */
static inline double qa_now_sec(void)
{
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static inline double qa_soak_seconds(double def)
{
    const char *e = getenv("SC_QA_SOAK_SECONDS");
    if (e && *e) { double v = atof(e); if (v > 0) return v; }
    return def;
}

/* ------------------------------------------------------------------ registration ---- */
typedef struct qa_test { const char *name; void (*fn)(void); } qa_test;
#define QA_TEST(fn) { #fn, fn }

/* Parses "--seed N", "--only NAME" and the first positional argument (scratch dir). */
static inline void qa_init(int argc, char **argv)
{
    const char *env_seed = getenv("SC_QA_SEED");
    bool have_seed = false;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--seed") && i + 1 < argc) { qa__seed = strtoull(argv[++i], NULL, 0); have_seed = true; }
        else if (!strcmp(argv[i], "--only") && i + 1 < argc) qa__only = argv[++i];
        else if (!qa__scratch) qa__scratch = argv[i];
    }
    if (!have_seed && env_seed && *env_seed) { qa__seed = strtoull(env_seed, NULL, 0); have_seed = true; }
    if (!have_seed) {
        struct timespec ts;
        timespec_get(&ts, TIME_UTC);
        uint64_t x = (uint64_t)ts.tv_sec * 1000000007ull ^ (uint64_t)ts.tv_nsec;
        qa__seed = qa_splitmix64(&x);
    }
    if (!qa__only) { const char *o = getenv("SC_QA_ONLY"); if (o && *o) qa__only = o; }
    if (qa__scratch) qa_mkdirs(qa__scratch);
    printf("[ SEED ] %llu  (reproduce with --seed %llu or SC_QA_SEED=%llu)\n",
           (unsigned long long)qa__seed, (unsigned long long)qa__seed, (unsigned long long)qa__seed);
    fflush(stdout);
}

static inline int qa_run(const qa_test *tests, size_t n)
{
    int ran = 0;
    for (size_t i = 0; i < n; ++i) {
        if (qa__only && strcmp(qa__only, tests[i].name) != 0) continue;
        int f0 = qa_failures();
        double t0 = qa_now_sec();
        printf("[ RUN  ] %s\n", tests[i].name);
        fflush(stdout);
        tests[i].fn();
        printf("[ %s ] %s (%.2f s)\n", qa_failures() == f0 ? " OK " : "FAIL", tests[i].name, qa_now_sec() - t0);
        fflush(stdout);
        ran++;
    }
    if (ran == 0) { fprintf(stderr, "no test matched '%s'\n", qa__only ? qa__only : ""); return 2; }
    int f = qa_failures();
    printf("%s: %d test(s), %d check(s), %d failure(s), seed %llu\n", f ? "FAILED" : "PASSED", ran,
           atomic_load(&qa__checks), f, (unsigned long long)qa__seed);
    return f ? 1 : 0;
}

#endif /* SC_QA_H */
