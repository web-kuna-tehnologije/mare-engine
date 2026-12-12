// Asset runtime internals (0.23.7, todo 412): the one header asset.cc, asset_import.cc and
// asset_stream.cc share - the includes, the job-system stand-in for headless builds, the
// build-time structs and the AssetRegistry declaration. Nothing outside engine/src/assets
// includes this; the public face is asset.h.
#ifndef MARE_ASSETS_ASSET_INTERNAL_HH
#define MARE_ASSETS_ASSET_INTERNAL_HH

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <atomic>

extern "C" {
#include "asset.h"
#include "gltf.h"
}
#include "../platform/sys.hh"
#include "../core/services.hh"
extern "C" {
#include "gjson.h"
#include "../core/diag.h"
#ifndef ASSET_NO_JOBS
#include "../core/jobs.h"
#else
// Headless builds (asset_test) do not link the C++ job unit: every stage then runs inline on the
// calling thread, which is exactly the job system's synchronous mode.
typedef unsigned job_counter_t; typedef void (*job_fn)(void *); typedef void (*job_range_fn)(void *, int, int, int);
enum { JOB_LANE_WORKER, JOB_LANE_DECODE, JOB_LANE_IO, JOB_LANE_MAIN };
static void jobs_submit(int lane, job_fn fn, void *arg, job_counter_t c) { (void)lane; (void)c; fn(arg); }
static int  jobs_help(void) { return 0; }
static void jobs_parallel_for_independent(int lane, job_range_fn fn, void *arg, int count, int grain) { (void)lane; if (grain < 1) grain = 1; for (int b = 0; b < count; b += grain) fn(arg, b, b + grain > count ? count : b + grain, 0); }
#endif
#if !defined(ASSET_NO_STB) && !defined(STBI_INCLUDE_STB_IMAGE_H)
#include "../../../ext/ext-image/ext-image/3rd/stb_image.h"   // declarations only unless the includer asked for the implementation
#endif
}

#define ASSET_VERT_FLOATS 12        // must equal MB_FLOATS (gpu.h); checked by the renderer at compile time
#define ASSET_MAX_WORLD_SIZE 1000.f // import validation: a normalised asset larger than this is a units mistake


#define ASSET_MAX_TEXBAKE 16
typedef struct texbake_t { unsigned char *px; int w, h; const gltf_model_t *model; int image; } texbake_t;   // decoded base colour texture, keyed by (model, image)

// resolved shading for one glTF material under the descriptor's rules
typedef struct matres_t { float color[3], rough, metal, slot; int bake_tex, image; } matres_t;

typedef struct texpass_t { texbake_t *tex; } texpass_t;

namespace mare::assets { class AssetRegistry; }

typedef struct asset_upload_arg_t {
    mare::assets::AssetRegistry *owner;
    asset_t *a;
    int lod;
    unsigned long long generation;
} asset_upload_arg_t;

typedef struct asset_job_t {
    mare::assets::AssetRegistry *owner;
    asset_t *a;                           // the registry entry, touched only by the commit stage
    asset_t  tmp;                         // private copy the build works on
    char     path[ASSET_MAX_LODS][ASSET_SOURCE_PATH];
    int      model_of[ASSET_MAX_LODS], nfiles;
    unsigned char *bytes[ASSET_MAX_LODS]; size_t size[ASSET_MAX_LODS];
    double   t0;
    int      ok;
    int      reload_lod;                  // -1 for a normal load
} asset_job_t;


namespace mare::assets {

class AssetRegistry {
public:
    ~AssetRegistry();
    int      registry_load(const char *manifest_path);
    enum class OverrideKind { None, City, Ship };
    int      register_desc(const char *desc_path, OverrideKind kind = OverrideKind::None);
    int      count(void);
    asset_t *at(int index);
    asset_t *find(const char *name);
    asset_t *get_role(asset_type_t type, const char *role);
    asset_t *get(const char *name);
    void     request(asset_t *a, int reload_lod = -1);
    int      request_all(void);
    int      load(asset_t *a);
    void     unload(asset_t *a);
    void     unload_all(void);
    unsigned generation(void);
    unsigned type_generation(asset_type_t type);
    int      loading_count(void);
    void     pipeline_counts(int *io, int *decode, int *commit, int *upload);
    void     set_upload_hook(void (*hook)(asset_t *a, int lod));
    void     stop_streaming();
    bool     can_resume_streaming();
    bool     resume_streaming(void (*hook)(asset_t *a, int lod));
    bool     streaming_stopped() const { return stopping.load(std::memory_order_acquire); }
    void     upload_lod(asset_t *a, int lod);
    void     lod0_trim(double idle_s);
    size_t   lod0_trimmed_bytes(void);
    void     free_cpu(asset_t *a, int lod);
    size_t   cpu_bytes(void);
    size_t   gpu_bytes(void);
    const char *root(void);
    float    footprint_radius(const asset_t *a);
    int      contains_xz(const asset_t *a, float ax, float az, float heading, float px, float pz);
    int      pick_lod(const asset_t *a, float d);
    float    lod_switch_dist(const asset_t *a, int lod);
    static int  desc_parse(const char *json, size_t n, const char *dir, asset_desc_t *d, char *err, size_t errcap);
    static int  desc_validate(const asset_desc_t *d, char *err, size_t errcap);
    int      build(asset_t *a);
    static const char *type_name(asset_type_t t);

private:
    asset_t assets[ASSET_MAX] = {};
    int nassets = 0;
    char asset_root_path[ASSET_PATH] = {};
    unsigned asset_gen = 0;   // (not "generation": v3 has a global of that name in the unity build)
    unsigned asset_type_gen[ASSET_TYPE_COUNT] = {};
    void bump_generation(asset_type_t type);
    void (*upload_hook)(asset_t *a, int lod) = nullptr;
    std::atomic<bool> stopping{false};
    std::atomic<unsigned> in_flight{0};
    size_t lod_trimmed_bytes = 0;

    static int asset_str_icontains(const char *hay, const char *needle);
    static void asset_path_dir(const char *path, char *dir, size_t cap);
    static char *asset_read_text(const char *path, size_t *n);
    static int asset_file_exists(const char *path);
    static int asset_parse_enum(const gjson_t *j, int tok, const char *const *names, int n, int dflt);
    static void asset_forward_rotate(int fwd, float *v);
    static const asset_matrule_t *asset_find_rule(const asset_desc_t *d, const char *matname);
    static int asset_prim_in_lod(const gltf_prim_t *p, const asset_lod_desc_t *l);
    static int asset_lod_bounds(const gltf_model_t *m, const asset_lod_desc_t *l, int fwd, float *bmin, float *bmax);
    static void asset_tex_decode_slot(texbake_t *t);
    static texbake_t *asset_tex_find(const gltf_model_t *m, int image, texbake_t *cache, int *ncache, int decode);
    static void asset_tex_sample(const texbake_t *t, float u, float v, float *rgb);
    static matres_t asset_resolve_material(const asset_desc_t *d, const gltf_model_t *m, int mat);
    static int asset_build_lod(asset_t *a, int li, gltf_model_t *m, const float *pivot, float scale, texbake_t *tex, int *ntex);
    static void asset_tex_decode_range(void *arg, int begin, int end, int slot);
    static void asset_tex_prepass(asset_t *a, gltf_model_t *models, const int *model_of, texbake_t *tex, int *ntex);
    static int asset_build_models(asset_t *a, gltf_model_t *models, int *model_of,
                                  const char (*paths)[ASSET_SOURCE_PATH]);
    static unsigned char *asset_read_bin(const char *path, size_t *n);
    void asset_stage_upload(void *p);
    void asset_stage_commit(void *p);
    static void asset_stage_build(void *p);
    static void asset_stage_read(void *p);
    // Jobs retain their owning registry; it must outlive the job drain.
    static void cb_stage_upload(void *p);
    static void cb_stage_commit(void *p);
};

// the registry an EngineContext owns, or the implicit default (asset.cc)
AssetRegistry &registry();
// the derived normal map of an albedo (asset_import.cc); asset_stream.cc re-derives it on reload
void asset_normal_from_albedo(const asset_image_t *src, asset_image_t *out, float strength);
// MARE_ASSET_TEXTURE_MAX (default 2048, 0 = unlimited) and the RGB box reduction that applies it;
// false only when the reduced image cannot be allocated (the input is then left unchanged)
int  asset_texture_max_dim(void);
void asset_texture_max_dim_set(int texels);
bool asset_image_cap(asset_image_t *image, int max_dim);
// generated LOD ladder for a single heavy LOD (asset_autolod.hh); MARE_ASSET_AUTO_LOD sets the
// minimum LOD 0 triangles (0 = off). Returns the number of levels added.
int  asset_auto_lod_min_tris(void);
int  asset_generate_lods(asset_t *a, int min_tris);
// the same through the on-disk cache in `dir` (asset_import.cc; null or empty = no cache)
int  asset_generate_lods_cached(asset_t *a, int min_tris, const char *dir);
// free the embedded albedo / derived normal an asset still holds (asset_stream.cc)
void asset_images_free(asset_t *a);
}  // namespace mare::assets

#endif
