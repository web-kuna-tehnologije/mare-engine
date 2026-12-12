// Asset runtime: the standard way to describe, load and cache authored 3D assets.
//
// An asset is a directory with a JSON descriptor and one or more glTF/GLB files. The descriptor
// (`<name>.asset.json`) says what the asset is, how big it should be in world units, where its
// pivot goes, which way it faces, how its materials map onto the game's PBR vertex format, and
// which LODs exist. The registry reads a manifest listing every descriptor; assets load on first
// use (asset_get) and stay cached until asset_unload_all.
//
// Everything here is CPU-side and GL-free: the result of a load is one builder-format vertex
// array (gpu.h MB_FLOATS layout: pos, normal, colour, material slot, roughness, metalness) plus
// a u32 index list per LOD, already normalised to world scale and pivot. The renderer uploads
// those lazily (gfx/scene.c) and frees the CPU copy.
//
// Descriptor example (game/assets/church/church.asset.json):
//   {
//     "name": "church", "type": "building", "role": "church",   // role: what town/ship generators look up
//     "file": "church.glb",                       // default file for every LOD
//     "lods": [ { "node": "Church_LOD0", "dist": 0 },        // LODs by node name in one file ...
//               { "node": "Church_LOD1", "dist": 40 },        // used from this camera distance (1080p, 45 deg)
//               { "file": "church_far.glb", "px": 24,         // ... or by separate file; "px": used once the
//                 "maps": "lod2" } ],                          //     model is smaller than this on a 1080p screen;
//                                                              //     "maps": own albedo_lod2.png/normal_lod2.png (uv_textures)
//     "scale":  { "fit": "height", "size": 0.45 },           // or { "factor": 0.01 }
//     "pivot":  "base_center",                                // keep | center | base_center
//     "pivot_offset": [0, 0, 0],                              // world units, after normalisation
//     "forward": "+z",                                        // model axis that should face heading 0 (+x)
//     "materials": [ { "match": "roof", "rough": 0.7, "metal": 0, "color": [0.6,0.3,0.2],
//                      "instance_color": false, "bake_texture": true } ],
//     "collision": { "type": "aabb" }                         // none | aabb | sphere (parsed, unused yet)
//   }

#ifndef MARE_ASSET_H
#define MARE_ASSET_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ASSET_MAX          1024   // ships + generated set + the 249-entry Meshy city catalogue
#define ASSET_MAX_LODS     6      // LOD0..LOD5 (tools/meshy_import.py); the selector allows one more level for the icon
#define ASSET_MAX_MATRULES 8
#define ASSET_PATH         256
#define ASSET_SOURCE_PATH  (ASSET_PATH * 2)

typedef enum asset_type_t  { ASSET_PROP, ASSET_BUILDING, ASSET_SHIP, ASSET_SHIP_PART, ASSET_TERRAIN, ASSET_TYPE_COUNT } asset_type_t;
typedef enum asset_pivot_t { PIVOT_KEEP, PIVOT_CENTER, PIVOT_BASE_CENTER } asset_pivot_t;
typedef enum asset_fit_t   { FIT_NONE, FIT_HEIGHT, FIT_LENGTH, FIT_WIDTH, FIT_MAX } asset_fit_t;   // which extent "size" refers to (y, x, z, largest)
typedef enum asset_coll_t  { COLL_NONE, COLL_AABB, COLL_SPHERE } asset_coll_t;

// material rule: applies to every glTF material whose name contains `match` (case-insensitive;
// "*" matches all). Unset fields keep the glTF values.
typedef struct asset_matrule_t {
    char  match[48];
    float rough, metal, color[3];
    int   has_rough, has_metal, has_color;
    int   instance_color;     // material slot 1: vertices take the per-instance colour (nation flag, roof)
    int   bake_texture;       // sample baseColorTexture into vertex colours (default 1)
} asset_matrule_t;

// Each LOD after the first says when it takes over: at `dist` world units of camera distance
// (converted to a pixel size for the reference 1080p view at load, so it holds at any
// resolution), or directly at `px` pixels of projected size. One of the two; px wins if both.
// maps: 0.23.42 - uv_textures LOD with its own unwrap; samples albedo_<maps>.png / normal_<maps>.png
// (/ surface_<maps>.png) beside the descriptor instead of the shared maps. Empty = shared.
typedef struct asset_lod_desc_t { char file[ASSET_PATH]; char node[64]; float dist, px; char maps[16]; } asset_lod_desc_t;

typedef struct asset_desc_t {
    char name[64];
    char role[32];                        // what the generators ask for ("church", "warehouse", "hull"...); "" = name
    char dir[ASSET_PATH];                 // directory the descriptor lives in (files resolve against it)
    asset_type_t type;
    asset_lod_desc_t lod[ASSET_MAX_LODS]; int nlods;
    asset_fit_t fit; float fit_size;      // fit != FIT_NONE: scale so that extent == fit_size
    float scale_factor;                   // used when fit == FIT_NONE (default 1)
    asset_pivot_t pivot; float pivot_offset[3];
    int forward;                          // 0 +x, 1 +z, 2 -x, 3 -z (model forward axis)
    asset_matrule_t mat[ASSET_MAX_MATRULES]; int nmat;
    asset_coll_t coll; float coll_radius, coll_half[3];   // from "collision" (radius/half optional: derived from bounds)
    int uv_tex;                           // 0 bake the base colour into vertex colours (props, buildings)
                                          // 1 0.22.39 ("uv_textures": true): keep UVs in the colour channel; albedo.png / normal.png beside the descriptor are sampled live
                                          // 2 0.23.2 (embedded): keep UVs, keep the glTF's own base-colour image on the asset (asset_t.albedo) and derive a normal map from it (asset_t.normal); the renderer uploads both. The default for ship and ship_part when the mesh carries a texture - the v1 scans do
    int surface_maps;                     // sidecar surface.png: roughness, metallic, AO, height (linear RGBA)
    float depth_scale;                    // UV relief amplitude, bounded to 0..0.02; zero disables parallax
} asset_desc_t;

// 0.23.2: an image the asset carries for the renderer to upload - the embedded base colour the
// loader kept instead of baking, and the normal map it derived from that (sobel over luminance:
// the v1 scans ship no normal maps, and plank relief that reacts to the light is most of what
// "textured" means at battle range). 8-bit RGB, top-down. Freed by asset_free_images once the
// renderer has them on the GPU, or by unload.
typedef struct asset_image_t { unsigned char *px; int w, h; } asset_image_t;

typedef struct asset_lod_t {
    float    *verts; int nverts;          // MB_FLOATS (12) floats per vertex, world scale, pivot applied
    unsigned *idx;   int nidx;
    float     dist;                       // use from this camera distance on (0 when the LOD is given in px)
    float     px;                         // or: use once the projected size is below this many reference pixels (0 = from dist)
    int       gpu;                        // renderer-owned flag: 1 once uploaded (verts/idx may then be freed)
    int       queued;                     // an upload job for this LOD is already in flight (asset_upload_lod)
    int       trimmed;                    // its CPU copy was freed un-uploaded (asset_lod0_trim); wanting it reloads the asset
} asset_lod_t;

// UNLOADED -> (asset_request) LOADING -> LOADED | FAILED. Loading runs on the job system
// (core/jobs.h): file reads on the IO lane, glTF parsing + texture decoding + mesh processing on
// the DECODE lane, and the commit (state, LODs, bounds) on the MAIN lane, so the state only ever
// changes on the render thread and nothing here needs a lock. GPU upload follows through the
// hook set by the renderer (asset_set_upload_hook), one budgeted MAIN job per LOD.
typedef enum asset_state_t { ASSET_UNLOADED, ASSET_LOADING, ASSET_LOADED, ASSET_FAILED } asset_state_t;

typedef struct asset_t {
    asset_desc_t  desc;
    asset_state_t state;
    asset_lod_t   lod[ASSET_MAX_LODS]; int nlods;
    float scale;                          // final model->world factor
    float bmin[3], bmax[3], radius;       // normalised bounds (LOD 0) and bounding-sphere radius about the pivot
    float muzzle_y; int muzzle_ok;       // gun_* -X muzzle axis, retained after CPU vertex upload/free
    float coll_radius, coll_half[3];      // collision shape, derived when the descriptor leaves them 0
    size_t cpu_bytes;                     // vertex + index memory held on the CPU
    size_t gpu_bytes;                     // what the renderer uploaded (asset_lod_t.gpu set by scene.c)
    double load_ms;
    double loaded_at;                     // diag_now() when it reached ASSET_LOADED (the trim's clock)
    int    stage;                         // internal; use asset_loading_stage() to read while workers are active
    unsigned long long upload_generation; // invalidates queued upload jobs when this asset is unloaded
    int    reload_lod;                    // 1 + a trimmed LOD being restored; coarse GPU meshes remain drawable
    unsigned reload_failed;               // failed restore bits; do not retry every frame until unload
    int    tex_handle[3];                 // albedo, normal, optional packed surface; zero = not requested
    int    lod_tex_handle[ASSET_MAX_LODS][3];   // the same for a LOD with its own maps (desc.lod[l].maps)
    asset_image_t albedo, normal;         // uv_tex == 2: the embedded base colour and the derived normal map, until the renderer takes them
    char   img_src[ASSET_SOURCE_PATH];    // file the embedded albedo was decoded from
    char   img_src_dir[ASSET_PATH];       // base directory used to resolve external glTF resources
    int    img_src_index;                 //   so an evicted map can be produced again (asset_reload_image)
    void  *img_source_owner;              // internal shared image-source state
    // 0.22.40: the hull's measured half-breadth by station and height (type == ship only).
    // sec[sx][sy] is max |z| over the verts in that (x, y) bin, in the asset's normalised model
    // units (the units of bmin/bmax); 0 where the hull has no geometry (above the sheer at that
    // station). The shipyard reads it for the gun deck's exact silhouette and the battery's
    // placement along the real side (asset_section_halfw).
    // 0.23.6: the table is EXACT plane slices of the triangle mesh - level l is the hull cut at
    // height l / (NY - 1), each crossing segment rasterised into the x bins - instead of the max
    // |z| of whatever vertices fell in a band an eighth of the hull tall. The band max caught the
    // wales and rails above and below, so a deck cut to it stood outside the planking at the
    // ends (issue2 "if visible on outside cut it"). sec_x0/x1 are each level's fore-and-aft
    // extent (0..1 along +x), so nothing fitted to a level reaches past the stem or sternpost.
#define ASSET_SEC_NX 64
#define ASSET_SEC_NY 24
    float  sec[ASSET_SEC_NX][ASSET_SEC_NY];
    float  sec_x0[ASSET_SEC_NY], sec_x1[ASSET_SEC_NY];
    float  deck_y[ASSET_SEC_NX];           // highest inboard horizontal surface at each station; zero when absent
    int    sec_ok;
    char  error[256];
} asset_t;

// registry
int      asset_registry_load(const char *manifest_path);   // registers every descriptor listed; returns count (0 + log on error)
int      asset_register_desc(const char *desc_path);       // one descriptor file; returns index or -1
// Startup-only building/prop override. Validates all referenced files before replacing an
// unloaded descriptor of the same name/type/role. Never replaces loading or resident data.
int      asset_register_city_override(const char *desc_path);
// Same startup-only safeguards, restricted to ships and ship parts.
int      asset_register_ship_override(const char *desc_path);
int      asset_count(void);
// Largest edge, in texels, an embedded base-colour image keeps when it is decoded (0 = full
// size). The game's texture-detail option sets it; MARE_ASSET_TEXTURE_MAX wins when set.
// Applies to images decoded afterwards.
void     asset_set_texture_max_dim(int texels);
asset_t *asset_at(int index);
asset_t *asset_find(const char *name);                     // registered asset, loaded or not
asset_t *asset_get_role(asset_type_t type, const char *role);   // first asset of a type with this role that is LOADED; requests unloaded ones; NULL while loading / none / failed
asset_t *asset_get(const char *name);                      // find + request on first use; NULL until LOADED (or if unknown / failed)
void     asset_request(asset_t *a);                        // start loading in the background (no-op unless UNLOADED)
int      asset_request_all(void);                          // request every registered asset; returns how many were started
int      asset_load(asset_t *a);                           // blocking: request + wait. 1 ok; 0 with a->error (idempotent). Main thread only.
void     asset_unload(asset_t *a);                         // frees CPU data, back to ASSET_UNLOADED (waits for a load in flight)
void     asset_unload_all(void);
void     asset_stop_streaming(void);                       // render thread: stop new loads/uploads; cancel pending work before jobs_wait_idle
// After stop and job drain, verify all asset GPU state has been released.
int      asset_can_resume_streaming(void);
// Render thread, between frames, after stopping external producers, draining all
// jobs and releasing scene asset meshes. Requires a live renderer and upload hook.
// Returns 0 and stays stopped if streaming jobs or registry GPU meshes remain.
int      asset_resume_streaming(void (*hook)(asset_t *a, int lod));
unsigned asset_generation(void);                           // bumps on successful loads and unloads across all types
unsigned asset_type_generation(asset_type_t type);        // same changes, restricted to one asset type
int      asset_loading_count(void);                        // assets in flight right now (dashboard)
int      asset_loading_stage(const asset_t *a);            // thread-safe stage snapshot: 0 idle, 1 IO, 2 decode, 3 commit
void     asset_pipeline_counts(int *io, int *decode, int *commit, int *upload);   // in flight per stage, plus LOADED assets with LODs still waiting for the GPU (dashboard)
void     asset_set_upload_hook(void (*hook)(asset_t *a, int lod));   // render thread; called on MAIN for each LOD once an asset is LOADED
// Ask for one LOD to reach the GPU (idempotent; no-op once uploaded or already queued). The
// commit queues every LOD but the finest this way, coarsest first; LOD 0 - which for an
// imported scan is the original, only ever drawn when the object fills the screen - is left
// for the first instance that actually picks it, so it costs no VRAM until then.
void     asset_upload_lod(asset_t *a, int lod);
// Free the CPU copy of any LOD that has sat un-uploaded for `idle_s` seconds of wall clock.
// An imported LOD 0 is the original scan - tens of MB per asset, hundreds across a fleet - and
// most of them are never drawn in a session, because LOD 0 only shows when an object fills the
// screen. A trimmed LOD is restored through the load pipeline when picked, without evicting
// the resident GPU ladder. Failed restores log once and retry only after unload.
// Call once every few seconds.
void     asset_lod0_trim(double idle_s);
size_t   asset_lod0_trimmed_bytes(void);   // freed this session (dashboard)
void     asset_free_cpu(asset_t *a, int lod);              // renderer: drop the CPU copy after upload
size_t   asset_cpu_bytes(void);                            // total held by the cache (CPU side)
size_t   asset_gpu_bytes(void);                            // total uploaded by the renderer
void     asset_log_gpu_top(int count);                     // log the assets holding the most uploaded geometry, with LOD sizes
const char *asset_root(void);                              // resolved assets directory (MARE_ASSETS or game/assets up the tree)
void     asset_free_images(asset_t *a);                    // 0.23.2: drop the CPU copies of albedo/normal once uploaded
int      asset_embedded_textures_default(void);            // 0.23.2: 1 unless MARE_TEX_EMBEDDED=0 - ships keep their own textures instead of baking

// collision (step 8): the descriptor's shape, derived from the normalised bounds when not
// given. Generators use the footprint to keep pieces apart; nothing physical yet.
float    asset_footprint_radius(const asset_t *a);         // XZ radius about the pivot (sphere, or the AABB's half diagonal)
float    asset_section_halfw(const asset_t *a, float tx, float ty);   // 0.22.40: hull half-breadth at station tx (0 bow..1 stern? 0..1 along +x) and height ty (0 keel..1 rail), model units; 0 when no table/geometry
// 0.23.7 (todo 478): decode an embedded map again from the asset's own file - which 0 the
// albedo, 1 the derived normal map. Returns malloc'd RGB8 pixels (free()) or NULL. Synchronous:
// it re-reads and re-parses one GLB, for the rare map the texture cache gave back and is asked for again.
typedef struct asset_image_source_t {
    char path[ASSET_SOURCE_PATH];
    char dir[ASSET_PATH];
    int image_index;
} asset_image_source_t;
// Snapshot is synchronized with streaming commits; the copy is safe to use on a decode worker.
int      asset_image_source_snapshot(const asset_t *a, asset_image_source_t *source);
unsigned char *asset_reload_image_from_source(const asset_image_source_t *source, int which, int *w, int *h);
unsigned char *asset_reload_image(const asset_t *a, int which, int *w, int *h);
// Render thread obtains a source for an asset owned by a live registry. The
// returned pointer is borrowed; retain it before storing beyond registry
// lifetime. Committed reloads update the same source.
void    *asset_image_source_owner(asset_t *a);
void     asset_image_source_retain(void *owner);
void     asset_image_source_release(void *owner);
unsigned char *asset_image_source_reload(void *owner, int which, int *w, int *h);
float    asset_section_slice(const asset_t *a, float tx, float ty);   // 0.23.6: the exact slice, no fallback - 0 outside the hull at that height (decks)
int      asset_section_deck(const asset_t *a, float tx, float *y);    // measured weather deck, retained after CPU upload/free
int      asset_section_extent(const asset_t *a, float ty, float *x0, float *x1);   // 0.23.6: fore-and-aft extent of the slice at ty (0..1 along +x); 0 when none
int      asset_contains_xz(const asset_t *a, float ax, float az, float heading, float px, float pz);   // is world point (px,pz) inside the instance's footprint?

// LOD for a camera distance (world units): the last LOD whose dist * asset_lod_bias <= d.
// The bias is a global quality knob (dashboard): 2 holds detailed LODs twice as far,
// 0.5 drops to coarse LODs at half the authored distance.
int          asset_pick_lod(const asset_t *a, float d);
float        asset_lod_switch_dist(const asset_t *a, int lod);   // camera distance (reference view) from which `lod` is used, bias applied
extern float asset_lod_bias;

// building blocks, exposed for tests and tools
int  asset_desc_parse(const char *json, size_t n, const char *dir, asset_desc_t *d, char *err, size_t errcap);
int  asset_desc_validate(const asset_desc_t *d, char *err, size_t errcap);
int  asset_build(asset_t *a);                              // synchronous build (tools/tests): same as asset_load
const char *asset_type_name(asset_type_t t);

#ifdef __cplusplus
}

// 0.23.1 (scope items 3-4, 12): the registry is an object with an owner, not a static inside
// asset.cc. EngineContext creates one and makes it current; everything above (asset_find,
// asset_load, ...) acts on whichever registry is current, so no caller changed. A program that
// builds no context gets an implicit default, exactly as before.
// extern "C++" on purpose: asset.cc includes this header from inside its own `extern "C"`
// block (the C faces above are the point of the file), and without it these would be declared
// - and then DEFINED - with C linkage there, while every other translation unit sees them with
// C++ linkage. That mismatch links everywhere except where it matters.
extern "C++" {
namespace mare::assets {
class AssetRegistry;
AssetRegistry *registry_create();
void           registry_destroy(AssetRegistry *r);
void           registry_set_current(AssetRegistry *r);
AssetRegistry &registry();                       // the current one (implicit default if none)
}  // namespace mare::assets
}
#endif

#endif
