# Physics notes — M5a foundations

Owner: physics. Scope of M5a: math, broadphase, narrowphase, voxel collision, kinematic capsule
prototype. The solver (sequential impulses with soft step, see "Next" below), debris and the full
character controller come in M5b+.

## Module map (`src/physics/`)

| File | Purpose |
|---|---|
| `phys_math_internal.h` | vec3/quat/mat3 (scalar), `phys_aabb4` 16-byte-aligned AABB with an SSE path (`PHYS_SIMD_SSE`) and a bit-identical scalar fallback (`-DPHYS_NO_SIMD`). |
| `phys_tree_internal.h`, `phys_tree.c` | Dynamic AABB tree broadphase. |
| `phys_narrow_internal.h`, `phys_narrow.c` | Sphere/capsule/box contact manifolds (<= 4 points, feature ids). |
| `phys_voxel_internal.h`, `phys_voxel.c` | Swept AABB / capsule / sphere vs the block grid; shape-vs-voxel contacts; active-feature filtering. |
| `phys_kcc_internal.h`, `phys_kcc.c` | Kinematic capsule move-and-slide (gravity, ground probe/snap, step-up, slope limit, depenetration). |
| `phys_character.c` | `sc_character_*` from `sc_physics.h` on top of the KCC (static table, generational handles). |

Voxels are read only through `sc_world.h` (`sc_world_get_block` on main or `sc_world_snapshot_get`
with a snapshot from jobs) plus `sc_block_get` for `SC_BF_SOLID`, cached in a 64 Ki-bit table by
`phys_voxel_refresh_registry()`.

## Techniques and why

### Broadphase: dynamic AABB tree
- Fat leaves (margin 0.1 m + 2x the predicted displacement), so slow bodies rarely touch the tree.
  Box2D `b2DynamicTree` / Bullet `btDbvt` style [1][2].
- Insertion: greedy SAH descent with inherited cost [1]. The descent may only stop at nodes of
  height <= 1, so the new parent is always balanced (with unrestricted greedy SAH a leaf can be
  paired with the whole tree; that produced |balance| = 5 in the 100k-op test).
- Balance: AVL rotation at every ancestor after insert/remove. BVH children are unordered, so one
  rotation (promote the taller child, keep its taller grandchild) always restores |h1 - h2| <= 1,
  which is verified on every node in the tests. Height <= 1.44 log2(n), so queries use a fixed
  128-entry stack.
- SAH rotations (Kopta et al. 2012 [3], as in Box2D v3): swap a child with a grandchild when that
  shrinks the inner node, accepted only if both touched nodes stay AVL-balanced. On its own, height
  balancing scrambled locality (SAH area ratio 112 -> 159 after 20 frames, 10k bodies); with SAH
  rotations it was 74 -> 94, which halved query and pair time. For uniformly random boxes about
  90-100 is the expected order, so this is close to the floor for that scene.
- One pool for all nodes (64-byte, cache-line nodes) with an intrusive free list. Steady state does
  no allocation (tested: 60 frames x 2000 moves with 0 allocations and 0 pool growths). Move and
  pair buffers grow geometrically only when full.
- Pairs: a move buffer re-queries only proxies whose fat box changed. If both proxies moved, the
  pair is emitted once. Output is sorted and unique, so it is deterministic.

### Narrowphase
- Ericson RTCD [4]: closest point on segment (5.1.2) and OBB (5.1.4), segment-segment (5.1.9), OBB
  SAT with 15 axes (4.4.1; Gottschalk et al. [5]).
- Capsule-box: exact segment-vs-box distance found by minimising the convex, piecewise-quadratic
  d²(t) over at most 7 slab-breakpoint intervals (closed form on each). This is exact and bounded,
  unlike iterative GJK [6]. A shallow face contact is clipped to the face rectangle to get 2 points.
  A deep contact (segment inside the box) uses SAT on 3 face and 3 edge axes, and the manifold
  always carries the full SAT depth, even when the deepest point is clipped away.
- Box-box: face bias (an edge or B-face axis must beat the A-face axis by 5% + 2 mm) for coherent
  manifolds. Reference/incident face Sutherland-Hodgman clipping (Gregorius 2013/2015 [7][8]); edge
  pairs use closest points between segments. Up to 8 clipped points are reduced to 4: deepest,
  farthest, max-area triangle, then the point farthest outside the triangle [8].
- Speculative margin: contacts within `margin` get negative depth for the future solver (Catto,
  speculative contacts [9]).
- Feature ids are stable under small motion (tested), for warm starting.

### Voxel collision
- Swept AABB: exact slab time of impact per candidate cell (box-box Minkowski is a box) [4 5.3.3,
  5.5]. Touching (overlap < 0.1 mm) does not count, so a box resting on the floor never hits the
  side faces of floor blocks.
- Swept capsule/sphere (any orientation): conservative advancement [10] on the exact segment-cell
  distance. For translation, d(t) is convex, so the Newton step dt = gap / approach never overshoots
  the first root (about 0.5 iterations per sweep in the bench, because most cells are culled first).
- No tunnelling: candidate cells are visited in time slices of at most one cell of travel along the
  dominant axis (an Amanatides-Woo [11]-style ordering with box extents). A sweep stops as soon as
  the best hit precedes the current slice, so cost scales with distance, and nothing is skipped at
  any speed (fuzzed at 100-300 m/s, including 300 m in a single sweep).
- Internal edges ("ghost" collisions), using active features in the spirit of Jolt's active
  edges [12]: a cell face shared with a solid neighbour is inactive. An edge or vertex is active only
  if all its faces are. A hit or contact whose normal belongs to an inactive feature is dropped.
  This is lossless: the dropped feature lies on the shared face, so the neighbour's swept Minkowski
  shape reaches it no later. Closest-point normals are classified exactly (a component is exactly 0
  inside a slab). SAT normals use a 1e-3 tolerance, and if their feature is inactive the box-box
  test falls back to the best allowed A-face axis.
- Edge/corner grazes (review M5a): a moving axis whose separation at the entry time is within
  the touch tolerance counts as tied with the entry axis. Without this, a cell grazed by
  < 0.1 mm on one axis was rejected as "touching" for the whole sweep and the box tunnelled
  into it (repro: 0.5 m box with 5e-5 m x-overlap moving (+1,-1,0) ended 0.5 m inside).
  `test_graze_fuzz` (385k AABB + sphere sweeps biased to block boundaries) gives 9 tunnels with
  the old rule and 0 with the new one. `test_capsule_graze_fuzz` (142k sweeps) gives 0 inside
  and 0 early stops.
- Input validation: sweeps/collide reject non-finite input, |coord| > 2^30, extents > 4096 m and
  displacements > 1e5 m (`invalid` flag / 0 contacts, warning logged once per site). `ifloor`
  also clamps NaN-safely to +-2^30, so float->int conversion is always defined (Debug builds use
  `-fsanitize=float-cast-overflow`). The tree rejects such boxes the same way (SC_ASSERT in
  SC_DEBUG builds), because one NaN fat box poisons every ancestor and hides all leaves from
  queries.
- Work cap (re-review R6): a query that would visit more than 2^20 cells (slices x per-slice
  region) returns `invalid` / 0 and logs once. A 100 m character sweep visits about 4k cells.
- Tree (re-review R1/R2): move/remove of `PHYS_TREE_NULL` are no-ops. A bad displacement is
  replaced by zero, so the proxy still follows its valid box.
- `phys_voxel_collide` reports `*truncated` (and logs once) when more manifolds exist than
  `max_out`.
- Initial overlaps deeper than 2 mm are ignored by sweeps (`start_solid` is reported) so a stuck
  body can move out. Shallower ones block deeper motion.
- Per-sweep occupancy bitmap (<= 8192 cells including a 1-cell border for face masks) to bound world
  reads.

### Kinematic capsule (prototype)
- Quake/Fauerby style move-and-slide [13]: up to 4 sweeps, clipping against all hit planes (two
  planes slide along the crease, three stop the move).
- Skin (1 cm) is restored along the hit normal at each TOI. Backing off along the motion by skin/|d|
  clamps to t=0 for short moves and lets the gap decay to zero (found by test).
- Ground is probed before moving when airborne (spawn, teleport, a block placed underneath), so the
  capsule never takes an airborne slide off a ledge it is standing on. Snap restores skin
  vertically, so a tilted rim contact does not drift the capsule sideways.
- Step-up: try up -> forward -> down, and keep it only if it lands on walkable ground and got further
  than the plain slide. Forward is at least radius + 2 skin so the capsule lands on the step top
  rather than balancing on the rim (a one-tick snap of <= ~0.32 m; the camera should smooth it).
- Slope limit: a walkable contact has n.y >= cos(max_slope). Voxel worlds have no slopes, so in
  practice this decides rim contacts: overhanging an edge by 0.8 r gives a 53° normal, which slides
  off at a 45° limit and holds at 60°.

## Determinism
- No randomness or wall-clock time in physics code. Tree pair output is sorted. Cell visits use a
  fixed z-y-x order, and ties keep the first visit. `-ffp-contract=off` is a PUBLIC option of
  `sc_physics`, because `phys_math_internal.h` inlines physics math into every includer.
- Golden scenario hash `b02e9b2931ff9a78` is checked in (`test_phys_determinism`). It is identical
  for Debug+ASan/UBSan(+float-cast-overflow), Debug+SC_DEBUG, Release -O3, Release
  `-march=native` and Release `PHYS_NO_SIMD` (x86-64, gcc 14, glibc). The scenario uses libm
  `cosf`/`sinf`, so re-baseline per platform, never per build flag.
- Found while checking in the golden hash: with `-march=native`, the test's `sc_rng_range`
  (`lo + (hi-lo)*u`) was fused into an FMA in a target without `-ffp-contract=off`, which changed
  the hash to `285643d1cfc17e20`. Physics was unaffected; its inputs differed. Anything that
  feeds the simulation (core RNG, gameplay, ragdoll, nuke) must also be built without
  contraction. That needs to be a project-wide flag (Lead/build).

## Measured (Ryzen 7 7445HS, gcc 14 -O2, single thread; machine shared with other agents' builds at load 3-7, so pessimistic)

| Benchmark | Result | Budget context |
|---|---|---|
| Tree, 10k debris-sized bodies all moving ~5 m/s: move + pairs per frame | 3.8-5.4 ms (1841 reinserts, ~1.3 us each; ~1-1.6 us per pair query) | Above any line in the budget at 10k. Not the target load: debris cap is 4000 (Ultra) / 800 (Low); budget scene is 2000. |
| Tree, 2000 bodies all moving: move + pairs per frame | 0.58-0.63 ms | Inside the 4 ms worker budget (~15%). Sleeping debris cost 0. |
| Tree queries, 10k tree | 450-850 AABB (4 m) queries/ms; 200-380 raycasts (<= 35 m)/ms | |
| Swept AABB vs voxels (0.5 m box, <= 1 m) | ~2400 sweeps/ms | A 2000-body CCD pass is ~0.8 ms worst case (only fast bodies need it). |
| Swept capsule vs voxels (character, <= 1.7 m) | ~2100 sweeps/ms | |
| KCC step (32 characters) | 1.7-1.8 us/step, 0.055 ms/tick for 32 | Main physics line is 0.6 ms. 32 characters use 9%. |
| Box-vs-voxel contacts, 2000 awake debris boxes | 3.7-4.5 ms/frame (1.95 manifolds/box, 68 block reads/box) | Too high if all debris were awake. Needs the M5b measures below. |

After the review fixes, the machine was at load 21-33 on 12 cores, so I ran an interleaved A/B
against the pre-review commit (4 rounds each, -O3, medians; old vs new): AABB sweeps 1515 vs
1504/ms, capsule sweeps 1271 vs 1289/ms, debris contacts 5.85 vs 5.19 ms, KCC 3.5 vs 3.2 us,
tree (2000 bodies) 1.05 vs 0.75 ms. The validation adds no measurable cost (all within noise).
Absolute numbers in that run are about 1.6x slower than the table above, because of load.

## Known limitations
- Tree quality slowly degrades under heavy incremental churn at 10k (area ratio 74 -> 139 over 300
  frames; stable at 2000: 57 -> 60). Follow-up: an occasional bottom-up rebuild when the ratio
  passes a threshold.
- Box-vs-voxel contact generation is about 2 us per awake box (box-box SAT per touching cell, and
  per-cell manifolds that are not merged). Planned: sleeping, manifold reuse while relative motion
  stays under a threshold, coplanar manifold merging (a box on 4 cells gives 4 manifolds today), a
  specialised identity-rotation box-vs-cell SAT, and an island-wide occupancy bitmap (via
  `sc_world_snapshot_copy_box` / `mask_bits`, sc_world v5; proposal 0001 is superseded by 0006).
- Deferred from the review to M5b: snapshot coverage via `mask_bits`; unloaded cells currently
  read as air (they should be solid); the debris contact budget.
- Positions are world-space floats (per-cell sweep math is cell-local). Far from the origin, precision
  is limited by the input floats.
- KCC prototype: instant acceleration (no friction or air control yet). Crouch, sprint, swim, fly,
  climb and mantle are ignored. A step snaps forward up to ~0.32 m in one tick.
- Voxel queries treat Y outside [0, 512) as air.
- `phys_voxel_refresh_registry()` must be called after the block registry is populated (startup,
  main thread). If it is not, solidity falls back to `sc_block_get` per lookup.

## Next (M5b)
Sequential impulses with sub-stepping and a soft step (Catto, "Solver2D" 2024 [14]; GDC 2006/2014
[15]): warm start from the feature ids above, speculative contacts from the margin, relax pass, and
restitution. Islands via union-find, solved as HIGH jobs. Sleeping with hysteresis.

## References
1. E. Catto, "Dynamic Bounding Volume Hierarchies", GDC 2019. https://box2d.org/files/ErinCatto_DynamicBVH_GDC2019.pdf ; Box2D `b2DynamicTree` (design description).
2. E. Coumans, Bullet Physics `btDbvt` (design description).
3. D. Kopta, T. Ize, J. Spjut, E. Brunvand, A. Davis, A. Kensler, "Fast, Effective BVH Updates for Animated Scenes", I3D 2012.
4. C. Ericson, *Real-Time Collision Detection*, Morgan Kaufmann 2005 — §4.4 OBBs, §5.1 closest points, §5.3.3 ray/slab, §5.5 swept tests, §6 BVHs, §7.4 grids.
5. S. Gottschalk, M. Lin, D. Manocha, "OBBTree: A Hierarchical Structure for Rapid Interference Detection", SIGGRAPH 1996.
6. E. Catto, "Computing Distance using GJK", GDC 2010.
7. D. Gregorius, "The Separating Axis Test between Convex Polyhedra", GDC 2013.
8. D. Gregorius, "Robust Contact Creation for Physics Simulations", GDC 2015.
9. E. Catto, "Continuous Collision" / speculative contacts, GDC 2013.
10. B. Mirtich, "Impulse-based Dynamic Simulation of Rigid Body Systems" (conservative advancement), PhD thesis, UC Berkeley 1996.
11. J. Amanatides, A. Woo, "A Fast Voxel Traversal Algorithm for Ray Tracing", Eurographics 1987.
12. J. Rouwe, Jolt Physics — active edge detection / enhanced internal edge removal (as described in the Godot Jolt docs: https://docs.godotengine.org/en/stable/tutorials/physics/using_jolt_physics.html).
13. K. Fauerby, "Improved Collision Detection and Response", 2003; id Software Quake `PM_SlideMove`/`ClipVelocity` (algorithm description).
14. E. Catto, "Solver2D", box2d.org blog, 2024.
15. E. Catto, "Fast and Simple Physics using Sequential Impulses", GDC 2006; "Understanding Constraints", GDC 2014.
