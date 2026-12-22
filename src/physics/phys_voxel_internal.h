/*
 * phys_voxel_internal.h — Collision against the voxel block grid (no meshes).
 *
 * Owner: physics (src/physics/). Private to the physics module.
 * Thread-safety:
 *   - phys_voxel_refresh_registry(): main thread, after the block registry is populated and
 *     before any query; it writes a module-global solidity table that is read-only afterwards.
 *   - All queries are reentrant. With src->snap == NULL they call sc_world_get_block and are
 *     therefore main-thread only (sc_world.h rule); with a snapshot they are safe on any thread.
 *
 * Techniques (see docs/physics/NOTES.md):
 *   - Swept AABB: exact slab time-of-impact per candidate cell (Minkowski sum of two boxes is a
 *     box; RTCD 5.3.3 / 5.5.8). Swept capsule (any orientation, sphere = zero-length capsule):
 *     conservative advancement on the exact segment-vs-cell distance. The distance between a
 *     translating convex set and a convex cell is convex in t, so the Newton step
 *     dt = (d(t) - r) / (-d'(t)) never overshoots the first root (Mirtich 1996; Catto 2013).
 *   - Candidate cells are visited in time order in slices of at most one cell of travel along
 *     the dominant axis, so a sweep never skips a cell (no tunnelling at any speed) and stops
 *     as soon as the earliest hit is proven.
 *   - Active features: a face of a solid cell shared with a solid neighbour is inactive; edges
 *     and corners are active only if all their faces are. Hits/contacts whose normal belongs to
 *     an inactive feature are dropped. This is lossless — the swept shape always reaches the
 *     neighbour's active features no later — and it removes snagging on internal edges between
 *     coplanar blocks (no "ghost" normals).
 *   - Inputs are validated (finite, |coord| <= 2^30, extents <= PHYS_MAX_EXTENT); rejected
 *     queries report `invalid` / return 0 and log once, so NaNs never reach float->int casts.
 *   - Work cap: a query whose slices x per-slice region exceeds PHYS_VOXEL_MAX_QUERY_CELLS
 *     (2^20; a 100 m character sweep is ~4k) is refused the same way instead of hanging.
 *   - Initial overlaps deeper than PHYS_VOXEL_PEN_TOL are ignored by sweeps (so a stuck body can
 *     move out) and reported via start_solid; shallow ones block motion that goes deeper.
 */
#ifndef PHYS_VOXEL_INTERNAL_H
#define PHYS_VOXEL_INTERNAL_H

#include "phys_narrow_internal.h"
#include "sc/sc_world.h"

#define PHYS_VOXEL_TOUCH_TOL 1e-4f   /* metres: overlap smaller than this is "touching" */
#define PHYS_VOXEL_PEN_TOL   2e-3f   /* metres: initial overlap that still blocks deeper motion */
#define PHYS_VOXEL_MAX_QUERY_CELLS (1 << 20) /* cells one sweep/collide may visit (R6) */

typedef struct phys_voxel_src {
    const sc_world_snapshot *snap;   /* NULL: live world through sc_world_get_block (main) */
} phys_voxel_src;

typedef struct phys_sweep_hit {
    bool     hit;
    bool     start_solid;   /* started overlapping a solid cell (ignored by the sweep) */
    bool     invalid;       /* input rejected (non-finite, beyond +-2^30, oversized, or the
                             * query would visit more than PHYS_VOXEL_MAX_QUERY_CELLS cells) */
    float    t;             /* fraction of the displacement at first contact, [0,1] */
    sc_vec3  normal;        /* unit, pointing out of the voxel surface toward the mover */
    sc_vec3  point;         /* approximate contact point on the voxel surface */
    sc_ivec3 cell;
} phys_sweep_hit;

typedef struct phys_voxel_contact {
    sc_ivec3      cell;
    phys_manifold m;        /* A = voxel cell, B = shape; normal points out of the voxel */
} phys_voxel_contact;

typedef struct phys_voxel_stats {
    uint64_t cells_tested;
    uint64_t ca_iterations;
} phys_voxel_stats;

/* Build the block-id -> solid lookup from the registry (sc_block_get(id)->flags & SC_BF_SOLID). */
void phys_voxel_refresh_registry(void);
bool phys_voxel_solid(const phys_voxel_src *src, int32_t x, int32_t y, int32_t z);
/* Active-face mask of a cell (bit 2*axis + (positive ? 1 : 0)); 0 if the cell is not solid. */
uint8_t phys_voxel_face_mask(const phys_voxel_src *src, int32_t x, int32_t y, int32_t z);

phys_sweep_hit phys_voxel_sweep_aabb(const phys_voxel_src *src, const sc_aabb *box, sc_vec3 disp);
phys_sweep_hit phys_voxel_sweep_capsule(const phys_voxel_src *src, sc_vec3 a, sc_vec3 b, float r, sc_vec3 disp);
SC_INLINE phys_sweep_hit phys_voxel_sweep_sphere(const phys_voxel_src *src, sc_vec3 c, float r, sc_vec3 disp)
{
    return phys_voxel_sweep_capsule(src, c, c, r, disp);
}

/* Contacts between a shape and every nearby solid cell (active features only). Returns the
 * number of manifolds written (<= max_out). margin > 0 adds speculative contacts.
 * *truncated (optional) is set when more manifolds existed than max_out (a warning is logged
 * once). Invalid input (non-finite, beyond +-2^30, oversized) returns 0. */
int32_t phys_voxel_collide(const phys_voxel_src *src, const phys_geom *g, float margin,
                           phys_voxel_contact *out, int32_t max_out, bool *truncated);

/* Debug/bench counters of the calling thread (thread-local, exact). */
phys_voxel_stats phys_voxel_get_stats(void);
void             phys_voxel_reset_stats(void);

#endif /* PHYS_VOXEL_INTERNAL_H */
