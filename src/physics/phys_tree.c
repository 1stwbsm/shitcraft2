/*
 * phys_tree.c — Dynamic AABB tree broadphase (see phys_tree_internal.h for the design).
 *
 * Owner: physics (src/physics/).
 * Thread-safety: single writer per tree; const queries may run concurrently when no writer is
 *   active. No global state, no locks.
 * Memory: SC_MEM_PHYSICS. Node pool, move buffer and pair buffer grow geometrically (doubling)
 *   only when full; reserve via the initial capacity to avoid any allocation at runtime.
 */
#include "phys_tree_internal.h"
#include "sc/sc_core.h"

#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------------------------ */
/* node pool                                                                            */
/* ------------------------------------------------------------------------------------ */

static void tree_link_free(phys_tree *t, int32_t from)
{
    for (int32_t i = from; i < t->node_capacity - 1; ++i) {
        t->nodes[i].parent = i + 1;
        t->nodes[i].height = -1;
    }
    t->nodes[t->node_capacity - 1].parent = PHYS_TREE_NULL;
    t->nodes[t->node_capacity - 1].height = -1;
    t->free_list = from;
}

bool phys_tree_init(phys_tree *t, int32_t initial_capacity, float margin)
{
    memset(t, 0, sizeof(*t));
    if (initial_capacity < 16) initial_capacity = 16;
    t->node_capacity = initial_capacity;
    t->nodes = SC_NEW_ARRAY(phys_tree_node, initial_capacity, SC_MEM_PHYSICS);
    if (!t->nodes) return false;
    memset(t->nodes, 0, sizeof(phys_tree_node) * (size_t)initial_capacity);
    tree_link_free(t, 0);
    t->root = PHYS_TREE_NULL;
    t->margin = margin;
    t->move_capacity = 64;
    t->move_buf = SC_NEW_ARRAY(int32_t, t->move_capacity, SC_MEM_PHYSICS);
    t->pair_capacity = 64;
    t->pairs = SC_NEW_ARRAY(phys_pair, t->pair_capacity, SC_MEM_PHYSICS);
    return t->move_buf && t->pairs;
}

void phys_tree_destroy(phys_tree *t)
{
    SC_FREE(t->nodes);
    SC_FREE(t->move_buf);
    SC_FREE(t->pairs);
    memset(t, 0, sizeof(*t));
    t->root = PHYS_TREE_NULL;
}

static int32_t tree_alloc_node(phys_tree *t)
{
    if (t->free_list == PHYS_TREE_NULL) {
        int32_t old_cap = t->node_capacity;
        int32_t new_cap = old_cap * 2;
        phys_tree_node *n = (phys_tree_node *)SC_REALLOC(t->nodes, sizeof(phys_tree_node) * (size_t)new_cap,
                                                         SC_MEM_PHYSICS);
        SC_ASSERT_ALWAYS(n != NULL, "physics tree: out of memory");
        memset(n + old_cap, 0, sizeof(phys_tree_node) * (size_t)(new_cap - old_cap));
        t->nodes = n;
        t->node_capacity = new_cap;
        tree_link_free(t, old_cap);
        t->grow_events++;
    }
    int32_t id = t->free_list;
    phys_tree_node *node = &t->nodes[id];
    t->free_list = node->parent;
    node->parent = PHYS_TREE_NULL;
    node->child1 = PHYS_TREE_NULL;
    node->child2 = PHYS_TREE_NULL;
    node->height = 0;
    node->moved = 0;
    node->user = 0;
    t->node_count++;
    return id;
}

static void tree_free_node(phys_tree *t, int32_t id)
{
    t->nodes[id].parent = t->free_list;
    t->nodes[id].height = -1;
    t->free_list = id;
    t->node_count--;
}

SC_INLINE bool node_is_leaf(const phys_tree_node *n) { return n->child1 == PHYS_TREE_NULL; }

/* ------------------------------------------------------------------------------------ */
/* balancing                                                                            */
/* ------------------------------------------------------------------------------------ */

static void tree_refit(phys_tree *t, int32_t i)
{
    phys_tree_node *n = &t->nodes[i];
    const phys_tree_node *c1 = &t->nodes[n->child1];
    const phys_tree_node *c2 = &t->nodes[n->child2];
    n->box = aabb4_union(&c1->box, &c2->box);
    n->height = (int16_t)(1 + (c1->height > c2->height ? c1->height : c2->height));
}

static void tree_replace_child(phys_tree *t, int32_t parent, int32_t old_child, int32_t new_child)
{
    if (parent == PHYS_TREE_NULL) {
        t->root = new_child;
    } else if (t->nodes[parent].child1 == old_child) {
        t->nodes[parent].child1 = new_child;
    } else {
        SC_ASSERT(t->nodes[parent].child2 == old_child);
        t->nodes[parent].child2 = new_child;
    }
    t->nodes[new_child].parent = parent;
}

/*
 * If node A is unbalanced, promote its taller child C into A's place:
 *
 *        A                 C
 *      /   \             /   \
 *     B     C    ==>    A     F       (F = taller child of C, G = shorter)
 *          / \         / \
 *         F   G       B   G
 *
 * With h(C) = h(B) + 2 and |h(F) - h(G)| <= 1 both A and C end up balanced. Child order is
 * irrelevant in a BVH, so this one rotation covers all four AVL cases. Returns the index of
 * the node now occupying A's slot in the tree.
 */
static int32_t tree_balance(phys_tree *t, int32_t ia)
{
    phys_tree_node *A = &t->nodes[ia];
    if (node_is_leaf(A) || A->height < 2) return ia;

    int32_t ib = A->child1, ic = A->child2;
    int32_t balance = t->nodes[ic].height - t->nodes[ib].height;
    if (balance > 1 || balance < -1) {
        if (balance < -1) { int32_t tmp = ib; ib = ic; ic = tmp; }   /* make C the taller */
        phys_tree_node *C = &t->nodes[ic];
        int32_t i_f = C->child1, i_g = C->child2;
        if (t->nodes[i_f].height < t->nodes[i_g].height) { int32_t tmp = i_f; i_f = i_g; i_g = tmp; }

        /* C takes A's place */
        tree_replace_child(t, A->parent, ia, ic);
        /* C's children: A and F */
        C->child1 = ia;
        C->child2 = i_f;
        A->parent = ic;
        t->nodes[i_f].parent = ic;
        /* A's children: B and G */
        A->child1 = ib;
        A->child2 = i_g;
        t->nodes[ib].parent = ia;
        t->nodes[i_g].parent = ia;

        tree_refit(t, ia);
        tree_refit(t, ic);
        return ic;
    }
    return ia;
}

/*
 * SAH rotation (Kopta et al. 2012, "Fast, Effective BVH Updates for Animated Scenes"; as in
 * Box2D v3): at node A = {B, C} try swapping B with a grandchild under C (or C with one under
 * B). A's box is unchanged; the swap pays off when the re-formed inner node shrinks. A swap is
 * accepted only if both touched nodes stay AVL-balanced, so the height guarantee holds; pure
 * height rotations alone scramble spatial coherence (area ratio ~150 vs ~30 with this).
 */
static void tree_sah_rotate(phys_tree *t, int32_t ia)
{
    phys_tree_node *A = &t->nodes[ia];
    if (A->height < 2) return;
    int32_t best_inner = -1, best_out = -1, best_in = -1;   /* inner node, child of A to move in, grandchild to move out */
    float best_gain = 0.0f;
    for (int side = 0; side < 2; ++side) {
        int32_t ib = side == 0 ? A->child1 : A->child2;       /* stays a direct child, gets swapped */
        int32_t ic = side == 0 ? A->child2 : A->child1;       /* inner node whose child is swapped */
        const phys_tree_node *C = &t->nodes[ic];
        if (node_is_leaf(C)) continue;
        float area_c = aabb4_half_area(&C->box);
        for (int g = 0; g < 2; ++g) {
            int32_t igo = g == 0 ? C->child1 : C->child2;     /* grandchild that moves up */
            int32_t igs = g == 0 ? C->child2 : C->child1;     /* grandchild that stays */
            /* new C = {B, gs}; new A = {go, C'} */
            int32_t hb = t->nodes[ib].height, hgs = t->nodes[igs].height, hgo = t->nodes[igo].height;
            int32_t hc_new = 1 + (hb > hgs ? hb : hgs);
            if (hb - hgs > 1 || hgs - hb > 1) continue;
            if (hgo - hc_new > 1 || hc_new - hgo > 1) continue;
            phys_aabb4 u = aabb4_union(&t->nodes[ib].box, &t->nodes[igs].box);
            float gain = area_c - aabb4_half_area(&u);
            if (gain > best_gain) { best_gain = gain; best_inner = ic; best_out = igo; best_in = ib; }
        }
    }
    if (best_inner < 0 || best_gain <= 1e-6f * aabb4_half_area(&A->box)) return;
    phys_tree_node *C = &t->nodes[best_inner];
    /* swap best_in (child of A) with best_out (child of C) */
    if (A->child1 == best_in) A->child1 = best_out; else A->child2 = best_out;
    if (C->child1 == best_out) C->child1 = best_in; else C->child2 = best_in;
    t->nodes[best_out].parent = ia;
    t->nodes[best_in].parent = best_inner;
    tree_refit(t, best_inner);
    tree_refit(t, ia);
}

static void tree_fix_upwards(phys_tree *t, int32_t i)
{
    while (i != PHYS_TREE_NULL) {
        tree_refit(t, i);
        i = tree_balance(t, i);
        tree_sah_rotate(t, i);
        i = t->nodes[i].parent;
    }
}

/* ------------------------------------------------------------------------------------ */
/* insert / remove                                                                      */
/* ------------------------------------------------------------------------------------ */

/* Greedy SAH descent with inherited cost (Catto GDC 2019, "branch and bound" lite). */
static int32_t tree_find_sibling(const phys_tree *t, const phys_aabb4 *leaf_box)
{
    int32_t index = t->root;
    while (!node_is_leaf(&t->nodes[index])) {
        const phys_tree_node *n = &t->nodes[index];
        float area = aabb4_half_area(&n->box);
        phys_aabb4 combined = aabb4_union(&n->box, leaf_box);
        float combined_area = aabb4_half_area(&combined);

        /* Cost of making a new parent for this node and the leaf. */
        float cost_here = 2.0f * combined_area;
        /* Minimum cost of pushing the leaf further down: every ancestor grows. */
        float inherited = 2.0f * (combined_area - area);

        float child_cost[2];
        int32_t child[2] = { n->child1, n->child2 };
        for (int k = 0; k < 2; ++k) {
            const phys_tree_node *c = &t->nodes[child[k]];
            phys_aabb4 u = aabb4_union(leaf_box, &c->box);
            if (node_is_leaf(c)) {
                child_cost[k] = aabb4_half_area(&u) + inherited;
            } else {
                child_cost[k] = (aabb4_half_area(&u) - aabb4_half_area(&c->box)) + inherited;
            }
        }
        /* Only stop at low nodes: pairing the leaf with a subtree of height <= 1 keeps the new
         * parent balanced, so a single rotation per ancestor restores the AVL invariant.
         * (Unrestricted greedy SAH can pair a leaf with the whole tree -> unbounded skew.) */
        if (n->height <= 1 && cost_here < child_cost[0] && cost_here < child_cost[1]) break;
        index = child_cost[0] <= child_cost[1] ? child[0] : child[1];
    }
    return index;
}

static void tree_insert_leaf(phys_tree *t, int32_t leaf)
{
    if (t->root == PHYS_TREE_NULL) {
        t->root = leaf;
        t->nodes[leaf].parent = PHYS_TREE_NULL;
        return;
    }
    phys_aabb4 leaf_box = t->nodes[leaf].box;
    int32_t sibling = tree_find_sibling(t, &leaf_box);

    int32_t old_parent = t->nodes[sibling].parent;
    int32_t new_parent = tree_alloc_node(t);        /* may realloc t->nodes */
    phys_tree_node *np = &t->nodes[new_parent];
    np->parent = old_parent;
    np->user = 0;
    np->child1 = sibling;
    np->child2 = leaf;
    np->box = aabb4_union(&leaf_box, &t->nodes[sibling].box);
    np->height = (int16_t)(t->nodes[sibling].height + 1);
    if (old_parent != PHYS_TREE_NULL) {
        if (t->nodes[old_parent].child1 == sibling) t->nodes[old_parent].child1 = new_parent;
        else t->nodes[old_parent].child2 = new_parent;
    } else {
        t->root = new_parent;
    }
    t->nodes[sibling].parent = new_parent;
    t->nodes[leaf].parent = new_parent;

    tree_fix_upwards(t, new_parent);
}

static void tree_remove_leaf(phys_tree *t, int32_t leaf)
{
    if (leaf == t->root) {
        t->root = PHYS_TREE_NULL;
        return;
    }
    int32_t parent = t->nodes[leaf].parent;
    int32_t grand = t->nodes[parent].parent;
    int32_t sibling = t->nodes[parent].child1 == leaf ? t->nodes[parent].child2 : t->nodes[parent].child1;

    if (grand != PHYS_TREE_NULL) {
        if (t->nodes[grand].child1 == parent) t->nodes[grand].child1 = sibling;
        else t->nodes[grand].child2 = sibling;
        t->nodes[sibling].parent = grand;
        tree_free_node(t, parent);
        tree_fix_upwards(t, grand);
    } else {
        t->root = sibling;
        t->nodes[sibling].parent = PHYS_TREE_NULL;
        tree_free_node(t, parent);
    }
}

static void tree_buffer_move(phys_tree *t, int32_t proxy)
{
    if (t->nodes[proxy].moved) return;
    if (t->move_count == t->move_capacity) {
        t->move_capacity *= 2;
        t->move_buf = (int32_t *)SC_REALLOC(t->move_buf, sizeof(int32_t) * (size_t)t->move_capacity, SC_MEM_PHYSICS);
        SC_ASSERT_ALWAYS(t->move_buf != NULL, "physics tree: out of memory");
    }
    t->move_buf[t->move_count++] = proxy;
    t->nodes[proxy].moved = 1;
}

static phys_aabb4 tree_fatten(const phys_tree *t, const sc_aabb *tight, sc_vec3 disp)
{
    sc_aabb b = *tight;
    sc_vec3 m = v3_splat(t->margin);
    b.min = v3_sub(b.min, m);
    b.max = v3_add(b.max, m);
    sc_vec3 d = v3_scale(disp, PHYS_TREE_DISP_MULT);
    if (d.x < 0.0f) b.min.x += d.x; else b.max.x += d.x;
    if (d.y < 0.0f) b.min.y += d.y; else b.max.y += d.y;
    if (d.z < 0.0f) b.min.z += d.z; else b.max.z += d.z;
    return aabb4_from(&b);
}

/* A single NaN box poisons every ancestor's union (NaN compares false) and silently hides all
 * leaves from queries, so non-finite or out-of-range boxes are refused at the door. */
static bool tree_box_ok(const sc_aabb *tight)
{
    return phys_aabb_valid(tight, 2.0f * PHYS_COORD_LIMIT);
}

int32_t phys_tree_insert(phys_tree *t, const sc_aabb *tight, uint32_t user)
{
    if (!tree_box_ok(tight)) {
        SC_ASSERT(!"phys_tree_insert: non-finite or out-of-range AABB");
        phys_warn_invalid(PHYS_WARN_TREE_INSERT, "phys_tree_insert");
        return PHYS_TREE_NULL;
    }
    int32_t id = tree_alloc_node(t);
    t->nodes[id].box = tree_fatten(t, tight, v3_zero());
    t->nodes[id].user = user;
    t->nodes[id].height = 0;
    tree_insert_leaf(t, id);
    t->leaf_count++;
    tree_buffer_move(t, id);
    return id;
}

void phys_tree_remove(phys_tree *t, int32_t proxy)
{
    if (proxy == PHYS_TREE_NULL) return;             /* e.g. a rejected insert */
    SC_ASSERT(proxy >= 0 && proxy < t->node_capacity && node_is_leaf(&t->nodes[proxy]));
    SC_ASSERT(t->nodes[proxy].height == 0);          /* not already freed (height -1) */
    if (t->nodes[proxy].moved) {
        for (int32_t i = 0; i < t->move_count; ++i)
            if (t->move_buf[i] == proxy) { t->move_buf[i] = PHYS_TREE_NULL; break; }
    }
    tree_remove_leaf(t, proxy);
    tree_free_node(t, proxy);
    t->leaf_count--;
}

bool phys_tree_move(phys_tree *t, int32_t proxy, const sc_aabb *tight, sc_vec3 displacement)
{
    if (proxy == PHYS_TREE_NULL) return false;      /* e.g. the proxy of a rejected insert */
    SC_ASSERT(proxy >= 0 && proxy < t->node_capacity && node_is_leaf(&t->nodes[proxy]));
    if (!tree_box_ok(tight)) {
        SC_ASSERT(!"phys_tree_move: non-finite or out-of-range AABB");
        phys_warn_invalid(PHYS_WARN_TREE_MOVE, "phys_tree_move");
        return false;                                /* keep the old (valid) fat box */
    }
    if (!phys_v3_within(displacement, PHYS_MAX_DISP)) {
        /* Only the fattening prediction is bad: still track the (valid) box, unpredicted. */
        phys_warn_invalid(PHYS_WARN_TREE_DISP, "phys_tree_move: displacement (treated as zero)");
        displacement = v3_zero();
    }
    phys_tree_node *n = &t->nodes[proxy];
    phys_aabb4 tight4 = aabb4_from(tight);
    phys_aabb4 fat = tree_fatten(t, tight, displacement);
    if (aabb4_contains(&n->box, &tight4)) {
        /* Still inside. Re-insert only if the old fat box is huge compared to a fresh one
         * (e.g. after a fast phase), otherwise pair finding degrades. */
        sc_vec3 big = v3_splat(4.0f * t->margin);
        sc_aabb huge = aabb4_to(&fat);
        huge.min = v3_sub(huge.min, big);
        huge.max = v3_add(huge.max, big);
        phys_aabb4 huge4 = aabb4_from(&huge);
        if (aabb4_contains(&huge4, &n->box)) return false;
    }
    tree_remove_leaf(t, proxy);
    t->nodes[proxy].box = fat;
    tree_insert_leaf(t, proxy);
    tree_buffer_move(t, proxy);
    return true;
}

/* ------------------------------------------------------------------------------------ */
/* queries                                                                              */
/* ------------------------------------------------------------------------------------ */

void phys_tree_query_aabb(const phys_tree *t, const sc_aabb *box, phys_tree_query_fn fn, void *ctx)
{
    if (t->root == PHYS_TREE_NULL) return;
    phys_aabb4 q = aabb4_from(box);
    int32_t stack[PHYS_TREE_STACK];
    int32_t sp = 0;
    stack[sp++] = t->root;
    while (sp > 0) {
        int32_t i = stack[--sp];
        const phys_tree_node *n = &t->nodes[i];
        if (!aabb4_overlap(&n->box, &q)) continue;
        if (node_is_leaf(n)) {
            if (!fn(i, n->user, ctx)) return;
        } else {
            SC_ASSERT_ALWAYS(sp + 2 <= PHYS_TREE_STACK, "physics tree: stack overflow");
            stack[sp++] = n->child1;
            stack[sp++] = n->child2;
        }
    }
}

/* Slab test of segment o + d*t, t in [0, tmax] against box. */
static bool seg_box(const phys_aabb4 *b, const float o[3], const float inv[3], const bool par[3], float tmax)
{
    float t0 = 0.0f, t1 = tmax;
    for (int k = 0; k < 3; ++k) {
        if (par[k]) {
            if (o[k] < b->min[k] || o[k] > b->max[k]) return false;
            continue;
        }
        float ta = (b->min[k] - o[k]) * inv[k];
        float tb = (b->max[k] - o[k]) * inv[k];
        if (ta > tb) { float tmp = ta; ta = tb; tb = tmp; }
        if (ta > t0) t0 = ta;
        if (tb < t1) t1 = tb;
        if (t0 > t1) return false;
    }
    return true;
}

void phys_tree_raycast(const phys_tree *t, sc_vec3 p0, sc_vec3 p1, float max_frac,
                       phys_tree_ray_fn fn, void *ctx)
{
    if (t->root == PHYS_TREE_NULL) return;
    sc_vec3 d = v3_sub(p1, p0);
    float o[3] = { p0.x, p0.y, p0.z };
    float dv[3] = { d.x, d.y, d.z };
    float inv[3];
    bool par[3];
    for (int k = 0; k < 3; ++k) {
        par[k] = phys_absf(dv[k]) < 1e-12f;
        inv[k] = par[k] ? 0.0f : 1.0f / dv[k];
    }
    int32_t stack[PHYS_TREE_STACK];
    int32_t sp = 0;
    stack[sp++] = t->root;
    while (sp > 0) {
        int32_t i = stack[--sp];
        const phys_tree_node *n = &t->nodes[i];
        if (!seg_box(&n->box, o, inv, par, max_frac)) continue;
        if (node_is_leaf(n)) {
            float f = fn(i, n->user, p0, p1, max_frac, ctx);
            if (f == 0.0f) return;
            if (f > 0.0f && f < max_frac) max_frac = f;
        } else {
            SC_ASSERT_ALWAYS(sp + 2 <= PHYS_TREE_STACK, "physics tree: stack overflow");
            stack[sp++] = n->child1;
            stack[sp++] = n->child2;
        }
    }
}

/* ------------------------------------------------------------------------------------ */
/* pairs                                                                                */
/* ------------------------------------------------------------------------------------ */

typedef struct pair_ctx { phys_tree *t; int32_t query; } pair_ctx;

static bool pair_cb(int32_t proxy, uint32_t user, void *vctx)
{
    SC_UNUSED(user);
    pair_ctx *c = (pair_ctx *)vctx;
    phys_tree *t = c->t;
    if (proxy == c->query) return true;
    /* Both moved: the pair is found from both sides; keep only the one from the lower id. */
    if (t->nodes[proxy].moved && proxy < c->query) return true;
    if (t->pair_count == t->pair_capacity) {
        t->pair_capacity *= 2;
        t->pairs = (phys_pair *)SC_REALLOC(t->pairs, sizeof(phys_pair) * (size_t)t->pair_capacity, SC_MEM_PHYSICS);
        SC_ASSERT_ALWAYS(t->pairs != NULL, "physics tree: out of memory");
    }
    phys_pair p;
    p.a = proxy < c->query ? proxy : c->query;
    p.b = proxy < c->query ? c->query : proxy;
    t->pairs[t->pair_count++] = p;
    return true;
}

static int pair_cmp(const void *va, const void *vb)
{
    const phys_pair *a = (const phys_pair *)va, *b = (const phys_pair *)vb;
    if (a->a != b->a) return a->a < b->a ? -1 : 1;
    if (a->b != b->b) return a->b < b->b ? -1 : 1;
    return 0;
}

int32_t phys_tree_update_pairs(phys_tree *t)
{
    SC_PROFILE_BEGIN("phys_tree_update_pairs");
    t->pair_count = 0;
    for (int32_t i = 0; i < t->move_count; ++i) {
        int32_t q = t->move_buf[i];
        if (q == PHYS_TREE_NULL) continue;
        pair_ctx c = { t, q };
        sc_aabb box = aabb4_to(&t->nodes[q].box);
        phys_tree_query_aabb(t, &box, pair_cb, &c);
    }
    for (int32_t i = 0; i < t->move_count; ++i)
        if (t->move_buf[i] != PHYS_TREE_NULL) t->nodes[t->move_buf[i]].moved = 0;
    t->move_count = 0;

    if (t->pair_count > 1) {
        qsort(t->pairs, (size_t)t->pair_count, sizeof(phys_pair), pair_cmp);
        int32_t w = 1;
        for (int32_t r = 1; r < t->pair_count; ++r)
            if (pair_cmp(&t->pairs[r], &t->pairs[w - 1]) != 0) t->pairs[w++] = t->pairs[r];
        t->pair_count = w;
    }
    SC_PROFILE_END();
    return t->pair_count;
}

/* ------------------------------------------------------------------------------------ */
/* diagnostics                                                                          */
/* ------------------------------------------------------------------------------------ */

static int32_t validate_rec(const phys_tree *t, int32_t i, int32_t parent, int32_t *leaves,
                            int32_t *nodes, const char **why)
{
    if (i < 0 || i >= t->node_capacity) { *why = "index out of range"; return -1; }
    const phys_tree_node *n = &t->nodes[i];
    if (n->height < 0) { *why = "reachable node is on the free list"; return -2; }
    if (n->parent != parent) { *why = "parent link mismatch"; return -3; }
    (*nodes)++;
    if (node_is_leaf(n)) {
        if (n->child2 != PHYS_TREE_NULL) { *why = "leaf with one child"; return -4; }
        if (n->height != 0) { *why = "leaf height != 0"; return -5; }
        (*leaves)++;
        return 0;
    }
    if (n->child2 == PHYS_TREE_NULL) { *why = "internal node with one child"; return -4; }
    const phys_tree_node *c1 = &t->nodes[n->child1], *c2 = &t->nodes[n->child2];
    int32_t h = 1 + (c1->height > c2->height ? c1->height : c2->height);
    if (n->height != h) { *why = "height mismatch"; return -6; }
    int32_t bal = c1->height - c2->height;
    if (bal > 1 || bal < -1) { *why = "unbalanced node"; return -7; }
    if (!aabb4_contains(&n->box, &c1->box) || !aabb4_contains(&n->box, &c2->box)) {
        *why = "parent AABB does not contain child";
        return -8;
    }
    int32_t r = validate_rec(t, n->child1, i, leaves, nodes, why);
    if (r) return r;
    return validate_rec(t, n->child2, i, leaves, nodes, why);
}

int32_t phys_tree_validate(const phys_tree *t, const char **why)
{
    const char *dummy;
    if (!why) why = &dummy;
    *why = "ok";
    int32_t leaves = 0, nodes = 0;
    if (t->root != PHYS_TREE_NULL) {
        int32_t r = validate_rec(t, t->root, PHYS_TREE_NULL, &leaves, &nodes, why);
        if (r) return r;
    }
    if (leaves != t->leaf_count) { *why = "leaf count mismatch (unreachable leaf)"; return -9; }
    if (nodes != t->node_count) { *why = "node count mismatch (leaked node)"; return -10; }
    int32_t free_count = 0;
    for (int32_t i = t->free_list; i != PHYS_TREE_NULL; i = t->nodes[i].parent) {
        if (++free_count > t->node_capacity) { *why = "free list cycle"; return -11; }
    }
    if (free_count + t->node_count != t->node_capacity) { *why = "free list size mismatch"; return -12; }
    return 0;
}

int32_t phys_tree_height(const phys_tree *t)
{
    return t->root == PHYS_TREE_NULL ? 0 : t->nodes[t->root].height;
}

int32_t phys_tree_max_balance(const phys_tree *t)
{
    int32_t worst = 0;
    for (int32_t i = 0; i < t->node_capacity; ++i) {
        const phys_tree_node *n = &t->nodes[i];
        if (n->height <= 1) continue;
        int32_t b = t->nodes[n->child2].height - t->nodes[n->child1].height;
        if (b < 0) b = -b;
        if (b > worst) worst = b;
    }
    return worst;
}

float phys_tree_area_ratio(const phys_tree *t)
{
    if (t->root == PHYS_TREE_NULL) return 0.0f;
    float root_area = aabb4_half_area(&t->nodes[t->root].box);
    float total = 0.0f;
    for (int32_t i = 0; i < t->node_capacity; ++i) {
        const phys_tree_node *n = &t->nodes[i];
        if (n->height <= 0) continue;
        total += aabb4_half_area(&n->box);
    }
    return root_area > 0.0f ? total / root_area : 0.0f;
}
