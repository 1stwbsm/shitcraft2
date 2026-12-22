#include "shim.h"
#include "phys_narrow_internal.h"
#include <math.h>
static void dump(const char *tag, const phys_box *A, const phys_box *B)
{
    sc_vec3 tl = m3_mul_tv(&A->R, v3_sub(B->c, A->c));
    float R[3][3]; sc_vec3 bcol[3];
    for (int j = 0; j < 3; ++j) { for (int i = 0; i < 3; ++i) R[i][j] = v3_dot(A->R.col[i], B->R.col[j]); bcol[j] = v3(R[0][j], R[1][j], R[2][j]); }
    float ha[3] = {A->h.x,A->h.y,A->h.z}, hb[3] = {B->h.x,B->h.y,B->h.z}, t[3] = {tl.x,tl.y,tl.z};
    printf("%s\n", tag);
    for (int i = 0; i < 3; ++i) { float rb = hb[0]*fabsf(R[i][0])+hb[1]*fabsf(R[i][1])+hb[2]*fabsf(R[i][2]); printf("  faceA %d sep %.4f\n", i, (double)(fabsf(t[i])-ha[i]-rb)); }
    for (int j = 0; j < 3; ++j) { float ra = ha[0]*fabsf(R[0][j])+ha[1]*fabsf(R[1][j])+ha[2]*fabsf(R[2][j]); float tj = v3_dot(tl,bcol[j]); printf("  faceB %d sep %.4f\n", j, (double)(fabsf(tj)-ra-hb[j])); }
    for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) { sc_vec3 L = v3_cross(v3_axis(i,1), bcol[j]); float len = v3_len(L); if (len < 1e-5f) continue; L = v3_scale(L, 1/len);
        float ra = ha[0]*fabsf(L.x)+ha[1]*fabsf(L.y)+ha[2]*fabsf(L.z); float rb = hb[0]*fabsf(v3_dot(L,bcol[0]))+hb[1]*fabsf(v3_dot(L,bcol[1]))+hb[2]*fabsf(v3_dot(L,bcol[2]));
        printf("  edge %d%d sep %.4f\n", i, j, (double)(fabsf(v3_dot(tl,L))-ra-rb)); }
}
int main(void)
{
    phys_geom a, b; FILE *f = fopen("case.bin","rb"); if (fread(&a,sizeof a,1,f) != 1 || fread(&b,sizeof b,1,f) != 1) return 1; fclose(f);
    printf("A c=(%.3f %.3f %.3f) h=(%.3f %.3f %.3f)  B c=(%.3f %.3f %.3f) h=(%.3f %.3f %.3f)\n", (double)a.u.box.c.x,(double)a.u.box.c.y,(double)a.u.box.c.z,(double)a.u.box.h.x,(double)a.u.box.h.y,(double)a.u.box.h.z,(double)b.u.box.c.x,(double)b.u.box.c.y,(double)b.u.box.c.z,(double)b.u.box.h.x,(double)b.u.box.h.y,(double)b.u.box.h.z);
    dump("A,B", &a.u.box, &b.u.box); dump("B,A", &b.u.box, &a.u.box);
    phys_manifold m; int n = phys_collide(&a, &b, 0.02f, &m);
    printf("collide(A,B): n=%d normal (%.3f %.3f %.3f)", n, (double)m.normal.x,(double)m.normal.y,(double)m.normal.z); for (int i=0;i<n;++i) printf(" d=%.4f", (double)m.pts[i].depth); printf("\n");
    n = phys_collide(&b, &a, 0.02f, &m);
    printf("collide(B,A): n=%d normal (%.3f %.3f %.3f)", n, (double)m.normal.x,(double)m.normal.y,(double)m.normal.z); for (int i=0;i<n;++i) printf(" d=%.4f", (double)m.pts[i].depth); printf("\n");
    return 0;
}
