/*
 * test_memory.c — Unit tests: tagged heap (alignment, realloc, tag accounting, leak detection,
 *                 guard-byte overrun death test), arenas (alignment, rewind, high water,
 *                 overflow), frame/tick arenas, pools (generations, stale handles, capacity,
 *                 thread-safe churn).
 *
 * Owner: engine-core (tests/core/).
 * Thread-safety: the pool stress test uses raw sc_thread workers; everything else main thread.
 */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#  define _POSIX_C_SOURCE 200809L
#endif
#include "sc_test.h"
#include "sc/sc_platform.h"

#if defined(__linux__)
#  include <signal.h>
#  include <sys/wait.h>
#  include <unistd.h>
#endif

static void test_heap_basic(void)
{
    size_t before = sc_mem_tag_bytes(SC_MEM_GAME);
    void *a = SC_ALLOC(100, SC_MEM_GAME);
    void *b = SC_ALLOC_ALIGNED(1000, 256, SC_MEM_GAME);
    CHECK(a && b);
    CHECK(((uintptr_t)a & 15u) == 0);
    CHECK(((uintptr_t)b & 255u) == 0);
    CHECK_EQ_INT(sc_mem_tag_bytes(SC_MEM_GAME), before + 1100);
    CHECK(sc_mem_tag_peak(SC_MEM_GAME) >= before + 1100);
    memset(a, 0x11, 100);
    a = SC_REALLOC(a, 5000, SC_MEM_GAME);
    CHECK(a != NULL);
    CHECK(((uint8_t *)a)[99] == 0x11);
    CHECK_EQ_INT(sc_mem_tag_bytes(SC_MEM_GAME), before + 6000);
    SC_FREE(a);
    SC_FREE(b);
    SC_FREE(NULL);
    CHECK_EQ_INT(sc_mem_tag_bytes(SC_MEM_GAME), before);
    CHECK_STR(sc_mem_tag_name(SC_MEM_NUKE), "NUKE");
}

static void test_leak_detection(void)
{
    if (!sc_mem_tracking_enabled()) { printf("  (tracking disabled in this build; skipped)\n"); return; }
    size_t base = sc_mem_live_blocks();
    void *leak1 = SC_ALLOC(64, SC_MEM_AI);
    void *leak2 = SC_ALLOC(32, SC_MEM_UI);
    CHECK_EQ_INT(sc_mem_live_blocks(), base + 2);
    /* The report logs each live block with file:line; it must count our two blocks. */
    size_t reported = sc_mem_report_leaks_count();
    CHECK(reported >= 2);
    SC_FREE(leak1);
    SC_FREE(leak2);
    CHECK_EQ_INT(sc_mem_live_blocks(), base);
}

static void test_guard_overrun_death(void)
{
#if defined(__linux__) && !defined(SC_TSAN)
    if (!sc_mem_tracking_enabled()) { printf("  (tracking disabled; skipped)\n"); return; }
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    if (pid == 0) {
        sc_log_set_stdout(false);
        uint8_t *p = (uint8_t *)SC_ALLOC(24, SC_MEM_TEMP);
        p[24] = 0x42;   /* one byte past the end: lands in the 16-byte guard, not ASan redzone */
        SC_FREE(p);     /* must abort / trap */
        _exit(0);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    CHECK(WIFSIGNALED(status));
    if (WIFSIGNALED(status)) printf("  child terminated by signal %d as expected\n", WTERMSIG(status));
#else
    printf("  (death test not available on this platform/sanitizer; skipped)\n");
#endif
}

static void test_arena(void)
{
    sc_arena a;
    CHECK(sc_arena_init(&a, 4096, SC_MEM_TEMP));
    uint8_t *p1 = (uint8_t *)sc_arena_push(&a, 3, 1);
    uint64_t *p2 = SC_ARENA_PUSH(&a, uint64_t, 4);
    CHECK(p1 && p2);
    CHECK(((uintptr_t)p2 & 7u) == 0);
    size_t mark = sc_arena_mark(&a);
    void *p3 = sc_arena_push_zero(&a, 1000, 64);
    CHECK(p3 && ((uintptr_t)p3 & 63u) == 0);
    CHECK(((uint8_t *)p3)[999] == 0);
    size_t hw = a.high_water;
    sc_arena_rewind(&a, mark);
    CHECK_EQ_INT(a.used, mark);
    CHECK_EQ_INT(a.high_water, hw);
    void *p4 = sc_arena_push(&a, 1000, 64);
    CHECK(p4 == p3);   /* rewound space is reused */
    CHECK(sc_arena_push(&a, 1u << 20, 16) == NULL);   /* overflow -> NULL (logged) */
    sc_arena_reset(&a);
    CHECK_EQ_INT(a.used, 0);
    sc_arena_destroy(&a);
    CHECK(a.base == NULL);
}

static void test_frame_and_tick_arena(void)
{
    sc_arena *f = sc_frame_arena();
    CHECK(f != NULL);
    void *p = sc_arena_push(f, 128, 16);
    CHECK(p != NULL);
    CHECK(f->used >= 128);
    sc_core_frame_begin();   /* main frame arena resets at frame start */
    CHECK_EQ_INT(sc_frame_arena()->used, 0);
    sc_arena *t = sc_tick_arena();
    CHECK(sc_arena_push(t, 64, 16) != NULL);
    sc_core_tick_begin();
    CHECK_EQ_INT(t->used, 0);
}

static void test_pool(void)
{
    sc_pool *p = sc_pool_create(24, 4, false, SC_MEM_PHYSICS);
    CHECK(p != NULL);
    sc_handle h[4];
    for (int i = 0; i < 4; ++i) {
        h[i] = sc_pool_alloc(p);
        CHECK(h[i] != SC_HANDLE_NULL);
        uint32_t *v = (uint32_t *)sc_pool_get(p, h[i]);
        CHECK(v && *v == 0);   /* zeroed */
        *v = 100u + (uint32_t)i;
    }
    CHECK(sc_pool_alloc(p) == SC_HANDLE_NULL);   /* full */
    CHECK_EQ_INT(sc_pool_count(p), 4);
    sc_pool_free(p, h[1]);
    CHECK(sc_pool_get(p, h[1]) == NULL);         /* stale */
    sc_pool_free(p, h[1]);                       /* double free: warned, ignored */
    sc_handle h1b = sc_pool_alloc(p);
    CHECK(SC_HANDLE_INDEX(h1b) == SC_HANDLE_INDEX(h[1]));
    CHECK(SC_HANDLE_GEN(h1b) != SC_HANDLE_GEN(h[1]));
    CHECK(sc_pool_get(p, h[1]) == NULL);
    CHECK(*(uint32_t *)sc_pool_get(p, h[2]) == 102u);
    CHECK(sc_pool_get(p, SC_HANDLE_NULL) == NULL);
    /* Generation wrap never yields handle 0 / gen 0. */
    for (int i = 0; i < 5000; ++i) {
        sc_pool_free(p, h1b);
        h1b = sc_pool_alloc(p);
        CHECK(h1b != SC_HANDLE_NULL && SC_HANDLE_GEN(h1b) != 0);
    }
    sc_pool_destroy(p);
}

typedef struct pool_ctx { sc_pool *p; int iters; } pool_ctx;
static int pool_worker(void *user)
{
    pool_ctx *c = (pool_ctx *)user;
    sc_handle mine[64];
    for (int it = 0; it < c->iters; ++it) {
        int n = 0;
        for (int i = 0; i < 64; ++i) {
            sc_handle h = sc_pool_alloc(c->p);
            if (h) { *(sc_handle *)sc_pool_get(c->p, h) = h; mine[n++] = h; }
        }
        for (int i = 0; i < n; ++i) {
            if (*(sc_handle *)sc_pool_get(c->p, mine[i]) != mine[i]) atomic_fetch_add(&g_test_failures, 1);
            sc_pool_free(c->p, mine[i]);
        }
    }
    return 0;
}

static void test_pool_threads(void)
{
    sc_pool *p = sc_pool_create(sizeof(sc_handle), 1024, true, SC_MEM_CORE);
    pool_ctx c = { p, 2000 };
    sc_thread *t[4];
    for (int i = 0; i < 4; ++i) t[i] = sc_thread_create(pool_worker, &c, "pooltest");
    for (int i = 0; i < 4; ++i) sc_thread_join(t[i]);
    CHECK_EQ_INT(sc_pool_count(p), 0);
    sc_pool_destroy(p);
}

int main(int argc, char **argv)
{
    test_init(argc, argv);
    RUN(test_heap_basic);
    RUN(test_leak_detection);
    RUN(test_guard_overrun_death);
    RUN(test_arena);
    RUN(test_frame_and_tick_arena);
    RUN(test_pool);
    RUN(test_pool_threads);
    return test_finish();
}
