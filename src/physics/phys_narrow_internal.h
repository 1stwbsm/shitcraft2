/*
 * phys_narrow_internal.h — Narrowphase: contact manifolds for sphere / capsule / box pairs.
 *
 * Owner: physics (src/physics/). Private to the physics module.
 * Thread-safety: pure functions on caller-owned data; safe from any thread.
 *
 * Conventions:
 *   - All geometry in world space (phys_geom built from shape + pose).
 *   - Manifold normal points from A to B. Moving B along +normal by `depth` separates them.
 *   - depth > 0 is penetration; depth in [-margin, 0) is a speculative contact (gap) that the
 *     solver can use to stop approach without tunnelling (Catto, "Contact manifolds" / GDC
 *     2013 speculative contacts).
 *   - point = midpoint between the two surfaces along the normal.
 *   - id is a stable feature key (same contact frame-to-frame) for warm starting.
 *   - At most 4 points; box-box clips up to 8 and reduces to the 4 that maximise area
 *     (Gregorius, "Robust Contact Creation for Physics Simulations", GDC 2015).
 *
 * Algorithms (Ericson, Real-Time Collision Detection [RTCD]):
 *   sphere-sphere / sphere-capsule: closest points (RTCD 5.1.2).
 *   capsule-capsule: segment-segment closest points (RTCD 5.1.9); 2 points when parallel.
 *   sphere-box: closest point on OBB (RTCD 5.1.4); min-axis push-out when the centre is inside.
 *   capsule-box: exact segment-vs-box distance (convex piecewise-quadratic minimisation over
 *     slab breakpoints), face clipping for 2 points; SAT on face + edge axes when the segment
 *     intersects the box.
 *   box-box: 15-axis SAT (RTCD 4.4.1, Gottschalk et al. OBBTree 1996) with face bias, then
 *     reference/incident face Sutherland–Hodgman clipping, or edge-edge closest points.
 *
 * Voxel support ("active features"): box-shaped A may carry a 6-bit face mask (bit 2*axis +
 * (positive side ? 1 : 0)). A contact normal is only allowed if the feature of A it belongs to
 * (face, edge or vertex: the set of A-local axes the normal has components on) consists solely
 * of active faces. Voxel cells mark faces shared with a solid neighbour inactive, which removes
 * ghost contacts on internal edges between coplanar blocks (cf. Jolt "active edges").
 */
#ifndef PHYS_NARROW_INTERNAL_H
#define PHYS_NARROW_INTERNAL_H

#include "phys_math_internal.h"

#define PHYS_MAX_CONTACTS 4
#define PHYS_FACES_ALL 0x3Fu

typedef enum phys_shape_type {             /* matches sc_shape_type (sc_rig.h) */
    PHYS_SHAPE_SPHERE = 0, PHYS_SHAPE_CAPSULE = 1, PHYS_SHAPE_BOX = 2
} phys_shape_type;

typedef struct phys_sphere  { sc_vec3 c; float r; } phys_sphere;
typedef struct phys_capsule { sc_vec3 a, b; float r; } phys_capsule;       /* segment + radius */
typedef struct phys_box     { sc_vec3 c; phys_mat3 R; sc_vec3 h; } phys_box;  /* centre, axes, half */

typedef struct phys_geom {
    uint8_t type;           /* phys_shape_type */
    uint8_t face_mask;      /* boxes only: active faces (PHYS_FACES_ALL for ordinary bodies) */
    union { phys_sphere sphere; phys_capsule capsule; phys_box box; } u;
} phys_geom;

typedef struct phys_contact {
    sc_vec3  point;
    float    depth;
    uint32_t id;
} phys_contact;

typedef struct phys_manifold {
    sc_vec3      normal;   /* A -> B, unit */
    int32_t      count;
    phys_contact pts[PHYS_MAX_CONTACTS];
} phys_manifold;

/* Build world geometry from shape parameters (sc_shape_desc semantics: sphere x=r; capsule
 * x=r, y=half-height of the segment along local Y; box half extents) and a pose. */
phys_geom phys_geom_make(uint8_t type, sc_vec3 size, sc_vec3 pos, sc_quat rot);
sc_aabb   phys_geom_aabb(const phys_geom *g);

/* Pairwise generators. Return contact count (0 = no contact within margin). */
int32_t phys_collide_sphere_sphere(const phys_sphere *a, const phys_sphere *b, float margin, phys_manifold *m);
int32_t phys_collide_sphere_capsule(const phys_sphere *a, const phys_capsule *b, float margin, phys_manifold *m);
int32_t phys_collide_capsule_capsule(const phys_capsule *a, const phys_capsule *b, float margin, phys_manifold *m);
/* Box-first variants: the box is A and may carry an active-face mask. */
int32_t phys_collide_box_sphere(const phys_box *a, uint8_t a_faces, const phys_sphere *b, float margin, phys_manifold *m);
int32_t phys_collide_box_capsule(const phys_box *a, uint8_t a_faces, const phys_capsule *b, float margin, phys_manifold *m);
int32_t phys_collide_box_box(const phys_box *a, uint8_t a_faces, const phys_box *b, float margin, phys_manifold *m);

/* Generic dispatcher for any pair (swaps internally and flips the normal as needed). */
int32_t phys_collide(const phys_geom *a, const phys_geom *b, float margin, phys_manifold *m);

/* ---- geometric utilities shared with voxel collision -------------------------------- */
/* Closest points between segments p1q1 and p2q2; returns squared distance (RTCD 5.1.9). */
float   phys_closest_seg_seg(sc_vec3 p1, sc_vec3 q1, sc_vec3 p2, sc_vec3 q2,
                             float *s, float *t, sc_vec3 *c1, sc_vec3 *c2);
sc_vec3 phys_closest_on_seg(sc_vec3 a, sc_vec3 b, sc_vec3 p, float *t);
/* Exact closest points between segment a->b and the origin-centred AABB [-h, h].
 * Returns squared distance; *t is the segment parameter, *on_seg / *on_box the points. */
float   phys_seg_aabb_closest(sc_vec3 a, sc_vec3 b, sc_vec3 h, float *t, sc_vec3 *on_seg, sc_vec3 *on_box);
/* Is the A-local outward normal n allowed by the active-face mask (see header comment)? */
bool    phys_feature_allowed(sc_vec3 n_local, uint8_t faces);        /* 1e-3 tolerance (SAT) */
bool    phys_feature_allowed_exact(sc_vec3 n_local, uint8_t faces);  /* closest-point normals */
/* Reduce up to 16 contacts to <= 4 maximising area (normal used for orientation). */
int32_t phys_reduce_contacts(phys_contact *pts, int32_t n, sc_vec3 normal);

#endif /* PHYS_NARROW_INTERNAL_H */
