# Voxel vertex format (v1)

Owner: voxel-mesher. Consumers: render-graphics (G-buffer voxel pass), voxel-mesher
(`src/render/voxel/`, after M1). Source of truth in code: `sc_mesh_vertex_pack/unpack` in
`src/world/mesh/mesh.h` (round-trip tested exhaustively in `tests/mesher/test_mesher.c`).

## Layout: 8 bytes per vertex, 4 vertices per quad

`struct sc_mesh_vertex { uint32_t lo, hi; }`, which is bound as one `uvec2` attribute
(`glVertexAttribIFormat(loc, 2, GL_UNSIGNED_INT, 0)`, stride 8).

| Word | Bits | Field | Range | Notes |
|---|---|---|---|---|
| lo | 0–5   | x       | 0..32 | section-local vertex position (block corners, so 33 values) |
| lo | 6–11  | y       | 0..32 | |
| lo | 12–17 | z       | 0..32 | |
| lo | 18–20 | face    | 0..5  | 0 +X, 1 −X, 2 +Y, 3 −Y, 4 +Z, 5 −Z (normal = table lookup) |
| lo | 21–22 | corner  | 0..3  | quad corner index, CCW seen from outside (see below) |
| lo | 23–24 | ao      | 0..3  | 0 = darkest, 3 = unoccluded |
| lo | 25–28 | sky     | 0..15 | smoothed sky light |
| lo | 29–31 | reserved | 0 | future: wind/sway flag, fluid flow dir |
| hi | 0–15  | tex     | 0..65535 | texture-array layer (per face; defaults to `sc_block_def.texture_set`) |
| hi | 16–19 | block   | 0..15 | smoothed block light |
| hi | 20–31 | reserved | 0 | future: fluid level, material flags, damage-decal id |

Section origin (`section_coord * 32`) comes from a per-draw value: a uniform, or with MDI
`gl_DrawID`/`gl_BaseInstance` indexing an SSBO of section origins. Use camera-relative origins
for precision far from the world origin.

## Indices and triangle split

Every quad is 4 consecutive vertices. Use **one shared static index buffer** with the pattern
`{0,1,2, 2,3,0} + 4*q`. Size it for `SC_MESH_MAX_QUADS` = 6·32³ = **196 608 quads per stream**,
the upper bound reached by a 3D checkerboard of two cutout textures or two glass cull groups,
where every face of every block is visible and unmerged. That's **1 179 648 `uint32` indices =
4.5 MiB**, shared by all sections and streams. (The opaque-only worst cases are lower: 98 304
for stone/air, 101 376 for an opaque-layer non-occluder against stone.)

The mesher bakes the AO anisotropy fix into the vertex order. With corners 0..3 CCW, if
`ao0 + ao2 < ao1 + ao3` it emits the quad starting at corner 1 (1,2,3,0), so the fixed index
pattern splits the quad along the 1–3 diagonal. In both cases the shared edge v0–v2 of the emitted
quad joins the brighter pair. The `corner` field always holds the original corner index, so the
shader knows each vertex's corner whichever way the quad was rotated.

Winding: CCW from outside, so cull back faces with `glFrontFace(GL_CCW)`.

## UVs

Greedy quads span up to 32×32 blocks, so UVs come from the world-space position on the face
plane with `GL_REPEAT`. The texture tiles once per block:

| face axis | u | v |
|---|---|---|
| X | z | y |
| Y | x | z |
| Z | x | y |

(Flip u on the negative faces if a texture needs to read mirror-correct. That is the renderer's
choice and doesn't affect meshing.)

## GLSL unpack (GL 4.6 / 4.1 compatible)

```glsl
layout(location = 0) in uvec2 a_packed;

uniform vec3 u_section_origin;      // or fetched via gl_DrawID / gl_BaseInstance (MDI)

const vec3 k_face_normal[6] = vec3[6](
    vec3( 1, 0, 0), vec3(-1, 0, 0), vec3(0,  1, 0),
    vec3( 0,-1, 0), vec3( 0, 0, 1), vec3(0,  0,-1));

out vec3  v_normal;
out vec3  v_uvw;        // uv + texture-array layer
out float v_ao;         // 0..1
out vec2  v_light;      // sky, block in 0..1
flat out uint v_corner;

void main() {
    uint lo = a_packed.x, hi = a_packed.y;
    vec3 p    = vec3(float(lo & 63u), float((lo >> 6) & 63u), float((lo >> 12) & 63u));
    uint face = (lo >> 18) & 7u;
    v_corner  = (lo >> 21) & 3u;
    uint ao   = (lo >> 23) & 3u;
    uint sky  = (lo >> 25) & 15u;
    uint tex  = hi & 0xFFFFu;
    uint blk  = (hi >> 16) & 15u;

    vec3 wp   = u_section_origin + p;
    v_normal  = k_face_normal[face];
    uint axis = face >> 1;
    vec2 uv   = axis == 0u ? p.zy : (axis == 1u ? p.xz : p.xy);
    v_uvw     = vec3(uv, float(tex));
    v_ao      = float(ao) / 3.0;    // the renderer chooses the curve, e.g. mix(0.35, 1.0, v_ao)
    v_light   = vec2(float(sky), float(blk)) / 15.0;
    gl_Position = u_view_proj * vec4(wp, 1.0);
}
```

## Trade-off: per-vertex (chosen) vs vertex pulling with one record per quad

Each greedy quad carries 4 corners × (AO 2 + sky 4 + block 4) = 40 bits of per-corner data. Add
position (15), size (10), face (3) and texture (16) and a per-quad record needs about 84 bits.
That doesn't fit in 8 bytes; it would take a 12- or 16-byte record.

| | per-vertex 8 B (v1) | vertex pulling, 16 B / quad |
|---|---|---|
| bytes per quad | 32 | 16 |
| index buffer | shared static | none (`gl_VertexID / 6`, `% 6`) |
| VS work | trivial unpack | SSBO fetch + corner expand |
| macOS GL 4.1 fallback | works | needs SSBO, so no (TBO emulation) |
| smooth light per corner | yes | yes (in the 16 B) |

v1 uses per-vertex records because it works on the GL 4.1 fallback, keeps the vertex shader
trivial, and is what the tests verify. Vertex pulling would halve VRAM and upload bandwidth. It's
the planned follow-up for the MDI arena path on GL 4.6, behind the same mesher output (a
repacking step on upload).
