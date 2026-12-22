/*
 * phys_kcc.c — Kinematic capsule move-and-slide (see phys_kcc_internal.h).
 *
 * Owner: physics (src/physics/).
 * Thread-safety: operates on a caller-owned phys_kcc; world reads via phys_voxel_src.
 */
#include "phys_kcc_internal.h"
#include "sc/sc_core.h"
#include "sc/sc_physics.h"

#define KCC_MAX_SLIDES 4
SC_STATIC_ASSERT(KCC_MAX_SLIDES <= 4, "phys_kcc.hit_normals holds 4 planes");
#define KCC_MAX_DEPEN_ITERS 4

void phys_kcc_default_config(phys_kcc_config *cfg)
{
    cfg->radius = 0.3f;
    cfg->height = 1.8f;
    cfg->step_height = 1.0f;
    cfg->max_slope_rad = 0.25f * PHYS_PI;   /* 45 degrees */
    cfg->skin = 0.01f;
    cfg->gravity = 24.0f;                   /* snappy game gravity */
    cfg->ground_snap = 0.25f;
    cfg->jump_speed = 7.5f;
    cfg->terminal_speed = 60.0f;
}

void phys_kcc_set_config(phys_kcc *k, const phys_kcc_config *cfg)
{
    k->cfg = *cfg;
    if (k->cfg.height < 2.0f * k->cfg.radius) k->cfg.height = 2.0f * k->cfg.radius;
    k->cos_max_slope = cosf(k->cfg.max_slope_rad);     /* precomputed once, not per sweep */
}

void phys_kcc_init(phys_kcc *k, const phys_kcc_config *cfg, sc_vec3 feet)
{
    phys_kcc_set_config(k, cfg);
    k->hit_count = 0;
    k->pos = feet;
    k->vel = v3_zero();
    k->ground_normal = v3(0.0f, 1.0f, 0.0f);
    k->state = SC_CHAR_AIRBORNE;
    k->grounded = false;
    k->stepped = false;
    k->pad = 0;
    k->ground_cell[0] = k->ground_cell[1] = k->ground_cell[2] = 0;
}

void phys_kcc_segment(const phys_kcc_config *cfg, sc_vec3 feet, sc_vec3 *a, sc_vec3 *b)
{
    *a = v3(feet.x, feet.y + cfg->radius, feet.z);
    *b = v3(feet.x, feet.y + cfg->height - cfg->radius, feet.z);
}

SC_INLINE float horiz_len(sc_vec3 v) { return sqrtf(v.x * v.x + v.z * v.z); }

/* Sweep the capsule from pos by d; returns the new feet position (TOI minus skin). */
static sc_vec3 kcc_sweep(const phys_kcc *k, const phys_voxel_src *src, sc_vec3 pos, sc_vec3 d, phys_sweep_hit *out)
{
    sc_vec3 a, b;
    phys_kcc_segment(&k->cfg, pos, &a, &b);
    phys_sweep_hit h = phys_voxel_sweep_capsule(src, a, b, k->cfg.radius, d);
    if (out) *out = h;
    if (!h.hit) return v3_add(pos, d);
    /* Stop at the TOI and restore the skin along the surface normal (into free space).
     * Backing off along the motion by skin/|d| instead clamps to t=0 for short moves and lets
     * the gap decay towards zero, after which every sweep starts in contact. */
    return v3_madd(v3_madd(pos, d, h.t), h.normal, k->cfg.skin);
}

SC_INLINE sc_vec3 clip_against(sc_vec3 v, sc_vec3 n)
{
    float dn = v3_dot(v, n);
    return dn < 0.0f ? v3_madd(v, n, -dn) : v;
}

/* Move-and-slide. Returns the end position; clips *vel against the hit planes. */
typedef struct kcc_planes { sc_vec3 n[KCC_MAX_SLIDES]; int32_t count; } kcc_planes;

static sc_vec3 kcc_slide(const phys_kcc *k, const phys_voxel_src *src, sc_vec3 pos, sc_vec3 disp,
                         sc_vec3 *vel, bool grounded, kcc_planes *hit)
{
    const float cos_slope = k->cos_max_slope;
    sc_vec3 *planes = hit->n;
    int np = 0;
    hit->count = 0;
    sc_vec3 rem = disp;
    const sc_vec3 orig = disp;
    for (int it = 0; it < KCC_MAX_SLIDES; ++it) {
        float len2 = v3_len2(rem);
        if (len2 < 1e-14f) break;
        phys_sweep_hit h;
        sc_vec3 np_pos = kcc_sweep(k, src, pos, rem, &h);
        if (!h.hit) { pos = np_pos; break; }
        float used = v3_dot(v3_sub(np_pos, pos), rem) / len2;
        pos = np_pos;
        rem = v3_scale(rem, phys_maxf(0.0f, 1.0f - used));

        sc_vec3 n = h.normal;
        if (grounded && n.y > 0.0f && n.y < cos_slope) {
            /* too steep to walk: behave like a vertical wall */
            sc_vec3 w = v3(n.x, 0.0f, n.z);
            if (v3_len2(w) > 1e-8f) n = v3_norm(w);
        }
        planes[np++] = n;
        hit->count = np;
        rem = clip_against(rem, n);
        *vel = clip_against(*vel, n);
        for (int j = 0; j < np - 1; ++j) {
            if (v3_dot(rem, planes[j]) >= -1e-7f) continue;
            sc_vec3 crease = v3_cross(planes[j], n);
            if (v3_len2(crease) < 1e-10f) { rem = v3_zero(); *vel = v3_zero(); break; }
            crease = v3_norm(crease);
            rem = v3_scale(crease, v3_dot(crease, rem));
            *vel = v3_scale(crease, v3_dot(crease, *vel));
            for (int m = 0; m < np; ++m) {
                if (m == j || m == np - 1) continue;
                if (v3_dot(rem, planes[m]) < -1e-7f) { rem = v3_zero(); *vel = v3_zero(); break; }
            }
            break;
        }
        if (v3_dot(rem, orig) <= 0.0f) break;   /* never slide back against the input */
    }
    return pos;
}

static void kcc_depenetrate(phys_kcc *k, const phys_voxel_src *src)
{
    phys_voxel_contact contacts[32];
    for (int it = 0; it < KCC_MAX_DEPEN_ITERS; ++it) {
        sc_vec3 a, b;
        phys_kcc_segment(&k->cfg, k->pos, &a, &b);
        phys_geom g;
        g.type = PHYS_SHAPE_CAPSULE;
        g.face_mask = PHYS_FACES_ALL;
        g.u.capsule.a = a;
        g.u.capsule.b = b;
        g.u.capsule.r = k->cfg.radius;
        int32_t n = phys_voxel_collide(src, &g, 0.0f, contacts, 32, NULL);
        float best = 1e-5f;
        sc_vec3 push = v3_zero();
        for (int32_t i = 0; i < n; ++i) {
            for (int32_t j = 0; j < contacts[i].m.count; ++j) {
                if (contacts[i].m.pts[j].depth > best) {
                    best = contacts[i].m.pts[j].depth;
                    push = contacts[i].m.normal;
                }
            }
        }
        if (best <= 1e-5f) return;
        k->pos = v3_madd(k->pos, push, best + 0.5f * k->cfg.skin);
        k->vel = clip_against(k->vel, push);
    }
}

/* Ground probe: sweep down by `probe`; walkable -> GROUNDED and snap (skin restored
 * vertically, so a tilted rim contact does not push the capsule sideways every tick). */
static void kcc_probe_ground(phys_kcc *k, const phys_voxel_src *src, float probe)
{
    const float cos_slope = k->cos_max_slope;
    k->grounded = false;
    sc_vec3 a, b;
    phys_kcc_segment(&k->cfg, k->pos, &a, &b);
    float dist = probe + k->cfg.skin;
    phys_sweep_hit hg = phys_voxel_sweep_capsule(src, a, b, k->cfg.radius, v3(0.0f, -dist, 0.0f));
    if (!hg.hit) { k->state = SC_CHAR_AIRBORNE; return; }
    k->ground_normal = hg.normal;
    k->ground_cell[0] = hg.cell.x;
    k->ground_cell[1] = hg.cell.y;
    k->ground_cell[2] = hg.cell.z;
    if (hg.normal.y >= cos_slope) {
        /* vertical gap to the surface along this column is skin / n.y for a tilted contact */
        float drop = hg.t * dist - k->cfg.skin / hg.normal.y;
        k->pos.y -= drop;                 /* drop < 0 lifts us back to the skin distance */
        k->grounded = true;
        if (k->vel.y < 0.0f) k->vel.y = 0.0f;
        k->state = SC_CHAR_GROUNDED;
    } else {
        k->state = SC_CHAR_SLIDING;
    }
}

void phys_kcc_probe_ground(phys_kcc *k, const phys_voxel_src *src)
{
    kcc_probe_ground(k, src, 2.0f * k->cfg.skin);
}

void phys_kcc_step(phys_kcc *k, const phys_voxel_src *src, sc_vec3 wish_vel, bool jump, float dt)
{
    SC_PROFILE_BEGIN("phys_kcc_step");
    const float cos_slope = k->cos_max_slope;
    bool jumped = false;

    /* 0. resolve blocks placed into us; detect ground before moving when airborne (spawn,
     *    teleport, block placed under us) so we never take an airborne slide off a ledge. */
    kcc_depenetrate(k, src);
    if (!k->grounded && k->vel.y <= 0.0f) kcc_probe_ground(k, src, 2.0f * k->cfg.skin);
    const bool was_grounded = k->grounded;

    /* 1. velocity */
    k->vel.x = wish_vel.x;
    k->vel.z = wish_vel.z;
    if (was_grounded) {
        if (jump) { k->vel.y = k->cfg.jump_speed; jumped = true; }
        else k->vel.y = 0.0f;
    } else {
        k->vel.y -= k->cfg.gravity * dt;
        if (k->vel.y < -k->cfg.terminal_speed) k->vel.y = -k->cfg.terminal_speed;
    }

    /* 2. move-and-slide */
    const sc_vec3 start = k->pos;
    const sc_vec3 disp = v3_scale(k->vel, dt);
    sc_vec3 vel_plain = k->vel;
    kcc_planes planes_plain, planes_step;
    sc_vec3 pos_plain = kcc_slide(k, src, start, disp, &vel_plain, was_grounded && !jumped, &planes_plain);
    const kcc_planes *planes_use = &planes_plain;
    sc_vec3 pos_use = pos_plain, vel_use = vel_plain;
    k->stepped = false;

    /* 3. step-up: up -> forward -> down, kept only if it lands on walkable ground further on.
     *    Forward is at least radius + 2 skin so the capsule clears the rim and lands on the
     *    step's top face instead of balancing on its edge (one-tick snap of <= ~0.3 m;
     *    the camera smooths it). A wall taller than step_height gains nothing -> refused. */
    float desired = horiz_len(disp);
    if (was_grounded && !jumped && k->cfg.step_height > 0.0f && desired > 1e-6f) {
        float prog_plain = horiz_len(v3_sub(pos_plain, start));
        if (prog_plain < desired * 0.99f - 1e-5f) {
            phys_sweep_hit hu, hd;
            sc_vec3 pos_up = kcc_sweep(k, src, start, v3(0.0f, k->cfg.step_height + k->cfg.skin, 0.0f), &hu);
            float raised = pos_up.y - start.y;
            if (raised > k->cfg.skin) {
                sc_vec3 vel_s = k->vel;
                vel_s.y = 0.0f;
                float fwd = phys_maxf(desired, k->cfg.radius + 2.0f * k->cfg.skin);
                sc_vec3 dir = v3_scale(v3(disp.x, 0.0f, disp.z), 1.0f / desired);
                sc_vec3 pos_s = kcc_slide(k, src, pos_up, v3_scale(dir, fwd), &vel_s, true, &planes_step);
                sc_vec3 pos_d = kcc_sweep(k, src, pos_s, v3(0.0f, -(raised + k->cfg.skin), 0.0f), &hd);
                bool land_ok = hd.hit && hd.normal.y >= cos_slope && pos_d.y > start.y + k->cfg.skin;
                float prog_s = horiz_len(v3_sub(pos_d, start));
                if (land_ok && prog_s > prog_plain + 1e-4f) {
                    pos_use = pos_d;
                    vel_use = vel_s;
                    planes_use = &planes_step;
                    k->stepped = true;
                }
            }
        }
    }
    k->pos = pos_use;
    k->vel = vel_use;
    k->hit_count = planes_use->count;
    for (int32_t i = 0; i < planes_use->count; ++i) k->hit_normals[i] = planes_use->n[i];

    /* 4. ground probe / snap (longer probe while walking keeps us glued going down steps) */
    if (k->vel.y <= 1e-4f) {
        float probe = (was_grounded && !jumped) ? phys_maxf(k->cfg.ground_snap, 2.0f * k->cfg.skin)
                                                : 2.0f * k->cfg.skin;
        kcc_probe_ground(k, src, probe);
    } else {
        k->grounded = false;
        k->state = SC_CHAR_AIRBORNE;
    }
    SC_PROFILE_END();
}
