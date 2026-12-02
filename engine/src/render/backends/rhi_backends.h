// The render backends (0.23.5; in the engine since 0.23.7, target mare_render_backends).
//
// The RHI interface and its registry live in the engine; GL and the native Vulkan/DX12
// presentation passes register here. The latter deliberately reject unported game operations.
#ifndef MARE_GFX_RHI_BACKENDS_H
#define MARE_GFX_RHI_BACKENDS_H

#include "render/rhi_device.hh"

#include <cstdio>
#include <cstring>

extern "C" {
#include "core/diag.h"
}

namespace mare::engine::rhi {

Device &gl_device();
Device &vulkan_device();             // rhi_vk.cc
Device &dx12_device();               // rhi_dx12.cc

// Shared honest fallback for native backends: only each backend's implemented pass can draw.
// Unsupported RHI calls return invalid/empty values and emit one clear error, never GL work.
struct UnsupportedDevice : Device {
    void set_native_window(void *window, void *instance) override {
        native_window_ = window;
        native_instance_ = instance;
    }

    rhi_mem_t memory() override { unsupported("memory"); return {}; }
    rhi_target_t target_make(int, int, rhi_format_t, int) override { unsupported("render target"); return {}; }
    rhi_target_t target_depth_make(int, int) override { unsupported("depth target"); return {}; }
    void target_clear_depth(const rhi_target_t *) override { unsupported("clear depth"); }
    void viewport(int, int, int, int) override { unsupported("viewport"); }
    void scissor(int, int, int, int) override { unsupported("scissor"); }
    void scissor_off() override { unsupported("scissor disable"); }
    void target_snapshot(const rhi_target_t *, rhi_texture_t *) override { unsupported("target snapshot"); }
    void target_snapshot_depth(const rhi_target_t *, rhi_texture_t *) override { unsupported("depth snapshot"); }
    void target_free(rhi_target_t *) override { unsupported("target destroy"); }
    void target_begin(const rhi_target_t *, float, float, float) override { unsupported("offscreen target"); }
    void target_resume(const rhi_target_t *) override { unsupported("target resume"); }
    void backbuffer(int, int) override { unsupported("backbuffer bind"); }
    void read_pixels(int, int, int, int, unsigned char *) override { unsupported("pixel readback"); }
    void read_depth(const rhi_target_t *, float *) override { unsupported("depth readback"); }
    int tessellation_supported() override { return 0; }
    int geometry_shader_supported() override { return 0; }
    rhi_pipeline_t pipeline_make(const rhi_pipeline_desc_t *) override { unsupported("game pipeline"); return {}; }
    void pipeline_destroy(rhi_pipeline_t *) override { unsupported("pipeline destroy"); }
    void pipeline_bind(const rhi_pipeline_t *) override { unsupported("pipeline bind"); }
    int uniform(const rhi_pipeline_t *, const char *) override { unsupported("uniform lookup"); return -1; }
    void set_f1(int, float) override { unsupported("uniform update"); }
    void set_f2(int, float, float) override { unsupported("uniform update"); }
    void set_f3(int, float, float, float) override { unsupported("uniform update"); }
    void set_f4(int, float, float, float, float) override { unsupported("uniform update"); }
    void set_i1(int, int) override { unsupported("uniform update"); }
    void set_mat4(int, const float *) override { unsupported("uniform update"); }
    void set_f3v(int, const float *, int) override { unsupported("uniform update"); }
    void set_f4v(int, const float *, int) override { unsupported("uniform update"); }
    void set_f1v(int, const float *, int) override { unsupported("uniform update"); }
    rhi_texture_t texture_make(int, int, rhi_format_t, rhi_filter_t, rhi_wrap_t, const void *) override { unsupported("texture"); return {}; }
    void texture_update(rhi_texture_t *, const void *) override { unsupported("texture update"); }
    void texture_update_rect(rhi_texture_t *, int, int, int, int, const void *) override { unsupported("texture update"); }
    void texture_bind(int, const rhi_texture_t *) override { unsupported("texture bind"); }
    void texture_destroy(rhi_texture_t *) override { unsupported("texture destroy"); }
    rhi_geometry_t geometry_make(const rhi_layout_t *, const void *, int, const unsigned *, int) override { unsupported("geometry"); return {}; }
    void geometry_free(rhi_geometry_t *) override { unsupported("geometry destroy"); }
    void geometry_update(rhi_geometry_t *, const void *, int) override { unsupported("geometry update"); }
    void geometry_instances(rhi_geometry_t *, const void *, int) override { unsupported("instance buffer"); }
    void draw(rhi_geometry_t *, int) override { unsupported("game draw"); }
    void frame_stats_reset() override { }
    rhi_stats_t frame_stats() override { return {}; }
    int gpu_timers_supported() override { return 0; }
    int gpu_scope(const char *) override { return -1; }
    const char *gpu_scope_name(int) override { return ""; }
    int gpu_scope_count() override { return 0; }
    float gpu_ms(int) override { return 0.f; }
    void gpu_begin(int) override { unsupported("GPU timer"); }
    void gpu_end() override { unsupported("GPU timer"); }
    void gpu_collect() override { }
    int occlusion_supported() override { return 0; }
    unsigned query_make() override { return 0; }
    void query_begin(unsigned) override { unsupported("occlusion query"); }
    void query_end() override { unsupported("occlusion query"); }
    int query_result(unsigned, int *) override { return 0; }
    void color_write(int) override { unsupported("color mask"); }
    float anisotropy() override { return 1.f; }
    float anisotropy_max() override { return 1.f; }
    void set_anisotropy(float) override { }

protected:
    void *native_window_ = nullptr;
    void *native_instance_ = nullptr;
    void unsupported(const char *operation) {
        for (int i = 0; i < unsupported_count_; ++i)
            if (!strcmp(unsupported_ops_[i], operation)) return;
        if (unsupported_count_ >= 32) return;
        snprintf(unsupported_ops_[unsupported_count_++], sizeof unsupported_ops_[0], "%s", operation);
        LOG_ERROR("rhi", "%s: '%s' is not implemented by this native backend; refusing GL fallback",
                  backend_name(), operation);
    }
private:
    char unsupported_ops_[32][40] = {};
    int unsupported_count_ = 0;
};

}  // namespace mare::engine::rhi

extern "C" void rhi_register_backends(void);
extern "C" int  rhi_gl_load(void);            // 0.23.7: glad's entry points, once a GL context is current (glad_impl.c); the GL version, 0 on failure   // main.cc, before anything draws

#endif
