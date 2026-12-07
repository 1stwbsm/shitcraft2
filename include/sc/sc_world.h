/*
 * sc_world.h — Voxel world: block registry, chunk access, edits, raycasts, streaming.
 *
 * Owner: Lead (contract) / world-gen (src/world/), voxel-mesher (src/world/mesh*).
 * Thread-safety:
 *   - sc_world_get_block / get_light / raycast: MAIN THREAD ONLY (main-thread lookup cache).
 *     Worker threads read through an sc_world_snapshot.
 *   - sc_world_set_block: main thread only (immediate, for player edits in GAMEPLAY phase).
 *   - sc_world_edit_batch_*: any thread; committed on main in SC_PHASE_WORLD_COMMIT.
 *   - Registry: written at startup only; read-only (any thread) afterwards.
 */
#ifndef SC_WORLD_H
#define SC_WORLD_H

#include "sc_types.h"

#define SC_WORLD_API_VERSION 6

#define SC_SECTION_SIZE      32
#define SC_SECTION_SHIFT     5
#define SC_COLUMN_SECTIONS   16
#define SC_WORLD_HEIGHT      (SC_SECTION_SIZE * SC_COLUMN_SECTIONS)   /* 512 */
#define SC_SEA_LEVEL         192
#define SC_REGION_COLUMNS    32   /* region file = 32x32 columns */

typedef uint16_t sc_block_id;     /* registry index incl. state; 0 = air */
#define SC_BLOCK_AIR ((sc_block_id)0)

/* Ballistic/destruction material classes (weapons-combat uses these for penetration). */
typedef enum sc_material_class {
    SC_MAT_NONE = 0, SC_MAT_SOIL, SC_MAT_SAND, SC_MAT_WOOD, SC_MAT_LEAVES, SC_MAT_PLANT,
    SC_MAT_STONE, SC_MAT_ORE, SC_MAT_BRICK, SC_MAT_CONCRETE, SC_MAT_METAL, SC_MAT_STEEL_PLATE,
    SC_MAT_GLASS, SC_MAT_ICE, SC_MAT_SNOW, SC_MAT_FLUID, SC_MAT_FLESH, SC_MAT_CLOTH,
    SC_MAT_ASH, SC_MAT_BEDROCK, SC_MAT_COUNT
} sc_material_class;

typedef enum sc_render_layer {
    SC_LAYER_INVISIBLE = 0, SC_LAYER_OPAQUE, SC_LAYER_CUTOUT, SC_LAYER_TRANSLUCENT, SC_LAYER_FLUID
} sc_render_layer;

typedef enum sc_block_flags {
    SC_BF_SOLID        = 1 << 0,   /* collides */
    SC_BF_OPAQUE       = 1 << 1,   /* blocks light & culls faces */
    SC_BF_FALLS        = 1 << 2,   /* gravity block (sand, gravel) */
    SC_BF_FLAMMABLE    = 1 << 3,
    SC_BF_ELECTRONIC   = 1 << 4,   /* disabled by EMP */
    SC_BF_REPLACEABLE  = 1 << 5,   /* grass tufts, snow layer */
    SC_BF_FLUID        = 1 << 6,
    SC_BF_CLIMBABLE    = 1 << 7,
    SC_BF_STRUCTURAL   = 1 << 8,   /* participates in stress/integrity */
    SC_BF_IRRADIATED   = 1 << 9    /* emits radiation */
} sc_block_flags;

typedef struct sc_block_def {
    const char       *name;            /* "sc:limestone" — original names only */
    uint32_t          flags;           /* sc_block_flags */
    sc_material_class material;
    sc_render_layer   layer;
    float             hardness;        /* mining time scale & block HP (bullet damage) */
    float             blast_resistance;
    float             ballistic_density; /* energy (J) absorbed per metre of penetration */
    float             mass_kg;         /* per block, for debris & stress */
    float             max_span;        /* stress: max unsupported span in blocks (0 = none) */
    uint8_t           light_emit;      /* 0..15 */
    uint8_t           light_opacity;   /* 0..15 */
    uint16_t          texture_set;     /* material index into texture arrays (render) */
    sc_block_id       scorched_to;     /* outer nuke radius / fire: grass->ash, wood->charcoal */
    sc_block_id       vitrified_to;    /* extreme heat: sand->glass */
    sc_block_id       broken_to;       /* what remains when broken (usually air) */
    uint16_t          sound_set;       /* audio material set */
    uint16_t          drop_item;       /* item id (gameplay) */
} sc_block_def;

/* Registry: populated by world-gen at startup from assets/data/blocks.ini. */
sc_block_id         sc_block_register(const sc_block_def *def);
const sc_block_def *sc_block_get(sc_block_id id);
#define SC_BLOCK_INVALID ((sc_block_id)0xFFFF)   /* v3: returned by sc_block_find on a miss */
sc_block_id         sc_block_find(const char *name);
uint32_t            sc_block_count(void);

/* ---------------- world lifecycle --------------------------------------------------- */
typedef struct sc_world_desc {
    uint64_t    seed;
    const char *save_dir;      /* NULL = no persistence */
    int32_t     view_distance; /* in sections horizontally */
} sc_world_desc;

bool sc_world_create(const sc_world_desc *desc);
void sc_world_destroy(void);                     /* flushes saves */
void sc_world_set_focus(sc_vec3 pos, sc_vec3 forward);   /* streaming centre */
void sc_world_update(void);                      /* main thread: drain completions */
bool sc_world_save_all(bool blocking);

/* ---------------- access ------------------------------------------------------------ */
sc_block_id sc_world_get_block(int32_t x, int32_t y, int32_t z);     /* air if unloaded */
bool        sc_world_is_loaded(int32_t x, int32_t y, int32_t z);
uint8_t     sc_world_get_light(int32_t x, int32_t y, int32_t z);     /* hi nibble sky, lo block */
uint16_t    sc_world_get_biome(int32_t x, int32_t y, int32_t z);
int32_t     sc_world_surface_height(int32_t x, int32_t z);           /* highest solid y */
bool        sc_world_set_block(int32_t x, int32_t y, int32_t z, sc_block_id id); /* main */

/* Accumulated damage (bullets chipping). Returns true when the block broke. */
bool  sc_world_damage_block(int32_t x, int32_t y, int32_t z, float amount, sc_vec3 hit_dir);
float sc_world_block_damage(int32_t x, int32_t y, int32_t z);       /* 0..1 of hardness */

/* Snapshot for worker threads: immutable view of a box region (copy-on-write refs). */
typedef struct sc_world_snapshot sc_world_snapshot;
/* Light in snapshots (v6 note): skylight is relit incrementally and time-sliced, so light can
 * lag block edits by several updates. A snapshot sees the light state at acquire time. Section-
 * dirty notifications for sections touched by an unfinished relight are held until that relight
 * settles (bounded), so the mesher normally meshes settled light. Final light never depends on
 * slicing. */
sc_world_snapshot *sc_world_snapshot_acquire(sc_ivec3 min, sc_ivec3 max);   /* main */
void               sc_world_snapshot_release(sc_world_snapshot *s);         /* any */
sc_block_id        sc_world_snapshot_get(const sc_world_snapshot *s, int32_t x, int32_t y, int32_t z);
/* v2 (proposal 0004): light (hi nibble sky, lo block) and bulk dense copy. Any thread.
 * copy_box copies [min, min+size) x-fastest, then z, then y; either output may be NULL.
 * Cells outside the snapshot read as air / light 0xF0. */
uint8_t            sc_world_snapshot_get_light(const sc_world_snapshot *s, int32_t x, int32_t y, int32_t z);
void               sc_world_snapshot_copy_box(const sc_world_snapshot *s, sc_ivec3 min, sc_ivec3 size,
                                              sc_block_id *out_ids, uint8_t *out_light);
/* v4 (proposal 0006): one bit per block in [min, max] inclusive, x fastest then z then y (same
 * order as copy_box), bit set when (sc_block_get(id)->flags & flag_mask) != 0. Returns false if
 * the region is not covered by the snapshot or out_words is too small. Any thread. */
bool               sc_world_snapshot_mask_bits(const sc_world_snapshot *s, sc_ivec3 min, sc_ivec3 max,
                                               uint32_t flag_mask, uint64_t *out_bits, size_t out_words);

/* ---------------- batched edits (explosions, nukes, structures) --------------------- */
typedef enum sc_edit_flags {
    SC_EDIT_NO_DROPS     = 1 << 0,
    SC_EDIT_SPAWN_DEBRIS = 1 << 1,   /* removed blocks become physics debris */
    SC_EDIT_NO_STRESS    = 1 << 2,   /* skip structural integrity re-check */
    SC_EDIT_SILENT       = 1 << 3    /* no BLOCK_BROKEN events (nuke vaporisation) */
} sc_edit_flags;

typedef struct sc_edit_batch sc_edit_batch;
sc_edit_batch *sc_world_edit_batch_begin(uint32_t flags);                  /* any thread */
/* v6 (proposal 0008): deterministic ordering. Batches are applied in ascending order_key
 * (ties: submit order on the same thread). Simulation systems MUST use this for batches that may
 * overlap other batches, with a key derived from simulation state (e.g. system id << 48 |
 * entity index << 16 | per-entity sequence), never from thread index or wall time.
 * sc_world_edit_batch_begin() == ordered with key UINT64_MAX; order among such batches from
 * different jobs is unspecified. */
sc_edit_batch *sc_world_edit_batch_begin_ordered(uint32_t flags, uint64_t order_key);   /* any */
void sc_world_edit_batch_set(sc_edit_batch *b, int32_t x, int32_t y, int32_t z, sc_block_id id);
void sc_world_edit_batch_submit(sc_edit_batch *b);   /* commit in WORLD_COMMIT, time-sliced
                                                        under the world commit budget */

/* ---------------- queries ----------------------------------------------------------- */
typedef struct sc_voxel_hit {
    bool        hit;
    sc_ivec3    block;
    sc_ivec3    normal;       /* face normal (-1/0/1) */
    sc_vec3     point;
    float       distance;
    sc_block_id id;
} sc_voxel_hit;

/* DDA (Amanatides–Woo). solid_mask: SC_BF_* flags that count as hits (e.g. SC_BF_SOLID). */
sc_voxel_hit sc_world_raycast(sc_ray ray, float max_dist, uint32_t solid_mask);

/* Structural integrity: request re-evaluation around a point (WORLD_COMMIT). */
void sc_world_stress_check(sc_ivec3 center, int32_t radius);

/* Fluids */
void sc_world_fluid_wake(sc_ivec3 pos);

/* Mesher interface (world -> voxel-mesher): section dirty notifications. */
typedef void (*sc_section_dirty_fn)(sc_ivec3 section_coord, void *user);
void sc_world_on_section_dirty(sc_section_dirty_fn fn, void *user);
void sc_world_off_section_dirty(sc_section_dirty_fn fn, void *user);   /* v3: unsubscribe */
/* v5 (proposal 0007): column unload notification (main thread, before the column's sections
 * are released). Consumers (mesher) drop GPU meshes for the column; neighbours' border sections
 * are additionally reported through the section-dirty callback. */
typedef void (*sc_column_unload_fn)(int32_t cx, int32_t cz, void *user);
void sc_world_on_column_unload(sc_column_unload_fn fn, void *user);
void sc_world_off_column_unload(sc_column_unload_fn fn, void *user);
/* Subscriptions (dirty, column-unload) are global and survive sc_world_create/destroy;
 * unsubscribe before freeing `user`. */

/* Biome ids (world-gen owns the table; names original). */
typedef enum sc_biome {
    SC_BIOME_TEMPERATE_FOREST = 0, SC_BIOME_REDWOOD_GIANTS, SC_BIOME_PRAIRIE, SC_BIOME_DUNES,
    SC_BIOME_MESAS, SC_BIOME_TUNDRA, SC_BIOME_GLACIER, SC_BIOME_SWAMP, SC_BIOME_JUNGLE,
    SC_BIOME_ASHLANDS, SC_BIOME_CORAL_SHALLOWS, SC_BIOME_TOXIC_WASTE, SC_BIOME_OCEAN,
    SC_BIOME_RIVER, SC_BIOME_SCORCHED /* post-nuke */, SC_BIOME_COUNT
} sc_biome;

#endif /* SC_WORLD_H */
