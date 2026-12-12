// mare::engine::render::GlDevice - the OpenGL 3 backend for the RHI (rhi.h). 0.23.7: in the
// engine (render/backends), on glad directly. Relies on v3's context: compatibility GL on
// Windows/Linux, 3.2 core on macOS, hence the attribute-by-name binding and no layout
// qualifiers (see glsl.h). The C ABI in rhi.h shims onto the device singleton; the Vulkan and
// DX12 backends of the rewrite plan (T4/T8) will join it behind an abstract rhi::Device.

// 0.23.7 (todo 475): GL through glad directly - compiled once in glad_impl.c, loaded by
// rhi_gl_load() - no framework in between.
#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#endif
#include "ext/ext-3rd/ext-0/ext-3rd/ext-glad/3rd/glad.h"

#include <cstring>
#include <cstdlib>
#include <cstdio>
#include <climits>
#include <limits>
#include <new>
#include <string>
#include <unordered_map>
#include <vector>

#include "render/rhi_device.hh"
#include "rhi_backends.h"

extern "C" {
#include "render/glsl.h"
#include "core/diag.h"
#include "core/util.h"
}

namespace mare::engine::render {

namespace {
class TextureBindingScope {
    GLint binding_ = 0, unpack_alignment_ = 4;
public:
    TextureBindingScope() {
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &binding_);
        glGetIntegerv(GL_UNPACK_ALIGNMENT, &unpack_alignment_);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    }
    ~TextureBindingScope() {
        glBindTexture(GL_TEXTURE_2D, (GLuint)binding_);
        glPixelStorei(GL_UNPACK_ALIGNMENT, unpack_alignment_);
    }
};
class FramebufferBindingScope {
    GLint draw_ = 0, read_ = 0;
public:
    FramebufferBindingScope() {
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw_);
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read_);
    }
    ~FramebufferBindingScope() {
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)draw_);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read_);
    }
};
}

// Anisotropic filtering (DESIGN_VISUAL.md step 2). Everything in this game is seen at a
// grazing angle: the sea stretches to the horizon, roofs and roads lie almost edge-on under a
// 12-28 degree camera. Trilinear filtering picks one mip level per pixel from the *largest*
// axis of the footprint, so those surfaces take a far blurrier mip than they need and the sea's
// ripples smear into grey a few units out. Anisotropy samples along the footprint instead.
// The extension is in core GL since 4.6 and present as EXT_texture_filter_anisotropic on
// everything older that matters; when it is missing the textures are plain trilinear.
#ifndef GL_TEXTURE_MAX_ANISOTROPY
#define GL_TEXTURE_MAX_ANISOTROPY 0x84FE
#endif
#ifndef GL_MAX_TEXTURE_MAX_ANISOTROPY
#define GL_MAX_TEXTURE_MAX_ANISOTROPY 0x84FF
#endif
#define RHI_ANISO_TRACK 128
#define RHI_GPU_LAG 4
struct gpu_scope_t {
    std::string name;
    unsigned q[RHI_GPU_LAG] = {};
    int issued[RHI_GPU_LAG] = {};
    uint64_t serial[RHI_GPU_LAG] = {}, latest = 0;
    float ms = 0;
};

class GlDevice : public rhi::Device {
public:
    const char *backend_name() override { return "gl"; }
    int gameplay_supported() override { return 1; }
    // --- the whole former file-scope state, same names so the bodies read unchanged
    float rhi_aniso_max = 0, rhi_aniso = 0;    // driver maximum, and what we ask for
    // Mipmapped textures made so far, so the dashboard knob can re-apply the level to textures
    // that already exist (the parameter is per texture object, set at creation).
    unsigned rhi_aniso_tex[RHI_ANISO_TRACK] = {}; int rhi_aniso_ntex = 0;
    std::unordered_map<unsigned, size_t> rhi_mip_extra_bytes;
    std::unordered_map<unsigned, size_t> geometry_vertex_bytes;
    rhi_mem_t rhi_mem = {};
    unsigned rhi_bound_vao = 0;      // avoid redundant binds in per-chunk loops
    int rhi_bound_patches = 0;       // the bound pipeline tessellates: draw issues GL_PATCHES
    int rhi_bound_lines = 0;         // the bound pipeline takes a line list (a geometry stage expands it)
    rhi_stats_t rhi_stats = {};
    gpu_scope_t gpu_scopes[RHI_GPU_SCOPES] = {};
    int gpu_nscopes = 0, gpu_open = -1, gpu_supported = -1;
    int tess_supported = -1, geometry_supported = -1;
    unsigned gpu_frame = 0, gpu_open_slot = 0;
    uint64_t gpu_serial = 0;
    int occq_target = 0;
    bool frame_open = false;
    bool context_lost = false;
    bool reset_supported = false;
    int     pending_texture_errors = 0;
    int pending_gpu_errors = 0;
    bool recovery_supported() override { return reset_supported; }
    bool probe_reset_support() {
        if (!glGetGraphicsResetStatus || !glGetIntegerv || !glGetError) return false;
        if (!release_errors("before checking GL reset support")) return false;
        GLint strategy = 0;
        glGetIntegerv(GL_RESET_NOTIFICATION_STRATEGY, &strategy);
        return release_errors("checking GL reset support") && strategy == GL_LOSE_CONTEXT_ON_RESET;
    }
    bool device_lost() override {
        if (!context_lost && glGetGraphicsResetStatus &&
            glGetGraphicsResetStatus() != GL_NO_ERROR) {
            context_lost = true;
            LOG_ERROR("rhi", "GL: graphics context reset detected");
        }
        return context_lost;
    }
    bool init_checked() override {
        if (!glGetString || !glGetString(GL_VERSION)) {
            LOG_ERROR("rhi", "GL: no current context during checked initialization");
            return false;
        }
        context_lost = false;
        if (!probe_reset_support()) {
            LOG_ERROR("rhi", "GL: replacement context cannot report graphics resets");
            return false;
        }
        if (device_lost()) return false;
        init();
        return !device_lost();
    }
    bool release_errors(const char *where) {
        GLenum error;
        bool ok = true;
        for (int i = 0; i < 8 && (error = glGetError()) != GL_NO_ERROR; ++i) {
            LOG_ERROR("rhi", "GL: error 0x%04x %s", (unsigned)error, where);
            ok = false;
        }
        return ok;
    }

    float anisotropy() { return rhi_aniso; }
    float anisotropy_max() { return rhi_aniso_max; }
    void set_anisotropy(float level) {
    if (rhi_aniso_max < 2.f) return;
    TextureBindingScope binding;
    rhi_aniso = clampf(level, 1.f, rhi_aniso_max);
    for (int i = 0; i < rhi_aniso_ntex; ++i) {
        glBindTexture(GL_TEXTURE_2D, rhi_aniso_tex[i]);
        glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY, rhi_aniso);
    }
}

void init() {
    frame_open = false;
    pending_texture_errors = 0;
    pending_gpu_errors = 0;
    // context is created by v3's app_create; query what the driver offers
    for (int i = 0; i < 8 && glGetError() != GL_NO_ERROR; ++i) {}
    reset_supported = probe_reset_support();
    GLfloat m = 0; glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY, &m);
    if (glGetError() || m < 2.f) { rhi_aniso_max = rhi_aniso = 1.f; LOG_WARN("gpu", "anisotropic filtering unsupported: textures stay trilinear"); return; }
    rhi_aniso_max = m; rhi_aniso = m;
    const char *e = getenv("MARE_ANISO");
    if (e) { rhi_aniso = clampf((float)atof(e), 1.f, m); LOG_INFO("gpu", "anisotropic filtering pinned to %.0fx of %.0fx (MARE_ANISO)", rhi_aniso, m); }
    else LOG_INFO("gpu", "anisotropic filtering %.0fx (driver maximum)", rhi_aniso);
}
const char *info() {
    static char buf[256];
    snprintf(buf, sizeof buf, "%s | %s", (const char*)glGetString(GL_RENDERER), (const char*)glGetString(GL_VERSION));
    return buf;
}
int check_errors(const char *where) {
    int n = pending_texture_errors;
    pending_texture_errors = 0;
    n = n > INT_MAX - pending_gpu_errors ? INT_MAX : n + pending_gpu_errors;
    pending_gpu_errors = 0;
    GLenum e;
    int drained = 0;
    while (drained < 8 && (e = glGetError()) != GL_NO_ERROR) {
        LOG_ERROR("rhi", "GL error 0x%04x after %s", (unsigned)e, where);
        ++drained;
    }
    n = n > INT_MAX - drained ? INT_MAX : n + drained;
    return n;
}

int texture_collect_errors(const char *where) {
    GLenum e;
    int n = 0;
    while (n < 8 && (e = glGetError()) != GL_NO_ERROR) {
        LOG_ERROR("rhi", "GL error 0x%04x after %s", (unsigned)e, where);
        ++n;
    }
    pending_texture_errors = pending_texture_errors > INT_MAX - n ? INT_MAX : pending_texture_errors + n;
    return n;
}

rhi_frame_result_t frame_begin(int w, int h, float r, float g, float b) override {
    if (frame_open) {
        LOG_ERROR("rhi", "GL: frame_begin called before frame_end");
        return RHI_FRAME_ERROR;
    }
    if (device_lost()) return RHI_FRAME_ERROR;
    if (w <= 0 || h <= 0) return RHI_FRAME_SKIPPED;
    frame_open = true;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, w, h);
    glDepthMask(GL_TRUE);   // a pipeline with depth_write 0 may be the last bound: clear needs the mask on
    glClearColor(r, g, b, 1); glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST); glDepthFunc(GL_LEQUAL); glDisable(GL_CULL_FACE);
    return RHI_FRAME_READY;
}
rhi_frame_result_t frame_end() override {
    if (!frame_open) {
        LOG_ERROR("rhi", "GL: frame_end called without an open frame");
        return RHI_FRAME_ERROR;
    }
    if (device_lost()) { frame_open = false; return RHI_FRAME_ERROR; }
    if (gpu_open >= 0) {
        LOG_ERROR("rhi", "GL: frame_end called with an open GPU scope");
        if (pending_gpu_errors < INT_MAX) ++pending_gpu_errors;
        return RHI_FRAME_ERROR;
    }
    frame_open = false;
    return RHI_FRAME_READY;
}

// ---------------------------------------------------------------------------
// GPU memory accounting (what we allocated, not what the driver committed)

rhi_mem_t memory() { rhi_mem_t result = rhi_mem; result.geometry_breakdown_supported = 1; return result; }

static size_t format_bpp(rhi_format_t f) {
    switch (f) {
    case RHI_FMT_R32F: return 4;
    case RHI_FMT_RGB8: case RHI_FMT_SRGB8: return 3;
    case RHI_FMT_RGBA8: case RHI_FMT_SRGB8_A8: case RHI_FMT_DEPTH24: return 4;
    case RHI_FMT_RGBA16F: return 8;
    default: return 4;
    }
}

// ---------------------------------------------------------------------------
// render targets

// render-target images are accounted under `targets`, not `textures`: rhi_texture_make has
// already counted them, so move the bytes across rather than counting them twice
void mem_reclassify_as_target(size_t bytes, int ntex) {
    rhi_mem.textures -= bytes; rhi_mem.ntextures -= ntex;
    rhi_mem.targets  += bytes;
}

rhi_target_t make_target(int w, int h, rhi_format_t color_fmt, bool with_depth, bool depth_only) {
    texture_collect_errors("before render target creation");
    if (w < 1) w = 1; if (h < 1) h = 1;
    const size_t bpp = depth_only ? 4 : format_bpp(color_fmt) + (with_depth ? 4 : 0);
    if ((!depth_only && color_fmt != RHI_FMT_RGBA8 && color_fmt != RHI_FMT_SRGB8_A8 &&
         color_fmt != RHI_FMT_RGB8 && color_fmt != RHI_FMT_SRGB8 &&
         color_fmt != RHI_FMT_R32F && color_fmt != RHI_FMT_RGBA16F) ||
        (size_t)w > std::numeric_limits<size_t>::max() / bpp / (size_t)h) {
        LOG_ERROR("rhi", "GL: invalid render target format or dimensions (%dx%d format %d)", w, h, color_fmt);
        if (pending_texture_errors < INT_MAX) ++pending_texture_errors;
        return {};
    }
    FramebufferBindingScope binding;
    rhi_target_t t = { .w = w, .h = h };
    const auto discard = [&] {
        if (t.fbo) glDeleteFramebuffers(1, &t.fbo);
        texture_destroy(&t.color);
        texture_destroy(&t.depth);
        texture_collect_errors("failed render target cleanup");
    };
    if (!depth_only) {
        t.color = texture_make(w, h, color_fmt, RHI_FILTER_LINEAR, RHI_WRAP_CLAMP, nullptr);
        if (!t.color.id) { discard(); return {}; }
    }
    if (with_depth) {
        t.depth = texture_make(w, h, RHI_FMT_DEPTH24,
                              depth_only ? RHI_FILTER_LINEAR : RHI_FILTER_NEAREST, RHI_WRAP_CLAMP, nullptr);
        if (!t.depth.id) { discard(); return {}; }
    }
    if (depth_only) {
        TextureBindingScope texture_binding;
        glBindTexture(GL_TEXTURE_2D, t.depth.id);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
    }
    int errors = texture_collect_errors("render target attachment parameters");
    if (!errors) {
        glGenFramebuffers(1, &t.fbo);
        errors += texture_collect_errors("render target framebuffer name");
    }
    if (!errors && t.fbo) {
        glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
        if (t.color.id)
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.color.id, 0);
        if (t.depth.id)
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, t.depth.id, 0);
        if (depth_only) { glDrawBuffer(GL_NONE); glReadBuffer(GL_NONE); }
        errors += texture_collect_errors("render target attachments");
    }
    GLenum status = t.fbo && !errors ? glCheckFramebufferStatus(GL_FRAMEBUFFER) : 0;
    errors += texture_collect_errors("render target completeness");
    if (errors || !t.fbo || status != GL_FRAMEBUFFER_COMPLETE) {
        if (!errors && pending_texture_errors < INT_MAX) ++pending_texture_errors;
        LOG_ERROR("rhi", "GL: render target %dx%d format %d creation failed (framebuffer 0x%04x)",
                  w, h, color_fmt, (unsigned)status);
        discard();
        return {};
    }
    mem_reclassify_as_target((size_t)w * h * bpp, depth_only ? 1 : with_depth ? 2 : 1);
    return t;
}
rhi_target_t target_make(int w, int h, rhi_format_t color_fmt, int with_depth) {
    return make_target(w, h, color_fmt, with_depth != 0, false);
}
rhi_target_t target_depth_make(int w, int h) {
    return make_target(w, h, RHI_FMT_DEPTH24, true, true);
}
void target_clear_depth(const rhi_target_t *t) {
    glBindFramebuffer(GL_FRAMEBUFFER, t->fbo);
    glViewport(0, 0, t->w, t->h);
    glDepthMask(GL_TRUE);
    glClear(GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST); glDepthFunc(GL_LEQUAL); glDisable(GL_CULL_FACE);
}
void viewport(int x, int y, int w, int h) { glViewport(x, y, w, h); }
void scissor(int x, int y, int w, int h) { glEnable(GL_SCISSOR_TEST); glScissor(x, y, w, h); }
void scissor_off() { glDisable(GL_SCISSOR_TEST); }
void target_snapshot(const rhi_target_t *t, rhi_texture_t *dst) {
    if (dst->id && (dst->w != t->w || dst->h != t->h || dst->fmt != t->color.fmt ||
                    rhi_mip_extra_bytes.find(dst->id) != rhi_mip_extra_bytes.end())) texture_destroy(dst);
    if (!dst->id) *dst = texture_make(t->w, t->h, t->color.fmt, RHI_FILTER_LINEAR, RHI_WRAP_CLAMP, 0);
    glActiveTexture(GL_TEXTURE0 + 7); glBindTexture(GL_TEXTURE_2D, dst->id);
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, t->w, t->h);
}
// The target's depth, copied the same way (0.22.4). The water used to sample the *live* depth
// attachment it was writing into - a feedback loop that handed it its own freshly written
// depth from the patches drawn before, so the refraction thickness read as zero in tiles and
// along patch borders and the staged battle's sea was ruled into sky-coloured blocks.
int target_snapshot_depth(const rhi_target_t *t, rhi_texture_t *dst) override {
    if (!t || !dst || !t->fbo || !t->depth.id ||
        (dst->id && (dst->id == t->color.id || dst->id == t->depth.id))) {
        LOG_ERROR("rhi", "GL depth snapshot requires a target, depth attachment and separate destination");
        return 0;
    }
    GLint read_target = 0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read_target);
    if ((GLuint)read_target != t->fbo) {
        LOG_ERROR("rhi", "GL depth snapshot requires the active read target");
        return 0;
    }
    if (dst->id && (dst->w != t->w || dst->h != t->h || dst->fmt != RHI_FMT_DEPTH24 ||
                    rhi_mip_extra_bytes.find(dst->id) != rhi_mip_extra_bytes.end())) texture_destroy(dst);
    if (!dst->id) *dst = texture_make(t->w, t->h, RHI_FMT_DEPTH24, RHI_FILTER_NEAREST, RHI_WRAP_CLAMP, 0);
    if (!dst->id) {
        LOG_ERROR("rhi", "GL depth snapshot destination creation failed");
        return 0;
    }
    glActiveTexture(GL_TEXTURE0 + 7); glBindTexture(GL_TEXTURE_2D, dst->id);
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, t->w, t->h);
    return check_errors("depth snapshot") == 0;
}

void target_free(rhi_target_t *t) {
    if (!t) return;
    const bool lost = device_lost();
    if (!lost && !release_errors("before target release")) return;
    if (t->fbo && !lost) glDeleteFramebuffers(1, &t->fbo);
    if (t->color.id && !lost) glDeleteTextures(1, &t->color.id);
    if (t->depth.id && !lost) glDeleteTextures(1, &t->depth.id);
    if (!lost && !release_errors("releasing target")) return;
    if (t->color.id) rhi_mem.targets -= (size_t)t->color.w * t->color.h * format_bpp(t->color.fmt);
    if (t->depth.id) rhi_mem.targets -= (size_t)t->depth.w * t->depth.h * format_bpp(t->depth.fmt);
    memset(t, 0, sizeof *t);
}
void target_begin(const rhi_target_t *t, float r, float g, float b) {
    glBindFramebuffer(GL_FRAMEBUFFER, t->fbo);
    glViewport(0, 0, t->w, t->h);
    glDepthMask(GL_TRUE);
    glClearColor(r, g, b, 1); glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST); glDepthFunc(GL_LEQUAL); glDisable(GL_CULL_FACE);
}
void target_resume(const rhi_target_t *t) {
    glBindFramebuffer(GL_FRAMEBUFFER, t->fbo);
    glViewport(0, 0, t->w, t->h);
    glDepthMask(GL_TRUE);
    glEnable(GL_DEPTH_TEST); glDepthFunc(GL_LEQUAL); glDisable(GL_CULL_FACE);
}
void backbuffer(int w, int h) {
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, w, h);
}
int read_pixels(int x, int y, int w, int h, unsigned char *rgba) override {
    if (!rgba || w <= 0 || h <= 0) return 0;
    glReadPixels(x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    return 1;
}
int read_pixels_supported() override { return 1; }
#ifdef MARE_EXPERIMENTAL_NATIVE_GAME_PASSES
int backbuffer_capture_read(int w, int h, unsigned char *rgba, size_t bytes) {
    if (frame_open || w <= 0 || h <= 0 || !rgba ||
        (size_t)w > std::numeric_limits<size_t>::max() / 4 / (size_t)h ||
        bytes < (size_t)w * (size_t)h * 4) {
        LOG_ERROR("rhi", "GL: invalid pre-swap backbuffer probe read");
        return 0;
    }
    if (check_errors("before GL backbuffer probe")) return 0;
    GLint old_read = 0, pack_buffer = 0, alignment = 0, row_length = 0, skip_rows = 0, skip_pixels = 0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &old_read);
    glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pack_buffer);
    glGetIntegerv(GL_PACK_ALIGNMENT, &alignment);
    glGetIntegerv(GL_PACK_ROW_LENGTH, &row_length);
    glGetIntegerv(GL_PACK_SKIP_ROWS, &skip_rows);
    glGetIntegerv(GL_PACK_SKIP_PIXELS, &skip_pixels);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    GLint old_buffer = 0, double_buffer = 0;
    glGetIntegerv(GL_READ_BUFFER, &old_buffer);
    glGetIntegerv(GL_DOUBLEBUFFER, &double_buffer);
    GLint red = 0, green = 0, blue = 0, alpha = 0;
    glGetFramebufferAttachmentParameteriv(GL_READ_FRAMEBUFFER, GL_BACK_LEFT, GL_FRAMEBUFFER_ATTACHMENT_RED_SIZE, &red);
    glGetFramebufferAttachmentParameteriv(GL_READ_FRAMEBUFFER, GL_BACK_LEFT, GL_FRAMEBUFFER_ATTACHMENT_GREEN_SIZE, &green);
    glGetFramebufferAttachmentParameteriv(GL_READ_FRAMEBUFFER, GL_BACK_LEFT, GL_FRAMEBUFFER_ATTACHMENT_BLUE_SIZE, &blue);
    glGetFramebufferAttachmentParameteriv(GL_READ_FRAMEBUFFER, GL_BACK_LEFT, GL_FRAMEBUFFER_ATTACHMENT_ALPHA_SIZE, &alpha);
    const bool valid = double_buffer && red == 8 && green == 8 && blue == 8 && alpha == 8;
    std::vector<unsigned char> pixels;
    if (valid) {
        pixels.resize((size_t)w * (size_t)h * 4);
        glReadBuffer(GL_BACK);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glPixelStorei(GL_PACK_ROW_LENGTH, 0);
        glPixelStorei(GL_PACK_SKIP_ROWS, 0);
        glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
        glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    }
    glPixelStorei(GL_PACK_ALIGNMENT, alignment);
    glPixelStorei(GL_PACK_ROW_LENGTH, row_length);
    glPixelStorei(GL_PACK_SKIP_ROWS, skip_rows);
    glPixelStorei(GL_PACK_SKIP_PIXELS, skip_pixels);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)pack_buffer);
    glReadBuffer((GLenum)old_buffer);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)old_read);
    if (check_errors("GL backbuffer probe") || !valid) {
        LOG_ERROR("rhi", "GL: unsupported backbuffer format or pre-swap read failed");
        return 0;
    }
    const size_t row = (size_t)w * 4;
    for (int y = 0; y < h; ++y)
        std::memcpy(rgba + (size_t)y * row, pixels.data() + (size_t)(h - 1 - y) * row, row);
    return 1;
}
#endif
int target_read_rgba8(const rhi_target_t *t, unsigned char *rgba, size_t bytes) override {
    if (frame_open || !t || !t->fbo || !t->color.id || t->color.fmt != RHI_FMT_RGBA8 ||
        t->w <= 0 || t->h <= 0 || !rgba ||
        (size_t)t->w > std::numeric_limits<size_t>::max() / 4 / (size_t)t->h ||
        bytes < (size_t)t->w * (size_t)t->h * 4 || !glIsFramebuffer(t->fbo) ||
        !glIsTexture(t->color.id)) {
        LOG_ERROR("rhi", "GL: invalid RGBA8 target readback");
        return 0;
    }
    if (check_errors("before RGBA8 target readback")) return 0;
    GLint old_read = 0, old_texture = 0, pack_buffer = 0, alignment = 0, row_length = 0, skip_rows = 0, skip_pixels = 0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &old_read);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &old_texture);
    glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pack_buffer);
    glGetIntegerv(GL_PACK_ALIGNMENT, &alignment);
    glGetIntegerv(GL_PACK_ROW_LENGTH, &row_length);
    glGetIntegerv(GL_PACK_SKIP_ROWS, &skip_rows);
    glGetIntegerv(GL_PACK_SKIP_PIXELS, &skip_pixels);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, t->fbo);
    GLint old_buffer = 0, attachment_type = 0, attachment = 0, width = 0, height = 0, internal_format = 0;
    glGetIntegerv(GL_READ_BUFFER, &old_buffer);
    glGetFramebufferAttachmentParameteriv(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                          GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &attachment_type);
    glGetFramebufferAttachmentParameteriv(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                          GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &attachment);
    glBindTexture(GL_TEXTURE_2D, t->color.id);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &internal_format);
    const bool valid = attachment_type == GL_TEXTURE && (unsigned)attachment == t->color.id &&
                       width == t->w && height == t->h && internal_format == GL_RGBA8 &&
                       glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    std::vector<unsigned char> pixels;
    if (valid) {
        pixels.resize((size_t)t->w * (size_t)t->h * 4);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glPixelStorei(GL_PACK_ROW_LENGTH, 0);
        glPixelStorei(GL_PACK_SKIP_ROWS, 0);
        glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
        glReadPixels(0, 0, t->w, t->h, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    }
    glPixelStorei(GL_PACK_ALIGNMENT, alignment);
    glPixelStorei(GL_PACK_ROW_LENGTH, row_length);
    glPixelStorei(GL_PACK_SKIP_ROWS, skip_rows);
    glPixelStorei(GL_PACK_SKIP_PIXELS, skip_pixels);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)pack_buffer);
    glBindTexture(GL_TEXTURE_2D, (GLuint)old_texture);
    glReadBuffer((GLenum)old_buffer);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)old_read);
    if (check_errors("RGBA8 target readback") || !valid) {
        LOG_ERROR("rhi", "GL: RGBA8 target attachment does not match the requested target or readback failed");
        return 0;
    }
    const size_t row = (size_t)t->w * 4;
    for (int y = 0; y < t->h; ++y)
        std::memcpy(rgba + (size_t)y * row, pixels.data() + (size_t)(t->h - 1 - y) * row, row);
    return 1;
}
void read_depth(const rhi_target_t *t, float *depth) {
    glBindFramebuffer(GL_FRAMEBUFFER, t->fbo);
    glReadPixels(0, 0, t->w, t->h, GL_DEPTH_COMPONENT, GL_FLOAT, depth);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

// ---------------------------------------------------------------------------
// pipelines

#ifndef GL_TESS_CONTROL_SHADER
#define GL_TESS_CONTROL_SHADER 0x8E88
#define GL_TESS_EVALUATION_SHADER 0x8E87
#define GL_PATCH_VERTICES 0x8E72
#define GL_PATCHES 0x000E
#endif
int tessellation_supported() {
    if (tess_supported < 0) {
        const char *e = getenv("MARE_TESS");
        tess_supported = GLAD_GL_VERSION_4_0 && glPatchParameteri && glCreateShader ? 1 : 0;
        if (e && !atoi(e)) tess_supported = 0;
        LOG_INFO("gpu", "tessellation %s%s", tess_supported ? "available (GL 4.0)" : "unavailable", e && !atoi(e) ? " (disabled by MARE_TESS=0)" : "");
    }
    return tess_supported;
}
#ifndef GL_GEOMETRY_SHADER
#define GL_GEOMETRY_SHADER 0x8DD9
#endif
// Geometry stage: core since GL 3.2. MARE_GEOM=0 forces the vertex-only fallbacks (the rig's
// cordage goes back to fixed-width quads), which is the A/B for the screen-space ropes.
int geometry_shader_supported() {
    if (geometry_supported < 0) {
        const char *e = getenv("MARE_GEOM");
        geometry_supported = (GLAD_GL_VERSION_3_2 || GLAD_GL_VERSION_4_0) && glCreateShader ? 1 : 0;
        if (e && !atoi(e)) geometry_supported = 0;
        LOG_INFO("gpu", "geometry stage %s%s", geometry_supported ? "available (GL 3.2)" : "unavailable", e && !atoi(e) ? " (disabled by MARE_GEOM=0)" : "");
    }
    return geometry_supported;
}
void set_f1(int loc, float x)                            { glUniform1f(loc, x); }
void set_f2(int loc, float x, float y)                   { glUniform2f(loc, x, y); }
void set_f3(int loc, float x, float y, float z)          { glUniform3f(loc, x, y, z); }
void set_f4(int loc, float x, float y, float z, float w) { glUniform4f(loc, x, y, z, w); }
void set_i1(int loc, int x)                              { glUniform1i(loc, x); }
void set_mat4(int loc, const float *m16)                 { glUniformMatrix4fv(loc, 1, GL_FALSE, m16); }
void set_f3v(int loc, const float *v, int n)             { glUniform3fv(loc, n, v); }
void set_f4v(int loc, const float *v, int n)             { glUniform4fv(loc, n, v); }
void set_f1v(int loc, const float *v, int n)             { glUniform1fv(loc, n, v); }
// the framework's shader() helper knows vertex/fragment/geometry only; tessellation stages
// compile here, with the same source dump on failure
static unsigned stage(GLenum type, int n, const char **src, const char *what) {
    LOG_DEBUG("rhi", "compiling %s stage (%d chars)", what, (int)strlen(src[n-1]));
    GLuint id = glCreateShader(type);
    if (!id) LOG_FATAL("rhi", "glCreateShader(%s) returned 0: GL error 0x%04x", what, (unsigned)glGetError());
    glShaderSource(id, n, src, NULL); glCompileShader(id);
    GLint ok; glGetShaderiv(id, GL_COMPILE_STATUS, &ok);
    if (!ok) { char log[2048]; glGetShaderInfoLog(id, sizeof log, NULL, log); LOG_FATAL("rhi", "%s shader failed: %s", what, log); }
    return id;
}

rhi_pipeline_t pipeline_make(const rhi_pipeline_desc_t *d) {
    rhi_pipeline_t p = { .depth_test = d->depth_test, .depth_write = d->depth_write, .blend = d->blend };
    p.lines = d->lines;
    int tess = d->tcs && d->tes, geom = d->gs != NULL;
    if (tess && !tessellation_supported()) {
        LOG_ERROR("rhi", "GL: tessellation pipeline requires an enabled GL 4.0 context and patch entry points");
        if (pending_texture_errors < INT_MAX) ++pending_texture_errors;
        return {};
    }
    // every stage of one program takes the same version header; tessellation needs 4.00, a
    // geometry stage 1.50 (GL 3.2)
    const char *ver = tess ? "#version 400\n" : geom ? "#version 150\n" : GLSL_VERSION;
    const char *v[2] = { ver, d->vs }, *f[2] = { ver, d->fs };
    unsigned vsh = stage(GL_VERTEX_SHADER, 2, v, "vertex");       // 0.23.7: every stage through stage() - v3's shader() helper is gone from the engine
    unsigned fsh = stage(GL_FRAGMENT_SHADER, 2, f, "fragment");
    p.id = glCreateProgram();
    glAttachShader(p.id, vsh); glAttachShader(p.id, fsh);
    unsigned csh = 0, esh = 0, gsh = 0;
    if (geom) {
        const char *g[2] = { ver, d->gs };
        gsh = stage(GL_GEOMETRY_SHADER, 2, g, "geometry");
        glAttachShader(p.id, gsh);
    }
    if (tess) {
        const char *c[2] = { ver, d->tcs }, *e[2] = { ver, d->tes };
        csh = stage(GL_TESS_CONTROL_SHADER, 2, c, "tess control"); esh = stage(GL_TESS_EVALUATION_SHADER, 2, e, "tess evaluation");
        glAttachShader(p.id, csh); glAttachShader(p.id, esh);
        p.patches = d->patch_verts > 0 ? d->patch_verts : 4;
        LOG_DEBUG("rhi", "tessellation stages attached, linking");
    }
    for (int i = 0; i < d->layout->nattrs; ++i) glBindAttribLocation(p.id, i, d->layout->attrs[i].name);
    glLinkProgram(p.id);
    GLint ok; glGetProgramiv(p.id, GL_LINK_STATUS, &ok);
    if (!ok) { char log[2048]; glGetProgramInfoLog(p.id, sizeof log, 0, log); LOG_FATAL("rhi", "shader link failed: %s", log); }
    glDeleteShader(vsh); glDeleteShader(fsh);
    if (csh) glDeleteShader(csh); if (esh) glDeleteShader(esh); if (gsh) glDeleteShader(gsh);
    for (int i = 0; d->uniforms && d->uniforms[i] && p.nuniforms < 24; ++i) { p.names[p.nuniforms] = d->uniforms[i]; p.locs[p.nuniforms] = glGetUniformLocation(p.id, d->uniforms[i]); p.nuniforms++; }
    LOG_DEBUG("rhi", "pipeline %u linked (%d attribs, %d uniforms)", p.id, d->layout->nattrs, p.nuniforms);
    return p;
}

void pipeline_destroy(rhi_pipeline_t *p) {
    if (p && p->id) {
        if (!device_lost()) {
            if (!release_errors("before pipeline release")) return;
            glDeleteProgram(p->id);
            if (!release_errors("releasing pipeline")) return;
        }
        *p = {};
    }
}

void frame_stats_reset() { memset(&rhi_stats, 0, sizeof rhi_stats); }
rhi_stats_t frame_stats() { return rhi_stats; }

// ---------------------------------------------------------------------------
// GPU timer queries (ARB_timer_query, core since GL 3.3)
//
// Each scope keeps a small ring of queries. Pending slots are never overwritten or waited on;
// when the GPU falls behind, the corresponding measurement is skipped until the slot is ready.

int gpu_timers_ok() {
    if (gpu_supported < 0) {
        gpu_supported = glGenQueries && glDeleteQueries && glBeginQuery && glEndQuery &&
                        glGetQueryObjectiv && glGetQueryObjectui64v ? 1 : 0;
        if (!gpu_supported) LOG_WARN("rhi", "GPU timer queries unavailable: per-pass GPU times will read 0");
    }
    return gpu_supported;
}
int gpu_timers_supported() { return gpu_timers_ok(); }

void shutdown() override {
    const bool lost = device_lost();
    if (!lost && gpu_open >= 0) glEndQuery(GL_TIME_ELAPSED);
    for (int i = 0; i < gpu_nscopes; ++i) {
        for (unsigned query : gpu_scopes[i].q)
            if (query && !lost) glDeleteQueries(1, &query);
        gpu_scopes[i] = {};
    }
    gpu_nscopes = gpu_frame = 0;
    gpu_serial = 0;
    gpu_open = gpu_supported = -1;
    tess_supported = geometry_supported = -1;
    occq_target = 0;
    rhi_bound_vao = 0;
    rhi_bound_patches = rhi_bound_lines = 0;
    frame_open = false;
}
bool shutdown_checked() override {
    if (rhi_mem.ntextures || rhi_mem.nbuffers || rhi_mem.targets || !geometry_vertex_bytes.empty()) {
        LOG_ERROR("rhi", "GL: GPU resources remain during checked shutdown");
        return false;
    }
    if (!device_lost()) {
        glFinish();
        if (glGetError() != GL_NO_ERROR) {
            LOG_ERROR("rhi", "GL: could not verify completion during shutdown");
            return false;
        }
    }
    shutdown();
    return true;
}

int gpu_scope(const char *name) {
    if (!name || !*name) {
        LOG_ERROR("rhi", "GL: GPU scope name must not be empty");
        if (pending_gpu_errors < INT_MAX) ++pending_gpu_errors;
        return -1;
    }
    for (int i = 0; i < gpu_nscopes; ++i) if (gpu_scopes[i].name == name) return i;
    if (gpu_nscopes >= RHI_GPU_SCOPES) {
        LOG_ERROR("rhi", "GL: GPU scope capacity exceeded");
        if (pending_gpu_errors < INT_MAX) ++pending_gpu_errors;
        return -1;
    }
    gpu_scopes[gpu_nscopes].name = name;
    return gpu_nscopes++;
}
const char *gpu_scope_name(int s) { return s >= 0 && s < gpu_nscopes ? gpu_scopes[s].name.c_str() : ""; }
int gpu_scope_count() { return gpu_nscopes; }
float gpu_ms(int s) { return s >= 0 && s < gpu_nscopes ? gpu_scopes[s].ms : 0.f; }

void gpu_begin(int s) {
    if (s < 0 || s >= gpu_nscopes) {
        LOG_ERROR("rhi", "GL: invalid GPU scope %d", s);
        if (pending_gpu_errors < INT_MAX) ++pending_gpu_errors;
        return;
    }
    if (!gpu_timers_ok() || gpu_open >= 0) return;
    gpu_scope_t *g = &gpu_scopes[s];
    unsigned slot = gpu_frame % RHI_GPU_LAG;
    if (g->issued[slot]) return;
    if (!g->q[slot]) glGenQueries(1, &g->q[slot]);
    if (!g->q[slot]) {
        LOG_ERROR("rhi", "GL: GPU timer query allocation failed");
        if (pending_gpu_errors < INT_MAX) ++pending_gpu_errors;
        return;
    }
    glBeginQuery(GL_TIME_ELAPSED, g->q[slot]);
    g->serial[slot] = ++gpu_serial;
    g->issued[slot] = 1; gpu_open = s; gpu_open_slot = slot;
}
void gpu_end() {
    if (gpu_open < 0) return;
    glEndQuery(GL_TIME_ELAPSED);
    gpu_open = -1;
}
void gpu_collect() {
    if (!gpu_timers_ok()) return;
    unsigned slot = (gpu_frame + 1) % RHI_GPU_LAG;     // the oldest slot in the ring
    for (int i = 0; i < gpu_nscopes; ++i) {
        gpu_scope_t *g = &gpu_scopes[i];
        if (!g->issued[slot] || !g->q[slot]) continue;
        if (gpu_open == i && slot == gpu_open_slot) continue;
        GLint ready = 0; glGetQueryObjectiv(g->q[slot], GL_QUERY_RESULT_AVAILABLE, &ready);
        if (!ready) continue;
        GLuint64 ns = 0; glGetQueryObjectui64v(g->q[slot], GL_QUERY_RESULT, &ns);
        if (g->serial[slot] > g->latest) {
            g->ms = (float)(ns / 1.0e6);
            g->latest = g->serial[slot];
        }
        g->issued[slot] = 0;
    }
    gpu_frame++;
}

void pipeline_bind(const rhi_pipeline_t *p) {
    glUseProgram(p->id);
    rhi_bound_vao = 0;   // v3 (debug draw, microui) may have bound its own VAO between passes
    rhi_bound_patches = p->patches;
    rhi_bound_lines = p->lines;
    if (p->patches && glPatchParameteri) glPatchParameteri(GL_PATCH_VERTICES, p->patches);
    if (p->depth_test) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
    glDepthMask(p->depth_write ? GL_TRUE : GL_FALSE);
    if (p->blend == RHI_BLEND_ALPHA) { glEnable(GL_BLEND); glBlendEquation(GL_FUNC_ADD); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA); }
    else if (p->blend == RHI_BLEND_MAX) { glEnable(GL_BLEND); glBlendEquation(GL_MAX); }
    else { glDisable(GL_BLEND); glBlendEquation(GL_FUNC_ADD); }
}

int uniform(const rhi_pipeline_t *p, const char *name) {
    for (int i = 0; i < p->nuniforms; ++i) if (p->names[i] == name || !strcmp(p->names[i], name)) return p->locs[i];
    return glGetUniformLocation(p->id, name);
}
// ---------------------------------------------------------------------------
// textures

static void gl_format(rhi_format_t fmt, GLint *internal, GLenum *format, GLenum *type) {
    switch (fmt) {
    case RHI_FMT_R32F:     *internal = GL_R32F;              *format = GL_RED;  *type = GL_FLOAT; break;
    case RHI_FMT_RGB8:     *internal = GL_RGB8;              *format = GL_RGB;  *type = GL_UNSIGNED_BYTE; break;
    case RHI_FMT_RGBA8:    *internal = GL_RGBA8;             *format = GL_RGBA; *type = GL_UNSIGNED_BYTE; break;
    case RHI_FMT_SRGB8:    *internal = GL_SRGB8;             *format = GL_RGB;  *type = GL_UNSIGNED_BYTE; break;
    case RHI_FMT_SRGB8_A8: *internal = GL_SRGB8_ALPHA8;      *format = GL_RGBA; *type = GL_UNSIGNED_BYTE; break;
    case RHI_FMT_RGBA16F:  *internal = GL_RGBA16F;           *format = GL_RGBA; *type = GL_HALF_FLOAT; break;
    case RHI_FMT_DEPTH24:  *internal = GL_DEPTH_COMPONENT24; *format = GL_DEPTH_COMPONENT; *type = GL_UNSIGNED_INT; break;
    default: LOG_FATAL("rhi", "unknown texture format %d", fmt);
    }
}

rhi_texture_t texture_make(int w, int h, rhi_format_t fmt, rhi_filter_t filter, rhi_wrap_t wrap, const void *data) {
    const bool trace = getenv("MARE_GL_TEXTURE_UPLOAD_TRACE") != nullptr;
    const double started = trace ? diag_now() : 0.0;
    double storage_ms = 0.0, mip_ms = 0.0;
    texture_collect_errors("before texture creation");
    TextureBindingScope binding;
    rhi_texture_t t = { .w = w, .h = h, .fmt = fmt };
    GLint internal; GLenum format, type; gl_format(fmt, &internal, &format, &type);
    GLint wr = wrap == RHI_WRAP_REPEAT ? GL_REPEAT : GL_CLAMP_TO_EDGE;
    glGenTextures(1, &t.id);
    int creation_errors = texture_collect_errors("texture name");
    if (t.id && !creation_errors) {
        glBindTexture(GL_TEXTURE_2D, t.id);
        creation_errors += texture_collect_errors("texture binding");
    }
    if (t.id && !creation_errors) {
        const double before_storage = trace ? diag_now() : 0.0;
        glTexImage2D(GL_TEXTURE_2D, 0, internal, w, h, 0, format, type, data);
        creation_errors += texture_collect_errors("texture storage");
        if (trace) storage_ms = (diag_now() - before_storage) * 1000.0;
    }
    if (creation_errors || !t.id) {
        if (!creation_errors && pending_texture_errors < INT_MAX) ++pending_texture_errors;
        if (t.id) glDeleteTextures(1, &t.id);
        texture_collect_errors("failed texture cleanup");
        LOG_ERROR("rhi", "GL: texture creation failed (%dx%d)", w, h);
        return {};
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                    filter == RHI_FILTER_MIPMAP ? GL_LINEAR_MIPMAP_LINEAR : filter == RHI_FILTER_LINEAR ? GL_LINEAR : GL_NEAREST);
    creation_errors += texture_collect_errors("texture minification filter");
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter == RHI_FILTER_NEAREST ? GL_NEAREST : GL_LINEAR);
    creation_errors += texture_collect_errors("texture magnification filter");
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wr);
    creation_errors += texture_collect_errors("texture horizontal wrap");
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wr);
    creation_errors += texture_collect_errors("texture vertical wrap");
    size_t extra = 0;
    if (filter == RHI_FILTER_MIPMAP) {
        const double before_mips = trace ? diag_now() : 0.0;
        glGenerateMipmap(GL_TEXTURE_2D);
        creation_errors += texture_collect_errors("texture mipmaps");
        if (trace) mip_ms = (diag_now() - before_mips) * 1000.0;
        for (int mw = w, mh = h; mw > 1 || mh > 1;) {
            mw = mw > 1 ? mw / 2 : 1;
            mh = mh > 1 ? mh / 2 : 1;
            extra += (size_t)mw * mh * format_bpp(fmt);
        }
        // only mipmapped textures benefit: anisotropy is about which mip a grazing pixel takes
        if (rhi_aniso_max > 1.f) {
            glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY, rhi_aniso);
            creation_errors += texture_collect_errors("texture anisotropy");
        }
    }
    if (creation_errors) {
        if (t.id) glDeleteTextures(1, &t.id);
        texture_collect_errors("failed texture cleanup");
        LOG_ERROR("rhi", "GL: texture creation failed (%dx%d)", w, h);
        return {};
    }
    rhi_mem.textures += (size_t)w * h * format_bpp(fmt) + extra;
    rhi_mem.ntextures++;
    if (filter == RHI_FILTER_MIPMAP) {
        rhi_mip_extra_bytes[t.id] = extra;
        if (rhi_aniso_max > 1.f && rhi_aniso_ntex < RHI_ANISO_TRACK)
            rhi_aniso_tex[rhi_aniso_ntex++] = t.id;
    }
    if (trace) {
        const double elapsed_ms = (diag_now() - started) * 1000.0;
        if (elapsed_ms >= 5.0)
            LOG_INFO("rhi", "GL texture upload trace: %dx%d format=%d mip=%d data=%d storage=%.3f ms mipgen=%.3f ms total=%.3f ms",
                     w, h, fmt, filter == RHI_FILTER_MIPMAP, data != nullptr,
                     storage_ms, mip_ms, elapsed_ms);
    }
    return t;
}
void texture_update(rhi_texture_t *t, const void *data) {
    TextureBindingScope binding;
    GLint internal; GLenum format, type; gl_format(t->fmt, &internal, &format, &type);
    glBindTexture(GL_TEXTURE_2D, t->id);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, t->w, t->h, format, type, data);
    if (rhi_mip_extra_bytes.find(t->id) != rhi_mip_extra_bytes.end()) glGenerateMipmap(GL_TEXTURE_2D);
}
void texture_update_rect(rhi_texture_t *t, int x, int y, int w, int h, const void *data) {
    TextureBindingScope binding;
    GLint internal; GLenum format, type; gl_format(t->fmt, &internal, &format, &type);
    glBindTexture(GL_TEXTURE_2D, t->id);
    glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, w, h, format, type, data);
    if (rhi_mip_extra_bytes.find(t->id) != rhi_mip_extra_bytes.end()) glGenerateMipmap(GL_TEXTURE_2D);
}
int texture_update_rect_checked(rhi_texture_t *t, int x, int y, int w, int h, const void *data) override {
    texture_collect_errors("before checked texture update");
    if (!t || !t->id || !data || x < 0 || y < 0 || w <= 0 || h <= 0 ||
        x > t->w || y > t->h || w > t->w - x || h > t->h - y) {
        LOG_ERROR("rhi", "GL: invalid texture update");
        if (pending_texture_errors < INT_MAX) ++pending_texture_errors;
        return 0;
    }
    texture_update_rect(t, x, y, w, h, data);
    return texture_collect_errors("checked texture update") == 0;
}
// 0.23.5 (todo 447): the texture cache evicts with this. The accounting texture_make added is
// given back, the name is deleted and the handle cleared, so a stale copy cannot bind a name
// the driver has since reused.
void texture_destroy(rhi_texture_t *t) {
    if (!t || !t->id) return;
    if (!device_lost()) {
        if (!release_errors("before texture release")) return;
        glDeleteTextures(1, &t->id);
        if (!release_errors("releasing texture")) return;
    }
    rhi_mem.textures -= (size_t)t->w * t->h * format_bpp(t->fmt);
    auto mip = rhi_mip_extra_bytes.find(t->id);
    if (mip != rhi_mip_extra_bytes.end()) {
        rhi_mem.textures -= mip->second;
        rhi_mip_extra_bytes.erase(mip);
    }
    for (int i = 0; i < rhi_aniso_ntex; ++i) {
        if (rhi_aniso_tex[i] == t->id) {
            rhi_aniso_tex[i] = rhi_aniso_tex[--rhi_aniso_ntex];
            break;
        }
    }
    if (rhi_mem.ntextures > 0) rhi_mem.ntextures--;
    *t = rhi_texture_t{};
}

void texture_bind(int slot, const rhi_texture_t *t) {
    glActiveTexture(GL_TEXTURE0 + slot); glBindTexture(GL_TEXTURE_2D, t->id);
}

// ---------------------------------------------------------------------------
// geometry

static void apply_layout(const rhi_layout_t *l, int buffer) {
    for (int i = 0; i < l->nattrs; ++i) {
        const rhi_attr_t *a = &l->attrs[i]; if (a->buffer != buffer) continue;
        glEnableVertexAttribArray(i);
        glVertexAttribPointer(i, a->components, GL_FLOAT, 0, l->stride[buffer], (void*)(size_t)a->offset);
        if (a->divisor) glVertexAttribDivisor(i, a->divisor);
    }
}

rhi_geometry_t geometry_make(const rhi_layout_t *layout, const void *verts, int nverts,
                             const unsigned *indices, int nindices) {
    texture_collect_errors("before geometry creation");
    if (!layout || layout->stride[0] <= 0 || layout->stride[1] < 0 ||
        layout->nattrs < 0 || (layout->nattrs && !layout->attrs) ||
        nverts < 0 || nindices < 0 || (nindices > 0 && !indices) ||
        (size_t)nverts > (size_t)std::numeric_limits<GLsizeiptr>::max() / (size_t)layout->stride[0] ||
        (size_t)nindices > (size_t)std::numeric_limits<GLsizeiptr>::max() / sizeof(unsigned) ||
        (size_t)layout->stride[1] > (size_t)std::numeric_limits<GLsizeiptr>::max() / 256) {
        LOG_ERROR("rhi", "GL: invalid geometry description");
        if (pending_texture_errors < INT_MAX) ++pending_texture_errors;
        return {};
    }
    rhi_geometry_t g = { .nverts = nverts, .nindices = nindices, .inst_stride = layout->stride[1] };
    glGenVertexArrays(1, &g.vao); glBindVertexArray(g.vao);
    glGenBuffers(1, &g.vbo); glBindBuffer(GL_ARRAY_BUFFER, g.vbo);
    glBufferData(GL_ARRAY_BUFFER, (size_t)nverts * layout->stride[0], verts, GL_STATIC_DRAW);
    apply_layout(layout, 0);
    if (indices) {
        glGenBuffers(1, &g.ebo); glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g.ebo);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, nindices * sizeof(unsigned), indices, GL_STATIC_DRAW);
    }
    if (g.inst_stride) {
        glGenBuffers(1, &g.ibo); glBindBuffer(GL_ARRAY_BUFFER, g.ibo);
        g.inst_capacity = 256; glBufferData(GL_ARRAY_BUFFER, (size_t)g.inst_capacity * g.inst_stride, 0, GL_STREAM_DRAW);
        apply_layout(layout, 1);
    }
    glBindVertexArray(0); rhi_bound_vao = 0;
    const auto discard_geometry = [&] {
        if (g.ibo) glDeleteBuffers(1, &g.ibo);
        if (g.ebo) glDeleteBuffers(1, &g.ebo);
        if (g.vbo) glDeleteBuffers(1, &g.vbo);
        if (g.vao) glDeleteVertexArrays(1, &g.vao);
        texture_collect_errors("failed geometry cleanup");
    };
    const int errors = texture_collect_errors("geometry creation");
    if (errors || !g.vao || !g.vbo || (indices && !g.ebo) || (g.inst_stride && !g.ibo)) {
        if (!errors && pending_texture_errors < INT_MAX) ++pending_texture_errors;
        discard_geometry();
        LOG_ERROR("rhi", "GL: geometry creation failed");
        return {};
    }
    g.vstride = layout->stride[0];
    try {
        if (!geometry_vertex_bytes.emplace(g.vbo, (size_t)nverts * g.vstride).second) {
            LOG_ERROR("rhi", "GL: geometry buffer %u is already tracked", g.vbo);
            if (pending_texture_errors < INT_MAX) ++pending_texture_errors;
            discard_geometry();
            return {};
        }
    } catch (const std::bad_alloc &) {
        LOG_ERROR("rhi", "GL: unable to track geometry allocation");
        if (pending_texture_errors < INT_MAX) ++pending_texture_errors;
        discard_geometry();
        return {};
    }
    rhi_mem.buffers += (size_t)nverts * g.vstride;
    rhi_mem.active_vertex_bytes += (size_t)nverts * g.vstride;
    ++rhi_mem.nbuffers;
    if (g.ebo) { rhi_mem.buffers += (size_t)nindices * sizeof(unsigned); rhi_mem.active_index_bytes += (size_t)nindices * sizeof(unsigned); ++rhi_mem.nbuffers; }
    if (g.ibo) { rhi_mem.buffers += (size_t)g.inst_capacity * g.inst_stride; rhi_mem.active_instance_bytes += (size_t)g.inst_capacity * g.inst_stride; ++rhi_mem.nbuffers; }
    return g;
}

// Release a geometry's buffers (LOD streaming: gfx/scene.c evicts meshes it has stopped
// drawing). The accounting mirrors rhi_geometry_make so rhi_memory() stays truthful.
void geometry_free(rhi_geometry_t *g) {
    if (!g || !g->vao) return;
    const bool lost = device_lost();
    if (g->vbo && !geometry_vertex_bytes.count(g->vbo)) {
        LOG_ERROR("rhi", "GL: geometry vertex allocation not tracked for buffer %u", g->vbo);
        if (pending_texture_errors < INT_MAX) ++pending_texture_errors;
        return;
    }
    if (!lost && !release_errors("before geometry release")) return;
    if (rhi_bound_vao == g->vao) { if (!lost) glBindVertexArray(0); rhi_bound_vao = 0; }
    if (!lost) {
        if (g->vbo) glDeleteBuffers(1, &g->vbo);
        if (g->ebo) glDeleteBuffers(1, &g->ebo);
        if (g->ibo) glDeleteBuffers(1, &g->ibo);
        glDeleteVertexArrays(1, &g->vao);
        if (!release_errors("releasing geometry")) return;
    }
    if (g->vbo) {
        const auto allocation = geometry_vertex_bytes.find(g->vbo);
        rhi_mem.buffers -= allocation->second;
        rhi_mem.active_vertex_bytes -= allocation->second;
        geometry_vertex_bytes.erase(allocation);
        rhi_mem.nbuffers--;
    }
    if (g->ebo) { rhi_mem.buffers -= (size_t)g->nindices * sizeof(unsigned); rhi_mem.active_index_bytes -= (size_t)g->nindices * sizeof(unsigned); rhi_mem.nbuffers--; }
    if (g->ibo) { rhi_mem.buffers -= (size_t)g->inst_capacity * g->inst_stride; rhi_mem.active_instance_bytes -= (size_t)g->inst_capacity * g->inst_stride; rhi_mem.nbuffers--; }
    memset(g, 0, sizeof *g);
}

// Dynamic vertices (a simulated flag rebuilt every frame): orphan the buffer, refill it, and
// grow it when the vertex count outruns the allocation. Accounting stays truthful.
void geometry_update(rhi_geometry_t *g, const void *verts, int nverts) {
    texture_collect_errors("before geometry update");
    const auto allocation = g ? geometry_vertex_bytes.find(g->vbo) : geometry_vertex_bytes.end();
    if (allocation == geometry_vertex_bytes.end() || !verts || nverts <= 0 || g->vstride <= 0 ||
        (size_t)nverts > (size_t)std::numeric_limits<GLsizeiptr>::max() / (size_t)g->vstride) {
        LOG_ERROR("rhi", "GL: invalid geometry update");
        if (pending_texture_errors < INT_MAX) ++pending_texture_errors;
        return;
    }
    const size_t requested = (size_t)nverts * g->vstride;
    const size_t capacity = std::max(allocation->second, requested);
    glBindBuffer(GL_ARRAY_BUFFER, g->vbo);
    glBufferData(GL_ARRAY_BUFFER, capacity, requested == capacity ? verts : nullptr, GL_STREAM_DRAW);
    if (texture_collect_errors("geometry update allocation")) return;
    rhi_mem.buffers += capacity - allocation->second;
    rhi_mem.active_vertex_bytes += capacity - allocation->second;
    allocation->second = capacity;
    if (requested < capacity) {
        glBufferSubData(GL_ARRAY_BUFFER, 0, requested, verts);
        if (texture_collect_errors("geometry update upload")) return;
    }
    g->nverts = nverts;
    rhi_stats.upload_bytes += (size_t)nverts * g->vstride;
}

void geometry_instances(rhi_geometry_t *g, const void *data, int n) {
    (void)geometry_instances_checked(g, data, n);
}
int geometry_instances_checked(rhi_geometry_t *g, const void *data, int n) override {
    if (n == 0) return 1;
    texture_collect_errors("before geometry instance update");
    if (!g || !g->ibo || !geometry_vertex_bytes.count(g->vbo) || !data || n < 0 ||
        g->inst_stride <= 0 || g->inst_capacity <= 0) {
        LOG_ERROR("rhi", "GL: invalid geometry instance update");
        if (pending_texture_errors < INT_MAX) ++pending_texture_errors;
        return 0;
    }
    const int capacity = n > g->inst_capacity ? (n <= INT_MAX / 2 ? n * 2 : n) : g->inst_capacity;
    if ((size_t)capacity > (size_t)std::numeric_limits<GLsizeiptr>::max() / (size_t)g->inst_stride) {
        LOG_ERROR("rhi", "GL: geometry instance allocation size overflow");
        if (pending_texture_errors < INT_MAX) ++pending_texture_errors;
        return 0;
    }
    const size_t bytes = (size_t)capacity * g->inst_stride;
    glBindBuffer(GL_ARRAY_BUFFER, g->ibo);
    // Replace the store before writing: the previous frame may still be reading it.
    glBufferData(GL_ARRAY_BUFFER, bytes, 0, GL_STREAM_DRAW);
    if (texture_collect_errors("geometry instance allocation")) return 0;
    rhi_mem.buffers += bytes - (size_t)g->inst_capacity * g->inst_stride;
    rhi_mem.active_instance_bytes += bytes - (size_t)g->inst_capacity * g->inst_stride;
    g->inst_capacity = capacity;
    glBufferSubData(GL_ARRAY_BUFFER, 0, (size_t)n * g->inst_stride, data);
    if (texture_collect_errors("geometry instance upload")) return 0;
    rhi_stats.upload_bytes += (size_t)n * g->inst_stride;
    return 1;
}

// ---------------------------------------------------------------------------
// occlusion queries (rhi.h): GL 3.3 boolean queries; the conservative variant (GL 4.3) is used
// when the loader has its token, since a proxy box only needs "might be visible".
#ifndef GL_ANY_SAMPLES_PASSED
#define GL_ANY_SAMPLES_PASSED 0x8C2F
#endif
#ifndef GL_ANY_SAMPLES_PASSED_CONSERVATIVE
#define GL_ANY_SAMPLES_PASSED_CONSERVATIVE 0x8D6A
#endif
#ifndef GL_QUERY_RESULT_AVAILABLE
#define GL_QUERY_RESULT_AVAILABLE 0x8867
#endif
#ifndef GL_QUERY_RESULT
#define GL_QUERY_RESULT 0x8866
#endif
int occlusion_supported() { return glGenQueries && glDeleteQueries && glBeginQuery && glEndQuery && glGetQueryObjectui64v ? 1 : 0; }
unsigned query_make() { unsigned q = 0; if (occlusion_supported()) glGenQueries(1, &q); return q; }
void query_begin(unsigned q) {
    if (!q) return;
    if (!occq_target) {   // probe once: GL 4.3 drivers accept the conservative target, older ones error
        while (glGetError()) {}
        glBeginQuery(GL_ANY_SAMPLES_PASSED_CONSERVATIVE, q);
        if (glGetError()) { occq_target = GL_ANY_SAMPLES_PASSED; glBeginQuery(occq_target, q); } else { occq_target = GL_ANY_SAMPLES_PASSED_CONSERVATIVE; }
        return;
    }
    glBeginQuery(occq_target, q);
}
void query_end() { if (occq_target) glEndQuery(occq_target); }
int query_result(unsigned q, int *passed) {
    if (!q) { *passed = 1; return 1; }
    GLuint64 avail = 0; glGetQueryObjectui64v(q, GL_QUERY_RESULT_AVAILABLE, &avail);
    if (!avail) return 0;
    GLuint64 r = 1; glGetQueryObjectui64v(q, GL_QUERY_RESULT, &r);
    *passed = r != 0; return 1;
}
void query_destroy(unsigned q) {
    if (!q || !glDeleteQueries) return;
    if (device_lost()) return;
    GLuint name = q; glDeleteQueries(1, &name);
}
void color_write(int on) { glColorMask(on, on, on, on); }

void draw(rhi_geometry_t *g, int ninstances) {
    if (g->vao != rhi_bound_vao) { glBindVertexArray(g->vao); rhi_bound_vao = g->vao; }
    rhi_stats.draws++; rhi_stats.instances += ninstances ? ninstances : 1;
    rhi_stats.tris += (g->nindices ? g->nindices : g->nverts) / (rhi_bound_lines ? 1 : 3) * (ninstances ? ninstances : 1);   // patches: the tessellator decides; counted as control points / 3; a line becomes one quad (2 tris)
    GLenum mode = rhi_bound_patches ? GL_PATCHES : rhi_bound_lines ? GL_LINES : GL_TRIANGLES;
    if (g->nindices) {
        if (ninstances) glDrawElementsInstanced(mode, g->nindices, GL_UNSIGNED_INT, 0, ninstances);
        else glDrawElements(mode, g->nindices, GL_UNSIGNED_INT, 0);
    } else {
        if (ninstances) glDrawArraysInstanced(mode, 0, g->nverts, ninstances);
        else glDrawArrays(mode, 0, g->nverts);
    }
}

};  // class GlDevice

GlDevice &gl_device_impl() { static GlDevice d; return d; }

} // namespace mare::engine::render

// the abstract-device accessor (rhi_device.hh); the C ABI shims live in rhi.cc
namespace mare::engine::rhi {
Device &gl_device() { return mare::engine::render::gl_device_impl(); }
int gl_backbuffer_capture_read(int width, int height, unsigned char *output, size_t bytes) {
#ifdef MARE_EXPERIMENTAL_NATIVE_GAME_PASSES
    return static_cast<mare::engine::render::GlDevice &>(gl_device()).backbuffer_capture_read(width, height, output, bytes);
#else
    (void)width; (void)height; (void)output; (void)bytes;
    return -1;
#endif
}
}
