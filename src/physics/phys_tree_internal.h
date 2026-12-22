/*
 * phys_tree_internal.h — Dynamic AABB tree (bounding volume hierarchy) broadphase.
 *
 * Owner: physics (src/physics/). Private to the physics module.
 * Thread-safety: a tree is single-writer. Mutating calls (insert/remove/move/update_pairs) must
 *   not run concurrently with anything else on the same tree. Const queries (query_aabb,
 *   raycast, validate, stats) may run concurrently from any number of threads while no writer
 *   is active (e.g. jobs during phases other than SC_PHASE_PHYSICS). No locks inside.
 *
 * Technique (see docs/physics/NOTES.md):
 *   - Leaves store "fat" AABBs: the tight AABB grown by a margin and extended along the
 *     predicted displacement, so a slowly moving body only touches the tree when it leaves its
 *     fat box (Box2D b2DynamicTree; Bullet btDbvt).
 *   - Insertion descends greedily by the surface-area heuristic with inherited cost
 *     (Catto, "Dynamic Bounding Volume Hierarchies", GDC 2019; Goldsmith & Salmon 1987).
 *     The descent may only stop at nodes of height <= 1, so the new parent is balanced.
 *   - After every insert/remove each ancestor is re-balanced with AVL-style rotations. Because
 *     BVH children are unordered, a single rotation always restores |h(c1) - h(c2)| <= 1, so
 *     the tree height is O(log n) and queries use a fixed-size traversal stack.
 *   - Nodes live in one contiguous pool with an intrusive free list. Steady-state operations
 *     never allocate; the pool and the move/pair buffers grow geometrically only when full.
 *   - Pair finding uses a move buffer: only proxies whose fat AABB changed are re-queried.
 *     Output pairs are normalised (a < b), sorted and unique -> deterministic order.
 */
#ifndef PHYS_TREE_INTERNAL_H
#define PHYS_TREE_INTERNAL_H

#include "phys_math_internal.h"

#define PHYS_TREE_NULL (-1)
#define PHYS_TREE_STACK 128          /* enough for any AVL-balanced tree (height <= 1.44 log2 n) */
#define PHYS_TREE_MARGIN 0.1f        /* default fat-AABB margin in metres */
#define PHYS_TREE_DISP_MULT 2.0f     /* predictive extension along displacement */

typedef struct phys_tree_node {
    phys_aabb4 box;        /* fat AABB for leaves, union of children for internal nodes */
    int32_t    parent;     /* parent index, or next free node when on the free list */
    int32_t    child1;     /* PHYS_TREE_NULL for leaves */
    int32_t    child2;
    int16_t    height;     /* 0 for leaves, -1 when free */
    uint8_t    moved;      /* leaf is in the move buffer */
    uint8_t    pad0;
    uint32_t   user;       /* user payload (body handle, debris index, ...) */
    uint32_t   pad1[2];
} phys_tree_node;

SC_STATIC_ASSERT(sizeof(phys_tree_node) == 64, "tree node should be one cache line");

typedef struct phys_pair { int32_t a, b; } phys_pair;   /* proxy ids, a < b */

typedef struct phys_tree {
    phys_tree_node *nodes;
    int32_t  root;
    int32_t  node_count;      /* allocated (in use) nodes */
    int32_t  node_capacity;
    int32_t  free_list;
    int32_t  leaf_count;
    float    margin;
    int32_t *move_buf;
    int32_t  move_count, move_capacity;
    phys_pair *pairs;         /* output of phys_tree_update_pairs */
    int32_t  pair_count, pair_capacity;
    uint32_t grow_events;     /* number of pool reallocations (should be 0 in steady state) */
} phys_tree;

bool    phys_tree_init(phys_tree *t, int32_t initial_capacity, float margin);
void    phys_tree_destroy(phys_tree *t);

/* Insert a proxy with its tight AABB; returns proxy id (stable until removed).
 * Non-finite / out-of-range boxes: SC_ASSERT in debug; in release PHYS_TREE_NULL is returned
 * and a warning logged once. move() likewise rejects a bad box (keeps the old fat box); a bad
 * displacement is replaced by zero (logged once) and the move proceeds. move/remove of
 * PHYS_TREE_NULL are no-ops (move returns false). */
int32_t phys_tree_insert(phys_tree *t, const sc_aabb *tight, uint32_t user);
void    phys_tree_remove(phys_tree *t, int32_t proxy);
/* Update a proxy. Returns true if the leaf was re-inserted (fat box changed) — then it is
 * queued for pair finding. `displacement` is the predicted motion over the next step. */
bool    phys_tree_move(phys_tree *t, int32_t proxy, const sc_aabb *tight, sc_vec3 displacement);

/* PHYS_TREE_NULL (a rejected insert) gives an empty box at the origin / user 0. */
SC_INLINE sc_aabb phys_tree_fat_aabb(const phys_tree *t, int32_t proxy)
{
    if (proxy < 0 || proxy >= t->node_capacity) { sc_aabb z = { { 0, 0, 0 }, { 0, 0, 0 } }; return z; }
    return aabb4_to(&t->nodes[proxy].box);
}
SC_INLINE uint32_t phys_tree_user(const phys_tree *t, int32_t proxy)
{
    return (proxy < 0 || proxy >= t->node_capacity) ? 0u : t->nodes[proxy].user;
}

/* AABB query: callback returns false to stop the traversal early. */
typedef bool (*phys_tree_query_fn)(int32_t proxy, uint32_t user, void *ctx);
void phys_tree_query_aabb(const phys_tree *t, const sc_aabb *box, phys_tree_query_fn fn, void *ctx);

/* Segment cast p0 -> p0 + (p1-p0) * max_frac. Callback returns:
 *   0      terminate,
 *   f > 0  clip the segment to fraction f (closest-hit search),
 *   f < 0  ignore this proxy (keep the current max fraction). */
typedef float (*phys_tree_ray_fn)(int32_t proxy, uint32_t user, sc_vec3 p0, sc_vec3 p1,
                                  float max_frac, void *ctx);
void phys_tree_raycast(const phys_tree *t, sc_vec3 p0, sc_vec3 p1, float max_frac,
                       phys_tree_ray_fn fn, void *ctx);

/* Find all overlapping fat-AABB pairs involving at least one proxy moved since the last call.
 * Result in t->pairs[0..return), sorted by (a, b), unique. Clears the move buffer. */
int32_t phys_tree_update_pairs(phys_tree *t);

/* Diagnostics. validate returns 0 when every invariant holds, otherwise a negative code and
 * (if non-NULL) a static description. */
int32_t phys_tree_validate(const phys_tree *t, const char **why);
int32_t phys_tree_height(const phys_tree *t);
int32_t phys_tree_max_balance(const phys_tree *t);
float   phys_tree_area_ratio(const phys_tree *t);    /* sum internal area / root area */

#endif /* PHYS_TREE_INTERNAL_H */
