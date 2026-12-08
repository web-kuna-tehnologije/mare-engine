// Asset streaming (0.23.7 split of asset.cc, todo 412): the IO -> DECODE -> MAIN pipeline that
// loads an asset, the GPU upload hand-off, CPU residency (unload, LOD 0 trim) and the
// on-demand re-decode of an embedded map the texture cache gave back (asset_reload_image).

#include "asset_internal.hh"
#include <mutex>

namespace {
std::mutex image_source_mutex;
}

namespace mare::assets {

void AssetRegistry::set_upload_hook(void (*hook)(asset_t *a, int lod)) { upload_hook = hook; }
void AssetRegistry::stop_streaming() {
    stopping.store(true, std::memory_order_release);
    upload_hook = nullptr;
}
unsigned AssetRegistry::generation(void) { return asset_gen; }

unsigned char *AssetRegistry::asset_read_bin(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); long len = ftell(f); fseek(f, 0, SEEK_SET);
    if (len < 0) { fclose(f); return NULL; }
    unsigned char *s = (unsigned char *)malloc((size_t)len + 1);
    size_t rd = fread(s, 1, (size_t)len, f);
    fclose(f);
    if (rd != (size_t)len) { free(s); return NULL; }
    *n = (size_t)len;
    return s;
}

void AssetRegistry::asset_stage_upload(void *p) {   // MAIN lane: one LOD per job so the frame's upload budget can split them
    asset_upload_arg_t *u = (asset_upload_arg_t *)p;
    if (u->a->upload_generation == u->generation &&
        u->a->state == ASSET_LOADED && u->lod < u->a->nlods) {
        u->a->lod[u->lod].queued = 0;
        if (!u->a->lod[u->lod].gpu && upload_hook) upload_hook(u->a, u->lod);
    }
    free(u);
}

size_t AssetRegistry::lod0_trimmed_bytes(void) { return lod_trimmed_bytes; }

void AssetRegistry::upload_lod(asset_t *a, int lod) {
    if (streaming_stopped()) return;
    if (!a || a->state != ASSET_LOADED || lod < 0 || lod >= a->nlods) return;
    // Restore trimmed CPU data without discarding the coarser GPU meshes still being drawn.
    if (a->lod[lod].trimmed && !a->lod[lod].verts) {
        if (a->reload_lod || (a->reload_failed & (1u << lod))) return;
        LOG_DEBUG("asset", "'%s' LOD %d was trimmed and is wanted again: reloading", a->desc.name, lod);
        request(a, lod); return;
    }
    if (a->lod[lod].gpu || a->lod[lod].queued || !upload_hook) return;
    a->lod[lod].queued = 1;
    asset_upload_arg_t *u = (asset_upload_arg_t *)malloc(sizeof *u); u->a = a; u->lod = lod; u->generation = a->upload_generation;
    jobs_submit(JOB_LANE_MAIN, cb_stage_upload, u, 0);
}

void AssetRegistry::asset_stage_commit(void *p) {   // MAIN lane: publish the result
    asset_job_t *j = (asset_job_t *)p;
    asset_t *a = j->a, *t = &j->tmp;
    if (streaming_stopped()) {
        asset_images_free(t);
        for (int i = 0; i < ASSET_MAX_LODS; ++i) {
            free(t->lod[i].verts); free(t->lod[i].idx);
        }
        if (j->reload_lod >= 0) a->reload_lod = 0;
        else a->state = ASSET_UNLOADED;
        a->stage = 0;
        free(j);
        return;
    }
    const asset_desc_t *d = &a->desc;
    if (j->reload_lod >= 0) {
        int l = j->reload_lod;
        a->reload_lod = 0; a->stage = 0;
        if (j->ok && l < t->nlods && t->lod[l].verts && t->lod[l].idx) {
            a->lod[l] = t->lod[l];
            t->lod[l].verts = nullptr; t->lod[l].idx = nullptr;
            a->cpu_bytes += (size_t)a->lod[l].nverts * ASSET_VERT_FLOATS * sizeof(float) + (size_t)a->lod[l].nidx * sizeof(unsigned);
            a->loaded_at = diag_now();
            LOG_DEBUG("asset", "'%s' LOD %d restored without evicting resident meshes", d->name, l);
            upload_lod(a, l);
        } else {
            a->reload_failed |= 1u << l;
            snprintf(a->error, sizeof a->error, "LOD %d restore failed: %.220s", l, t->error[0] ? t->error : "missing geometry");
            LOG_ERROR("asset", "'%s': %s; retaining resident LODs", d->name, a->error);
        }
        asset_images_free(t);
        for (int i = 0; i < ASSET_MAX_LODS; ++i) { free(t->lod[i].verts); free(t->lod[i].idx); }
        free(j);
        return;
    }
    memcpy(a->lod, t->lod, sizeof a->lod); a->nlods = t->nlods;
    a->scale = t->scale; memcpy(a->bmin, t->bmin, sizeof a->bmin); memcpy(a->bmax, t->bmax, sizeof a->bmax); a->radius = t->radius;
    a->coll_radius = t->coll_radius; memcpy(a->coll_half, t->coll_half, sizeof a->coll_half);
    a->muzzle_y = t->muzzle_y; a->muzzle_ok = t->muzzle_ok;
    a->cpu_bytes = t->cpu_bytes; memcpy(a->error, t->error, sizeof a->error);
    memcpy(a->sec, t->sec, sizeof a->sec); memcpy(a->sec_x0, t->sec_x0, sizeof a->sec_x0); memcpy(a->sec_x1, t->sec_x1, sizeof a->sec_x1); a->sec_ok = t->sec_ok;
    memcpy(a->deck_y, t->deck_y, sizeof a->deck_y);
    {
        std::lock_guard<std::mutex> lock(image_source_mutex);
        memcpy(a->img_src, t->img_src, sizeof a->img_src);
        a->img_src_index = t->img_src_index;
    }
    a->albedo = t->albedo; a->normal = t->normal; a->desc.uv_tex = t->desc.uv_tex;   // 0.23.2: the kept images, and whether the LODs carry UVs
    a->load_ms = (diag_now() - j->t0) * 1000; a->loaded_at = diag_now(); a->stage = 0;
    if (j->ok) {
        a->state = ASSET_LOADED;
        asset_gen++;
        // The whole triangle ladder on one line: a LOD repair that silently substitutes a finer
        // mesh is invisible in a per-LOD DEBUG line nobody turns on, and it is what let
        // mast_carrack draw 150 000 triangles at ten pixels for four releases (issue20 [206]).
        char ladder[128]; int lp = 0;
        for (int i = 0; i < a->nlods && lp < (int)sizeof ladder - 12; ++i)
            lp += snprintf(ladder + lp, sizeof ladder - lp, "%s%d", i ? "/" : "", a->lod[i].nidx / 3);
        LOG_INFO("asset", "loaded '%s' (%s): %d LOD%s, tris %s, size %.2fx%.2fx%.2f, scale %.4f, %.1f MB, %.0f ms",
                 d->name, type_name(d->type), a->nlods, a->nlods == 1 ? "" : "s", ladder,
                 a->bmax[0] - a->bmin[0], a->bmax[1] - a->bmin[1], a->bmax[2] - a->bmin[2], a->scale, a->cpu_bytes / (1024.0 * 1024.0), a->load_ms);
        for (int i = 1; i < a->nlods; ++i) LOG_DEBUG("asset", "  '%s' LOD %d: %d tris from %.0f units", d->name, i, a->lod[i].nidx / 3, a->lod[i].dist);
        // Progressive residency (DESIGN_STREAMING.md task 4): uploads queue coarsest-first, so
        // the first budgeted MAIN job puts *something* drawable on the GPU and the scene walks
        // icon -> LOD4 -> ... -> LOD1 as the finer meshes land. LOD 0 is deliberately left out:
        // for an imported scan it is the original mesh, worth tens of MB, and is only ever
        // drawn when the object fills the screen - the scene asks for it then (asset_upload_lod).
        for (int i = a->nlods - 1; i >= (a->nlods > 1 ? 1 : 0); --i) upload_lod(a, i);
    } else {
        a->state = ASSET_FAILED;
        LOG_ERROR("asset", "'%s' failed to load: %s", d->name, a->error);
    }
    free(j);
}

void AssetRegistry::asset_stage_build(void *p) {    // DECODE lane: parse, decode textures (parallel), build LODs
    asset_job_t *j = (asset_job_t *)p;
    asset_t *t = &j->tmp;
    gltf_model_t models[ASSET_MAX_LODS]; int nmodels = 0;
    memset(models, 0, sizeof models);
    for (int i = 0; i < j->nfiles && j->ok && !j->owner->streaming_stopped(); ++i) {
        if (!gltf_load_memory(j->bytes[i], j->size[i], t->desc.dir, &models[nmodels])) {
            snprintf(t->error, sizeof t->error, "%s: %s", j->path[i] + strlen(t->desc.dir) + 1, models[nmodels].error); j->ok = 0; break;
        }
        nmodels++;
    }
    for (int i = 0; i < j->nfiles; ++i) { free(j->bytes[i]); j->bytes[i] = NULL; }
    if (j->ok && !j->owner->streaming_stopped()) j->ok = asset_build_models(t, models, j->model_of);
    for (int i = 0; i < nmodels; ++i) gltf_free(&models[i]);
    j->a->stage = 3;
    jobs_submit(JOB_LANE_MAIN, cb_stage_commit, j, 0);
}

void AssetRegistry::asset_stage_read(void *p) {     // IO lane: pull every distinct file into memory
    asset_job_t *j = (asset_job_t *)p;
    for (int i = 0; i < j->nfiles && j->ok && !j->owner->streaming_stopped(); ++i) {
        j->bytes[i] = asset_read_bin(j->path[i], &j->size[i]);
        if (!j->bytes[i]) { snprintf(j->tmp.error, sizeof j->tmp.error, "%s: cannot read '%s'", j->path[i] + strlen(j->tmp.desc.dir) + 1, j->path[i]); j->ok = 0; }
    }
    j->a->stage = 2;
    jobs_submit(JOB_LANE_DECODE, asset_stage_build, j, 0);
}

void AssetRegistry::request(asset_t *a, int reload_lod) {
    if (!a) return;
    if (streaming_stopped()) {
        LOG_ERROR("asset", "cannot request '%s': asset streaming has stopped", a->desc.name);
        return;
    }
    if (reload_lod < 0) { if (a->state != ASSET_UNLOADED) return; }
    else if (a->state != ASSET_LOADED || a->reload_lod || reload_lod >= a->nlods) return;
    const asset_desc_t *d = &a->desc;
    asset_job_t *j = (asset_job_t *)calloc(1, sizeof *j);
    j->owner = this; j->a = a; j->tmp.desc = *d; j->t0 = diag_now(); j->ok = 1; j->reload_lod = reload_lod;
    // each distinct file once (LODs by node name share one GLB)
    for (int i = 0; i < d->nlods; ++i) {
        j->model_of[i] = -1;
        for (int k = 0; k < i; ++k) if (!strcmp(d->lod[k].file, d->lod[i].file)) { j->model_of[i] = j->model_of[k]; break; }
        if (j->model_of[i] >= 0) continue;
        snprintf(j->path[j->nfiles], sizeof j->path[j->nfiles], "%s/%s", d->dir, d->lod[i].file);
        // 0.22.33 ([206] closed): a re-exported level may live in an OVERLAY beside the build -
        // MARE_ASSET_OVERLAY, else ../assets_overlay from the exe (build/assets_overlay) - laid
        // out as <asset name>/<file>, so a fixed LOD replaces a collapsed one without anything
        // in the read-only assets/ tree being written (tools/lod_reexport.py makes them)
        {   static const char *ov = NULL; static int ov_read = 0;
            if (!ov_read) { ov_read = 1; ov = getenv("MARE_ASSET_OVERLAY"); if (!ov) ov = "../assets_overlay"; }
            char alt[sizeof j->path[0]]; snprintf(alt, sizeof alt, "%s/%s/%s", ov, d->name, d->lod[i].file);
            FILE *probe = fopen(alt, "rb");
            if (probe) { fclose(probe); snprintf(j->path[j->nfiles], sizeof j->path[j->nfiles], "%s", alt);
                         LOG_INFO("asset", "'%s' LOD %d from the overlay (%s)", d->name, i, alt); }
        }
        j->model_of[i] = j->nfiles++;
    }
    if (reload_lod >= 0) a->reload_lod = reload_lod + 1;
    else { a->error[0] = 0; a->cpu_bytes = 0; a->nlods = 0; a->state = ASSET_LOADING; }
    a->stage = 1;
    // No join counter: the chain is fire-and-forget and the state flips on the MAIN lane. A
    // blocking caller (asset_load) helps the pool until it sees the state change.
    jobs_submit(JOB_LANE_IO, asset_stage_read, j, 0);
}
void AssetRegistry::pipeline_counts(int *io, int *decode, int *commit, int *upload) {
    int c[4] = { 0, 0, 0, 0 }, up = 0;
    for (int i = 0; i < nassets; ++i) {
        const asset_t *a = &assets[i];
        if (a->state == ASSET_LOADING || a->reload_lod) c[(unsigned)a->stage < 4 ? a->stage : 0]++;
        else if (a->state == ASSET_LOADED && upload_hook) for (int l = 0; l < a->nlods; ++l) if (!a->lod[l].gpu) { up++; break; }
    }
    if (io) *io = c[1]; if (decode) *decode = c[2]; if (commit) *commit = c[3]; if (upload) *upload = up;
}
int AssetRegistry::request_all(void) { int n = 0; for (int i = 0; i < nassets; ++i) if (assets[i].state == ASSET_UNLOADED) { request(&assets[i]); n++; } return n; }

int AssetRegistry::build(asset_t *a) { return load(a); }   // kept for tools/tests: synchronous build

int AssetRegistry::load(asset_t *a) {
    if (a->state == ASSET_LOADED) return 1;
    if (a->state == ASSET_FAILED) return 0;   // do not retry every frame
    request(a);
    while (a->state == ASSET_LOADING) jobs_help();   // runs queued work here, including the commit (MAIN lane) - main thread only
    return a->state == ASSET_LOADED;
}
void AssetRegistry::free_cpu(asset_t *a, int lod) {
    asset_lod_t *L = &a->lod[lod];
    a->cpu_bytes -= (size_t)L->nverts * ASSET_VERT_FLOATS * sizeof(float) + (size_t)L->nidx * sizeof(unsigned);
    free(L->verts); free(L->idx); L->verts = NULL; L->idx = NULL;
}
void asset_images_free(asset_t *a) {
#ifndef ASSET_NO_STB
    if (a->albedo.px) stbi_image_free(a->albedo.px);   // decoded by stb
#else
    free(a->albedo.px);
#endif
    free(a->normal.px);                                 // ours
    a->albedo = asset_image_t{}; a->normal = asset_image_t{};
}

void AssetRegistry::unload(asset_t *a) {   // CPU data only: GPU meshes are owned and reclaimed by the renderer
    while (a->state == ASSET_LOADING || a->reload_lod) jobs_help();
    ++a->upload_generation;
    asset_images_free(a);
    for (int i = 0; i < ASSET_MAX_LODS; ++i) { free(a->lod[i].verts); free(a->lod[i].idx); }
    memset(a->lod, 0, sizeof a->lod);
    a->nlods = 0; a->cpu_bytes = 0; a->gpu_bytes = 0; a->state = ASSET_UNLOADED; a->error[0] = 0; a->reload_failed = 0;
    asset_gen++;   // an asset going away invalidates the same caches a loaded one does (towns fall back to boxes)
}
void AssetRegistry::lod0_trim(double idle_s) {
    double now = diag_now();
    for (int i = 0; i < nassets; ++i) {
        asset_t *a = &assets[i];
        if (a->state != ASSET_LOADED) continue;
        for (int l = 0; l < a->nlods; ++l) {
            asset_lod_t *L = &a->lod[l];
            if (L->gpu || L->queued || !L->verts) continue;      // on the GPU, on its way, or already gone
            if (a->load_ms >= 0 && now - a->loaded_at < idle_s) continue;
            size_t bytes = (size_t)L->nverts * ASSET_VERT_FLOATS * sizeof(float) + (size_t)L->nidx * sizeof(unsigned);
            free_cpu(a, l);
            L->trimmed = 1; lod_trimmed_bytes += bytes;
            LOG_DEBUG("asset", "'%s' LOD %d trimmed: %.1f MB of CPU data nothing has asked to draw",
                      a->desc.name, l, bytes / (1024.0 * 1024.0));
        }
    }
}

void AssetRegistry::unload_all(void) { for (int i = 0; i < nassets; ++i) unload(&assets[i]); }

} // namespace mare::assets

// 0.23.7 (todo 478): the embedded map again, from the file it was decoded from at load.
int asset_image_source_snapshot(const asset_t *a, asset_image_source_t *source) {
    if (!a || !source) return 0;
    std::lock_guard<std::mutex> lock(image_source_mutex);
    if (!a->img_src[0] || a->img_src_index < 0) return 0;
    memcpy(source->path, a->img_src, sizeof source->path);
    source->path[sizeof source->path - 1] = 0;
    source->image_index = a->img_src_index;
    return 1;
}

unsigned char *asset_reload_image_from_source(const asset_image_source_t *source, int which, int *w, int *h) {
    if (w) *w = 0; if (h) *h = 0;
    if (!source || !source->path[0] || source->image_index < 0 || (which != 0 && which != 1)) return NULL;
#ifdef ASSET_NO_STB
    (void)which; return NULL;
#else
    gltf_model_t m; memset(&m, 0, sizeof m);
    if (!gltf_load_file(source->path, &m)) { LOG_WARN("asset", "cannot re-read %s for its map", source->path); gltf_free(&m); return NULL; }
    unsigned char *out = NULL;
    if (source->image_index < m.nimages && m.images[source->image_index].data) {
        asset_image_t alb = {}; int n = 0;
        alb.px = stbi_load_from_memory(m.images[source->image_index].data, (int)m.images[source->image_index].size, &alb.w, &alb.h, &n, 3);
        if (alb.px && which == 1) {
            asset_image_t nm = {}; mare::assets::asset_normal_from_albedo(&alb, &nm, 2.0f);
            stbi_image_free(alb.px); alb = nm;
        }
        out = alb.px; if (w) *w = alb.w; if (h) *h = alb.h;
    }
    gltf_free(&m);
    return out;
#endif
}

unsigned char *asset_reload_image(const asset_t *a, int which, int *w, int *h) {
    asset_image_source_t source = {};
    if (!asset_image_source_snapshot(a, &source)) {
        if (w) *w = 0; if (h) *h = 0;
        return NULL;
    }
    return asset_reload_image_from_source(&source, which, w, h);
}
