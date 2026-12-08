// mare::engine::render::Textures (see render.h): streamed textures. PNG/JPEG files decoded off
// the render thread and uploaded inside the frame's upload budget (DESIGN_JOBS.md). A caller
// asks once and polls: until the texture is resident it draws with whatever fallback it has
// (the sea uses its procedural wave map), so a slow disk costs a second of lower fidelity,
// never a stall.
//
//   IO lane      read the file
//   DECODE lane  stb_image decode to 8-bit RGB
//   MAIN lane    rhi_texture_make (GL context), then the CPU copy is freed

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <atomic>

extern "C" {
#include "textures.h"
#include "rhi.h"
#include "core/diag.h"
#include "core/jobs.h"
}
#if !defined(STBI_INCLUDE_STB_IMAGE_H)
#include "../../../ext/ext-image/ext-image/3rd/stb_image.h"
#endif

#define TEX_IDLE_FRAMES 240u   // protect recently drawn maps while other passes stream assets

namespace mare::engine::render {

class Textures {
private:
    enum { TEX_UNUSED, TEX_LOADING, TEX_READY, TEX_FAILED, TEX_EVICTED };
    typedef struct texstream_t {
        char path[512]; rhi_format_t fmt; rhi_filter_t filter; rhi_wrap_t wrap;
        int state;
        unsigned char *bytes; size_t size;      // file contents (IO -> DECODE)
        unsigned char *px; int w, h;            // decoded (DECODE -> MAIN)
        rhi_texture_t tex;
        double t0;
        size_t gpu_bytes;                       // what it costs on the GPU, mip chain included
        unsigned last_frame;                    // 0.23.5: when a draw last asked for it (LRU)
        int    evicted;                         // given back to the driver; ask again to reload
        int    reloadable;                      // 1: it came from a file and can be read again.
                                                // 0: a caller uploaded pixels it has since freed
                                                // (an asset's embedded albedo) - evicting that
                                                // one loses it for good, so we never do
        texture_source_fn source; void *source_user;   // 0.23.7 (478): pixels that can be produced again
        int    regenerated;                     // times the source brought it back
        int    gpu_retryable;
        unsigned gpu_failed_frame;
    } texstream_t;
    // Streaming jobs retain entry pointers while the render thread registers more maps.
    std::deque<texstream_t> texs; int ntexs = 0;
    size_t vram_bytes_ = 0;      // 0.23.4 (row 447): what this cache has put on the GPU
    size_t budget_ = 0;          // 0 until first use: MARE_TEX_BUDGET_MB, else 2048 MB
    unsigned frame_ = 1;         // the frame counter the LRU orders by
    int    evictions_ = 0;
    int    stuck_said_ = 0;
    bool   eviction_failed_ = false;
    unsigned eviction_failed_frame_ = 0;
    bool   eviction_pending_ = false;
    unsigned eviction_retry_frame_ = 0;
public:
    // 0.23.7: set by texture_shutdown(). A stream still in flight when the program leaves (the
    // budget keeps evicted textures re-streaming, so there nearly always is one) frees its
    // buffers and never reaches GL: before this, a run with MARE_TEX_BUDGET_MB set ended in an
    // access violation at exit, every time, since 0.23.5.
    std::atomic<bool> closing_{false};
private:

    static void tex_stage_upload(void *p);      // MAIN
    static void tex_stage_decode(void *p);      // DECODE
    static void tex_stage_read(void *p);        // IO
    static void tex_stage_source(void *p);      // DECODE

public:
    int  request(const char *path, rhi_format_t fmt, rhi_filter_t filter, rhi_wrap_t wrap);
    // 0.23.2: an image that is already decoded - an asset's embedded albedo or its derived
    // normal map - goes straight to the GPU on the calling (render) thread. `key` is the cache
    // name, so asking twice returns the same handle.
    int  from_pixels(const char *key, int w, int h, const unsigned char *rgb, rhi_format_t fmt, rhi_filter_t filter, rhi_wrap_t wrap,
                     texture_source_fn source = nullptr, void *user = nullptr);
    const rhi_texture_t *get(int handle);
    int  state(int handle);
    int  count();
    const char *path(int handle);
    void size(int handle, int *w, int *h);
    void   frame_begin();
    size_t vram() const;
    int    evictions() const;
    void   set_budget(size_t bytes);
    // Texel cost with its mip chain (4/3), by format. Called once per upload; the budget here
    // is advisory - evicting a texture needs an RHI that can destroy one, which it cannot yet
    // (rhi.h has make/update and no destroy), so this is the measurement that has to come
    // first. The number is what todo row 447's eviction will be judged against.
    static size_t cost(int w, int h, rhi_format_t fmt) {
        int bpp = (fmt == RHI_FMT_RGBA8 || fmt == RHI_FMT_SRGB8_A8) ? 4 : fmt == RHI_FMT_R32F ? 4 : 3;
        return (size_t)((double)w * h * bpp * 4.0 / 3.0);   // the mip chain is a third again
    }
    size_t budget() {
        if (!budget_) {
            const char *e = getenv("MARE_TEX_BUDGET_MB");
            budget_ = (size_t)(e ? atoi(e) : 2048) * 1024u * 1024u;
            if (budget_ < 16u * 1024u * 1024u) budget_ = 16u * 1024u * 1024u;
        }
        return budget_;
    }
    void note_resident(texstream_t *t) {
        t->gpu_bytes = cost(t->w, t->h, t->fmt);
        t->last_frame = frame_;
        t->evicted = 0;
        vram_bytes_ += t->gpu_bytes;
        if (vram_bytes_ > budget()) evict_to_budget(t);
    }
    // 0.23.5 (todo 447): give the least recently used textures back to the driver until the
    // cache is inside its budget again. `keep` is the one just uploaded - evicting it would be
    // a loop. A texture unused for TEX_IDLE_FRAMES is fair game; an evicted handle reloads
    // (a path) or waits for its owner to upload it again (pixels), which is why the entry
    // stays and only the GPU object goes.
    void evict_to_budget(const texstream_t *keep) {
        if (eviction_failed_ && frame_ - eviction_failed_frame_ < 60u) return;
        if (vram_bytes_ <= budget()) {
            eviction_failed_ = false;
            eviction_pending_ = false;
            stuck_said_ = 0;
            return;
        }
        int freed = 0;
        while (vram_bytes_ > budget()) {
            int victim = -1;
            unsigned oldest = ~0u;
            // Protect recently used maps across passes: opaque uploads run before the sea
            // has had a chance to mark its textures as used this frame.
            for (int pass = 0; pass < 2 && victim < 0; ++pass)
            for (int i = 0; i < ntexs; ++i) {
                texstream_t *t = &texs[i];
                if (t == keep || t->state != TEX_READY || t->evicted || !t->gpu_bytes) continue;
                if (!t->reloadable) continue;                   // nothing could bring it back
                if (frame_ - t->last_frame < TEX_IDLE_FRAMES) continue;
                if (t->source && pass == 0) continue;
                if (t->last_frame < oldest) { oldest = t->last_frame; victim = i; }
            }
            if (victim < 0) {
                if (eviction_failed_) eviction_failed_frame_ = frame_;
                if (!stuck_said_) {
                    stuck_said_ = 1;
                    size_t pinned = 0;
                    for (int i = 0; i < ntexs; ++i) if (texs[i].state == TEX_READY && !texs[i].reloadable) pinned += texs[i].gpu_bytes;
                    LOG_INFO("gfx", "texture cache is %.0f MB over its %.0f MB budget with nothing evictable left "
                                    "(%.0f MB was uploaded from memory and cannot be reloaded)",
                             (vram_bytes_ - budget()) / (1024.0 * 1024.0), budget() / (1024.0 * 1024.0),
                             pinned / (1024.0 * 1024.0));
                }
                break;
            }
            texstream_t *t = &texs[victim];
            rhi_texture_destroy(&t->tex);
            if (t->tex.id) {
                if (!eviction_failed_)
                    LOG_ERROR("gfx", "texture %s: GPU eviction failed; retaining handle and accounting", t->path);
                eviction_failed_ = true;
                eviction_failed_frame_ = frame_;
                break;
            }
            eviction_failed_ = false;
            vram_bytes_ -= t->gpu_bytes;
            t->gpu_bytes = 0; t->evicted = 1; t->state = TEX_EVICTED;
            ++evictions_; ++freed;
        }
        if (freed && !budget_warned) {
            budget_warned = 1;
            LOG_INFO("gfx", "texture cache over budget (%.0f MB): %d evicted, %.0f MB resident, %d entries",
                     budget() / (1024.0 * 1024.0), freed, vram_bytes_ / (1024.0 * 1024.0), ntexs);
        }
        eviction_pending_ = vram_bytes_ > budget();
        if (!eviction_pending_) stuck_said_ = 0;
        eviction_retry_frame_ = frame_;
    }
    int    budget_warned = 0;
};

Textures &textures() { static Textures t; return t; }

void Textures::tex_stage_upload(void *p) {     // MAIN
    texstream_t *t = (texstream_t *)p;
    if (mare::engine::render::textures().closing_) {               // leaving: no GL, just give the memory back
        if (t->px) stbi_image_free(t->px);
        free(t->bytes); t->px = NULL; t->bytes = NULL; t->state = TEX_FAILED;
        return;
    }
    if (t->px) {
        t->tex = rhi_texture_make(t->w, t->h, t->fmt, t->filter, t->wrap, t->px);
        stbi_image_free(t->px); t->px = NULL;
        if (t->tex.id) {
            t->gpu_retryable = 0;
            t->state = TEX_READY;
            mare::engine::render::textures().note_resident(t);
            LOG_INFO("gfx", "texture %s: %dx%d resident after %.0f ms", t->path, t->w, t->h, (diag_now() - t->t0) * 1000);
        } else {
            t->state = TEX_FAILED;
            t->gpu_retryable = t->reloadable;
            t->gpu_failed_frame = mare::engine::render::textures().frame_;
            LOG_ERROR("gfx", "texture %s: GPU upload failed", t->path);
        }
    } else {
        t->state = TEX_FAILED;
        t->gpu_retryable = 0;
        t->gpu_failed_frame = mare::engine::render::textures().frame_;
        LOG_WARN("gfx", "texture %s: not loaded (%s)", t->path, t->bytes ? "decode failed" : "cannot read");
        free(t->bytes); t->bytes = NULL;
    }
}
void Textures::tex_stage_decode(void *p) {     // DECODE
    texstream_t *t = (texstream_t *)p;
    if (t->bytes && !mare::engine::render::textures().closing_) {
        int n, want = (t->fmt == RHI_FMT_RGBA8 || t->fmt == RHI_FMT_SRGB8_A8) ? 4 : 3;   // 0.22.13: the sprite atlases carry alpha
        t->px = stbi_load_from_memory(t->bytes, (int)t->size, &t->w, &t->h, &n, want);
        if (!t->px) LOG_WARN("gfx", "texture %s: %s", t->path, stbi_failure_reason());
        free(t->bytes); t->bytes = NULL; t->size = 0;
    }
    jobs_submit(JOB_LANE_MAIN, tex_stage_upload, t, 0);
}
void Textures::tex_stage_read(void *p) {       // IO
    texstream_t *t = (texstream_t *)p;
    FILE *f = mare::engine::render::textures().closing_ ? NULL : fopen(t->path, "rb");
    if (f) {
        fseek(f, 0, SEEK_END); long len = ftell(f); fseek(f, 0, SEEK_SET);
        if (len > 0) { t->bytes = (unsigned char *)malloc((size_t)len); t->size = fread(t->bytes, 1, (size_t)len, f); }
        fclose(f);
    }
    jobs_submit(JOB_LANE_DECODE, tex_stage_decode, t, 0);
}

void Textures::tex_stage_source(void *p) {
    texstream_t *t = (texstream_t *)p;
    if (!textures().closing_) {
        int w = 0, h = 0;
        t->px = t->source(t->source_user, &w, &h);
        if (t->px && w == t->w && h == t->h) {
            ++t->regenerated;
        } else {
            LOG_WARN("gfx", "texture %s: its source could not restore %dx%d pixels (returned %dx%d)",
                     t->path, t->w, t->h, w, h);
            free(t->px); t->px = NULL;
        }
    }
    jobs_submit(JOB_LANE_MAIN, tex_stage_upload, t, 0);
}

int Textures::request(const char *path, rhi_format_t fmt, rhi_filter_t filter, rhi_wrap_t wrap) {
    for (int i = 0; i < ntexs; ++i) if (!strcmp(texs[i].path, path)) return i;
    texs.emplace_back();
    texstream_t *t = &texs.back();
    memset(t, 0, sizeof *t);
    snprintf(t->path, sizeof t->path, "%s", path);
    t->fmt = fmt; t->filter = filter; t->wrap = wrap; t->state = TEX_LOADING; t->t0 = diag_now();
    t->reloadable = 1;                       // it is a file: it can always be read again
    jobs_submit(JOB_LANE_IO, tex_stage_read, t, 0);
    return ntexs++;
}
int Textures::from_pixels(const char *key, int w, int h, const unsigned char *rgb, rhi_format_t fmt, rhi_filter_t filter, rhi_wrap_t wrap,
                          texture_source_fn source, void *user) {
    for (int i = 0; i < ntexs; ++i) if (!strcmp(texs[i].path, key)) {
        texstream_t *t = &texs[i];
        if (t->state == TEX_FAILED && !closing_ && rgb && w == t->w && h == t->h &&
            fmt == t->fmt && filter == t->filter && wrap == t->wrap &&
            frame_ - t->gpu_failed_frame >= 60u) {
            t->tex = rhi_texture_make(w, h, fmt, filter, wrap, rgb);
            if (t->tex.id) {
                t->gpu_retryable = 0;
                t->state = TEX_READY;
                note_resident(t);
                LOG_INFO("gfx", "texture %s: GPU upload retry from retained pixels succeeded", key);
            } else {
                t->gpu_retryable = t->reloadable;
                t->gpu_failed_frame = frame_;
                LOG_ERROR("gfx", "texture %s: GPU upload retry from retained pixels failed", key);
            }
        }
        return i;
    }
    if (!rgb || w <= 0 || h <= 0) return -1;
    texs.emplace_back();
    texstream_t *t = &texs.back();
    memset(t, 0, sizeof *t);
    snprintf(t->path, sizeof t->path, "%s", key);
    t->fmt = fmt; t->filter = filter; t->wrap = wrap; t->t0 = diag_now(); t->w = w; t->h = h;
    t->reloadable = source != nullptr;       // the caller's pixels; without a source we cannot get them back
    t->source = source; t->source_user = user;
    t->tex = rhi_texture_make(w, h, fmt, filter, wrap, rgb);
    if (t->tex.id) {
        t->state = TEX_READY;
        note_resident(t);
        LOG_INFO("gfx", "texture %s: %dx%d resident from memory", key, w, h);
    } else {
        t->state = TEX_FAILED;
        t->gpu_retryable = t->reloadable;
        t->gpu_failed_frame = frame_;
        LOG_ERROR("gfx", "texture %s: GPU upload failed", key);
    }
    return ntexs++;
}
const rhi_texture_t *Textures::get(int handle) {
    if (handle < 0 || handle >= ntexs) return NULL;
    texstream_t *t = &texs[handle];
    if (t->state == TEX_FAILED && t->gpu_retryable && !closing_ &&
        frame_ - t->gpu_failed_frame >= 60u) {
        t->gpu_retryable = 0;
        t->state = TEX_EVICTED;
    }
    if (t->state == TEX_EVICTED && t->reloadable && t->source) {        // 0.23.7 (478): pixels its owner can produce again
        t->state = TEX_LOADING; t->evicted = 0; t->t0 = diag_now();
        jobs_submit(JOB_LANE_DECODE, tex_stage_source, t, 0);
    }
    if (t->state == TEX_EVICTED && t->reloadable) {                     // a file can come back on its own
        t->state = TEX_LOADING; t->evicted = 0; t->t0 = diag_now();
        jobs_submit(JOB_LANE_IO, tex_stage_read, t, 0);
        return NULL;
    }
    if (t->state != TEX_READY) return NULL;
    t->last_frame = frame_;                      // this is what the LRU orders by
    return &t->tex;
}
void texture_cache_close(void) {
    Textures &c = textures();
    c.closing_.store(true, std::memory_order_release);
}
void Textures::frame_begin() {
    ++frame_; budget_warned = 0;
    if (eviction_pending_ && frame_ - eviction_retry_frame_ >= 60u) evict_to_budget(nullptr);
}
size_t Textures::vram() const { return vram_bytes_; }
int Textures::evictions() const { return evictions_; }
void Textures::set_budget(size_t b) {
    budget_ = b;
    if (vram_bytes_ > budget()) {
        if (!eviction_pending_) eviction_retry_frame_ = frame_ - 60u;
        eviction_pending_ = true;
    } else {
        eviction_pending_ = false;
        eviction_failed_ = false;
        stuck_said_ = 0;
    }
}

int Textures::state(int handle) { return handle < 0 || handle >= ntexs ? TEX_FAILED : texs[handle].state; }
int Textures::count() { return ntexs; }
const char *Textures::path(int handle) { return handle < 0 || handle >= ntexs ? "" : texs[handle].path; }
void Textures::size(int handle, int *w, int *h) { int ok = handle >= 0 && handle < ntexs && texs[handle].state == TEX_READY; if (w) *w = ok ? texs[handle].w : 0; if (h) *h = ok ? texs[handle].h : 0; }

} // namespace mare::engine::render

// C ABI (render.h) for the unported callers
extern "C" {
int  texture_request(const char *path, rhi_format_t fmt, rhi_filter_t filter, rhi_wrap_t wrap) { return mare::engine::render::textures().request(path, fmt, filter, wrap); }
size_t texture_vram_bytes(void) { return mare::engine::render::textures().vram(); }
void   texture_frame_begin(void) { mare::engine::render::textures().frame_begin(); }
void   texture_set_budget(size_t bytes) { mare::engine::render::textures().set_budget(bytes); }
int    texture_evictions(void) { return mare::engine::render::textures().evictions(); }
void   texture_shutdown(void) { mare::engine::render::texture_cache_close(); }
int  texture_from_pixels(const char *key, int w, int h, const unsigned char *rgb, rhi_format_t fmt, rhi_filter_t filter, rhi_wrap_t wrap) { return mare::engine::render::textures().from_pixels(key, w, h, rgb, fmt, filter, wrap); }
int  texture_from_pixels_src(const char *key, int w, int h, const unsigned char *rgb, rhi_format_t fmt, rhi_filter_t filter, rhi_wrap_t wrap,
                             texture_source_fn source, void *user) { return mare::engine::render::textures().from_pixels(key, w, h, rgb, fmt, filter, wrap, source, user); }
const rhi_texture_t *texture_get(int handle) { return mare::engine::render::textures().get(handle); }
int  texture_state(int handle) { return mare::engine::render::textures().state(handle); }
int  texture_count(void) { return mare::engine::render::textures().count(); }
const char *texture_path(int handle) { return mare::engine::render::textures().path(handle); }
void texture_size(int handle, int *w, int *h) { mare::engine::render::textures().size(handle, w, h); }
}
