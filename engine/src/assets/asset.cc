// Asset runtime (see asset.h): descriptor parsing and validation, registry + cache, glTF import
// through gltf.c, scale / pivot / forward-axis normalisation, material rules, base-colour
// texture baking into vertex colours, LOD assembly and import validation.
//
// Texture decoding uses stb_image, which v3 already compiles into the game (image(stb).h);
// the headless test defines STB_IMAGE_IMPLEMENTATION itself. Define ASSET_NO_STB to build
// without any image decoding (textures are then ignored).

// 0.23.7 (todo 412): split by responsibility -
//   asset.cc          the registry: descriptors, the manifest, lookups, footprints, the C ABI
//   asset_import.cc   glTF -> normalised LOD ladders, materials, texture bake, hull sections
//   asset_stream.cc   the IO / DECODE / MAIN pipeline, GPU upload hand-off, residency, map reload
//   asset_internal.hh what the three share

#include "asset_internal.hh"
#include <algorithm>
#include <vector>

float asset_lod_bias = 1.f;   // global LOD quality knob, see asset.h

namespace mare::assets {

// The registry an EngineContext owns, or the implicit default (tools, headless tests).
static AssetRegistry *g_current = nullptr;

AssetRegistry *registry_create() { return new AssetRegistry(); }
void           registry_destroy(AssetRegistry *r) { delete r; }
void           registry_set_current(AssetRegistry *r) { g_current = r; }

AssetRegistry &registry() {
    if (g_current) return *g_current;
    mare::core::services_note_fallback("the asset registry");
    static AssetRegistry implicit;
    return implicit;
}

void AssetRegistry::cb_stage_upload(void *p) {
    static_cast<asset_upload_arg_t *>(p)->owner->asset_stage_upload(p);
}
void AssetRegistry::cb_stage_commit(void *p) {
    static_cast<asset_job_t *>(p)->owner->asset_stage_commit(p);
}


// --------------------------------------------------------------------------
// small helpers

int AssetRegistry::asset_str_icontains(const char *hay, const char *needle) {
    if (!needle[0] || !strcmp(needle, "*")) return 1;
    size_t n = strlen(needle);
    for (; *hay; ++hay) {
        size_t i = 0;
        while (i < n && hay[i] && ((hay[i] | 32) == (needle[i] | 32))) ++i;
        if (i == n) return 1;
    }
    return 0;
}
void AssetRegistry::asset_path_dir(const char *path, char *dir, size_t cap) {
    snprintf(dir, cap, "%s", path);
    mare::platform::sys::path_dirname(dir);   // 0.23.3: one answer on every platform
}
char *AssetRegistry::asset_read_text(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); long len = ftell(f); fseek(f, 0, SEEK_SET);
    if (len < 0) { fclose(f); return NULL; }
    char *s = (char *)malloc((size_t)len + 1);
    size_t rd = fread(s, 1, (size_t)len, f);
    fclose(f);
    if (rd != (size_t)len) { free(s); return NULL; }
    s[len] = 0; *n = (size_t)len;
    return s;
}
int AssetRegistry::asset_file_exists(const char *path) { FILE *f = fopen(path, "rb"); if (f) fclose(f); return f != NULL; }

const char *AssetRegistry::type_name(asset_type_t t) {
    static const char *names[ASSET_TYPE_COUNT] = { "prop", "building", "ship", "ship_part", "terrain" };
    return (unsigned)t < ASSET_TYPE_COUNT ? names[t] : "?";
}

// --------------------------------------------------------------------------
// descriptor

#define DFAIL(...) do { snprintf(err, errcap, __VA_ARGS__); return 0; } while (0)

int AssetRegistry::asset_parse_enum(const gjson_t *j, int tok, const char *const *names, int n, int dflt) {
    if (tok < 0) return dflt;
    for (int i = 0; i < n; ++i) if (jstreq(j, tok, names[i])) return i;
    return -1;
}

int AssetRegistry::desc_parse(const char *json, size_t n, const char *dir, asset_desc_t *d, char *err, size_t errcap) {
    static const char *const type_names[] = { "prop", "building", "ship", "ship_part", "terrain" };
    static const char *const pivot_names[] = { "keep", "center", "base_center" };
    static const char *const fit_names[] = { "none", "height", "length", "width", "max" };
    static const char *const fwd_names[] = { "+x", "+z", "-x", "-z" };
    static const char *const coll_names[] = { "none", "aabb", "sphere" };
    memset(d, 0, sizeof *d);
    d->scale_factor = 1;
    snprintf(d->dir, sizeof d->dir, "%s", dir ? dir : ".");
    gjson_t j;
    int parsed = gjson_parse(&j, json, (int)n);
    if (parsed < 0 || j.t[0].type != JS_OBJ) {
        free(j.t);
        DFAIL("%s", parsed == -2 ? "cannot allocate descriptor JSON tokens" : "descriptor is not a JSON object");
    }
    int ok = 0;
    jstrcpy(&j, jget(&j, 0, "name"), d->name, sizeof d->name);
    jstrcpy(&j, jget(&j, 0, "role"), d->role, sizeof d->role);
    if (!d->role[0]) snprintf(d->role, sizeof d->role, "%s", d->name);
    int t;
    {   // C++: scope for the initialised locals below, so the gotos to `done` do not jump over them
    if ((t = asset_parse_enum(&j, jget(&j, 0, "type"), type_names, ASSET_TYPE_COUNT, ASSET_PROP)) < 0) { snprintf(err, errcap, "unknown asset type"); goto done; }
    d->type = (asset_type_t)t;
    char file[ASSET_PATH] = "";
    jstrcpy(&j, jget(&j, 0, "file"), file, sizeof file);
    int lods = jget(&j, 0, "lods");
    if (lods >= 0) {
        if (j.t[lods].type != JS_ARR || jlen(&j, lods) < 1 || jlen(&j, lods) > ASSET_MAX_LODS) { snprintf(err, errcap, "'lods' must be an array of 1..%d entries", ASSET_MAX_LODS); goto done; }
        d->nlods = jlen(&j, lods);
        for (int i = 0; i < d->nlods; ++i) {
            int l = jat(&j, lods, i);
            int lf = jget(&j, l, "file");
            if (lf >= 0) jstrcpy(&j, lf, d->lod[i].file, sizeof d->lod[i].file);
            else snprintf(d->lod[i].file, sizeof d->lod[i].file, "%s", file);
            jstrcpy(&j, jget(&j, l, "node"), d->lod[i].node, sizeof d->lod[i].node);
            d->lod[i].dist = (float)jnum(&j, jget(&j, l, "dist"), 0);
            d->lod[i].px = (float)jnum(&j, jget(&j, l, "px"), 0);
            jstrcpy(&j, jget(&j, l, "maps"), d->lod[i].maps, sizeof d->lod[i].maps);
        }
    } else {
        d->nlods = 1;
        snprintf(d->lod[0].file, sizeof d->lod[0].file, "%s", file);
    }
    int sc = jget(&j, 0, "scale");
    if (sc >= 0) {
        if (j.t[sc].type == JS_NUM) d->scale_factor = (float)jnum(&j, sc, 1);
        else {
            if ((t = asset_parse_enum(&j, jget(&j, sc, "fit"), fit_names, 5, FIT_NONE)) < 0) { snprintf(err, errcap, "unknown scale.fit (height|length|width|max)"); goto done; }
            d->fit = (asset_fit_t)t;
            d->fit_size = (float)jnum(&j, jget(&j, sc, "size"), 0);
            d->scale_factor = (float)jnum(&j, jget(&j, sc, "factor"), 1);
        }
    }
    if ((t = asset_parse_enum(&j, jget(&j, 0, "pivot"), pivot_names, 3, PIVOT_BASE_CENTER)) < 0) { snprintf(err, errcap, "unknown pivot (keep|center|base_center)"); goto done; }
    d->pivot = (asset_pivot_t)t;
    jfloats(&j, jget(&j, 0, "pivot_offset"), d->pivot_offset, 3);
    if ((d->forward = asset_parse_enum(&j, jget(&j, 0, "forward"), fwd_names, 4, 0)) < 0) { snprintf(err, errcap, "unknown forward axis (+x|+z|-x|-z)"); goto done; }
    int mats = jget(&j, 0, "materials");
    if (mats >= 0) {
        if (jlen(&j, mats) > ASSET_MAX_MATRULES) { snprintf(err, errcap, "too many material rules (max %d)", ASSET_MAX_MATRULES); goto done; }
        d->nmat = jlen(&j, mats);
        for (int i = 0; i < d->nmat; ++i) {
            int m = jat(&j, mats, i); asset_matrule_t *r = &d->mat[i];
            jstrcpy(&j, jget(&j, m, "match"), r->match, sizeof r->match);
            if (!r->match[0]) snprintf(r->match, sizeof r->match, "*");
            if (jget(&j, m, "rough") >= 0) { r->has_rough = 1; r->rough = (float)jnum(&j, jget(&j, m, "rough"), 0.8); }
            if (jget(&j, m, "metal") >= 0) { r->has_metal = 1; r->metal = (float)jnum(&j, jget(&j, m, "metal"), 0); }
            if (jget(&j, m, "color") >= 0) { r->has_color = 1; r->color[0] = r->color[1] = r->color[2] = 1; jfloats(&j, jget(&j, m, "color"), r->color, 3); }
            r->instance_color = jbool(&j, jget(&j, m, "instance_color"), 0);
            r->bake_texture = jbool(&j, jget(&j, m, "bake_texture"), 1);
        }
    }
    d->uv_tex = jbool(&j, jget(&j, 0, "uv_textures"), 0);   // 0.22.39: sample albedo.png/normal.png beside the descriptor instead of baking (UVs ride the colour channel)
    // 0.23.2: a ship or a ship part keeps the texture its mesh carries instead of baking it into
    // vertex colours - the v1 scans all have one. The prepass downgrades to baking when a mesh
    // turns out to carry none, so a descriptor never has to know.
    if (!d->uv_tex && (d->type == ASSET_SHIP || d->type == ASSET_SHIP_PART) && asset_embedded_textures_default()) d->uv_tex = 2;
    d->surface_maps = jbool(&j, jget(&j, 0, "surface_maps"), 0);
    d->depth_scale = (float)jnum(&j, jget(&j, 0, "depth_scale"), 0);
    int coll = jget(&j, 0, "collision");
    if (coll >= 0) {
        if ((t = asset_parse_enum(&j, jget(&j, coll, "type"), coll_names, 3, COLL_NONE)) < 0) { snprintf(err, errcap, "unknown collision type (none|aabb|sphere)"); goto done; }
        d->coll = (asset_coll_t)t;
        d->coll_radius = (float)jnum(&j, jget(&j, coll, "radius"), 0);
        jfloats(&j, jget(&j, coll, "half"), d->coll_half, 3);
    }
    ok = desc_validate(d, err, errcap);
    }
done:
    free(j.t);
    return ok;
}

int AssetRegistry::desc_validate(const asset_desc_t *d, char *err, size_t errcap) {
    if (!std::isfinite(d->depth_scale) || d->depth_scale < 0.f || d->depth_scale > 0.02f)
        DFAIL("'%s': depth_scale must be finite and in [0,0.02]", d->name);
    if (d->surface_maps && d->uv_tex != 1) DFAIL("'%s': surface_maps requires UV texture sidecars", d->name);
    for (int i = 0; i < d->nlods; ++i)
        if (d->lod[i].maps[0] && d->uv_tex != 1) DFAIL("'%s': LOD %d 'maps' requires UV texture sidecars", d->name, i);
    for (int i = 0; i < d->nlods; ++i)
        if (strpbrk(d->lod[i].maps, "/\\ .\t\"")) DFAIL("'%s': LOD %d 'maps' must be a plain suffix", d->name, i);
    if (!d->name[0]) DFAIL("descriptor has no 'name'");
    if (strpbrk(d->name, "/\\ \t\"")) DFAIL("asset name '%s' may not contain spaces or slashes", d->name);
    if (d->nlods < 1 || d->nlods > ASSET_MAX_LODS) DFAIL("'%s': %d LODs (1..%d allowed)", d->name, d->nlods, ASSET_MAX_LODS);
    for (int i = 0; i < d->nlods; ++i) {
        if (!d->lod[i].file[0]) DFAIL("'%s': LOD %d has no file (set 'file' at the top level or per LOD)", d->name, i);
        if (strstr(d->lod[i].file, "..")) DFAIL("'%s': LOD %d file escapes the asset directory", d->name, i);
        if (i > 0 && d->lod[i].px <= 0 && d->lod[i].dist <= d->lod[i-1].dist) DFAIL("'%s': LOD distances must increase (LOD %d: %.1f <= %.1f)", d->name, i, d->lod[i].dist, d->lod[i-1].dist);
        if (i > 1 && d->lod[i].px > 0 && d->lod[i-1].px > 0 && d->lod[i].px >= d->lod[i-1].px) DFAIL("'%s': LOD pixel sizes must decrease (LOD %d: %.0f >= %.0f)", d->name, i, d->lod[i].px, d->lod[i-1].px);
        if (i > 0 && d->lod[i].px <= 0 && d->lod[i].dist <= 0) DFAIL("'%s': LOD %d needs a 'dist' or a 'px'", d->name, i);
    }
    if (d->lod[0].dist != 0 || d->lod[0].px != 0) DFAIL("'%s': LOD 0 must start at distance 0", d->name);
    if (d->fit != FIT_NONE && !(d->fit_size > 0)) DFAIL("'%s': scale.size must be > 0 when scale.fit is set", d->name);
    if (!(d->scale_factor > 0)) DFAIL("'%s': scale factor must be > 0", d->name);
    for (int c = 0; c < 3; ++c) if (!(d->pivot_offset[c] == d->pivot_offset[c])) DFAIL("'%s': pivot_offset is not a number", d->name);
    return 1;
}

// --------------------------------------------------------------------------
// registry

const char *AssetRegistry::root(void) {
    if (asset_root_path[0]) return asset_root_path;
    const char *env = getenv("MARE_ASSETS");
    // This worktree's generated assets (every hull, mast part, oar and building with all six
    // LODs) are consolidated under assets/generated (assets/README.md): prefer that tree wherever the
    // game is started from - the repo root, a build dir, or a staged copy under tmp/<name>/ -
    // and fall back to the git-tracked game/assets. MARE_ASSETS still overrides everything.
    // 0.22.13: the store's tree is `assets/generated` (the sorted asset store, assets/README.md); `assets/elm` is the name it had
    static const char *candidates[] = { "assets/generated", "../assets/generated", "../../assets/generated", "../../../assets/generated", "../../../../assets/generated",
                                        "assets/elm", "../assets/elm", "../../assets/elm", "../../../assets/elm", "../../../../assets/elm",
                                        "game/assets", "../game/assets", "../../game/assets", "../../../game/assets", "assets" };
    char probe[ASSET_PATH];
    if (env) { snprintf(asset_root_path, sizeof asset_root_path, "%s", env); return asset_root_path; }
    for (size_t i = 0; i < sizeof candidates / sizeof *candidates; ++i) {
        snprintf(probe, sizeof probe, "%s/manifest.json", candidates[i]);
        if (asset_file_exists(probe)) { snprintf(asset_root_path, sizeof asset_root_path, "%s", candidates[i]); return asset_root_path; }
    }
    snprintf(asset_root_path, sizeof asset_root_path, "game/assets");
    return asset_root_path;
}

int AssetRegistry::register_desc(const char *desc_path, OverrideKind kind) {
    const bool replace_unloaded = kind != OverrideKind::None;
    const bool ship_override = kind == OverrideKind::Ship;
    size_t n; char *json = asset_read_text(desc_path, &n);
    if (!json) { LOG_ERROR("asset", "cannot read descriptor %s", desc_path); return -1; }
    char dir[ASSET_PATH], err[256] = "";
    asset_path_dir(desc_path, dir, sizeof dir);
    asset_desc_t parsed{};
    int ok = desc_parse(json, n, dir, &parsed, err, sizeof err);
    free(json);
    if (!ok) { LOG_ERROR("asset", "%s: %s", desc_path, err); return -1; }
    asset_t *existing = find(parsed.name);
    if (replace_unloaded) {
        bool allowed = ship_override ? (parsed.type == ASSET_SHIP || parsed.type == ASSET_SHIP_PART)
                                     : (parsed.type == ASSET_BUILDING || parsed.type == ASSET_PROP);
        if (!allowed ||
            (existing && (existing->state != ASSET_UNLOADED || existing->desc.type != parsed.type ||
                          strcmp(existing->desc.role, parsed.role)))) {
            LOG_ERROR("asset", "%s: %s override requires an unloaded asset of an allowed type with matching type and role",
                      desc_path, ship_override ? "ship" : "city");
            return -1;
        }
        for (int l = 0; l < parsed.nlods; ++l) {
            char file[ASSET_PATH * 2]; snprintf(file, sizeof file, "%s/%s", parsed.dir, parsed.lod[l].file);
            if (!asset_file_exists(file)) {
                LOG_ERROR("asset", "%s: override LOD %d missing: %s (existing descriptor retained)", desc_path, l, file);
                return -1;
            }
            const char *kinds[] = {"albedo", "normal", "surface"};
            for (int k = 0; parsed.lod[l].maps[0] && k < (parsed.surface_maps ? 3 : 2); ++k) {
                snprintf(file, sizeof file, "%s/%s_%s.png", parsed.dir, kinds[k], parsed.lod[l].maps);
                if (!asset_file_exists(file)) {
                    LOG_ERROR("asset", "%s: LOD %d map missing: %s (existing descriptor retained)", desc_path, l, file);
                    return -1;
                }
            }
        }
        if (parsed.surface_maps) {
            const char *maps[] = {"albedo.png", "normal.png", "surface.png"};
            for (const char *name : maps) {
                char file[ASSET_PATH * 2]; snprintf(file, sizeof file, "%s/%s", parsed.dir, name);
                if (!asset_file_exists(file)) {
                    LOG_ERROR("asset", "%s: required surface map missing: %s (existing descriptor retained)", desc_path, file);
                    return -1;
                }
            }
        }
    }
    if (existing) {
        if (!replace_unloaded) { LOG_ERROR("asset", "%s: duplicate asset name '%s'", desc_path, parsed.name); return -1; }
        LOG_INFO("asset", "%s override '%s': %s -> %s (%d LODs)", ship_override ? "ship" : "city", parsed.name, existing->desc.dir, parsed.dir, parsed.nlods);
        existing->desc = parsed;
        return (int)(existing - assets);
    }
    if (nassets >= ASSET_MAX) { LOG_ERROR("asset", "registry full (%d)", ASSET_MAX); return -1; }
    asset_t *a = &assets[nassets];
    memset(a, 0, sizeof *a);
    a->desc = parsed;
    LOG_DEBUG("asset", "registered '%s' (%s, %d LOD%s) from %s", a->desc.name, type_name(a->desc.type), a->desc.nlods, a->desc.nlods == 1 ? "" : "s", desc_path);
    return nassets++;
}

int AssetRegistry::registry_load(const char *manifest_path) {
    size_t n; char *json = asset_read_text(manifest_path, &n);
    if (!json) { LOG_WARN("asset", "no asset manifest at %s (authored assets disabled)", manifest_path); return 0; }
    gjson_t j;
    int count = 0;
    int parsed = gjson_parse(&j, json, (int)n);
    if (parsed < 0) {
        LOG_ERROR("asset", "%s: %s", manifest_path,
                  parsed == -2 ? "cannot allocate JSON tokens" : "invalid JSON");
        goto done;
    }
    {
        char dir[ASSET_PATH]; asset_path_dir(manifest_path, dir, sizeof dir);
        int list = jget(&j, 0, "assets");
        for (int i = 0; i < jlen(&j, list); ++i) {
            char rel[ASSET_PATH], path[ASSET_PATH * 2];
            jstrcpy(&j, jat(&j, list, i), rel, sizeof rel);
            snprintf(path, sizeof path, "%s/%s", dir, rel);
            if (register_desc(path) >= 0) count++;
        }
        LOG_INFO("asset", "manifest %s: %d of %d assets registered", manifest_path, count, jlen(&j, list));
    }
done:
    free(j.t); free(json);
    return count;
}

int AssetRegistry::count(void) { return nassets; }
asset_t *AssetRegistry::at(int index) { return index >= 0 && index < nassets ? &assets[index] : NULL; }
asset_t *AssetRegistry::find(const char *name) {
    for (int i = 0; i < nassets; ++i) if (!strcmp(assets[i].desc.name, name)) return &assets[i];
    return NULL;
}
asset_t *AssetRegistry::get_role(asset_type_t type, const char *role) {
    for (int i = 0; i < nassets; ++i)
        if (assets[i].desc.type == type && !strcmp(assets[i].desc.role, role) && assets[i].state != ASSET_FAILED) {
            if (assets[i].state == ASSET_UNLOADED) request(&assets[i]);
            if (assets[i].state == ASSET_LOADED) return &assets[i];
        }
    return NULL;
}
asset_t *AssetRegistry::get(const char *name) {
    asset_t *a = find(name);
    if (!a) { static int warned; if (!warned++) LOG_WARN("asset", "unknown asset '%s'", name); return NULL; }
    if (a->state == ASSET_UNLOADED) request(a);
    return a->state == ASSET_LOADED ? a : NULL;
}
int AssetRegistry::loading_count(void) { int n = 0; for (int i = 0; i < nassets; ++i) n += assets[i].state == ASSET_LOADING || assets[i].reload_lod; return n; }
size_t AssetRegistry::cpu_bytes(void) { size_t s = 0; for (int i = 0; i < nassets; ++i) s += assets[i].cpu_bytes; return s; }
size_t AssetRegistry::gpu_bytes(void) { size_t s = 0; for (int i = 0; i < nassets; ++i) s += assets[i].gpu_bytes; return s; }

// collision helpers (asset.h). AABB tests rotate the point into the instance frame.
float AssetRegistry::footprint_radius(const asset_t *a) {
    if (a->desc.coll == COLL_SPHERE) return a->coll_radius;
    return sqrtf(a->coll_half[0] * a->coll_half[0] + a->coll_half[2] * a->coll_half[2]);
}
int AssetRegistry::contains_xz(const asset_t *a, float ax, float az, float heading, float px, float pz) {
    float dx = px - ax, dz = pz - az;
    if (a->desc.coll == COLL_SPHERE) return dx * dx + dz * dz <= a->coll_radius * a->coll_radius;
    // inst_t heading rotates model +x to (cos h, -sin h) in world (meshes.c); undo it
    float c = cosf(heading), s = sinf(heading);
    float lx = dx * c - dz * s, lz = dx * s + dz * c;
    return fabsf(lx) <= a->coll_half[0] && fabsf(lz) <= a->coll_half[2];
}


// Distance-based pick for tools and the dashboard (the renderer selects in screen space, see
// gfx/lod.h). A px threshold is turned into the distance at which this asset reaches it on the
// reference 1080p / 45 degree view: d = 2 r k_ref / px.
float AssetRegistry::lod_switch_dist(const asset_t *a, int lod) {
    if (lod <= 0 || lod >= a->nlods) return 0;
    if (a->lod[lod].px > 0) return 2.f * a->radius * 1303.9f / a->lod[lod].px * asset_lod_bias;
    return a->lod[lod].dist * asset_lod_bias;
}
int AssetRegistry::pick_lod(const asset_t *a, float d) {
    int l = 0;
    while (l + 1 < a->nlods && d >= lod_switch_dist(a, l + 1)) ++l;
    return l;
}

// --------------------------------------------------------------------------
// build: glTF -> normalised builder vertices per LOD
//
// The build never touches the registry entry it is for. It works on a private asset_t copy
// (asset_job_t.tmp) on a DECODE worker and the finished result is committed on the MAIN lane,
// so the render thread sees an asset flip from LOADING to LOADED atomically between two frames.


} // namespace mare::assets


// C ABI (asset.h) for the unported callers
extern "C" {
int      asset_registry_load(const char *manifest_path) { return mare::assets::registry().registry_load(manifest_path); }
int      asset_register_desc(const char *desc_path) { return mare::assets::registry().register_desc(desc_path); }
int      asset_register_city_override(const char *desc_path) { return mare::assets::registry().register_desc(desc_path, mare::assets::AssetRegistry::OverrideKind::City); }
int      asset_register_ship_override(const char *desc_path) { return mare::assets::registry().register_desc(desc_path, mare::assets::AssetRegistry::OverrideKind::Ship); }
int      asset_count(void) { return mare::assets::registry().count(); }
void     asset_set_texture_max_dim(int texels) { mare::assets::asset_texture_max_dim_set(texels); }
asset_t *asset_at(int index) { return mare::assets::registry().at(index); }
asset_t *asset_find(const char *name) { return mare::assets::registry().find(name); }
asset_t *asset_get_role(asset_type_t type, const char *role) { return mare::assets::registry().get_role(type, role); }
asset_t *asset_get(const char *name) { return mare::assets::registry().get(name); }
void     asset_request(asset_t *a) { mare::assets::registry().request(a); }
int      asset_request_all(void) { return mare::assets::registry().request_all(); }
int      asset_load(asset_t *a) { return mare::assets::registry().load(a); }
void     asset_unload(asset_t *a) { mare::assets::registry().unload(a); }
void     asset_unload_all(void) { mare::assets::registry().unload_all(); }
void     asset_stop_streaming(void) { mare::assets::registry().stop_streaming(); }
int      asset_can_resume_streaming(void) { return mare::assets::registry().can_resume_streaming() ? 1 : 0; }
int      asset_resume_streaming(void (*hook)(asset_t *a, int lod)) { return mare::assets::registry().resume_streaming(hook) ? 1 : 0; }
unsigned asset_generation(void) { return mare::assets::registry().generation(); }
unsigned asset_type_generation(asset_type_t type) { return mare::assets::registry().type_generation(type); }
int      asset_loading_count(void) { return mare::assets::registry().loading_count(); }
void     asset_pipeline_counts(int *io, int *decode, int *commit, int *upload) { mare::assets::registry().pipeline_counts(io, decode, commit, upload); }
void     asset_set_upload_hook(void (*hook)(asset_t *a, int lod)) { mare::assets::registry().set_upload_hook(hook); }
void     asset_upload_lod(asset_t *a, int lod) { mare::assets::registry().upload_lod(a, lod); }
void     asset_lod0_trim(double idle_s) { mare::assets::registry().lod0_trim(idle_s); }
size_t   asset_lod0_trimmed_bytes(void) { return mare::assets::registry().lod0_trimmed_bytes(); }
void     asset_free_cpu(asset_t *a, int lod) { mare::assets::registry().free_cpu(a, lod); }
size_t   asset_cpu_bytes(void) { return mare::assets::registry().cpu_bytes(); }
size_t   asset_gpu_bytes(void) { return mare::assets::registry().gpu_bytes(); }
void     asset_log_gpu_top(int count) {
    std::vector<const asset_t *> uploaded;
    size_t total = 0;
    for (int i = 0; i < asset_count(); ++i) {
        const asset_t *a = asset_at(i);
        if (a && a->gpu_bytes) { uploaded.push_back(a); total += a->gpu_bytes; }
    }
    std::sort(uploaded.begin(), uploaded.end(), [](const asset_t *x, const asset_t *y) { return x->gpu_bytes > y->gpu_bytes; });
    LOG_INFO("asset", "asset GPU geometry: %zu MB in %zu assets; largest %d follow (vertex %zu B, index 4 B)",
             total >> 20, uploaded.size(), count, (size_t)ASSET_VERT_FLOATS * sizeof(float));
    for (int i = 0; i < count && i < (int)uploaded.size(); ++i) {
        const asset_t *a = uploaded[i];
        char lods[160] = ""; size_t used = 0;
        for (int l = 0; l < a->nlods && used + 32 < sizeof lods; ++l)
            used += (size_t)snprintf(lods + used, sizeof lods - used, "%s%d:%dv/%dt%s", l ? " " : "", l,
                                     a->lod[l].nverts, a->lod[l].nidx / 3, a->lod[l].gpu ? "" : "(-)");
        LOG_INFO("asset", "  %-32s %6.1f MB  LODs %s", a->desc.name, a->gpu_bytes / 1048576.0, lods);
    }
}
const char *asset_root(void) { return mare::assets::registry().root(); }
void     asset_free_images(asset_t *a) { if (a) { size_t b = (size_t)a->albedo.w * a->albedo.h * 3 + (size_t)a->normal.w * a->normal.h * 3; mare::assets::asset_images_free(a); if (a->cpu_bytes >= b) a->cpu_bytes -= b; } }
int      asset_embedded_textures_default(void) { static int v = -1; if (v < 0) { const char *e = getenv("MARE_TEX_EMBEDDED"); v = e ? atoi(e) != 0 : 1; } return v; }
float    asset_footprint_radius(const asset_t *a) { return mare::assets::registry().footprint_radius(a); }
int      asset_contains_xz(const asset_t *a, float ax, float az, float heading, float px, float pz) { return mare::assets::registry().contains_xz(a, ax, az, heading, px, pz); }
int      asset_pick_lod(const asset_t *a, float d) { return mare::assets::registry().pick_lod(a, d); }
float    asset_lod_switch_dist(const asset_t *a, int lod) { return mare::assets::registry().lod_switch_dist(a, lod); }
int      asset_desc_parse(const char *json, size_t n, const char *dir, asset_desc_t *d, char *err, size_t errcap) { return mare::assets::AssetRegistry::desc_parse(json, n, dir, d, err, errcap); }
int      asset_desc_validate(const asset_desc_t *d, char *err, size_t errcap) { return mare::assets::AssetRegistry::desc_validate(d, err, errcap); }
int      asset_build(asset_t *a) { return mare::assets::registry().build(a); }
const char *asset_type_name(asset_type_t t) { return mare::assets::AssetRegistry::type_name(t); }
}
