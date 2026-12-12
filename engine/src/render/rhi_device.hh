// mare::engine::rhi::Device - the abstract render device the C ABI in rhi.h dispatches to
// (docs/archive/REWRITE_PLAN.md T4). Every backend implements this one interface:
//
//   GlDevice      rhi_gl.cc    the production backend (GL 3 / 4.0 tessellation / 3.2 geometry)
//   VulkanDevice  rhi_vk.cc    native Win32 surface and swapchain; the full game renderer when
//                              built with the native game passes (MARE_EXPERIMENTAL_NATIVE_GAME_PASSES),
//                              otherwise unsupported game RHI operations report errors
//   Dx12Device    rhi_dx12.cc  native DXGI swapchain; same as Vulkan
//
// The active device is chosen once, before rhi_init (rhi_select / --rhi= / MARE_RHI), and the
// `rhi_*` C functions in rhi.cc are one-line shims onto it, so no pass knows which backend it
// draws through. The handles (rhi_texture_t, rhi_pipeline_t, ...) stay the plain structs of
// rhi.h: a backend owns what their `id`/`vao`/`fbo` fields mean.

#ifndef MARE_RHI_DEVICE_HH
#define MARE_RHI_DEVICE_HH

extern "C" {
#include "rhi.h"
}

namespace mare::engine::rhi {

// The tail of the native backends' startup lines: what the build can draw beyond the swapchain.
inline const char *native_scope_suffix() {
#ifdef MARE_EXPERIMENTAL_NATIVE_GAME_PASSES
    return "; full game renderer";
#else
    return "; other game RHI operations unsupported";
#endif
}

struct Device {
    virtual ~Device() {}
    virtual const char *backend_name() = 0;
    virtual void set_native_window(void *window, void *instance) { (void)window; (void)instance; }

    // device
    virtual void        init() = 0;
    // Checked initialization is opt-in: a void init alone cannot prove that
    // a replacement device is usable.
    virtual bool        init_checked() { return false; }
    virtual bool        device_lost() { return false; }
    virtual bool        recovery_supported() { return false; }
    virtual void        shutdown() {}
    virtual bool        shutdown_checked() { shutdown(); return false; }
    virtual const char *info() = 0;
    virtual int         check_errors(const char *where) = 0;
    virtual int         gameplay_supported() { return 0; }

    // The Vulkan sky pass (docs/archive/ROADMAP.md "port a real pass to Vulkan"): render the sky
    // offscreen from a 40-float std140 UBO (mat4 inv_vp + campos, sun, sky, suncol, params,
    // cloud as vec4s) into w*h RGBA8. Returns 1 when the backend did it, 0 when it cannot -
    // the GL device and a Vulkan build without SPIR-V both say 0, and gfx/sky.cc's start-up
    // comparison reports the pass as absent instead of failing.
    virtual int sky_offscreen(const float *ubo40, int w, int h, unsigned char *rgba) {
        (void)ubo40; (void)w; (void)h; (void)rgba; return 0;
    }

    // frame & targets
    virtual rhi_frame_result_t frame_begin(int w, int h, float r, float g, float b) = 0;
    virtual rhi_frame_result_t frame_end() { return RHI_FRAME_READY; }
    virtual rhi_mem_t    memory() = 0;
    virtual rhi_target_t target_make(int w, int h, rhi_format_t color_fmt, int with_depth) = 0;
    virtual rhi_target_t target_depth_make(int w, int h) = 0;
    virtual void         target_clear_depth(const rhi_target_t *t) = 0;
    virtual void         viewport(int x, int y, int w, int h) = 0;
    virtual void         scissor(int x, int y, int w, int h) = 0;   // 0.23.8: clip rect, bottom-left origin
    virtual void         scissor_off() = 0;
    virtual void         target_snapshot(const rhi_target_t *t, rhi_texture_t *dst) = 0;
    virtual int          target_snapshot_depth(const rhi_target_t *t, rhi_texture_t *dst) = 0;
    virtual void         target_free(rhi_target_t *t) = 0;
    virtual void         target_begin(const rhi_target_t *t, float r, float g, float b) = 0;
    virtual void         target_resume(const rhi_target_t *t) = 0;
    virtual void         backbuffer(int w, int h) = 0;
    virtual int          read_pixels(int x, int y, int w, int h, unsigned char *rgba) = 0;   // 1 ok, 0 failed
    virtual int          read_pixels_supported() { return 0; }
    virtual int          target_read_rgba8(const rhi_target_t *t, unsigned char *rgba, size_t bytes) = 0;
    virtual void         read_depth(const rhi_target_t *t, float *depth) = 0;

    // pipelines & uniforms
    virtual int            tessellation_supported() = 0;
    virtual int            geometry_shader_supported() = 0;
    virtual rhi_pipeline_t pipeline_make(const rhi_pipeline_desc_t *d) = 0;
    virtual void           pipeline_destroy(rhi_pipeline_t *p) = 0;
    virtual void           pipeline_bind(const rhi_pipeline_t *p) = 0;
    virtual int            uniform(const rhi_pipeline_t *p, const char *name) = 0;
    virtual void set_f1(int loc, float x) = 0;
    virtual void set_f2(int loc, float x, float y) = 0;
    virtual void set_f3(int loc, float x, float y, float z) = 0;
    virtual void set_f4(int loc, float x, float y, float z, float w) = 0;
    virtual void set_i1(int loc, int x) = 0;
    virtual void set_mat4(int loc, const float *m16) = 0;
    virtual void set_f3v(int loc, const float *v, int n) = 0;
    virtual void set_f4v(int loc, const float *v, int n) = 0;
    virtual void set_f1v(int loc, const float *v, int n) = 0;

    // textures
    virtual rhi_texture_t texture_make(int w, int h, rhi_format_t fmt, rhi_filter_t filter, rhi_wrap_t wrap, const void *data) = 0;
    virtual void          texture_update(rhi_texture_t *t, const void *data) = 0;
    virtual void          texture_update_rect(rhi_texture_t *t, int x, int y, int w, int h, const void *data) = 0;
    virtual int           texture_update_rect_checked(rhi_texture_t *t, int x, int y, int w, int h, const void *data) {
        texture_update_rect(t, x, y, w, h, data);
        return 0;
    }
    virtual void          texture_bind(int slot, const rhi_texture_t *t) = 0;
    // 0.23.5 (todo 447): give a texture back to the driver. The cache evicts with this; a
    // backend that cannot (the bring-up ones) says so once and leaves the handle alone.
    virtual void          texture_destroy(rhi_texture_t *t) = 0;

    // geometry & draws
    virtual rhi_geometry_t geometry_make(const rhi_layout_t *layout, const void *verts, int nverts, const unsigned *indices, int nindices) = 0;
    virtual void           geometry_free(rhi_geometry_t *g) = 0;
    virtual void           geometry_update(rhi_geometry_t *g, const void *verts, int nverts) = 0;
    virtual void           geometry_instances(rhi_geometry_t *g, const void *data, int n) = 0;
    virtual int            geometry_instances_checked(rhi_geometry_t *g, const void *data, int n) {
        geometry_instances(g, data, n);
        return 0;
    }
    virtual void           draw(rhi_geometry_t *g, int ninstances) = 0;
    virtual void           frame_stats_reset() = 0;
    virtual rhi_stats_t    frame_stats() = 0;

    // GPU timers
    virtual int         gpu_timers_supported() = 0;
    virtual int         gpu_scope(const char *name) = 0;
    virtual const char *gpu_scope_name(int s) = 0;
    virtual int         gpu_scope_count() = 0;
    virtual float       gpu_ms(int s) = 0;
    virtual void        gpu_begin(int s) = 0;
    virtual void        gpu_end() = 0;
    virtual void        gpu_collect() = 0;

    // occlusion queries
    virtual int      occlusion_supported() = 0;
    virtual unsigned query_make() = 0;
    virtual void     query_begin(unsigned q) = 0;
    virtual void     query_end() = 0;
    virtual int      query_result(unsigned q, int *passed) = 0;
    virtual void     query_destroy(unsigned q) = 0;
    virtual void     color_write(int on) = 0;

    // anisotropy
    virtual float anisotropy() = 0;
    virtual float anisotropy_max() = 0;
    virtual void  set_anisotropy(float level) = 0;
};

// Backends register themselves with the engine's device registry (rhi.cc); nothing in the
// engine names a particular one. `register_device` returns the device so a backend can do it
// from one line at start-up, and `active()` falls back to the null device - a build with no
// graphics API at all still runs the render layer's bookkeeping (see rhi_null.cc).
Device *register_device(const char *name, Device *d);
Device &active();                    // the selected backend, or the null device
void    select_device(const char *name);   // "gl" | "vulkan" | "dx12" | "null"; unknown names log and keep the current
                                           // (not `select`: <winsock2.h> has one, and rhi_gl.cc sees it first)
const char *backend_name();
int     device_count();
const char *device_name_at(int i);

}  // namespace mare::engine::rhi

#endif
