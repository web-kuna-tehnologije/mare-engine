// Asset import (0.23.7 split of asset.cc, todo 412): glTF models to normalised LOD ladders -
// scale / pivot / forward-axis normalisation, material rules, base-colour baking, the median
// LOD check, import validation - and the measured hull sections (asset_section_*).

#include "asset_internal.hh"
#include "asset_autolod.hh"
#include <string>
#include <filesystem>
#include <climits>
#include <cstdint>
#include <atomic>

namespace mare::assets {

void AssetRegistry::asset_forward_rotate(int fwd, float *v) {   // model forward axis -> +x (heading 0)
    float x = v[0], z = v[2];
    switch (fwd) { case 1: v[0] = z; v[2] = -x; break; case 2: v[0] = -x; v[2] = -z; break; case 3: v[0] = -z; v[2] = x; break; default: break; }
}
const asset_matrule_t *AssetRegistry::asset_find_rule(const asset_desc_t *d, const char *matname) {
    for (int i = 0; i < d->nmat; ++i) if (asset_str_icontains(matname, d->mat[i].match)) return &d->mat[i];
    return NULL;
}
int AssetRegistry::asset_prim_in_lod(const gltf_prim_t *p, const asset_lod_desc_t *l) {
    return !l->node[0] || !strcmp(p->node_name, l->node);
}

// bounds of the primitives selected for LOD descriptor `l`, after the forward rotation
int AssetRegistry::asset_lod_bounds(const gltf_model_t *m, const asset_lod_desc_t *l, int fwd, float *bmin, float *bmax) {
    int any = 0;
    bmin[0] = bmin[1] = bmin[2] = 1e30f; bmax[0] = bmax[1] = bmax[2] = -1e30f;
    for (int p = 0; p < m->nprims; ++p) {
        if (!asset_prim_in_lod(&m->prims[p], l)) continue;
        for (int i = 0; i < m->prims[p].nindices; ++i) {
            float v[3]; memcpy(v, m->pos + m->idx[m->prims[p].first_index + i] * 3, 12);
            asset_forward_rotate(fwd, v);
            for (int c = 0; c < 3; ++c) { if (v[c] < bmin[c]) bmin[c] = v[c]; if (v[c] > bmax[c]) bmax[c] = v[c]; }
            any = 1;
        }
    }
    return any;
}

// decode one cache slot (called from the parallel pre-pass, or lazily if the pre-pass missed one)
void AssetRegistry::asset_tex_decode_slot(texbake_t *t) {
#ifndef ASSET_NO_STB
    const gltf_model_t *m = t->model; int image = t->image;
    if (image >= 0 && image < m->nimages && m->images[image].data) {
        double t0 = diag_now();
        int n;
        t->px = stbi_load_from_memory(m->images[image].data, (int)m->images[image].size, &t->w, &t->h, &n, 3);
        if (!t->px) LOG_WARN("asset", "image %d (%s, %zu bytes): %s", image, m->images[image].mime, m->images[image].size, stbi_failure_reason());
        else LOG_DEBUG("asset", "decoded image %d: %dx%d %s in %.0f ms", image, t->w, t->h, m->images[image].mime, (diag_now() - t0) * 1000);
    }
#else
    (void)t;
#endif
}
texbake_t *AssetRegistry::asset_tex_find(const gltf_model_t *m, int image, texbake_t *cache, int *ncache, int decode) {
    for (int i = 0; i < *ncache; ++i) if (cache[i].model == m && cache[i].image == image) return cache[i].px ? &cache[i] : NULL;
    if (*ncache >= ASSET_MAX_TEXBAKE) { LOG_WARN("asset", "texture cache full (%d): image %d not baked", ASSET_MAX_TEXBAKE, image); return NULL; }
    texbake_t *t = &cache[(*ncache)++];
    memset(t, 0, sizeof *t); t->model = m; t->image = image;
    if (decode) asset_tex_decode_slot(t);
    return t->px ? t : NULL;
}
void AssetRegistry::asset_tex_sample(const texbake_t *t, float u, float v, float *rgb) {   // nearest, repeat; sRGB 0..1
    u -= floorf(u); v -= floorf(v);
    int x = (int)(u * t->w), y = (int)(v * t->h);
    if (x >= t->w) x = t->w - 1; if (y >= t->h) y = t->h - 1;
    const unsigned char *p = t->px + ((size_t)y * t->w + x) * 3;
    rgb[0] = p[0] / 255.f; rgb[1] = p[1] / 255.f; rgb[2] = p[2] / 255.f;
}

matres_t AssetRegistry::asset_resolve_material(const asset_desc_t *d, const gltf_model_t *m, int mat) {
    matres_t r = { {1,1,1}, 0.85f, 0.f, 0.f, 1, -1 };
    const char *name = "default";
    if (mat >= 0 && mat < m->nmats) {
        const gltf_material_t *g = &m->mats[mat];
        name = g->name;
        memcpy(r.color, g->base_color, 12);
        r.rough = g->rough; r.metal = g->metal; r.image = g->base_tex;
        // glTF's defaults are metallic 1 / roughness 1, which no exporter means literally (it is
        // what you get when a material has no pbrMetallicRoughness block or only a texture):
        // treat that as a plain matte dielectric rather than rendering a chrome church.
        if (g->metal >= 0.999f && g->rough >= 0.999f) { r.metal = 0; r.rough = 0.85f; }
    }
    const asset_matrule_t *rule = asset_find_rule(d, name);
    if (rule) {
        if (rule->has_rough) r.rough = rule->rough;
        if (rule->has_metal) r.metal = rule->metal;
        if (rule->has_color) memcpy(r.color, rule->color, 12);
        r.slot = rule->instance_color ? 1.f : 0.f;
        r.bake_tex = rule->bake_texture;
    }
    return r;
}

// builds LOD `li` of asset `a` from model `m`; transform = forward rotation, then (p - pivot) * scale + offset
int AssetRegistry::asset_build_lod(asset_t *a, int li, gltf_model_t *m, const float *pivot, float scale, texbake_t *tex, int *ntex) {
    const asset_desc_t *d = &a->desc;
    const asset_lod_desc_t *ld = &d->lod[li];
    asset_lod_t *L = &a->lod[li];
    int nv = 0, ni = 0, total = 0;
    for (int p = 0; p < m->nprims; ++p) if (asset_prim_in_lod(&m->prims[p], ld)) {
        int count = m->prims[p].nindices;
        if (count < 0 || count > INT_MAX - total) {
            snprintf(a->error, sizeof a->error, "LOD %d: index count overflow", li);
            return 0;
        }
        total += count;
    }
    if (!total) { snprintf(a->error, sizeof a->error, "LOD %d: no geometry%s%s in %s", li, ld->node[0] ? " for node " : "", ld->node, ld->file); return 0; }
    if (m->nverts <= 0 || (size_t)m->nverts > SIZE_MAX / sizeof(int) ||
        (size_t)total > SIZE_MAX / (ASSET_VERT_FLOATS * sizeof(float)) ||
        (size_t)total > SIZE_MAX / sizeof(unsigned)) {
        snprintf(a->error, sizeof a->error, "LOD %d: invalid or oversized geometry", li);
        return 0;
    }
    // vertices are re-emitted per primitive: material data is per vertex in the builder format
    int *remap = (int *)malloc((size_t)m->nverts * sizeof *remap);
    L->verts = (float *)malloc((size_t)total * ASSET_VERT_FLOATS * sizeof(float));   // upper bound, shrunk below
    L->idx = (unsigned *)malloc((size_t)total * sizeof *L->idx);
    if (!remap || !L->verts || !L->idx) {
        free(remap); free(L->verts); free(L->idx);
        L->verts = nullptr; L->idx = nullptr;
        snprintf(a->error, sizeof a->error, "LOD %d: cannot allocate geometry", li);
        return 0;
    }
    for (int p = 0; p < m->nprims; ++p) {
        const gltf_prim_t *pr = &m->prims[p];
        if (!asset_prim_in_lod(pr, ld)) continue;
        matres_t mr = asset_resolve_material(d, m, pr->material);
        texbake_t *t = !d->uv_tex && mr.bake_tex && mr.image >= 0 ? asset_tex_find(m, mr.image, tex, ntex, 1) : NULL;
        for (int i = 0; i < m->nverts; ++i) remap[i] = -1;
        for (int i = 0; i < pr->nindices; ++i) {
            unsigned src = m->idx[pr->first_index + i];
            if (remap[src] < 0) {
                float *o = L->verts + (size_t)nv * ASSET_VERT_FLOATS;
                float pos[3], nrm[3], col[3];
                memcpy(pos, m->pos + src * 3, 12); memcpy(nrm, m->nrm + src * 3, 12);
                asset_forward_rotate(d->forward, pos); asset_forward_rotate(d->forward, nrm);
                for (int c = 0; c < 3; ++c) o[c] = (pos[c] - pivot[c]) * scale + d->pivot_offset[c];
                memcpy(o + 3, nrm, 12);
                if (d->uv_tex) {   // 0.22.39: the hull shader samples the real maps - the colour channel carries the UV instead
                    col[0] = m->uv[src * 2]; col[1] = m->uv[src * 2 + 1]; col[2] = 0.f;
                } else {
                    for (int c = 0; c < 3; ++c) col[c] = m->col[src * 3 + c] * mr.color[c];
                    if (t) { float tc[3]; asset_tex_sample(t, m->uv[src * 2], m->uv[src * 2 + 1], tc); for (int c = 0; c < 3; ++c) col[c] *= tc[c]; }
                }
                memcpy(o + 6, col, 12);
                o[9] = d->uv_tex ? 0.f : mr.slot; o[10] = mr.rough; o[11] = mr.metal;
                remap[src] = nv++;
            }
            L->idx[ni++] = (unsigned)remap[src];
        }
    }
    free(remap);
    float *smaller = (float *)realloc(L->verts, (size_t)nv * ASSET_VERT_FLOATS * sizeof(float));
    if (!smaller) {
        free(L->verts); free(L->idx);
        L->verts = nullptr; L->idx = nullptr;
        snprintf(a->error, sizeof a->error, "LOD %d: cannot resize geometry", li);
        return 0;
    }
    L->verts = smaller;
    L->nverts = nv; L->nidx = ni; L->dist = ld->dist; L->px = ld->px; L->gpu = 0;
    a->cpu_bytes += (size_t)nv * ASSET_VERT_FLOATS * sizeof(float) + (size_t)ni * sizeof(unsigned);
    return 1;
}

// texture pre-pass: every base-colour image any LOD will bake, decoded in parallel on the
// DECODE lane (a 4k JPEG is ~800 ms; three of them in flight at once is the whole point)
void AssetRegistry::asset_tex_decode_range(void *arg, int begin, int end, int slot) {
    (void)slot;
    texpass_t *tp = (texpass_t *)arg;
    for (int i = begin; i < end; ++i) asset_tex_decode_slot(&tp->tex[i]);
}
void AssetRegistry::asset_tex_prepass(asset_t *a, gltf_model_t *models, const int *model_of, texbake_t *tex, int *ntex) {
    const asset_desc_t *d = &a->desc;
    if (d->uv_tex == 1) return;   // 0.22.39: nothing is baked - the maps are sampled live by the hull shader
    for (int li = 0; li < d->nlods; ++li) {
        gltf_model_t *m = &models[model_of[li]];
        for (int p = 0; p < m->nprims; ++p) {
            if (!asset_prim_in_lod(&m->prims[p], &d->lod[li])) continue;
            matres_t mr = asset_resolve_material(d, m, m->prims[p].material);
            if (!mr.bake_tex || mr.image < 0) continue;
            int seen = 0;
            for (int i = 0; i < *ntex; ++i) if (tex[i].model == m && tex[i].image == mr.image) { seen = 1; break; }
            if (seen || *ntex >= ASSET_MAX_TEXBAKE) continue;
            memset(&tex[*ntex], 0, sizeof tex[*ntex]); tex[*ntex].model = m; tex[*ntex].image = mr.image; (*ntex)++;
        }
    }
    // 0.23.2: embedded mode wants exactly one image to keep; a mesh with none goes back to the
    // baked path (the LODs below then write colours, not UVs)
    if (d->uv_tex == 2 && *ntex == 0) a->desc.uv_tex = 0;
    texpass_t tp = { tex };
    jobs_parallel_for_independent(JOB_LANE_DECODE, asset_tex_decode_range, &tp, *ntex, 1);
}

// 0.23.2: a tangent-space normal map from a base-colour image. Height is luminance, the
// gradient a 3x3 Sobel with wrap, strength tuned so planking seams and hull strakes read as
// relief under a raking sun without turning a flat panel into corrugated iron. The v1 scans
// ship no normal maps; this is what stands in until an author paints one.
// Embedded base-colour images are halved with a 2x2 box filter until neither side exceeds the
// cap. A 4096^2 hull albedo plus its derived normal map was a 64 MiB upload with mip generation
// in one frame (50-150 ms GL submit spikes on the 2026-12-11 route) for detail a strategic
// camera never resolves. Runs on the DECODE worker, before the normal map is derived, and the
// source reload path applies the same cap so a re-read image matches the resident size.
// MARE_ASSET_TEXTURE_MAX: the cap in texels (default 2048; 0 keeps full size).
static std::atomic<int> asset_texture_cap_option{2048};

void asset_texture_max_dim_set(int texels) {
    asset_texture_cap_option.store(texels <= 0 ? 0 : texels < 64 ? 64 : texels > 16384 ? 16384 : texels,
                                   std::memory_order_relaxed);
}

int asset_texture_max_dim(void) {
    static const int env_cap = [] {
        const char *setting = getenv("MARE_ASSET_TEXTURE_MAX");
        if (!setting || !*setting) return -1;
        char *end = nullptr;
        const long value = strtol(setting, &end, 10);
        if (end == setting || *end || value < 0) {
            LOG_ERROR("asset", "MARE_ASSET_TEXTURE_MAX must be 0 or a texel count; using 2048");
            return 2048;
        }
        return value == 0 ? 0 : (int)(value < 64 ? 64 : value > 16384 ? 16384 : value);
    }();
    return env_cap >= 0 ? env_cap : asset_texture_cap_option.load(std::memory_order_relaxed);
}

bool asset_image_cap(asset_image_t *image, int max_dim) {
    if (!image || !image->px || max_dim <= 0) return true;
    while (image->w > max_dim || image->h > max_dim) {
        const int w = image->w > 1 ? image->w / 2 : 1, h = image->h > 1 ? image->h / 2 : 1;
        unsigned char *out = (unsigned char *)malloc((size_t)w * h * 3);
        if (!out) return false;
        const int sx = image->w > 1 ? 2 : 1, sy = image->h > 1 ? 2 : 1;
        for (int y = 0; y < h; ++y) {
            const unsigned char *r0 = image->px + (size_t)(y * sy) * image->w * 3;
            const unsigned char *r1 = image->px + (size_t)(y * sy + sy - 1) * image->w * 3;
            unsigned char *o = out + (size_t)y * w * 3;
            for (int x = 0; x < w; ++x) {
                const int a = x * sx * 3, b = (x * sx + sx - 1) * 3;
                for (int c = 0; c < 3; ++c)
                    o[x * 3 + c] = (unsigned char)((r0[a + c] + r0[b + c] + r1[a + c] + r1[b + c] + 2) / 4);
            }
        }
        free(image->px);   // stb's default allocator is malloc/free (stb_impl.cc sets no override)
        image->px = out; image->w = w; image->h = h;
    }
    return true;
}

void asset_normal_from_albedo(const asset_image_t *src, asset_image_t *out, float strength) {
    int w = src->w, h = src->h;
    out->px = NULL; out->w = out->h = 0;
    if (!src->px || w < 3 || h < 3) return;
    float *lum = (float *)malloc((size_t)w * h * sizeof(float));
    unsigned char *n = (unsigned char *)malloc((size_t)w * h * 3);
    if (!lum || !n) { free(lum); free(n); return; }
    for (int i = 0; i < w * h; ++i) { const unsigned char *p = src->px + (size_t)i * 3; lum[i] = (0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2]) / 255.f; }
    for (int y = 0; y < h; ++y) {
        int y0 = (y + h - 1) % h, y1 = (y + 1) % h;
        for (int x = 0; x < w; ++x) {
            int x0 = (x + w - 1) % w, x1 = (x + 1) % w;
            float tl = lum[y0 * w + x0], t = lum[y0 * w + x], tr = lum[y0 * w + x1];
            float l  = lum[y * w + x0],                        r  = lum[y * w + x1];
            float bl = lum[y1 * w + x0], b = lum[y1 * w + x], br = lum[y1 * w + x1];
            float dx = (tr + 2.f * r + br) - (tl + 2.f * l + bl);
            float dy = (bl + 2.f * b + br) - (tl + 2.f * t + tr);
            float nx = -dx * strength, ny = -dy * strength, nz = 1.f;
            float il = 1.f / sqrtf(nx * nx + ny * ny + nz * nz);
            unsigned char *o = n + ((size_t)y * w + x) * 3;
            o[0] = (unsigned char)(127.5f + 127.5f * nx * il);
            o[1] = (unsigned char)(127.5f + 127.5f * ny * il);
            o[2] = (unsigned char)(127.5f + 127.5f * nz * il);
        }
    }
    free(lum);
    out->px = n; out->w = w; out->h = h;
}

// the CPU build proper, from parsed models. `a` is the private copy; nothing else may look at it.

// PROPOSALS.md point 4: a single heavy LOD (the gen1/gen4 ship scans, ~300k triangles) gets a
// generated ladder, so distant ships, the strategic view and the shadow cascades (which cast
// from the coarsest LOD) stop drawing the full scan, and LOD 0 is uploaded only when a ship is
// actually close (the commit queues every LOD but the finest). Authored ladders are untouched.
int asset_auto_lod_min_tris(void) {
    static const int min_tris = autolod::min_source_tris_from(getenv("MARE_ASSET_AUTO_LOD"));
    return min_tris;
}

int asset_generate_lods(asset_t *a, int min_tris) {
    if (!a || min_tris <= 0 || a->nlods != 1 || a->desc.nlods != 1) return 0;
    const asset_lod_t *L0 = &a->lod[0];
    if (!L0->verts || !L0->idx || L0->nidx / 3 < min_tris) return 0;
    const double t0 = diag_now();
    const int src_tris = L0->nidx / 3;
    int prev_tris = src_tris, cells = 0, made = 0;
    char ladder[160]; int used = snprintf(ladder, sizeof ladder, "%d", src_tris);
    for (int level = 0; level < autolod::max_levels && a->nlods < ASSET_MAX_LODS; ++level) {
        const int target = (int)(src_tris * autolod::level_ratio[level]);
        if (target < autolod::min_level_tris) break;
        if (!cells) cells = std::max(4, (int)sqrtf((float)target));
        autolod::Mesh m;
        // LOD 1 clusters the scan itself; each coarser level clusters the level before it, which
        // is a fraction of the size and keeps the import time of a 300k-triangle hull down
        const asset_lod_t *src = &a->lod[a->nlods - 1];
        if (!autolod::simplify(src->verts, src->nverts, src->idx, src->nidx, target, a->desc.uv_tex != 0, m, cells)) {
            LOG_INFO("asset", "'%s': generated LOD %d found no grid under %d triangles; the ladder ends at LOD %d",
                     a->desc.name, a->nlods, target, a->nlods - 1);
            break;
        }
        if (m.tris() > prev_tris * 7 / 10) break;   // the grid stopped reducing: the ladder ends here
        asset_lod_t *L = &a->lod[a->nlods];
        const size_t vbytes = m.verts.size() * sizeof(float), ibytes = m.idx.size() * sizeof(unsigned);
        float *v = (float *)malloc(vbytes);
        unsigned *ix = (unsigned *)malloc(ibytes);
        if (!v || !ix) { free(v); free(ix); break; }
        memcpy(v, m.verts.data(), vbytes); memcpy(ix, m.idx.data(), ibytes);
        memset(L, 0, sizeof *L);
        L->verts = v; L->nverts = (int)(m.verts.size() / ASSET_VERT_FLOATS);
        L->idx = ix; L->nidx = (int)m.idx.size();
        L->px = autolod::level_px[level]; L->dist = 0.f;
        a->cpu_bytes += vbytes + ibytes;
        a->nlods++; made++;
        prev_tris = m.tris();
        if (used > 0 && used < (int)sizeof ladder) used += snprintf(ladder + used, sizeof ladder - used, " -> %d", prev_tris);
    }
    if (made)
        LOG_INFO("asset", "'%s': generated %d LOD%s (%s triangles) in %.0f ms (MARE_ASSET_AUTO_LOD)",
                  a->desc.name, made, made == 1 ? "" : "s", ladder, (diag_now() - t0) * 1000.0);
    return made;
}

// Generated ladders are cached on disk (MARE_AUTOLOD_CACHE, default cache/autolod; empty = off),
// keyed by a hash of LOD 0 itself, so a hull pays the clustering once rather than at every load
// (~230 ms per 300k-triangle scan on a DECODE worker). A changed scan hashes differently, and a
// file that does not match exactly is ignored and rewritten.
static const char *asset_autolod_cache_dir(void) {
    static const char *dir = [] {
        const char *env = getenv("MARE_AUTOLOD_CACHE");
        return env ? env : "cache/autolod";
    }();
    return dir;
}

static uint64_t asset_autolod_key(const asset_t *a) {
    const asset_lod_t *L0 = &a->lod[0];
    uint64_t h = 1469598103934665603ull;
    auto mix = [&h](const void *data, size_t n) {
        const unsigned char *p = static_cast<const unsigned char *>(data);
        for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 1099511628211ull; }
    };
    const int header[4] = { 1 /* format */, a->desc.uv_tex != 0, L0->nverts, L0->nidx };
    mix(header, sizeof header);
    mix(autolod::level_ratio, sizeof autolod::level_ratio);
    mix(autolod::level_px, sizeof autolod::level_px);
    mix(L0->verts, (size_t)L0->nverts * ASSET_VERT_FLOATS * sizeof(float));
    mix(L0->idx, (size_t)L0->nidx * sizeof(unsigned));
    return h;
}

static std::string asset_autolod_path(const char *dir, const asset_t *a, uint64_t key) {
    char name[96];
    snprintf(name, sizeof name, "%.60s-%016llx.lods", a->desc.name, (unsigned long long)key);
    for (char *c = name; *c; ++c) if (*c == '/' || *c == '\\' || *c == ':') *c = '_';
    return std::string(dir) + "/" + name;
}

static int asset_autolod_load(asset_t *a, const std::string &path) {
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return 0;
    int header[2] = {};
    int made = 0;
    if (fread(header, sizeof header, 1, f) == 1 && header[0] == 0x444c414d /* MALD */ &&
        header[1] > 0 && header[1] <= ASSET_MAX_LODS - 1) {
        for (int level = 0; level < header[1]; ++level) {
            float px = 0.f; int counts[2] = {};
            if (fread(&px, sizeof px, 1, f) != 1 || fread(counts, sizeof counts, 1, f) != 1 ||
                counts[0] <= 0 || counts[1] < 3 || counts[0] > a->lod[0].nverts || counts[1] > a->lod[0].nidx) { made = -1; break; }
            const size_t vbytes = (size_t)counts[0] * ASSET_VERT_FLOATS * sizeof(float), ibytes = (size_t)counts[1] * sizeof(unsigned);
            float *v = (float *)malloc(vbytes);
            unsigned *ix = (unsigned *)malloc(ibytes);
            bool ok = v && ix && fread(v, vbytes, 1, f) == 1 && fread(ix, ibytes, 1, f) == 1;
            for (int i = 0; ok && i < counts[1]; ++i) ok = ix[i] < (unsigned)counts[0];
            if (!ok) { free(v); free(ix); made = -1; break; }
            asset_lod_t *L = &a->lod[a->nlods];
            memset(L, 0, sizeof *L);
            L->verts = v; L->nverts = counts[0]; L->idx = ix; L->nidx = counts[1]; L->px = px;
            a->cpu_bytes += vbytes + ibytes;
            a->nlods++; made++;
        }
    } else made = -1;
    const bool tail = made > 0 && fgetc(f) == EOF;
    fclose(f);
    if (made > 0 && tail) return made;
    // a truncated or foreign file: drop whatever was read and regenerate
    while (a->nlods > 1) {
        asset_lod_t *L = &a->lod[--a->nlods];
        a->cpu_bytes -= (size_t)L->nverts * ASSET_VERT_FLOATS * sizeof(float) + (size_t)L->nidx * sizeof(unsigned);
        free(L->verts); free(L->idx); memset(L, 0, sizeof *L);
    }
    return 0;
}

// A changed scan hashes to a new file and the old one would stay forever: after a new ladder is
// written, older ladders of the same asset (same "<name>-" + 16 hex digits + ".lods") and
// abandoned temporaries of it are removed. Other assets' files are never touched.
static void asset_autolod_prune(const char *dir, const std::string &kept) {
    namespace fs = std::filesystem;
    const std::string kept_name = fs::path(kept).filename().string();
    const size_t dash = kept_name.size() - 22;              // "-" + 16 hex + ".lods"
    if (kept_name.size() < 23 || kept_name[dash] != '-') return;
    const std::string prefix = kept_name.substr(0, dash + 1);
    auto is_hex16 = [](const std::string &s, size_t at) {
        if (s.size() < at + 16) return false;
        for (size_t i = at; i < at + 16; ++i)
            if (!isxdigit((unsigned char)s[i])) return false;
        return true;
    };
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (name == kept_name || name.compare(0, prefix.size(), prefix) || !is_hex16(name, prefix.size()))
            continue;
        const std::string rest = name.substr(prefix.size() + 16);
        if (rest == ".lods" || rest.compare(0, 9, ".lods.tmp") == 0) {
            std::error_code rm;
            if (fs::remove(it->path(), rm)) LOG_DEBUG("asset", "auto-LOD cache: removed stale %s", name.c_str());
        }
    }
}

static void asset_autolod_save(const asset_t *a, const char *dir, const std::string &path) {
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const std::string tmp = path + ".tmp" + std::to_string((unsigned long long)(diag_now() * 1e6));
    FILE *f = fopen(tmp.c_str(), "wb");
    if (!f) return;
    const int header[2] = { 0x444c414d, a->nlods - 1 };
    bool ok = fwrite(header, sizeof header, 1, f) == 1;
    for (int l = 1; ok && l < a->nlods; ++l) {
        const asset_lod_t *L = &a->lod[l];
        const int counts[2] = { L->nverts, L->nidx };
        ok = fwrite(&L->px, sizeof L->px, 1, f) == 1 && fwrite(counts, sizeof counts, 1, f) == 1 &&
             fwrite(L->verts, (size_t)L->nverts * ASSET_VERT_FLOATS * sizeof(float), 1, f) == 1 &&
             fwrite(L->idx, (size_t)L->nidx * sizeof(unsigned), 1, f) == 1;
    }
    ok = fclose(f) == 0 && ok;
    if (ok) std::filesystem::rename(tmp, path, ec);
    if (!ok || ec) { std::filesystem::remove(tmp, ec); return; }
    asset_autolod_prune(dir, path);
}

int asset_generate_lods_cached(asset_t *a, int min_tris, const char *dir) {
    if (!a || min_tris <= 0 || a->nlods != 1 || a->desc.nlods != 1) return 0;
    const asset_lod_t *L0 = &a->lod[0];
    if (!L0->verts || !L0->idx || L0->nidx / 3 < min_tris) return 0;
    if (!dir || !*dir) return asset_generate_lods(a, min_tris);
    const double t0 = diag_now();
    const std::string path = asset_autolod_path(dir, a, asset_autolod_key(a));
    if (const int loaded = asset_autolod_load(a, path)) {
        LOG_DEBUG("asset", "'%s': %d generated LODs from the cache in %.0f ms", a->desc.name, loaded, (diag_now() - t0) * 1000.0);
        return loaded;
    }
    const int made = asset_generate_lods(a, min_tris);
    if (made) asset_autolod_save(a, dir, path);
    return made;
}

int AssetRegistry::asset_build_models(asset_t *a, gltf_model_t *models, int *model_of,
                                      const char (*paths)[ASSET_SOURCE_PATH]) {
    const asset_desc_t *d = &a->desc;
    texbake_t tex[ASSET_MAX_TEXBAKE]; int ntex = 0;
    float pivot[3] = {0,0,0}, scale = d->scale_factor;
    int ok = 1;
    {   // normalisation is derived from LOD 0 so every LOD lands in the same place at the same size
        float bmin[3], bmax[3];
        if (!asset_lod_bounds(&models[model_of[0]], &d->lod[0], d->forward, bmin, bmax)) { snprintf(a->error, sizeof a->error, "LOD 0: no geometry%s%s", d->lod[0].node[0] ? " for node " : "", d->lod[0].node); ok = 0; }
        else {
            float ext[3] = { bmax[0] - bmin[0], bmax[1] - bmin[1], bmax[2] - bmin[2] };
            float e = d->fit == FIT_HEIGHT ? ext[1] : d->fit == FIT_LENGTH ? ext[0] : d->fit == FIT_WIDTH ? ext[2] : fmaxf(ext[0], fmaxf(ext[1], ext[2]));
            if (d->fit != FIT_NONE) {
                if (!(e > 1e-6f)) { snprintf(a->error, sizeof a->error, "cannot fit: the model is flat along the fit axis"); ok = 0; }
                else scale = d->fit_size / e;
            }
            if (d->pivot == PIVOT_CENTER) for (int c = 0; c < 3; ++c) pivot[c] = (bmin[c] + bmax[c]) * 0.5f;
            if (d->pivot == PIVOT_BASE_CENTER) { pivot[0] = (bmin[0] + bmax[0]) * 0.5f; pivot[1] = bmin[1]; pivot[2] = (bmin[2] + bmax[2]) * 0.5f; }
            for (int c = 0; c < 3 && ok; ++c) {
                a->bmin[c] = (bmin[c] - pivot[c]) * scale + d->pivot_offset[c];
                a->bmax[c] = (bmax[c] - pivot[c]) * scale + d->pivot_offset[c];
                if (a->bmax[c] - a->bmin[c] > ASSET_MAX_WORLD_SIZE) { snprintf(a->error, sizeof a->error, "normalised size %.0f world units is implausible (check scale / units)", a->bmax[c] - a->bmin[c]); ok = 0; }
            }
        }
    }
    if (ok) asset_tex_prepass(a, models, model_of, tex, &ntex);

    // 0.22.26 (issue20 [206]): decide which LODs are broken *before* building any of them, and
    // decide it against the median extent of the whole ladder rather than against LOD 0.
    //
    // Measuring the ladder is what settles it. mast_carrack is 0.662 wide at LOD 0 and 0.227 at
    // LODs 1-4: the extra 0.33 is a crosstree platform at y 0.53-0.57 that only the source mesh
    // carries, so it is *LOD 0* that is the odd one out, not the four levels below it. Judged
    // against LOD 0 every one of those four looked wrong, each was replaced by the level above,
    // and the replacement cascaded - the mast drew LOD 0's 150 000 triangles at every distance
    // down to a ten-pixel speck. The median is the majority of the ladder, so the outlier is
    // identified as the outlier whichever end of the ladder it sits at.
    float lext[ASSET_MAX_LODS][3]; int lhave[ASSET_MAX_LODS] = {0}, lbad[ASSET_MAX_LODS] = {0};
    if (ok) {
        for (int i = 0; i < d->nlods; ++i) {
            float bn[3], bx[3];
            if (!asset_lod_bounds(&models[model_of[i]], &d->lod[i], d->forward, bn, bx)) continue;
            lhave[i] = 1;
            for (int c = 0; c < 3; ++c) lext[i][c] = bx[c] - bn[c];
        }
        float med[3] = {0,0,0};
        for (int c = 0; c < 3; ++c) {
            float v[ASSET_MAX_LODS]; int n = 0;
            for (int i = 0; i < d->nlods; ++i) if (lhave[i]) v[n++] = lext[i][c];
            for (int x = 1; x < n; ++x) { float t = v[x]; int y = x - 1; for (; y >= 0 && v[y] > t; --y) v[y+1] = v[y]; v[y+1] = t; }
            med[c] = n ? v[n / 2] : 0;
        }
        // Two levels cannot vote: the median is just their midpoint and neither can be called the
        // outlier, so say nothing rather than guess.
        // 0.22.26d: one line per level, on its worst axis, not one per axis. A collapsed LOD 5
        // fails on all three and said so three times; across seven assets that was eighteen
        // WARN lines a run for nine defects, all of them the same known export fault and all of
        // them repaired here. Reported at INFO when this loader can deal with it - a ship part
        // whose level is dropped or substituted below - and left at WARN only when it cannot,
        // because then the wrong mesh really is on screen.
        if (d->nlods >= 3) for (int i = 0; i < d->nlods; ++i) {
            if (!lhave[i]) continue;
            int worst = -1; float worst_ratio = 1.f, worst_el = 0, worst_med = 0;
            for (int c = 0; c < 3; ++c) {
                if (!(med[c] > 0.01f)) continue;
                float el = lext[i][c];
                if (el <= med[c] * 1.5f && el >= med[c] * 0.5f) continue;
                float r = el > med[c] ? el / med[c] : med[c] / (el > 1e-6f ? el : 1e-6f);
                if (r > worst_ratio) { worst_ratio = r; worst = c; worst_el = el; worst_med = med[c]; }
            }
            if (worst < 0) continue;
            if (i == 0) {   // not a fault to draw: LOD 0 simply has a part the rest were decimated out of
                LOG_INFO("asset", "'%s' LOD 0 extent %.2f against the ladder's %.2f on axis %d: LOD 0 carries geometry the lower levels lack",
                         d->name, worst_el, worst_med, worst);
            } else {
                lbad[i] = 1;
                if (d->type == ASSET_SHIP_PART)
                    LOG_INFO("asset", "'%s' LOD %d is %.0fx off the ladder on axis %d (%.2f against %.2f): the export's level is a stub - handled below",
                             d->name, i, worst_ratio, worst, worst_el, worst_med);
                else
                    LOG_WARN("asset", "'%s' LOD %d extent %.2f differs from the ladder's %.2f on axis %d: wrong node? (kept - this type is not repaired)",
                             d->name, i, worst_el, worst_med, worst);
            }
        }
    }

    for (int i = 0; i < d->nlods && ok; ++i) {
        // Pivot per LOD from its own bounds: LOD nodes are often scattered around the source
        // scene (separate objects), so recentring each one is what puts every LOD in the same
        // place at the instance position. The scale stays derived from LOD 0.
        float lpivot[3] = { pivot[0], pivot[1], pivot[2] }, lbmin[3], lbmax[3];
        if (i > 0 && asset_lod_bounds(&models[model_of[i]], &d->lod[i], d->forward, lbmin, lbmax)) {
            if (d->pivot == PIVOT_CENTER) for (int c = 0; c < 3; ++c) lpivot[c] = (lbmin[c] + lbmax[c]) * 0.5f;
            if (d->pivot == PIVOT_BASE_CENTER) { lpivot[0] = (lbmin[0] + lbmax[0]) * 0.5f; lpivot[1] = lbmin[1]; lpivot[2] = (lbmin[2] + lbmax[2]) * 0.5f; }
            if (d->pivot == PIVOT_KEEP) { lpivot[0] = lpivot[1] = lpivot[2] = 0; }
            int bad = lbad[i];   // judged above against the ladder's median, not against LOD 0
            // 0.22.5: a wrong-node LOD of a ship part is not drawn - it is what made the
            // carrack's mizzens stubs at a distance (mast_mizzen's LOD 4 is a third of its
            // height). The previous LOD stands in at this level's own switch distance.
            // 0.22.26d: a dead level at the *end* of the ladder is dropped, not duplicated.
            // Substituting LOD n-1 into slot n uploads the same mesh twice and asks the
            // selector to cross-fade between two identical levels; dropping it hands straight
            // over from the last good mesh to the icon, which is what the ladder would say if
            // the GLB had never been exported broken. (A dead level in the *middle* is still
            // substituted - the levels past it are real and the ladder must stay contiguous.)
            int tail_dead = bad && i > 0 && d->type == ASSET_SHIP_PART;
            if (tail_dead) for (int j = i + 1; j < d->nlods; ++j) if (!lbad[j]) { tail_dead = 0; break; }
            if (tail_dead) {
                LOG_INFO("asset", "'%s' LOD %d and beyond dropped: the mesh is a %s of LOD %d, so the ladder ends at %d (the export is short a level)",
                         d->name, i, "collapsed stub", i - 1, i - 1);
                break;
            }
            if (bad && i > 0 && d->type == ASSET_SHIP_PART) {   // the rig parts are where the scans have wrong nodes; props keep their authored LODs (asset_test's tiny LOD 1)
                float px = a->desc.lod[i].px, dist = a->desc.lod[i].dist;
                a->desc.lod[i] = a->desc.lod[i - 1]; a->desc.lod[i].px = px; a->desc.lod[i].dist = dist;
                model_of[i] = model_of[i - 1];
                if (asset_lod_bounds(&models[model_of[i]], &d->lod[i], d->forward, lbmin, lbmax)) {
                    if (d->pivot == PIVOT_CENTER) for (int c = 0; c < 3; ++c) lpivot[c] = (lbmin[c] + lbmax[c]) * 0.5f;
                    if (d->pivot == PIVOT_BASE_CENTER) { lpivot[0] = (lbmin[0] + lbmax[0]) * 0.5f; lpivot[1] = lbmin[1]; lpivot[2] = (lbmin[2] + lbmax[2]) * 0.5f; }
                }
                LOG_INFO("asset", "'%s' LOD %d replaced by LOD %d", d->name, i, i - 1);
            }
        }
        ok = asset_build_lod(a, i, &models[model_of[i]], lpivot, scale, tex, &ntex);
        if (ok) a->nlods++;
    }
    if (ok && d->type == ASSET_SHIP_PART && !strncmp(d->role, "gun_", 4)) {
        const asset_lod_t *L = &a->lod[0];
        float front = a->bmin[0] + (a->bmax[0] - a->bmin[0]) * 0.08f;
        float low = 1e30f, high = -1e30f;
        for (int i = 0; L->verts && i < L->nverts; ++i) {
            const float *v = &L->verts[i * ASSET_VERT_FLOATS];
            if (v[0] <= front) { low = fminf(low, v[1]); high = fmaxf(high, v[1]); }
        }
        a->muzzle_ok = high >= low;
        a->muzzle_y = a->muzzle_ok ? (low + high) * 0.5f : 0.f;
        if (!a->muzzle_ok) { snprintf(a->error, sizeof a->error, "gun muzzle slice is empty"); ok = 0; }
    }
    // 0.22.40: measure a ship hull's half-breadth by station and height from the built verts
    // (LOD 1 when the ladder has one - plenty of samples, a tenth of LOD 0's). The shipyard
    // fits the gun deck's silhouette and the battery's stations to THIS, not to a guess.
    if (ok && d->type == ASSET_SHIP) {
        int li = a->nlods > 1 ? 1 : 0;
        const asset_lod_t *L = &a->lod[li];
        float ex = a->bmax[0] - a->bmin[0], ey = a->bmax[1] - a->bmin[1];
        if (L->verts && L->idx && L->nidx >= 3 && ex > 1e-4f && ey > 1e-4f) {
            memset(a->sec, 0, sizeof a->sec);
            for (int l = 0; l < ASSET_SEC_NY; ++l) { a->sec_x0[l] = 2.f; a->sec_x1[l] = -1.f; }
            for (int t = 0; t + 2 < L->nidx; t += 3) {
                const float *P[3];
                float tymin = 1e30f, tymax = -1e30f;
                for (int q = 0; q < 3; ++q) {
                    unsigned vi = L->idx[t + q]; if ((int)vi >= L->nverts) { tymin = 1e30f; break; }
                    P[q] = L->verts + (size_t)vi * ASSET_VERT_FLOATS;
                    float ty = (P[q][1] - a->bmin[1]) / ey; if (ty < tymin) tymin = ty; if (ty > tymax) tymax = ty;
                }
                if (tymin > tymax) continue;
                int l0 = (int)ceilf(tymin * (ASSET_SEC_NY - 1)), l1 = (int)floorf(tymax * (ASSET_SEC_NY - 1));
                if (l0 < 0) l0 = 0; if (l1 > ASSET_SEC_NY - 1) l1 = ASSET_SEC_NY - 1;
                for (int l = l0; l <= l1; ++l) {
                    float lt = l / (float)(ASSET_SEC_NY - 1);
                    if (lt < 0.002f) lt = 0.002f; if (lt > 0.998f) lt = 0.998f;
                    float yl = a->bmin[1] + ey * lt;
                    float cx[3], cz[3]; int nc = 0;
                    for (int e = 0; e < 3 && nc < 3; ++e) {
                        const float *p0 = P[e], *p1 = P[(e + 1) % 3];
                        float d0 = p0[1] - yl, d1 = p1[1] - yl;
                        if ((d0 < 0.f) == (d1 < 0.f) || d0 == d1) continue;
                        float k = d0 / (d0 - d1);
                        cx[nc] = p0[0] + (p1[0] - p0[0]) * k; cz[nc] = p0[2] + (p1[2] - p0[2]) * k; nc++;
                    }
                    if (nc < 2) continue;
                    // rasterise the crossing segment into the x bins
                    float xa = (cx[0] - a->bmin[0]) / ex, xb = (cx[1] - a->bmin[0]) / ex;
                    float za = cz[0] < 0 ? -cz[0] : cz[0], zb = cz[1] < 0 ? -cz[1] : cz[1];
                    if (xa > xb) { float tt = xa; xa = xb; xb = tt; tt = za; za = zb; zb = tt; }
                    if (xa < a->sec_x0[l]) a->sec_x0[l] = xa; if (xb > a->sec_x1[l]) a->sec_x1[l] = xb;
                    int b0 = (int)(xa * ASSET_SEC_NX), b1 = (int)(xb * ASSET_SEC_NX);
                    if (b0 < 0) b0 = 0; if (b1 > ASSET_SEC_NX - 1) b1 = ASSET_SEC_NX - 1;
                    for (int bx = b0; bx <= b1; ++bx) {
                        float xc = (bx + 0.5f) / ASSET_SEC_NX;
                        float k = xb - xa > 1e-6f ? (xc - xa) / (xb - xa) : 0.5f;
                        if (k < 0.f) k = 0.f; if (k > 1.f) k = 1.f;
                        float w = za + (zb - za) * k;
                        if (w > a->sec[bx][l]) a->sec[bx][l] = w;
                    }
                }
            }
            for (int l = 0; l < ASSET_SEC_NY; ++l) if (a->sec_x1[l] < a->sec_x0[l]) { a->sec_x0[l] = 0.f; a->sec_x1[l] = 0.f; }
            a->sec_ok = 1;
            memset(a->deck_y, 0, sizeof a->deck_y);
            for (int station = 0; station < ASSET_SEC_NX; ++station) {
                float x = a->bmin[0] + ex * (station + .5f) / ASSET_SEC_NX, halfwidth = 0.f;
                for (int l = 0; l < ASSET_SEC_NY; ++l) halfwidth = fmaxf(halfwidth, a->sec[station][l]);
                const float lateral_samples[] = {0.55f, 0.35f, 0.72f, 0.15f, 0.85f};
                for (float lateral : lateral_samples) {
                    if (a->deck_y[station] > 0.f) break;
                    for (int t = 0; t + 2 < L->nidx; t += 3) {
                        const float *p = &L->verts[L->idx[t] * ASSET_VERT_FLOATS];
                        const float *q = &L->verts[L->idx[t + 1] * ASSET_VERT_FLOATS];
                        const float *r = &L->verts[L->idx[t + 2] * ASSET_VERT_FLOATS];
                        float ux = q[0]-p[0], uy = q[1]-p[1], uz = q[2]-p[2];
                        float vx = r[0]-p[0], vy = r[1]-p[1], vz = r[2]-p[2];
                        float nx = uy*vz-uz*vy, ny = uz*vx-ux*vz, nz = ux*vy-uy*vx;
                        if (ny*ny < .55f * (nx*nx + ny*ny + nz*nz) || fabsf(ny) < 1e-12f) continue;
                        for (int side = -1; side <= 1; side += 2) {
                            float z = side * halfwidth * lateral;
                            float a0 = ((x-p[0])*vz - (z-p[2])*vx) / -ny;
                            float b0 = (ux*(z-p[2]) - uz*(x-p[0])) / -ny;
                            if (a0 < 0.f || b0 < 0.f || a0+b0 > 1.f) continue;
                            float y = p[1] + uy*a0 + vy*b0;
                            if (lateral != .55f && y < a->bmin[1] + ey * .20f) continue;
                            if (y > a->deck_y[station]) a->deck_y[station] = y;
                        }
                    }
                }
            }
        }
    }
    // 0.23.2 (uv_tex == 2): the first decoded base colour is the asset's albedo from here on -
    // it is handed to the renderer, not freed - and its normal map is derived now, on this
    // DECODE worker, so the main thread only ever uploads.
    if (ok && a->desc.uv_tex == 2) {
        for (int i = 0; i < ntex; ++i) if (tex[i].px) {
            a->albedo.px = tex[i].px; a->albedo.w = tex[i].w; a->albedo.h = tex[i].h; tex[i].px = NULL;
            a->img_src[0] = 0; a->img_src_index = tex[i].image;          // 0.23.7 (478): remember where it came from
            memcpy(a->img_src_dir, d->dir, sizeof a->img_src_dir);
            for (int li = 0; li < d->nlods && li < ASSET_MAX_LODS; ++li)
                if (&models[model_of[li]] == tex[i].model) {
                    const char *path = paths[model_of[li]];
                    if (strlen(path) < sizeof a->img_src)
                        memcpy(a->img_src, path, strlen(path) + 1);
                    else
                        LOG_ERROR("asset", "'%s': embedded image source path is too long to restore: %s", d->name, path);
                    break;
                }
            const int full_w = a->albedo.w, full_h = a->albedo.h;
            if (!asset_image_cap(&a->albedo, asset_texture_max_dim()))
                LOG_WARN("asset", "'%s': cannot allocate reduced albedo; keeping %dx%d", d->name, full_w, full_h);
            else if (a->albedo.w != full_w)
                LOG_DEBUG("asset", "'%s': embedded albedo %dx%d reduced to %dx%d (MARE_ASSET_TEXTURE_MAX)",
                          d->name, full_w, full_h, a->albedo.w, a->albedo.h);
            asset_normal_from_albedo(&a->albedo, &a->normal, 2.0f);
            a->cpu_bytes += (size_t)a->albedo.w * a->albedo.h * 3 + (size_t)a->normal.w * a->normal.h * 3;
            break;
        }
        if (!a->albedo.px) a->desc.uv_tex = 0;   // decode failed: the LODs carry UVs for nothing, but a flat-grey hull beats no hull
    }
    if (ok) asset_generate_lods_cached(a, asset_auto_lod_min_tris(), asset_autolod_cache_dir());
    for (int i = 0; i < ntex; ++i) if (tex[i].px) {
#ifndef ASSET_NO_STB
        stbi_image_free(tex[i].px);
#endif
    }
    if (ok) {
        // import validation on the result + derived collision shape
        a->radius = 0;
        for (int c = 0; c < 3; ++c) a->radius = fmaxf(a->radius, fmaxf(fabsf(a->bmin[c]), fabsf(a->bmax[c])));
        a->radius *= 1.7321f;   // corner of the box
        for (int i = 1; i < a->nlods; ++i)
            if (a->lod[i].nidx > a->lod[i-1].nidx) LOG_WARN("asset", "'%s': LOD %d has more triangles than LOD %d (%d > %d)", d->name, i, i-1, a->lod[i].nidx/3, a->lod[i-1].nidx/3);
        a->coll_radius = d->coll_radius > 0 ? d->coll_radius : fmaxf(a->bmax[0] - a->bmin[0], a->bmax[2] - a->bmin[2]) * 0.5f;
        for (int c = 0; c < 3; ++c) a->coll_half[c] = d->coll_half[c] > 0 ? d->coll_half[c] : (a->bmax[c] - a->bmin[c]) * 0.5f;
        a->scale = scale;
    } else {
        for (int i = 0; i < ASSET_MAX_LODS; ++i) { free(a->lod[i].verts); free(a->lod[i].idx); }
        memset(a->lod, 0, sizeof a->lod);
        a->nlods = 0; a->cpu_bytes = 0;
    }
    return ok;
}

// --------------------------------------------------------------------------
// the pipeline: read (IO) -> parse + decode + build (DECODE) -> commit (MAIN)


} // namespace mare::assets

int asset_section_deck(const asset_t *a, float tx, float *y) {
    if (!a || !a->sec_ok || !y || !std::isfinite(tx)) return 0;
    float f = fminf(fmaxf(tx * ASSET_SEC_NX - .5f, 0.f), (float)(ASSET_SEC_NX - 1));
    int lo = (int)f, hi = lo + 1 < ASSET_SEC_NX ? lo + 1 : lo;
    if (a->deck_y[lo] <= 0.f || a->deck_y[hi] <= 0.f) return 0;
    *y = a->deck_y[lo] + (a->deck_y[hi] - a->deck_y[lo]) * (f - lo);
    return 1;
}

// 0.22.40: bilinear read of the measured half-breadth table (see asset.h). tx, ty in 0..1.
float asset_section_halfw(const asset_t *a, float tx, float ty) {
    if (!a || !a->sec_ok) return 0.f;
    if (tx < 0.f) tx = 0.f; if (tx > 1.f) tx = 1.f;
    if (ty < 0.f) ty = 0.f; if (ty > 1.f) ty = 1.f;
    float fx = tx * ASSET_SEC_NX - 0.5f, fy = ty * (ASSET_SEC_NY - 1);
    if (fx < 0.f) fx = 0.f;
    int x0 = (int)fx, y0 = (int)fy;
    int x1 = x0 + 1 < ASSET_SEC_NX ? x0 + 1 : x0, y1 = y0 + 1 < ASSET_SEC_NY ? y0 + 1 : y0;
    float ax = fx - x0, ay = fy - y0;
    // a bin that caught no verts (open sheer) falls back to the bin below it, so the read
    // never drops to zero in the middle of the side
    #define SEC_AT(X, Y) (a->sec[X][Y] > 0.f ? a->sec[X][Y] : ((Y) > 0 ? a->sec[X][(Y) - 1] : 0.f))
    float v0 = SEC_AT(x0, y0) * (1.f - ax) + SEC_AT(x1, y0) * ax;
    float v1 = SEC_AT(x0, y1) * (1.f - ax) + SEC_AT(x1, y1) * ax;
    #undef SEC_AT
    return v0 * (1.f - ay) + v1 * ay;
}

// 0.23.6: the exact slice - bilinear between the two nearest levels, and 0 wherever either
// level has no hull at that station (a deck must not be extrapolated past the planking)
float asset_section_slice(const asset_t *a, float tx, float ty) {
    if (!a || !a->sec_ok) return 0.f;
    if (tx < 0.f) tx = 0.f; if (tx > 1.f) tx = 1.f;
    if (ty < 0.f) ty = 0.f; if (ty > 1.f) ty = 1.f;
    float fx = tx * ASSET_SEC_NX - 0.5f, fy = ty * (ASSET_SEC_NY - 1);
    if (fx < 0.f) fx = 0.f;
    int x0 = (int)fx, y0 = (int)fy;
    int x1 = x0 + 1 < ASSET_SEC_NX ? x0 + 1 : x0, y1 = y0 + 1 < ASSET_SEC_NY ? y0 + 1 : y0;
    float ax = fx - x0, ay = fy - y0;
    float s00 = a->sec[x0][y0], s10 = a->sec[x1][y0], s01 = a->sec[x0][y1], s11 = a->sec[x1][y1];
    if (s00 <= 0.f || s10 <= 0.f || (ay > 1e-4f && (s01 <= 0.f || s11 <= 0.f))) {
        // at an end bin: take the smallest non-empty neighbour rather than interpolating to 0
        float m = 1e30f; int any = 0;
        const float c4[4] = { s00, s10, ay > 1e-4f ? s01 : s00, ay > 1e-4f ? s11 : s10 };
        for (float v : c4) { if (v <= 0.f) return 0.f; if (v < m) { m = v; any = 1; } }
        return any ? m : 0.f;
    }
    float v0 = s00 * (1.f - ax) + s10 * ax, v1 = s01 * (1.f - ax) + s11 * ax;
    return v0 * (1.f - ay) + v1 * ay;
}

int asset_section_extent(const asset_t *a, float ty, float *x0, float *x1) {
    if (!a || !a->sec_ok) return 0;
    if (ty < 0.f) ty = 0.f; if (ty > 1.f) ty = 1.f;
    int l = (int)(ty * (ASSET_SEC_NY - 1) + 0.5f);
    if (a->sec_x1[l] <= a->sec_x0[l]) return 0;
    *x0 = a->sec_x0[l]; *x1 = a->sec_x1[l];
    return 1;
}