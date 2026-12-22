/*
 * shim.c — Test implementation of the sc_core alloc/log/profiler/assert symbols and the
 *          sc_world block registry + snapshot accessor, on top of libc.
 *
 * Owner: voxel-mesher (tests/mesher/). Never linked into the game (engine-core and world-gen
 *   provide the real implementations).
 * Thread-safety: see shim.h.
 */
#include "shim.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static atomic_long g_live_allocs;
static sc_block_def g_defs[B_COUNT];
static uint32_t g_count;

long shim_live_allocs(void) { return atomic_load(&g_live_allocs); }

void *sc_mem_alloc(size_t size, size_t align, sc_mem_tag tag, const char *file, int line) {
    (void)tag; (void)file; (void)line;
    if (align < 16) align = 16;
    size_t rounded = (size + align - 1) / align * align;
    void *p = aligned_alloc(align, rounded ? rounded : align);
    if (p) atomic_fetch_add(&g_live_allocs, 1);
    return p;
}

static atomic_size_t g_fail_realloc_above;   /* 0 = off */

void shim_fail_realloc_above(size_t bytes) { atomic_store(&g_fail_realloc_above, bytes); }

void *sc_mem_realloc(void *p, size_t size, size_t align, sc_mem_tag tag, const char *file, int line) {
    const size_t lim = atomic_load(&g_fail_realloc_above);
    if (lim && size > lim) return NULL;   /* injected OOM: p stays valid, as with realloc */
    if (!p) return sc_mem_alloc(size, align, tag, file, line);
    return realloc(p, size);   /* glibc realloc keeps 16-byte alignment */
}

void sc_mem_free(void *p) {
    if (!p) return;
    atomic_fetch_sub(&g_live_allocs, 1);
    free(p);
}

void sc_logv(sc_log_level lvl, const char *channel, const char *fmt, va_list ap) {
    fprintf(stderr, "[%d][%s] ", (int)lvl, channel);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
}

void sc_log(sc_log_level lvl, const char *channel, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    sc_logv(lvl, channel, fmt, ap);
    va_end(ap);
}

void sc_assert_fail(const char *expr, const char *file, int line, const char *msg) {
    fprintf(stderr, "assert failed: %s (%s:%d) %s\n", expr, file, line, msg ? msg : "");
    abort();
}

uint32_t sc_prof_register(const char *name) { (void)name; return 1; }
sc_prof_scope sc_prof_begin(uint32_t id) { sc_prof_scope s = { id, 0 }; return s; }
sc_prof_scope sc_prof_begin_site(sc_prof_site *site) { (void)site; return sc_prof_begin(1); }
void sc_prof_end(sc_prof_scope s) { (void)s; }

static void def(sc_block_id id, const char *name, sc_render_layer layer, uint32_t flags,
                uint16_t tex) {
    sc_block_def *d = &g_defs[id];
    memset(d, 0, sizeof(*d));
    d->name = name;
    d->layer = layer;
    d->flags = flags;
    d->texture_set = tex;
}

void shim_registry_init(void) {
    def(B_AIR, "t:air", SC_LAYER_INVISIBLE, 0, 0);
    def(B_STONE, "t:stone", SC_LAYER_OPAQUE, SC_BF_SOLID | SC_BF_OPAQUE, 1);
    def(B_DIRT, "t:dirt", SC_LAYER_OPAQUE, SC_BF_SOLID | SC_BF_OPAQUE, 2);
    def(B_GRASS, "t:grass", SC_LAYER_OPAQUE, SC_BF_SOLID | SC_BF_OPAQUE, 3);
    def(B_LEAVES, "t:leaves", SC_LAYER_CUTOUT, SC_BF_SOLID, 4);
    def(B_GLASS, "t:glass", SC_LAYER_TRANSLUCENT, SC_BF_SOLID, 5);
    def(B_WATER, "t:water", SC_LAYER_FLUID, SC_BF_FLUID, 6);
    def(B_WATER_LOW, "t:water_l3", SC_LAYER_FLUID, SC_BF_FLUID, 6);   /* same cull group */
    def(B_LAVA, "t:lava", SC_LAYER_FLUID, SC_BF_FLUID, 7);
    def(B_SAND, "t:sand", SC_LAYER_OPAQUE, SC_BF_SOLID | SC_BF_OPAQUE | SC_BF_FALLS, 8);
    def(B_BARRIER, "t:barrier", SC_LAYER_INVISIBLE, SC_BF_SOLID, 0);
    def(B_LOG, "t:log", SC_LAYER_OPAQUE, SC_BF_SOLID | SC_BF_OPAQUE, 9);
    def(B_PANEL, "t:panel", SC_LAYER_OPAQUE, SC_BF_SOLID, 10);          /* no SC_BF_OPAQUE */
    def(B_LEAVES2, "t:leaves_red", SC_LAYER_CUTOUT, SC_BF_SOLID, 11);
    def(B_GLASS2, "t:glass_tinted", SC_LAYER_TRANSLUCENT, SC_BF_SOLID, 12);
    g_count = B_COUNT;
}

const sc_block_def *sc_block_get(sc_block_id id) { return id < g_count ? &g_defs[id] : NULL; }
uint32_t sc_block_count(void) { return g_count; }

sc_block_id sc_world_snapshot_get(const sc_world_snapshot *s, int32_t x, int32_t y, int32_t z) {
    return s->get(s->user, x, y, z);
}

uint8_t sc_world_snapshot_get_light(const sc_world_snapshot *s, int32_t x, int32_t y, int32_t z) {
    return s->get_light(s->user, x, y, z);
}

/* Contract (sc_world.h v2+): dense copy of [min, min+size), x fastest, then z, then y. */
void sc_world_snapshot_copy_box(const sc_world_snapshot *s, sc_ivec3 min, sc_ivec3 size,
                                sc_block_id *out_ids, uint8_t *out_light) {
    size_t i = 0;
    for (int32_t y = 0; y < size.y; ++y)
        for (int32_t z = 0; z < size.z; ++z)
            for (int32_t x = 0; x < size.x; ++x, ++i) {
                if (out_ids) out_ids[i] = s->get(s->user, min.x + x, min.y + y, min.z + z);
                if (out_light) out_light[i] = s->get_light(s->user, min.x + x, min.y + y, min.z + z);
            }
}
