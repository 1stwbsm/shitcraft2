/*
 * sc_render.h — Renderer front-end contract: frame packet that game code fills during
 *               render_extract, plus the thin RHI used by render-internal modules.
 *
 * Owner: Lead (contract) / render-graphics (src/render/), voxel-mesher (src/render/voxel/),
 *        gore-vfx (src/render/particles/, src/render/decals/).
 * Thread-safety: main thread only (owns the GL context). sc_render_frame fields may be filled
 * by jobs that the extract step joins before sc_render_submit.
 * Game code NEVER includes GL headers.
 */
#ifndef SC_RENDER_H
#define SC_RENDER_H

#include "sc_types.h"
#include "sc_ecs.h"

#define SC_RENDER_API_VERSION 1

/* ---------------- graphics settings ---------------------------------------------------- */
typedef enum sc_gfx_preset { SC_GFX_POTATO = 0, SC_GFX_LOW, SC_GFX_MEDIUM, SC_GFX_HIGH, SC_GFX_ULTRA } sc_gfx_preset;

/* ---------------- frame packet --------------------------------------------------------- */
typedef struct sc_camera {
    sc_vec3 pos;           /* world */
    sc_quat rot;
    float   fov_y;         /* radians */
    float   near_z, far_z;
    float   aperture_focus_dist;  /* DoF when aiming (0 = off) */
    sc_vec2 jitter;        /* TAA sub-pixel jitter, filled by renderer */
} sc_camera;

typedef enum sc_light_type { SC_LIGHT_POINT = 0, SC_LIGHT_SPOT, SC_LIGHT_AREA_SPHERE } sc_light_type;
typedef struct sc_light {
    uint8_t type, casts_shadow, pad[2];
    sc_vec3 pos, dir;
    sc_vec3 color;          /* linear RGB */
    float   intensity;      /* lumens-ish (renderer documents units) */
    float   radius, spot_angle, lifetime;   /* lifetime > 0: transient (muzzle flash) */
} sc_light;

typedef struct sc_skinned_draw {
    uint32_t       mesh;          /* render mesh handle (assets) */
    uint32_t       material;
    const sc_mat4 *bone_matrices; /* frame-arena memory */
    uint32_t       bone_count;
    sc_mat4        model;
    float          wetness, burn, blood;  /* per-draw shading params */
    uint8_t        covering;      /* sc_covering: drives fur shells / feather shading */
    uint8_t        pad[3];
    uint32_t       wound_buffer;  /* gore: wound decal set id (0 none) */
} sc_skinned_draw;

typedef struct sc_static_draw {
    uint32_t mesh, material;
    sc_mat4  model;
} sc_static_draw;

/* Volumetric emitters rendered by raymarch (fireball, mushroom cloud, smoke, fog volumes). */
typedef enum sc_volume_kind { SC_VOL_FIREBALL = 0, SC_VOL_MUSHROOM, SC_VOL_SMOKE, SC_VOL_FOG, SC_VOL_DUST } sc_volume_kind;
typedef struct sc_volume_draw {
    uint8_t  kind, pad[3];
    sc_aabb  bounds;
    uint32_t density_texture;     /* 3D texture handle (0 = procedural) */
    float    time, emission, density_scale;
    sc_vec3  emission_color;
    sc_vec4  params;              /* kind-specific */
} sc_volume_draw;

typedef struct sc_environment {
    float   time_of_day;          /* 0..24 h */
    float   day_of_year;          /* seasons, moon phase */
    float   cloud_coverage, rain, snow, sandstorm, fog_density, wind_speed;
    sc_vec3 wind_dir;
    float   lightning_flash;      /* 0..1 */
    float   nuclear_winter;       /* 0..1 darkens sky, cools grade */
    float   flash_blind;          /* 0..1 exposure blowout (nuke flash) */
    sc_vec3 flash_origin;         /* for hard shadows thrown from the flash */
    float   screen_shake;         /* consumed by camera, also renderer for blur */
    float   shockwave_radius;     /* screen-space distortion ring (0 = none) */
    sc_vec3 shockwave_center;
    float   underwater;           /* 0..1 */
} sc_environment;

typedef struct sc_render_frame {
    sc_camera        camera;
    sc_camera        scope_camera;       /* PiP scope render; fov_y == 0 disables */
    sc_environment   env;
    float            alpha;              /* interpolation factor */
    const sc_light  *lights;        uint32_t light_count;
    const sc_skinned_draw *skinned; uint32_t skinned_count;
    const sc_static_draw  *statics; uint32_t static_count;
    const sc_volume_draw  *volumes; uint32_t volume_count;
    /* voxel draw lists, particles and decals are owned by their subsystems and referenced
     * internally; they register "extract" callbacks with sc_render_register_extract. */
} sc_render_frame;

bool sc_render_init(void);
void sc_render_shutdown(void);
void sc_render_resize(int32_t w, int32_t h);
void sc_render_submit(const sc_render_frame *frame);      /* main thread */
void sc_render_set_preset(sc_gfx_preset p);
bool sc_render_screenshot(const char *path);              /* PNG of last presented frame */

/* Subsystems (voxel, particles, decals, ui) hook into the frame graph at named passes. */
typedef enum sc_render_pass_id {
    SC_PASS_SHADOW = 0, SC_PASS_GBUFFER, SC_PASS_DECALS, SC_PASS_LIGHTING, SC_PASS_SKY,
    SC_PASS_VOLUMETRICS, SC_PASS_TRANSPARENT, SC_PASS_PARTICLES, SC_PASS_POST, SC_PASS_UI,
    SC_PASS_DEBUG, SC_PASS_COUNT
} sc_render_pass_id;
typedef void (*sc_render_pass_fn)(sc_render_pass_id pass, const sc_render_frame *frame, void *user);
void sc_render_register_pass_hook(sc_render_pass_id pass, int32_t order, sc_render_pass_fn fn, void *user);

/* Debug draw (immediate, cleared every frame) — used by ragdoll_debug, AI, physics. */
void sc_debug_line(sc_vec3 a, sc_vec3 b, uint32_t rgba);
void sc_debug_aabb(sc_aabb box, uint32_t rgba);
void sc_debug_sphere(sc_vec3 c, float r, uint32_t rgba);
void sc_debug_text(sc_vec3 world_pos, uint32_t rgba, const char *text);

/* ---------------- minimal RHI (render-internal + particles/decals/voxel/ui) ---------- */
typedef uint32_t sc_rhi_buffer;
typedef uint32_t sc_rhi_texture;
typedef uint32_t sc_rhi_pipeline;
typedef enum sc_rhi_buffer_usage { SC_BUF_VERTEX, SC_BUF_INDEX, SC_BUF_UNIFORM, SC_BUF_STORAGE, SC_BUF_INDIRECT } sc_rhi_buffer_usage;
sc_rhi_buffer  sc_rhi_buffer_create(sc_rhi_buffer_usage usage, size_t size, const void *data, bool persistent_map);
void          *sc_rhi_buffer_map(sc_rhi_buffer b);
void           sc_rhi_buffer_update(sc_rhi_buffer b, size_t offset, size_t size, const void *data);
void           sc_rhi_buffer_destroy(sc_rhi_buffer b);
sc_rhi_pipeline sc_rhi_pipeline_load(const char *shader_name);   /* assets/shaders/<name>.{vert,frag,comp}; hot-reloaded */
void           sc_rhi_pipeline_destroy(sc_rhi_pipeline p);
uint32_t       sc_rhi_gpu_timer_begin(const char *name);
void           sc_rhi_gpu_timer_end(uint32_t t);

#endif /* SC_RENDER_H */
