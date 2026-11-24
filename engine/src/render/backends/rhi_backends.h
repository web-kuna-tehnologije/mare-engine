// The render backends (0.23.5; in the engine since 0.23.7, target mare_render_backends).
//
// The RHI interface and its registry live in the engine (engine/src/render); the backends live
// here, with the thing that can build them: the GL device loads its entry points through the v3
// framework, and the Vulkan and DX12 bring-up devices are compiled against SDKs the game's
// CMake already finds. `rhi_register_backends()` hands them to the engine's registry at
// start-up - which is the whole reason the registry is open rather than a switch over names.
#ifndef MARE_GFX_RHI_BACKENDS_H
#define MARE_GFX_RHI_BACKENDS_H

#include "render/rhi_device.hh"

namespace mare::engine::rhi {

Device &gl_device();                 // always available: the bring-up backends draw through it
Device &vulkan_device();             // rhi_vk.cc
Device &dx12_device();               // rhi_dx12.cc

// A bring-up backend: opens its own API for the report, delegates every call to the GL device.
// Shared by the Vulkan and DX12 devices so the interface stays the single point of contact.
struct DelegatingDevice : Device {
    Device &gl() { return gl_device(); }
    void         frame_begin(int w, int h, float r, float g, float b) override { gl().frame_begin(w, h, r, g, b); }
    rhi_mem_t    memory() override { return gl().memory(); }
    rhi_target_t target_make(int w, int h, rhi_format_t f, int d) override { return gl().target_make(w, h, f, d); }
    rhi_target_t target_depth_make(int w, int h) override { return gl().target_depth_make(w, h); }
    void         target_clear_depth(const rhi_target_t *t) override { gl().target_clear_depth(t); }
    void         viewport(int x, int y, int w, int h) override { gl().viewport(x, y, w, h); }
    void         scissor(int x, int y, int w, int h) override { gl().scissor(x, y, w, h); }
    void         scissor_off() override { gl().scissor_off(); }
    void         target_snapshot(const rhi_target_t *t, rhi_texture_t *dst) override { gl().target_snapshot(t, dst); }
    void         target_snapshot_depth(const rhi_target_t *t, rhi_texture_t *dst) override { gl().target_snapshot_depth(t, dst); }
    void         target_free(rhi_target_t *t) override { gl().target_free(t); }
    void         target_begin(const rhi_target_t *t, float r, float g, float b) override { gl().target_begin(t, r, g, b); }
    void         target_resume(const rhi_target_t *t) override { gl().target_resume(t); }
    void         backbuffer(int w, int h) override { gl().backbuffer(w, h); }
    void         read_pixels(int x, int y, int w, int h, unsigned char *rgba) override { gl().read_pixels(x, y, w, h, rgba); }
    void         read_depth(const rhi_target_t *t, float *depth) override { gl().read_depth(t, depth); }
    int            tessellation_supported() override { return gl().tessellation_supported(); }
    int            geometry_shader_supported() override { return gl().geometry_shader_supported(); }
    rhi_pipeline_t pipeline_make(const rhi_pipeline_desc_t *d) override { return gl().pipeline_make(d); }
    void           pipeline_destroy(rhi_pipeline_t *p) override { gl().pipeline_destroy(p); }
    void           pipeline_bind(const rhi_pipeline_t *p) override { gl().pipeline_bind(p); }
    int            uniform(const rhi_pipeline_t *p, const char *name) override { return gl().uniform(p, name); }
    void set_f1(int loc, float x) override { gl().set_f1(loc, x); }
    void set_f2(int loc, float x, float y) override { gl().set_f2(loc, x, y); }
    void set_f3(int loc, float x, float y, float z) override { gl().set_f3(loc, x, y, z); }
    void set_f4(int loc, float x, float y, float z, float w) override { gl().set_f4(loc, x, y, z, w); }
    void set_i1(int loc, int x) override { gl().set_i1(loc, x); }
    void set_mat4(int loc, const float *m16) override { gl().set_mat4(loc, m16); }
    void set_f3v(int loc, const float *v, int n) override { gl().set_f3v(loc, v, n); }
    void set_f4v(int loc, const float *v, int n) override { gl().set_f4v(loc, v, n); }
    void set_f1v(int loc, const float *v, int n) override { gl().set_f1v(loc, v, n); }
    rhi_texture_t texture_make(int w, int h, rhi_format_t fmt, rhi_filter_t filter, rhi_wrap_t wrap, const void *data) override { return gl().texture_make(w, h, fmt, filter, wrap, data); }
    void          texture_update(rhi_texture_t *t, const void *data) override { gl().texture_update(t, data); }
    void          texture_update_rect(rhi_texture_t *t, int x, int y, int w, int h, const void *d) override { gl().texture_update_rect(t, x, y, w, h, d); }
    void          texture_bind(int slot, const rhi_texture_t *t) override { gl().texture_bind(slot, t); }
    void          texture_destroy(rhi_texture_t *t) override { gl().texture_destroy(t); }
    rhi_geometry_t geometry_make(const rhi_layout_t *l, const void *v, int nv, const unsigned *i, int ni) override { return gl().geometry_make(l, v, nv, i, ni); }
    void           geometry_free(rhi_geometry_t *g) override { gl().geometry_free(g); }
    void           geometry_update(rhi_geometry_t *g, const void *v, int n) override { gl().geometry_update(g, v, n); }
    void           geometry_instances(rhi_geometry_t *g, const void *d, int n) override { gl().geometry_instances(g, d, n); }
    void           draw(rhi_geometry_t *g, int n) override { gl().draw(g, n); }
    void           frame_stats_reset() override { gl().frame_stats_reset(); }
    rhi_stats_t    frame_stats() override { return gl().frame_stats(); }
    int         gpu_timers_supported() override { return gl().gpu_timers_supported(); }
    int         gpu_scope(const char *name) override { return gl().gpu_scope(name); }
    const char *gpu_scope_name(int s) override { return gl().gpu_scope_name(s); }
    int         gpu_scope_count() override { return gl().gpu_scope_count(); }
    float       gpu_ms(int s) override { return gl().gpu_ms(s); }
    void        gpu_begin(int s) override { gl().gpu_begin(s); }
    void        gpu_end() override { gl().gpu_end(); }
    void        gpu_collect() override { gl().gpu_collect(); }
    int      occlusion_supported() override { return gl().occlusion_supported(); }
    unsigned query_make() override { return gl().query_make(); }
    void     query_begin(unsigned q) override { gl().query_begin(q); }
    void     query_end() override { gl().query_end(); }
    int      query_result(unsigned q, int *passed) override { return gl().query_result(q, passed); }
    void     color_write(int on) override { gl().color_write(on); }
    float anisotropy() override { return gl().anisotropy(); }
    float anisotropy_max() override { return gl().anisotropy_max(); }
    void  set_anisotropy(float level) override { gl().set_anisotropy(level); }
};

}  // namespace mare::engine::rhi

extern "C" void rhi_register_backends(void);
extern "C" int  rhi_gl_load(void);            // 0.23.7: glad's entry points, once a GL context is current (glad_impl.c); the GL version, 0 on failure   // main.cc, before anything draws

#endif
