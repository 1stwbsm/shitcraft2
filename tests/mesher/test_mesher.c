/*
 * test_mesher.c — Unit tests for the greedy voxel mesher (src/world/mesh/).
 *
 * Owner: voxel-mesher (tests/mesher/).
 * Thread-safety: single-threaded except t_threads, which runs one sc_mesh_ctx per pthread.
 *
 * The central oracle is an independent naive mesher (ref_build) written directly against the
 * block registry and world coordinates: one record per visible unit face with its per-corner
 * AO / sky / block light. ref_check_output() expands every greedy quad back into unit faces and
 * evaluates the attributes at each unit corner by *per-triangle* barycentric interpolation over
 * the emitted triangle split (what the GPU rasterises) and requires an exact match. This proves
 * same covered faces (no holes, no overlaps, no extra faces) and that merging kept AO/light exact.
 */
#include "mesh.h"
#include "shim.h"
#include "testworld.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks, g_fails;
#define CHECK(c, ...) do { ++g_checks; if (!(c)) { ++g_fails; \
    fprintf(stderr, "FAIL %s:%d: %s :: ", __FILE__, __LINE__, #c); \
    fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

static sc_mesh_tables *g_tables;
static sc_block_id g_blocks[SC_MESH_PAD_VOLUME];
static uint8_t g_light[SC_MESH_PAD_VOLUME];

/* ============================== naive reference mesher ============================== */

typedef struct ref_face {
    uint8_t  present, covered, stream;
    uint16_t tex;
    uint8_t  ao[2][2], sky[2][2], blk[2][2];   /* [cu][cv] */
} ref_face;

typedef struct ref_mesh {
    int x0, y0, z0, sx, sy, sz;
    ref_face *f;
    uint32_t count;
    int errors_printed;
} ref_mesh;

static const sc_block_def *rdef(sc_block_id id) {
    const sc_block_def *d = sc_block_get(id);
    return (d && d->layer != SC_LAYER_INVISIBLE) ? d : NULL;
}
static int r_layer(sc_block_id id) { const sc_block_def *d = rdef(id); return d ? (int)d->layer : 0; }
static int r_occ(sc_block_id id) {
    const sc_block_def *d = rdef(id);
    return d && d->layer == SC_LAYER_OPAQUE && (d->flags & SC_BF_OPAQUE);
}

static ref_face *ref_at(ref_mesh *r, int face, int x, int y, int z) {
    x -= r->x0; y -= r->y0; z -= r->z0;
    if (x < 0 || y < 0 || z < 0 || x >= r->sx || y >= r->sy || z >= r->sz) return NULL;
    return &r->f[(((size_t)face * (size_t)r->sy + (size_t)y) * (size_t)r->sz + (size_t)z) * (size_t)r->sx + (size_t)x];
}

static const int k_axis_dir[6][3] = { {1,0,0}, {-1,0,0}, {0,1,0}, {0,-1,0}, {0,0,1}, {0,0,-1} };

/* Builds the reference for world box [x0,x0+sx) x ... using light (or default 0xF0 if !use_light). */
static void ref_build(ref_mesh *r, const tw_world *w, int x0, int y0, int z0, int sx, int sy, int sz,
                      bool use_light, uint8_t default_light, uint32_t flags) {
    memset(r, 0, sizeof(*r));
    r->x0 = x0; r->y0 = y0; r->z0 = z0; r->sx = sx; r->sy = sy; r->sz = sz;
    r->f = calloc((size_t)6 * (size_t)sx * (size_t)sy * (size_t)sz, sizeof(ref_face));
    for (int face = 0; face < 6; ++face) {
        const int d = face >> 1, ua = (d + 1) % 3, va = (d + 2) % 3;
        for (int y = y0; y < y0 + sy; ++y)
            for (int z = z0; z < z0 + sz; ++z)
                for (int x = x0; x < x0 + sx; ++x) {
                    const sc_block_id id = tw_get(w, x, y, z);
                    const int L = r_layer(id);
                    if (!L) continue;
                    const int fr[3] = { x + k_axis_dir[face][0], y + k_axis_dir[face][1], z + k_axis_dir[face][2] };
                    const sc_block_id nid = tw_get(w, fr[0], fr[1], fr[2]);
                    bool vis;
                    if (r_occ(nid)) vis = false;
                    else if (L == SC_LAYER_OPAQUE || r_layer(nid) != L) vis = true;
                    else if (L == SC_LAYER_CUTOUT) vis = !((flags & SC_MESH_CULL_CUTOUT_SAME) && id == nid);
                    else vis = rdef(id)->texture_set != rdef(nid)->texture_set;
                    if (!vis) continue;
                    ref_face *rf = ref_at(r, face, x, y, z);
                    rf->present = 1;
                    rf->stream = (uint8_t)(L - 1);
                    rf->tex = rdef(id)->texture_set;
                    r->count++;
                    for (int cu = 0; cu < 2; ++cu)
                        for (int cv = 0; cv < 2; ++cv) {
                            int p1[3] = { fr[0], fr[1], fr[2] }, p2[3] = { fr[0], fr[1], fr[2] };
                            p1[ua] += cu ? 1 : -1;
                            p2[va] += cv ? 1 : -1;
                            int pc[3] = { p1[0], p1[1], p1[2] };
                            pc[va] += cv ? 1 : -1;
                            const int s1 = r_occ(tw_get(w, p1[0], p1[1], p1[2]));
                            const int s2 = r_occ(tw_get(w, p2[0], p2[1], p2[2]));
                            const int cc = r_occ(tw_get(w, pc[0], pc[1], pc[2]));
                            int ao = 3;
                            if (L <= SC_LAYER_CUTOUT) ao = (s1 && s2) ? 0 : 3 - (s1 + s2 + cc);
                            rf->ao[cu][cv] = (uint8_t)ao;
                            if (!use_light) {
                                rf->sky[cu][cv] = (uint8_t)(default_light >> 4);
                                rf->blk[cu][cv] = (uint8_t)(default_light & 15);
                                continue;
                            }
                            int sky = 0, blk = 0, n = 0;
                            const int *pts[4] = { fr, p1, p2, pc };
                            const int use[4] = { 1, !s1, !s2, !(s1 && s2) && !cc };
                            for (int k = 0; k < 4; ++k) {
                                if (!use[k]) continue;
                                const uint8_t l = tw_light(w, pts[k][0], pts[k][1], pts[k][2]);
                                sky += l >> 4; blk += l & 15; ++n;
                            }
                            rf->sky[cu][cv] = (uint8_t)((2 * sky + n) / (2 * n));
                            rf->blk[cu][cv] = (uint8_t)((2 * blk + n) / (2 * n));
                        }
                }
    }
}

static void ref_free(ref_mesh *r) { free(r->f); r->f = NULL; }

/* Barycentric interpolation of val over triangle (a,b,c) at q; returns false if q outside. */
static bool tri_interp(const float *pu, const float *pv, const float *val, int a, int b, int c,
                       float qu, float qv, float *out) {
    const float den = (pv[b] - pv[c]) * (pu[a] - pu[c]) + (pu[c] - pu[b]) * (pv[a] - pv[c]);
    const float l1 = ((pv[b] - pv[c]) * (qu - pu[c]) + (pu[c] - pu[b]) * (qv - pv[c])) / den;
    const float l2 = ((pv[c] - pv[a]) * (qu - pu[c]) + (pu[a] - pu[c]) * (qv - pv[c])) / den;
    const float l3 = 1.0f - l1 - l2;
    const float e = -1e-5f;
    if (l1 < e || l2 < e || l3 < e) return false;
    *out = l1 * val[a] + l2 * val[b] + l3 * val[c];
    return true;
}

static float quad_interp(const float *pu, const float *pv, const float *val, float qu, float qv) {
    float r;
    if (tri_interp(pu, pv, val, 0, 1, 2, qu, qv, &r)) return r;
    if (tri_interp(pu, pv, val, 2, 3, 0, qu, qv, &r)) return r;
    return -100.0f;
}

#define REF_ERR(r, ...) do { ++g_checks; ++g_fails; if ((r)->errors_printed++ < 12) { \
    fprintf(stderr, "  ref mismatch: "); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

/* Validates one section's output (section min corner bx,by,bz) against the reference. */
static void ref_check_output(ref_mesh *r, const sc_mesh_output *out, int bx, int by, int bz) {
    for (int s = 0; s < SC_MESH_STREAM_COUNT; ++s) {
        const sc_mesh_stream_out *so = &out->stream[s];
        if (so->face_first[0] != 0 || so->face_first[6] != so->quad_count)
            REF_ERR(r, "stream %d face_first bounds", s);
        for (uint32_t q = 0; q < so->quad_count; ++q) {
            sc_mesh_vertex_fields v[4];
            for (int j = 0; j < 4; ++j) v[j] = sc_mesh_vertex_unpack(so->verts[q * 4 + (uint32_t)j]);
            const int face = v[0].face, d = face >> 1, ua = (d + 1) % 3, va = (d + 2) % 3, neg = face & 1;
            if (q < so->face_first[face] || q >= so->face_first[face + 1]) REF_ERR(r, "quad %u outside face group", q);
            const int start = v[0].corner;
            bool okv = (start == 0 || start == 1);
            for (int j = 0; j < 4; ++j) {
                okv &= v[j].face == face && v[j].tex == v[0].tex && v[j].corner == ((start + j) & 3);
                okv &= v[j].x <= 32 && v[j].y <= 32 && v[j].z <= 32;
            }
            if (!okv) { REF_ERR(r, "quad %u malformed", q); continue; }
            /* AO anisotropy: the shared diagonal v0-v2 must be the brighter pair. */
            if (v[0].ao + v[2].ao < v[1].ao + v[3].ao) REF_ERR(r, "quad %u diagonal not flipped", q);
            float pu[4], pv[4], fao[4], fsky[4], fblk[4], pd[4];
            int umin = 99, umax = -1, vmin = 99, vmax = -1;
            for (int j = 0; j < 4; ++j) {
                const int p[3] = { v[j].x, v[j].y, v[j].z };
                pu[j] = (float)p[ua]; pv[j] = (float)p[va]; pd[j] = (float)p[d];
                fao[j] = v[j].ao; fsky[j] = v[j].sky; fblk[j] = v[j].block;
                if (p[ua] < umin) umin = p[ua];
                if (p[ua] > umax) umax = p[ua];
                if (p[va] < vmin) vmin = p[va];
                if (p[va] > vmax) vmax = p[va];
            }
            if (pd[1] != pd[0] || pd[2] != pd[0] || pd[3] != pd[0] || umax <= umin || vmax <= vmin) {
                REF_ERR(r, "quad %u not planar/degenerate", q); continue;
            }
            /* Winding: (p1-p0) x (p2-p0) along the outward normal (CCW from outside). */
            {
                const float e1u = pu[1] - pu[0], e1v = pv[1] - pv[0], e2u = pu[2] - pu[0], e2v = pv[2] - pv[0];
                const float cr = e1u * e2v - e1v * e2u;   /* component along u x v = +d */
                if ((neg ? -cr : cr) <= 0.0f) REF_ERR(r, "quad %u wrong winding", q);
            }
            const int plane = (int)pd[0];
            for (int i = umin; i < umax; ++i)
                for (int j = vmin; j < vmax; ++j) {
                    int c[3];
                    c[d] = neg ? plane : plane - 1; c[ua] = i; c[va] = j;
                    ref_face *rf = ref_at(r, face, bx + c[0], by + c[1], bz + c[2]);
                    if (!rf || !rf->present) { REF_ERR(r, "extra face f%d (%d,%d,%d)", face, bx + c[0], by + c[1], bz + c[2]); continue; }
                    if (rf->covered) { REF_ERR(r, "overlap f%d (%d,%d,%d)", face, bx + c[0], by + c[1], bz + c[2]); continue; }
                    rf->covered = 1;
                    if (rf->stream != s || rf->tex != v[0].tex) {
                        REF_ERR(r, "stream/tex f%d (%d,%d,%d): %d/%d vs %d/%d", face, bx + c[0], by + c[1], bz + c[2],
                                s, v[0].tex, rf->stream, rf->tex);
                        continue;
                    }
                    for (int cu = 0; cu < 2; ++cu)
                        for (int cv = 0; cv < 2; ++cv) {
                            const float qu = (float)(i + cu), qv = (float)(j + cv);
                            const float a = quad_interp(pu, pv, fao, qu, qv);
                            const float sk = quad_interp(pu, pv, fsky, qu, qv);
                            const float bl = quad_interp(pu, pv, fblk, qu, qv);
                            if (fabsf(a - rf->ao[cu][cv]) > 1e-3f || fabsf(sk - rf->sky[cu][cv]) > 1e-3f ||
                                fabsf(bl - rf->blk[cu][cv]) > 1e-3f)
                                REF_ERR(r, "attr f%d (%d,%d,%d) c(%d,%d): ao %.2f/%d sky %.2f/%d blk %.2f/%d", face,
                                        bx + c[0], by + c[1], bz + c[2], cu, cv, (double)a, rf->ao[cu][cv],
                                        (double)sk, rf->sky[cu][cv], (double)bl, rf->blk[cu][cv]);
                        }
                }
        }
    }
}

/* Every reference face inside the box must have been covered. Returns #missing. */
static uint32_t ref_check_complete(ref_mesh *r) {
    uint32_t missing = 0;
    const size_t n = (size_t)6 * (size_t)r->sx * (size_t)r->sy * (size_t)r->sz;
    for (size_t i = 0; i < n; ++i)
        if (r->f[i].present && !r->f[i].covered) {
            if (missing < 8) fprintf(stderr, "  missing face index %zu\n", i);
            ++missing;
        }
    ++g_checks;
    if (missing) ++g_fails;
    return missing;
}

/* ================================== helpers ========================================= */

static sc_mesh_ctx *g_ctx;

static const sc_mesh_output *mesh_world(const tw_world *w, int bx, int by, int bz, bool light,
                                        uint32_t flags) {
    static sc_mesh_output out;
    tw_extract(w, bx, by, bz, g_blocks, light ? g_light : NULL);
    sc_mesh_input in = { g_blocks, light ? g_light : NULL, 0xF0, flags };
    bool ok = sc_mesh_section(g_ctx, &in, &out);
    CHECK(ok, "sc_mesh_section failed");
    return &out;
}

/* Full single-section verification against the naive mesher. Returns reference face count. */
static uint32_t verify_section(const tw_world *w, int bx, int by, int bz, bool light, uint32_t flags,
                               const sc_mesh_output **out_p) {
    const sc_mesh_output *out = mesh_world(w, bx, by, bz, light, flags);
    ref_mesh r;
    ref_build(&r, w, bx, by, bz, 32, 32, 32, light, 0xF0, flags);
    ref_check_output(&r, out, bx, by, bz);
    uint32_t missing = ref_check_complete(&r);
    CHECK(missing == 0, "%u faces missing", missing);
    CHECK(out->stats.visible_faces == r.count, "visible %u vs ref %u", out->stats.visible_faces, r.count);
    uint32_t n = r.count;
    ref_free(&r);
    if (out_p) *out_p = out;
    return n;
}

static uint32_t total_quads(const sc_mesh_output *o) {
    uint32_t n = 0;
    for (int s = 0; s < SC_MESH_STREAM_COUNT; ++s) n += o->stream[s].quad_count;
    return n;
}

/* Finds the quad of `face` in `stream` covering section-local cell c; returns quad index or -1. */
static int find_quad(const sc_mesh_output *o, int stream, int face, int cx, int cy, int cz) {
    const sc_mesh_stream_out *so = &o->stream[stream];
    const int d = face >> 1, ua = (d + 1) % 3, va = (d + 2) % 3, neg = face & 1;
    const int c[3] = { cx, cy, cz };
    for (uint32_t q = so->face_first[face]; q < so->face_first[face + 1]; ++q) {
        int umin = 99, umax = -1, vmin = 99, vmax = -1, plane = 0;
        for (int j = 0; j < 4; ++j) {
            sc_mesh_vertex_fields v = sc_mesh_vertex_unpack(so->verts[q * 4 + (uint32_t)j]);
            const int p[3] = { v.x, v.y, v.z };
            umin = p[ua] < umin ? p[ua] : umin; umax = p[ua] > umax ? p[ua] : umax;
            vmin = p[va] < vmin ? p[va] : vmin; vmax = p[va] > vmax ? p[va] : vmax;
            plane = p[d];
        }
        const int cd = neg ? plane : plane - 1;
        if (cd == c[d] && c[ua] >= umin && c[ua] < umax && c[va] >= vmin && c[va] < vmax) return (int)q;
    }
    return -1;
}

/* AO of the unit corner (cu,cv) of cell c's face, read back from the emitted quad. */
static int quad_corner_ao(const sc_mesh_output *o, int stream, int face, int cx, int cy, int cz, int cu, int cv) {
    const int q = find_quad(o, stream, face, cx, cy, cz);
    if (q < 0) return -1;
    const int d = face >> 1, ua = (d + 1) % 3, va = (d + 2) % 3;
    const int c[3] = { cx, cy, cz };
    float pu[4], pv[4], val[4];
    for (int j = 0; j < 4; ++j) {
        sc_mesh_vertex_fields v = sc_mesh_vertex_unpack(o->stream[stream].verts[(uint32_t)q * 4 + (uint32_t)j]);
        const int p[3] = { v.x, v.y, v.z };
        pu[j] = (float)p[ua]; pv[j] = (float)p[va]; val[j] = v.ao;
    }
    return (int)lrintf(quad_interp(pu, pv, val, (float)(c[ua] + cu), (float)(c[va] + cv)));
}

/* ==================================== tests ========================================= */

static void t_pack_roundtrip(void) {
    uint64_t n = 0, bad = 0;
    /* every position x every face/corner/ao, light/tex varied */
    for (int x = 0; x <= 32; ++x)
        for (int y = 0; y <= 32; ++y)
            for (int z = 0; z <= 32; ++z)
                for (int f = 0; f < 6; ++f)
                    for (int c = 0; c < 4; ++c)
                        for (int a = 0; a < 4; ++a) {
                            const uint32_t h = tw_hash3(7u, x * 33 + y, z * 6 + f, c * 4 + a);
                            sc_mesh_vertex_fields in = { (uint8_t)x, (uint8_t)y, (uint8_t)z, (uint8_t)f,
                                                         (uint8_t)c, (uint8_t)a, (uint8_t)(h & 15u),
                                                         (uint8_t)((h >> 4) & 15u), (uint16_t)(h >> 16) };
                            sc_mesh_vertex_fields o = sc_mesh_vertex_unpack(sc_mesh_vertex_pack(&in));
                            bad += memcmp(&in, &o, sizeof(in)) != 0;
                            ++n;
                        }
    /* every sky x block x texture layer, other fields varied */
    for (uint32_t sky = 0; sky < 16; ++sky)
        for (uint32_t blk = 0; blk < 16; ++blk)
            for (uint32_t tex = 0; tex < 65536; ++tex) {
                const uint32_t h = tw_hash3(9u, (int)sky, (int)blk, (int)tex);
                sc_mesh_vertex_fields in = { (uint8_t)(h % 33u), (uint8_t)((h >> 6) % 33u), (uint8_t)((h >> 12) % 33u),
                                             (uint8_t)((h >> 18) % 6u), (uint8_t)((h >> 21) & 3u), (uint8_t)((h >> 23) & 3u),
                                             (uint8_t)sky, (uint8_t)blk, (uint16_t)tex };
                sc_mesh_vertex v = sc_mesh_vertex_pack(&in);
                sc_mesh_vertex_fields o = sc_mesh_vertex_unpack(v);
                bad += memcmp(&in, &o, sizeof(in)) != 0;
                bad += (v.lo >> 29) != 0 || (v.hi >> 20) != 0;   /* reserved bits stay zero */
                ++n;
            }
    CHECK(bad == 0, "%llu of %llu round-trips failed", (unsigned long long)bad, (unsigned long long)n);
    printf("  pack/unpack: %llu combinations round-tripped\n", (unsigned long long)n);
}

static void t_single_block(void) {
    tw_world *w = tw_create(32, 32, 32);
    tw_set(w, 10, 10, 10, B_STONE);
    const sc_mesh_output *o;
    verify_section(w, 0, 0, 0, false, 0, &o);
    CHECK(o->stream[SC_MESH_STREAM_OPAQUE].quad_count == 6, "quads %u", o->stream[0].quad_count);
    CHECK(total_quads(o) == 6, "total %u", total_quads(o));
    uint32_t verts = o->stream[0].quad_count * 4;
    CHECK(verts == 24, "verts %u", verts);
    for (int f = 0; f < 6; ++f)
        CHECK(o->stream[0].face_first[f + 1] - o->stream[0].face_first[f] == 1, "face %d count", f);
    for (uint32_t i = 0; i < verts; ++i) {
        sc_mesh_vertex_fields v = sc_mesh_vertex_unpack(o->stream[0].verts[i]);
        CHECK(v.ao == 3 && v.tex == 1 && v.sky == 15 && v.block == 0, "vertex %u attrs", i);
        CHECK(v.x >= 10 && v.x <= 11 && v.y >= 10 && v.y <= 11 && v.z >= 10 && v.z <= 11, "vertex %u pos", i);
        if (v.face == SC_FACE_POS_Y) CHECK(v.y == 11, "+Y plane");
        if (v.face == SC_FACE_NEG_X) CHECK(v.x == 10, "-X plane");
    }
    printf("  single block: %u quads, %u vertices\n", total_quads(o), verts);
    tw_destroy(w);
}

static void t_solid(void) {
    tw_world *w = tw_create(32, 32, 32);
    tw_fill(w, B_STONE);
    const sc_mesh_output *o;
    uint32_t faces = verify_section(w, 0, 0, 0, false, 0, &o);
    CHECK(total_quads(o) == 6 && faces == 6 * 32 * 32, "solid/air border: %u quads, %u faces", total_quads(o), faces);
    printf("  solid 32^3, air border: %u quads (%u unit faces merged)\n", total_quads(o), faces);
    w->outside = B_STONE;
    faces = verify_section(w, 0, 0, 0, false, 0, &o);
    CHECK(total_quads(o) == 0 && faces == 0, "enclosed: %u quads", total_quads(o));
    printf("  solid 32^3, enclosed: %u quads\n", total_quads(o));
    /* enclosed by glass: stone faces still visible (glass does not occlude) */
    w->outside = B_GLASS;
    verify_section(w, 0, 0, 0, false, 0, &o);
    CHECK(total_quads(o) == 6, "glass-enclosed: %u quads", total_quads(o));
    tw_destroy(w);
}

static void t_checkerboard(void) {
    tw_world *w = tw_create(32, 32, 32);
    for (int y = 0; y < 32; ++y)
        for (int z = 0; z < 32; ++z)
            for (int x = 0; x < 32; ++x)
                if ((x + y + z) & 1) tw_set(w, x, y, z, B_STONE);
    const sc_mesh_output *o;
    verify_section(w, 0, 0, 0, false, 0, &o);
    CHECK(total_quads(o) == 16384 * 6, "checkerboard quads %u", total_quads(o));
    printf("  checkerboard: %u quads, %u vertices\n", total_quads(o), total_quads(o) * 4);
    verify_section(w, 0, 0, 0, true, 0, NULL);
    tw_destroy(w);
}

static void t_ao_cases(void) {
    tw_world *w = tw_create(32, 32, 32);
    for (int z = 0; z < 32; ++z)
        for (int x = 0; x < 32; ++x) tw_set(w, x, 0, z, B_STONE);
    /* top face of the floor: axis Y, u = Z, v = X; corners (cu,cv) = (dz, dx) */
    tw_set(w, 10, 1, 10, B_STONE);                                   /* one side / one corner  */
    tw_set(w, 20, 1, 21, B_STONE); tw_set(w, 21, 1, 20, B_STONE);    /* two sides              */
    tw_set(w, 5, 1, 6, B_STONE);   tw_set(w, 5, 1, 5, B_STONE);      /* side + corner          */
    tw_set(w, 25, 1, 26, B_STONE); tw_set(w, 26, 1, 25, B_STONE); tw_set(w, 25, 1, 25, B_STONE); /* all 3 */
    tw_set(w, 15, 1, 5, B_STONE);                                    /* corner at index 1      */
    const sc_mesh_output *o;
    verify_section(w, 0, 0, 0, false, 0, &o);
    const int F = SC_FACE_POS_Y, S = SC_MESH_STREAM_OPAQUE;
    /* cell (11,0,10): pillar at -X side => both x=11 vertices (cv=0) ao 2 */
    CHECK(quad_corner_ao(o, S, F, 11, 0, 10, 0, 0) == 2, "one side (0,0)");
    CHECK(quad_corner_ao(o, S, F, 11, 0, 10, 1, 0) == 2, "one side (1,0)");
    CHECK(quad_corner_ao(o, S, F, 11, 0, 10, 0, 1) == 3, "one side (0,1)");
    CHECK(quad_corner_ao(o, S, F, 11, 0, 10, 1, 1) == 3, "one side (1,1)");
    /* cell (11,0,11): pillar only diagonal => corner (0,0) ao 2 */
    CHECK(quad_corner_ao(o, S, F, 11, 0, 11, 0, 0) == 2, "corner only");
    CHECK(quad_corner_ao(o, S, F, 11, 0, 11, 1, 1) == 3, "corner only far");
    /* two sides => 0 regardless of corner */
    CHECK(quad_corner_ao(o, S, F, 21, 0, 21, 0, 0) == 0, "two sides");
    /* side + corner => 1 */
    CHECK(quad_corner_ao(o, S, F, 6, 0, 6, 0, 0) == 1, "side+corner = %d", quad_corner_ao(o, S, F, 6, 0, 6, 0, 0));
    /* all three => 0 */
    CHECK(quad_corner_ao(o, S, F, 26, 0, 26, 0, 0) == 0, "all three");
    /* open floor far from everything => 3 */
    CHECK(quad_corner_ao(o, S, F, 28, 0, 2, 0, 0) == 3, "open");
    /* pillar side faces touching the floor: -X face of (10,1,10): bottom edge vertices see the
     * floor as side AND corner => ao 1; top edge free => 3. -X face: axis X, u = Y, v = Z. */
    CHECK(quad_corner_ao(o, S, SC_FACE_NEG_X, 10, 1, 10, 0, 0) == 1, "wall/floor crease");
    CHECK(quad_corner_ao(o, S, SC_FACE_NEG_X, 10, 1, 10, 0, 1) == 1, "wall/floor crease 2");
    CHECK(quad_corner_ao(o, S, SC_FACE_NEG_X, 10, 1, 10, 1, 0) == 3, "wall top");
    CHECK(quad_corner_ao(o, S, SC_FACE_NEG_X, 10, 1, 10, 1, 1) == 3, "wall top 2");

    /* Diagonal flip: dark corner at index 0 (+face corner 0 = (0,0)) => rotated start 1. */
    int q = find_quad(o, S, F, 11, 0, 11);
    CHECK(q >= 0, "flip quad found");
    if (q >= 0) {
        sc_mesh_vertex_fields v0 = sc_mesh_vertex_unpack(o->stream[S].verts[(uint32_t)q * 4]);
        CHECK(v0.corner == 1, "dark corner 0 => flipped (v0.corner=%d)", v0.corner);
    }
    /* dark corner at index 1 ((cu,cv)=(1,0): z+1, x) for cell (16,0,4) by pillar (15,1,5) => no flip */
    CHECK(quad_corner_ao(o, S, F, 16, 0, 4, 1, 0) == 2, "corner idx1 dark");
    q = find_quad(o, S, F, 16, 0, 4);
    CHECK(q >= 0, "noflip quad found");
    if (q >= 0) {
        sc_mesh_vertex_fields v0 = sc_mesh_vertex_unpack(o->stream[S].verts[(uint32_t)q * 4]);
        CHECK(v0.corner == 0, "dark corner 1 => not flipped (v0.corner=%d)", v0.corner);
    }
    printf("  AO cases: %u opaque quads on the test floor\n", o->stream[S].quad_count);
    tw_destroy(w);
}

static void t_layers(void) {
    const sc_mesh_output *o;
    /* water + lower-level water (same cull group): shared face culled */
    tw_world *w = tw_create(32, 32, 32);
    tw_set(w, 5, 5, 5, B_WATER); tw_set(w, 6, 5, 5, B_WATER_LOW);
    uint32_t faces = verify_section(w, 0, 0, 0, false, 0, &o);
    CHECK(faces == 10 && o->stream[SC_MESH_STREAM_FLUID].quad_count == 6 && total_quads(o) == 6,
          "water-water: faces %u quads %u", faces, o->stream[SC_MESH_STREAM_FLUID].quad_count);
    printf("  water|water: %u faces -> %u fluid quads\n", faces, o->stream[SC_MESH_STREAM_FLUID].quad_count);
    /* glass + glass: culled */
    tw_fill(w, B_AIR);
    tw_set(w, 5, 5, 5, B_GLASS); tw_set(w, 5, 6, 5, B_GLASS);
    faces = verify_section(w, 0, 0, 0, false, 0, &o);
    CHECK(faces == 10 && o->stream[SC_MESH_STREAM_TRANSLUCENT].quad_count == 6, "glass-glass %u", faces);
    /* water next to lava (different fluid) and next to glass: both sides emit */
    tw_fill(w, B_AIR);
    tw_set(w, 5, 5, 5, B_WATER); tw_set(w, 6, 5, 5, B_LAVA); tw_set(w, 4, 5, 5, B_GLASS);
    faces = verify_section(w, 0, 0, 0, false, 0, &o);
    CHECK(faces == 18, "water/lava/glass faces %u", faces);
    CHECK(o->stream[SC_MESH_STREAM_FLUID].quad_count == 12 && o->stream[SC_MESH_STREAM_TRANSLUCENT].quad_count == 6,
          "fluid %u translucent %u", o->stream[SC_MESH_STREAM_FLUID].quad_count, o->stream[SC_MESH_STREAM_TRANSLUCENT].quad_count);
    /* water next to stone: water face culled, stone face kept */
    tw_fill(w, B_AIR);
    tw_set(w, 5, 5, 5, B_WATER); tw_set(w, 6, 5, 5, B_STONE);
    verify_section(w, 0, 0, 0, false, 0, &o);
    CHECK(o->stream[SC_MESH_STREAM_FLUID].quad_count == 5 && o->stream[SC_MESH_STREAM_OPAQUE].quad_count == 6,
          "water|stone fluid %u opaque %u", o->stream[SC_MESH_STREAM_FLUID].quad_count, o->stream[0].quad_count);
    /* leaves pair: interior faces kept by default, culled with SC_MESH_CULL_CUTOUT_SAME */
    tw_fill(w, B_AIR);
    tw_set(w, 5, 5, 5, B_LEAVES); tw_set(w, 6, 5, 5, B_LEAVES);
    faces = verify_section(w, 0, 0, 0, false, 0, &o);
    CHECK(faces == 12 && o->stream[SC_MESH_STREAM_CUTOUT].quad_count == 8, "leaves %u/%u", faces, o->stream[1].quad_count);
    faces = verify_section(w, 0, 0, 0, false, SC_MESH_CULL_CUTOUT_SAME, &o);
    CHECK(faces == 10 && o->stream[SC_MESH_STREAM_CUTOUT].quad_count == 6, "leaves culled %u/%u", faces, o->stream[1].quad_count);
    /* leaves next to stone: stone face kept, leaf face culled */
    tw_set(w, 7, 5, 5, B_STONE);
    verify_section(w, 0, 0, 0, false, 0, &o);
    CHECK(o->stream[SC_MESH_STREAM_OPAQUE].quad_count == 6, "stone beside leaves");
    /* invisible barrier: no geometry, does not cull */
    tw_fill(w, B_AIR);
    tw_set(w, 5, 5, 5, B_BARRIER); tw_set(w, 6, 5, 5, B_STONE);
    verify_section(w, 0, 0, 0, false, 0, &o);
    CHECK(total_quads(o) == 6, "barrier %u", total_quads(o));
    /* unknown block id (beyond registry) meshes as air */
    tw_set(w, 5, 5, 5, (sc_block_id)999);
    verify_section(w, 0, 0, 0, false, 0, &o);
    CHECK(total_quads(o) == 6, "unknown id %u", total_quads(o));
    tw_destroy(w);
}

static void t_terrain_vs_naive(void) {
    tw_world *w = tw_create(96, 96, 96);
    tw_gen_terrain(w, 1234u, 50, 22, 46);
    tw_compute_light(w, 6);
    uint32_t faces = 0, quads = 0, sections = 0;
    for (int by = 0; by < 96; by += 32)
        for (int bz = 0; bz < 96; bz += 32)
            for (int bx = 0; bx < 96; bx += 32) {
                const sc_mesh_output *o;
                faces += verify_section(w, bx, by, bz, true, 0, &o);
                quads += total_quads(o);
                verify_section(w, bx, by, bz, false, 0, NULL);
                verify_section(w, bx, by, bz, true, SC_MESH_NO_GREEDY | SC_MESH_CULL_CUTOUT_SAME, NULL);
                ++sections;
            }
    printf("  terrain: %u sections, %u unit faces -> %u quads (%.2fx merge) exact vs naive\n",
           sections, faces, quads, quads ? (double)faces / quads : 0.0);
    tw_destroy(w);
}

static void t_random_vs_naive(void) {
    tw_world *w = tw_create(32, 32, 32);
    const sc_block_id pool[] = { B_STONE, B_DIRT, B_GRASS, B_LEAVES, B_GLASS, B_WATER, B_WATER_LOW, B_LAVA,
                                 B_SAND, B_BARRIER, B_LOG, B_PANEL, B_LEAVES2, B_GLASS2,
                                 SC_BLOCK_INVALID, 999 };
    for (uint32_t seed = 1; seed <= 6; ++seed) {
        const uint32_t density = 20u + seed * 12u;   /* % filled */
        w->outside = (seed & 1) ? B_AIR : B_STONE;
        for (int y = 0; y < 32; ++y)
            for (int z = 0; z < 32; ++z)
                for (int x = 0; x < 32; ++x) {
                    const uint32_t h = tw_hash3(seed, x, y, z);
                    const sc_block_id id = (h % 100u < density) ? pool[(h >> 8) % SC_ARRAY_COUNT(pool)] : B_AIR;
                    tw_set(w, x, y, z, (seed >= 5 && id != B_AIR) ? B_STONE : id);
                    w->l[(size_t)x + 32u * ((size_t)z + 32u * (size_t)y)] = (uint8_t)(h >> 20);
                }
        verify_section(w, 0, 0, 0, true, 0, NULL);
        verify_section(w, 0, 0, 0, false, 0, NULL);
    }
    printf("  random fills (6 seeds, all layers, random light): exact vs naive\n");
    tw_destroy(w);
}

static void t_seams(void) {
    /* 2x2x2 sections meshed independently; union must equal the naive mesh of the whole box. */
    tw_world *w = tw_create(64, 64, 64);
    tw_gen_terrain(w, 99u, 32, 24, 30);
    for (int i = 0; i < 64; ++i) {   /* blocks straddling the section planes */
        tw_set(w, 31, i, 31, B_GLASS); tw_set(w, 32, i, 32, B_LEAVES);
        tw_set(w, i, 31, 32, B_STONE); tw_set(w, 32, 33, i, B_WATER);
    }
    tw_compute_light(w, 4);
    ref_mesh r;
    ref_build(&r, w, 0, 0, 0, 64, 64, 64, true, 0xF0, 0);
    uint32_t quads = 0;
    for (int by = 0; by < 64; by += 32)
        for (int bz = 0; bz < 64; bz += 32)
            for (int bx = 0; bx < 64; bx += 32) {
                const sc_mesh_output *o = mesh_world(w, bx, by, bz, true, 0);
                ref_check_output(&r, o, bx, by, bz);
                quads += total_quads(o);
            }
    uint32_t missing = ref_check_complete(&r);
    CHECK(missing == 0, "seams: %u missing", missing);
    CHECK(r.errors_printed == 0, "seams: %d mismatches", r.errors_printed);
    printf("  seams: 8 sections, %u faces / %u quads, union == naive whole-box mesh\n", r.count, quads);
    ref_free(&r);
    tw_destroy(w);
}

static void t_face_texture(void) {
    sc_mesh_tables *t = sc_mesh_tables_create();
    CHECK(sc_mesh_tables_set_face_texture(t, B_GRASS, SC_FACE_POS_Y, 33), "set tex");
    CHECK(!sc_mesh_tables_set_face_texture(t, 999, SC_FACE_POS_Y, 33), "reject bad id");
    sc_mesh_ctx *ctx = sc_mesh_ctx_create(t);
    tw_world *w = tw_create(32, 32, 32);
    tw_set(w, 3, 3, 3, B_GRASS);
    tw_extract(w, 0, 0, 0, g_blocks, NULL);
    sc_mesh_input in = { g_blocks, NULL, 0xF0, 0 };
    sc_mesh_output o;
    CHECK(sc_mesh_section(ctx, &in, &o), "mesh");
    for (uint32_t i = 0; i < o.stream[0].quad_count * 4; ++i) {
        sc_mesh_vertex_fields v = sc_mesh_vertex_unpack(o.stream[0].verts[i]);
        CHECK(v.tex == (v.face == SC_FACE_POS_Y ? 33 : 3), "face %d tex %d", v.face, v.tex);
    }
    tw_destroy(w);
    sc_mesh_ctx_destroy(ctx);
    sc_mesh_tables_destroy(t);
}

static sc_block_id snap_get(const void *user, int32_t x, int32_t y, int32_t z) {
    return tw_get((const tw_world *)user, x, y, z);
}

static uint8_t snap_light(const void *user, int32_t x, int32_t y, int32_t z) {
    return tw_light((const tw_world *)user, x, y, z);
}

static void t_gather(void) {
    tw_world *w = tw_create(96, 96, 96);
    tw_gen_terrain(w, 5u, 50, 20, 45);
    tw_compute_light(w, 2);
    sc_world_snapshot snap = { snap_get, snap_light, w };
    static sc_block_id a[SC_MESH_PAD_VOLUME];
    static uint8_t al[SC_MESH_PAD_VOLUME];
    const sc_ivec3 secs[3] = { { 1, 1, 1 }, { 0, 0, 0 }, { 2, 2, 2 } };   /* inner + borders */
    for (int i = 0; i < 3; ++i) {
        sc_mesh_gather_snapshot(&snap, secs[i], a, al);
        tw_extract(w, secs[i].x * 32, secs[i].y * 32, secs[i].z * 32, g_blocks, g_light);
        CHECK(memcmp(a, g_blocks, sizeof(a)) == 0, "gather ids == extract (sec %d)", i);
        CHECK(memcmp(al, g_light, sizeof(al)) == 0, "gather light == extract (sec %d)", i);
    }
    sc_mesh_gather_snapshot(&snap, secs[0], a, NULL);   /* light optional */
    tw_destroy(w);
}

/* Worst cases per stream: every stream must stay <= SC_MESH_MAX_QUADS, and the all-faces
 * cases must hit the bound exactly (proves the bound is tight). */
static void t_max_quads(void) {
    struct { const char *name; sc_block_id a, b; uint32_t expect_stream; uint32_t expect; } cases[] = {
        { "cutout 2-texture checkerboard", B_LEAVES, B_LEAVES2, SC_MESH_STREAM_CUTOUT, SC_MESH_MAX_QUADS },
        { "glass 2-group checkerboard", B_GLASS, B_GLASS2, SC_MESH_STREAM_TRANSLUCENT, SC_MESH_MAX_QUADS },
        { "panel/stone checkerboard", B_PANEL, B_STONE, SC_MESH_STREAM_OPAQUE, 101376u },
        { "stone/air checkerboard", B_STONE, B_AIR, SC_MESH_STREAM_OPAQUE, 98304u },
    };
    tw_world *w = tw_create(32, 32, 32);
    for (size_t c = 0; c < SC_ARRAY_COUNT(cases); ++c) {
        for (int y = 0; y < 32; ++y)
            for (int z = 0; z < 32; ++z)
                for (int x = 0; x < 32; ++x) tw_set(w, x, y, z, ((x + y + z) & 1) ? cases[c].a : cases[c].b);
        for (int lit = 0; lit < 2; ++lit) {
            const sc_mesh_output *o;
            verify_section(w, 0, 0, 0, lit != 0, 0, &o);
            for (int s = 0; s < SC_MESH_STREAM_COUNT; ++s)
                CHECK(o->stream[s].quad_count <= SC_MESH_MAX_QUADS, "%s stream %d: %u", cases[c].name, s,
                      o->stream[s].quad_count);
            CHECK(o->stream[cases[c].expect_stream].quad_count == cases[c].expect, "%s: %u quads, expected %u",
                  cases[c].name, o->stream[cases[c].expect_stream].quad_count, cases[c].expect);
            if (!lit) printf("  %-30s stream %u: %u quads (max %d)\n", cases[c].name, cases[c].expect_stream,
                             o->stream[cases[c].expect_stream].quad_count, SC_MESH_MAX_QUADS);
        }
    }
    tw_destroy(w);
}

/* Shrink policy with hysteresis (mesh.h): a pathological section grows the cutout stream to
 * SC_MESH_MAX_QUADS. A medium section (6 alternating-leaf layers, 36 864 quads, < cap/4) is
 * then meshed SC_MESH_SHRINK_AFTER_CALLS times through the naive-checked verify_section: the
 * capacity must stay put until the last call, which shrinks (realloc keeps the live output)
 * and must still verify exactly. trim releases immediately. */
static void t_shrink(void) {
    tw_world *w = tw_create(32, 32, 32);
    sc_mesh_ctx_trim(g_ctx);
    const size_t base = sc_mesh_ctx_bytes(g_ctx);
    for (int y = 0; y < 32; ++y)
        for (int z = 0; z < 32; ++z)
            for (int x = 0; x < 32; ++x) tw_set(w, x, y, z, ((x + y + z) & 1) ? B_LEAVES : B_LEAVES2);
    const sc_mesh_output *o = mesh_world(w, 0, 0, 0, false, 0);
    const size_t grown = sc_mesh_ctx_bytes(g_ctx);
    CHECK(o->stream[SC_MESH_STREAM_CUTOUT].quad_count == SC_MESH_MAX_QUADS, "worst quads");
    CHECK(grown <= base + (size_t)SC_MESH_MAX_QUADS * 32u, "growth clamped to MAX_QUADS (%zu)", grown - base);

    for (int y = 0; y < 32; ++y)
        for (int z = 0; z < 32; ++z)
            for (int x = 0; x < 32; ++x)
                tw_set(w, x, y, z, y < 6 ? (((x + y + z) & 1) ? B_LEAVES : B_LEAVES2) : B_AIR);
    size_t before_last = 0;
    for (int i = 0; i < SC_MESH_SHRINK_AFTER_CALLS; ++i) {
        if (i == SC_MESH_SHRINK_AFTER_CALLS - 1) before_last = sc_mesh_ctx_bytes(g_ctx);
        verify_section(w, 0, 0, 0, i & 1, 0, &o);   /* alternate lit/unlit; always exact */
        CHECK(o->stream[SC_MESH_STREAM_CUTOUT].quad_count == 6u * 6u * 1024u, "medium quads %u",
              o->stream[SC_MESH_STREAM_CUTOUT].quad_count);
    }
    const size_t after = sc_mesh_ctx_bytes(g_ctx);
    CHECK(before_last == grown, "hysteresis: no shrink before call %d (%zu vs %zu)", SC_MESH_SHRINK_AFTER_CALLS,
          before_last, grown);
    /* shrunk to the smallest 4096*2^k >= 36 864 = 65 536 quads */
    CHECK(after == base + (size_t)(65536 - SC_MESH_INITIAL_QUADS) * 32u, "shrunk to 65536 quads (%zu KiB)",
          after / 1024);

    /* a well-used call resets the hysteresis counter */
    for (int y = 0; y < 32; ++y)
        for (int z = 0; z < 32; ++z)
            for (int x = 0; x < 32; ++x) tw_set(w, x, y, z, ((x + y + z) & 1) ? B_GLASS : B_GLASS2);
    mesh_world(w, 0, 0, 0, false, 0);
    sc_mesh_ctx_trim(g_ctx);
    CHECK(sc_mesh_ctx_bytes(g_ctx) == base, "trim back to base");
    printf("  shrink: base %zu KiB -> worst %zu KiB -> after %d medium calls %zu KiB (verified) -> trim %zu KiB\n",
           base / 1024, grown / 1024, SC_MESH_SHRINK_AFTER_CALLS, after / 1024, sc_mesh_ctx_bytes(g_ctx) / 1024);
    tw_destroy(w);
}

/* OOM while growing (injected via the shim): sc_mesh_section returns false, every stream is
 * empty with face_first[6] == 0, nothing leaks (global check in main), the ctx stays usable. */
static void t_oom(void) {
    sc_mesh_ctx *ctx = sc_mesh_ctx_create(g_tables);
    tw_world *w = tw_create(32, 32, 32);
    for (int y = 0; y < 32; ++y)
        for (int z = 0; z < 32; ++z)
            for (int x = 0; x < 32; ++x) tw_set(w, x, y, z, ((x + y + z) & 1) ? B_GLASS : B_GLASS2);
    tw_extract(w, 0, 0, 0, g_blocks, NULL);
    sc_mesh_input in = { g_blocks, NULL, 0xF0, 0 };
    sc_mesh_output o;
    const long live_before = shim_live_allocs();
    shim_fail_realloc_above((size_t)1 << 20);   /* growth to 32 768 quads ok, then fail */
    bool ok = sc_mesh_section(ctx, &in, &o);
    shim_fail_realloc_above(0);
    CHECK(!ok, "oom must return false");
    CHECK(o.stats.quads == 0 && o.stats.visible_faces == 0, "oom stats empty");
    for (int s = 0; s < SC_MESH_STREAM_COUNT; ++s)
        CHECK(o.stream[s].quad_count == 0 && o.stream[s].face_first[SC_FACE_COUNT] == 0, "oom stream %d", s);
    CHECK(shim_live_allocs() == live_before, "oom leaked/lost blocks: %ld vs %ld", shim_live_allocs(), live_before);
    ok = sc_mesh_section(ctx, &in, &o);
    CHECK(ok && o.stream[SC_MESH_STREAM_TRANSLUCENT].quad_count == SC_MESH_MAX_QUADS, "ctx usable after oom: %u",
          o.stream[SC_MESH_STREAM_TRANSLUCENT].quad_count);
    printf("  oom: failed cleanly (empty output, no leak), next call %u quads\n",
           o.stream[SC_MESH_STREAM_TRANSLUCENT].quad_count);
    tw_destroy(w);
    sc_mesh_ctx_destroy(ctx);
}

/* Light grid edge cases (from the M2b re-review probe): side+side occluders with a bright free
 * diagonal (grid must fall back to the front cell), the same with non-occluding panels as
 * sides (corner must be included), and vertices fully enclosed by occluders. */
static void t_lone_corner(void) {
    tw_world *w = tw_create(32, 32, 32);
    memset(w->l, 0x00, 32u * 32u * 32u);
    for (int z = 0; z < 32; ++z)
        for (int x = 0; x < 32; ++x) tw_set(w, x, 0, z, B_STONE);
    for (int z = 2; z < 30; z += 4)
        for (int x = 2; x < 30; x += 4) {
            tw_set(w, x - 1, 1, z, B_STONE);
            tw_set(w, x, 1, z - 1, B_STONE);
            w->l[(size_t)(x - 1) + 32u * ((size_t)(z - 1) + 32u * 1u)] = 0xFF;   /* free corner: bright */
            w->l[(size_t)x + 32u * ((size_t)z + 32u * 1u)] = 0x31;               /* front: dim */
        }
    verify_section(w, 0, 0, 0, true, 0, NULL);
    for (int z = 2; z < 30; z += 4)
        for (int x = 2; x < 30; x += 4) tw_set(w, x - 1, 1, z, B_PANEL);
    verify_section(w, 0, 0, 0, true, 0, NULL);
    for (int z = 0; z < 32; ++z)
        for (int x = 0; x < 32; ++x)
            if ((x / 2 + z / 2) & 1) tw_set(w, x, 1, z, B_STONE);
    verify_section(w, 0, 0, 0, true, 0, NULL);
    tw_destroy(w);
}

/* ---- threads: independent contexts produce byte-identical output -------------------- */
typedef struct thread_job {
    const tw_world *w;
    uint64_t hash[27];
    bool ok;
} thread_job;

static uint64_t hash_output(const sc_mesh_output *o) {
    uint64_t h = 1469598103934665603ull;
    for (int s = 0; s < SC_MESH_STREAM_COUNT; ++s) {
        const uint8_t *p = (const uint8_t *)o->stream[s].verts;
        for (size_t i = 0; i < (size_t)o->stream[s].quad_count * 32u; ++i) h = (h ^ p[i]) * 1099511628211ull;
        h = (h ^ o->stream[s].quad_count) * 1099511628211ull;
    }
    return h;
}

static void *thread_main(void *arg) {
    thread_job *j = arg;
    sc_mesh_ctx *ctx = sc_mesh_ctx_create(g_tables);
    sc_block_id *b = malloc(sizeof(sc_block_id) * SC_MESH_PAD_VOLUME);
    uint8_t *l = malloc(SC_MESH_PAD_VOLUME);
    j->ok = ctx && b && l;
    for (int i = 0; i < 27 && j->ok; ++i) {
        tw_extract(j->w, (i % 3) * 32, (i / 9) * 32, ((i / 3) % 3) * 32, b, l);
        sc_mesh_input in = { b, l, 0xF0, 0 };
        sc_mesh_output o;
        j->ok = sc_mesh_section(ctx, &in, &o);
        j->hash[i] = hash_output(&o);
    }
    free(b); free(l);
    sc_mesh_ctx_destroy(ctx);
    return NULL;
}

static void t_threads(void) {
    tw_world *w = tw_create(96, 96, 96);
    tw_gen_terrain(w, 77u, 50, 22, 46);
    tw_compute_light(w, 4);
    thread_job ref = { w, {0}, false };
    thread_main(&ref);
    thread_job jobs[4];
    pthread_t th[4];
    for (int i = 0; i < 4; ++i) { jobs[i] = (thread_job){ w, {0}, false }; pthread_create(&th[i], NULL, thread_main, &jobs[i]); }
    for (int i = 0; i < 4; ++i) pthread_join(th[i], NULL);
    for (int i = 0; i < 4; ++i) {
        CHECK(jobs[i].ok, "thread %d ok", i);
        CHECK(memcmp(jobs[i].hash, ref.hash, sizeof(ref.hash)) == 0, "thread %d output differs", i);
    }
    printf("  threads: 4 workers x 27 sections, outputs identical to single-thread\n");
    tw_destroy(w);
}

int main(void) {
    shim_registry_init();
    g_tables = sc_mesh_tables_create();
    g_ctx = sc_mesh_ctx_create(g_tables);
    if (!g_tables || !g_ctx) { fprintf(stderr, "init failed\n"); return 1; }

    struct { const char *name; void (*fn)(void); } tests[] = {
        { "pack_roundtrip", t_pack_roundtrip }, { "single_block", t_single_block },
        { "solid", t_solid }, { "checkerboard", t_checkerboard }, { "ao_cases", t_ao_cases },
        { "layers", t_layers }, { "terrain_vs_naive", t_terrain_vs_naive },
        { "random_vs_naive", t_random_vs_naive }, { "seams", t_seams },
        { "face_texture", t_face_texture }, { "gather", t_gather }, { "max_quads", t_max_quads },
        { "shrink", t_shrink }, { "oom", t_oom }, { "lone_corner", t_lone_corner },
        { "threads", t_threads },
    };
    for (size_t i = 0; i < SC_ARRAY_COUNT(tests); ++i) {
        const int before = g_fails;
        printf("[ RUN  ] %s\n", tests[i].name);
        tests[i].fn();
        printf("[ %s ] %s\n", g_fails == before ? " OK " : "FAIL", tests[i].name);
    }
    sc_mesh_ctx_destroy(g_ctx);
    sc_mesh_tables_destroy(g_tables);
    CHECK(shim_live_allocs() == 0, "leaked %ld SC_ALLOC blocks", shim_live_allocs());
    printf("%d checks, %d failures\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
