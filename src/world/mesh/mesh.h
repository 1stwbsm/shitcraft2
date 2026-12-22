/*
 * mesh.h — CPU voxel mesher: greedy meshing of one 32^3 section into packed 8-byte vertices,
 *          with per-vertex ambient occlusion (side/side/corner rule + anisotropy diagonal flip),
 *          smooth sky/block light, and separate streams per render layer.
 *
 * Owner: voxel-mesher (src/world/mesh*). Module-internal to sc_world; the voxel renderer
 *        (src/render/voxel/, also voxel-mesher) consumes the output. Not a Lead contract.
 *
 * Thread-safety:
 *   - sc_mesh_tables: built once on the main thread after the block registry is final
 *     (sc_block_register is startup-only), then immutable and shared read-only by all workers.
 *   - sc_mesh_ctx: per-worker scratch + output buffers. One ctx must only be used by one
 *     thread at a time. sc_mesh_section() is reentrant across distinct contexts; it holds no
 *     locks and touches no global state except sc_block_get (read-only registry, at table build).
 *   - Output pointers in sc_mesh_output stay valid until the next sc_mesh_section() call on the
 *     same ctx or sc_mesh_ctx_destroy().
 * Memory: all allocations are SC_MEM_MESH via SC_ALLOC; buffers grow geometrically and are
 *   reused across calls (no per-quad allocation; steady-state meshing allocates nothing).
 *   Growth doubles and is clamped at SC_MESH_MAX_QUADS (6 MiB per stream).
 *   Shrink policy: at the end of every sc_mesh_section(), a stream buffer whose capacity
 *   exceeds 4 x SC_MESH_INITIAL_QUADS and that this call filled to less than 1/4 counts as
 *   under-used. After SC_MESH_SHRINK_AFTER_CALLS consecutive under-used calls it is
 *   realloc'd down to the smallest SC_MESH_INITIAL_QUADS x 2^k holding this call's quads
 *   (output preserved). Any well-used call resets the count; the hysteresis avoids
 *   grow/shrink thrash when big and small sections alternate. A pathological section holds
 *   its memory for at most that many further calls. sc_mesh_ctx_trim() releases everything
 *   above the initial capacity right away, once the caller has copied the output.
 *
 * Input layout ("padded section"): SC_MESH_PAD^3 = 34^3 entries covering section-local block
 * coordinates [-1, 32] on each axis (the section plus a one-block border copied from the six
 * face neighbours, twelve edge neighbours and eight corner neighbours; the border is needed for
 * face culling and for AO/light at the section boundary). Index with SC_MESH_PIDX(x, y, z) on
 * *padded* coordinates (local + 1): x fastest, then z, then y.
 *
 * Vertex format: see docs/mesher/VERTEX_FORMAT.md (bit layout + GLSL unpack). Quads are emitted
 * as 4 vertices each, drawn with one shared static index buffer {0,1,2, 2,3,0} + 4*q. The AO
 * anisotropy flip is baked into the vertex order (rotated by one corner), so no per-mesh index
 * buffer is needed.
 */
#ifndef SC_WORLD_MESH_H
#define SC_WORLD_MESH_H

#include "sc/sc_types.h"
#include "sc/sc_world.h"

#define SC_MESH_SIZE  SC_SECTION_SIZE          /* 32 */
#define SC_MESH_PAD   (SC_SECTION_SIZE + 2)    /* 34 */
#define SC_MESH_PAD_VOLUME (SC_MESH_PAD * SC_MESH_PAD * SC_MESH_PAD)   /* 39304 */
/* Upper bound on quads in ONE stream of one section: every face of every block, unmerged
 * (e.g. a 3D checkerboard of two cutout textures or two glass cull groups). Size shared index
 * buffers from this: 6 indices per quad = 1 179 648 uint32 indices = 4.5 MiB. */
#define SC_MESH_MAX_QUADS  (6 * SC_MESH_SIZE * SC_MESH_SIZE * SC_MESH_SIZE)   /* 196608 */
#define SC_MESH_INITIAL_QUADS 4096   /* per-stream starting / shrink-back capacity */
#define SC_MESH_SHRINK_AFTER_CALLS 8 /* consecutive under-used calls before a stream shrinks */
/* Padded index; px,py,pz in [0, 33] (= section-local coordinate + 1). */
#define SC_MESH_PIDX(px, py, pz) ((px) + SC_MESH_PAD * ((pz) + SC_MESH_PAD * (py)))

/* Face ids. Axis of a face = face >> 1, sign = (face & 1) ? -1 : +1. */
typedef enum sc_mesh_face {
    SC_FACE_POS_X = 0, SC_FACE_NEG_X, SC_FACE_POS_Y, SC_FACE_NEG_Y, SC_FACE_POS_Z, SC_FACE_NEG_Z,
    SC_FACE_COUNT
} sc_mesh_face;

/* Output streams; index = sc_render_layer - 1 (SC_LAYER_INVISIBLE produces no geometry). */
typedef enum sc_mesh_stream {
    SC_MESH_STREAM_OPAQUE = 0, SC_MESH_STREAM_CUTOUT, SC_MESH_STREAM_TRANSLUCENT,
    SC_MESH_STREAM_FLUID, SC_MESH_STREAM_COUNT
} sc_mesh_stream;

/* ---------------- packed vertex (8 bytes) --------------------------------------------- *
 * lo: [0..5] x  [6..11] y  [12..17] z   (0..32, section-local vertex position)
 *     [18..20] face (sc_mesh_face)  [21..22] corner (0..3, CCW from outside)
 *     [23..24] ao (0 = darkest .. 3 = unoccluded)  [25..28] sky light (0..15)
 *     [29..31] reserved (0)
 * hi: [0..15] texture layer  [16..19] block light (0..15)  [20..31] reserved (0)
 */
typedef struct sc_mesh_vertex { uint32_t lo, hi; } sc_mesh_vertex;
SC_STATIC_ASSERT(sizeof(sc_mesh_vertex) == 8, "packed voxel vertex must be 8 bytes");

typedef struct sc_mesh_vertex_fields {
    uint8_t  x, y, z;     /* 0..32 */
    uint8_t  face;        /* 0..5 */
    uint8_t  corner;      /* 0..3 */
    uint8_t  ao;          /* 0..3 */
    uint8_t  sky, block;  /* 0..15 */
    uint16_t tex;         /* texture array layer */
} sc_mesh_vertex_fields;

static inline sc_mesh_vertex sc_mesh_vertex_pack(const sc_mesh_vertex_fields *f) {
    sc_mesh_vertex v;
    v.lo = ((uint32_t)f->x & 63u) | (((uint32_t)f->y & 63u) << 6) | (((uint32_t)f->z & 63u) << 12)
         | (((uint32_t)f->face & 7u) << 18) | (((uint32_t)f->corner & 3u) << 21)
         | (((uint32_t)f->ao & 3u) << 23) | (((uint32_t)f->sky & 15u) << 25);
    v.hi = (uint32_t)f->tex | (((uint32_t)f->block & 15u) << 16);
    return v;
}

static inline sc_mesh_vertex_fields sc_mesh_vertex_unpack(sc_mesh_vertex v) {
    sc_mesh_vertex_fields f;
    f.x      = (uint8_t)(v.lo & 63u);
    f.y      = (uint8_t)((v.lo >> 6) & 63u);
    f.z      = (uint8_t)((v.lo >> 12) & 63u);
    f.face   = (uint8_t)((v.lo >> 18) & 7u);
    f.corner = (uint8_t)((v.lo >> 21) & 3u);
    f.ao     = (uint8_t)((v.lo >> 23) & 3u);
    f.sky    = (uint8_t)((v.lo >> 25) & 15u);
    f.tex    = (uint16_t)(v.hi & 0xFFFFu);
    f.block  = (uint8_t)((v.hi >> 16) & 15u);
    return f;
}

/* ---------------- block tables (immutable, shared) ------------------------------------ */
typedef struct sc_mesh_tables sc_mesh_tables;

/* Builds per-id meshing info from sc_block_get for ids [0, sc_block_count()). Every face
 * texture defaults to the def's texture_set. Main thread, after registry population. */
sc_mesh_tables *sc_mesh_tables_create(void);
void            sc_mesh_tables_destroy(sc_mesh_tables *t);
/* Optional per-face texture override (e.g. grass top/side/bottom). Call before sharing the
 * tables with workers. Returns false for out-of-range id/face. */
bool sc_mesh_tables_set_face_texture(sc_mesh_tables *t, sc_block_id id, sc_mesh_face face,
                                     uint16_t layer);

/* ---------------- input / output ------------------------------------------------------ */
typedef enum sc_mesh_flags {
    /* Cull faces between two identical cutout blocks (cheaper "fast leaves"). Default off:
     * interior leaf faces are kept so canopies look dense through alpha-tested holes. */
    SC_MESH_CULL_CUTOUT_SAME = 1u << 0,
    /* Disable greedy merging (1 quad per visible face). Debug / reference only. */
    SC_MESH_NO_GREEDY        = 1u << 1
} sc_mesh_flags;

typedef struct sc_mesh_input {
    const sc_block_id *blocks;   /* SC_MESH_PAD_VOLUME ids, SC_MESH_PIDX layout. Required. */
    const uint8_t     *light;    /* optional, same layout: hi nibble sky, lo nibble block
                                    (as sc_world_get_light). NULL => default_light everywhere */
    uint8_t            default_light;   /* used when light == NULL; e.g. 0xF0 = full sky */
    uint32_t           flags;           /* sc_mesh_flags */
} sc_mesh_input;

typedef struct sc_mesh_stream_out {
    const sc_mesh_vertex *verts;              /* 4 per quad */
    uint32_t              quad_count;
    /* Quads are grouped by face: face f occupies quads [face_first[f], face_first[f+1]).
     * Lets the renderer skip back-facing groups per section (camera-side face culling). */
    uint32_t              face_first[SC_FACE_COUNT + 1];
} sc_mesh_stream_out;

typedef struct sc_mesh_stats {
    uint32_t visible_faces;   /* unit faces before merging (all streams) */
    uint32_t quads;           /* after greedy merging (all streams) */
} sc_mesh_stats;

typedef struct sc_mesh_output {
    sc_mesh_stream_out stream[SC_MESH_STREAM_COUNT];
    sc_mesh_stats      stats;
} sc_mesh_output;

/* ---------------- per-worker context -------------------------------------------------- */
typedef struct sc_mesh_ctx sc_mesh_ctx;

sc_mesh_ctx *sc_mesh_ctx_create(const sc_mesh_tables *tables);   /* any thread */
void         sc_mesh_ctx_destroy(sc_mesh_ctx *ctx);
/* Bytes currently held by the ctx (scratch + output capacity), for SC_MEM_MESH accounting. */
size_t       sc_mesh_ctx_bytes(const sc_mesh_ctx *ctx);
/* Shrinks every oversized output buffer back to SC_MESH_INITIAL_QUADS now. Invalidates the
 * last sc_mesh_output. Optional; sc_mesh_section() applies the shrink policy automatically. */
void         sc_mesh_ctx_trim(sc_mesh_ctx *ctx);

/* Meshes one section. Returns false only on out-of-memory (output then empty).
 * Every stream's quad_count <= SC_MESH_MAX_QUADS.
 * Thread: the calling worker owns ctx for the duration. */
bool sc_mesh_section(sc_mesh_ctx *ctx, const sc_mesh_input *in, sc_mesh_output *out);

/* ---------------- gathering input from the world -------------------------------------- */
/* Copies the padded 34^3 block ids (and light, if out_light != NULL) for section
 * `section_coord` (section units) out of a snapshot covering [sec*32-1, sec*32+32] on every
 * axis, with one sc_world_snapshot_copy_box call (its x, z, y order matches SC_MESH_PIDX).
 * Any thread holding the snapshot. */
void sc_mesh_gather_snapshot(const sc_world_snapshot *snap, sc_ivec3 section_coord,
                             sc_block_id *out_blocks, uint8_t *out_light);

#endif /* SC_WORLD_MESH_H */
