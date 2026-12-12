// The null render device (0.23.5, scope items 8-9).
//
// Every call succeeds and nothing happens. It exists so the engine always has a device: a
// headless build, a test, the editor's batch tooling and a CI container all run the render
// layer's bookkeeping - handles, the texture cache, LOD selection - with no graphics API
// present at all. It is also what `active()` falls back to when no backend has registered,
// which is how a program that forgot to call rhi_register_backends() gets a clear report
// instead of a null-pointer dereference.
//
// Generated once from the Device interface and kept beside it: when a method is added to the
// interface, this file is where the compiler sends you first.

#include "rhi_device.hh"
#include "core/diag.h"

#include <cstring>

namespace mare::engine::rhi {
namespace {

struct NullDevice : Device {
    const char *backend_name() override { return "null"; }
    void        init() override {}
    const char *info() override { return "null device (no graphics API)"; }
    int         check_errors(const char *) override { return 0; }
    rhi_frame_result_t frame_begin(int w, int h, float, float, float) override {
        return w > 0 && h > 0 ? RHI_FRAME_READY : RHI_FRAME_SKIPPED;
    }
    rhi_mem_t memory() override { return rhi_mem_t{}; }
    rhi_target_t target_make(int, int, rhi_format_t, int) override { return rhi_target_t{}; }
    rhi_target_t target_depth_make(int, int) override { return rhi_target_t{}; }
    void target_clear_depth(const rhi_target_t *) override {  }
    void viewport(int, int, int, int) override {  }
    void scissor(int, int, int, int) override {  }
    void scissor_off() override {  }
    void target_snapshot(const rhi_target_t *, rhi_texture_t *) override {  }
    int target_snapshot_depth(const rhi_target_t *, rhi_texture_t *) override { return 0; }
    void target_free(rhi_target_t *) override {  }
    void target_begin(const rhi_target_t *, float, float, float) override {  }
    void target_resume(const rhi_target_t *) override {  }
    void backbuffer(int, int) override {  }
    int read_pixels(int, int, int, int, unsigned char *) override { return 0; }
    int target_read_rgba8(const rhi_target_t *, unsigned char *, size_t) override {
        LOG_ERROR("rhi", "null device cannot read color targets");
        return 0;
    }
    void read_depth(const rhi_target_t *, float *) override {  }
    int tessellation_supported() override { return 0; }
    int geometry_shader_supported() override { return 0; }
    rhi_pipeline_t pipeline_make(const rhi_pipeline_desc_t *) override { return rhi_pipeline_t{}; }
    void pipeline_destroy(rhi_pipeline_t *p) override { if (p) *p = {}; }
    void pipeline_bind(const rhi_pipeline_t *) override {  }
    int uniform(const rhi_pipeline_t *, const char *) override { return 0; }
    void set_f1(int, float) override {  }
    void set_f2(int, float, float) override {  }
    void set_f3(int, float, float, float) override {  }
    void set_f4(int, float, float, float, float) override {  }
    void set_i1(int, int) override {  }
    void set_mat4(int, const float *) override {  }
    void set_f3v(int, const float *, int) override {  }
    void set_f4v(int, const float *, int) override {  }
    void set_f1v(int, const float *, int) override {  }
    rhi_texture_t texture_make(int, int, rhi_format_t, rhi_filter_t, rhi_wrap_t, const void *) override { return rhi_texture_t{}; }
    void texture_update(rhi_texture_t *, const void *) override {  }
    void texture_update_rect(rhi_texture_t *, int, int, int, int, const void *) override {  }
    void texture_bind(int, const rhi_texture_t *) override {  }
    void texture_destroy(rhi_texture_t *) override {  }
    rhi_geometry_t geometry_make(const rhi_layout_t *, const void *, int, const unsigned *, int) override { return rhi_geometry_t{}; }
    void geometry_free(rhi_geometry_t *) override {  }
    void geometry_update(rhi_geometry_t *, const void *, int) override {  }
    void geometry_instances(rhi_geometry_t *, const void *, int) override {  }
    void draw(rhi_geometry_t *, int) override {  }
    void frame_stats_reset() override {  }
    rhi_stats_t frame_stats() override { return {}; }
    int gpu_timers_supported() override { return 0; }
    int gpu_scope(const char *) override { return 0; }
    int gpu_scope_count() override { return 0; }
    float gpu_ms(int) override { return 0.f; }
    void gpu_begin(int) override {  }
    void gpu_end() override {  }
    void gpu_collect() override {  }
    int occlusion_supported() override { return 0; }
    unsigned query_make() override { return {}; }
    void query_begin(unsigned) override {  }
    void query_end() override {  }
    int query_result(unsigned, int *) override { return 0; }
    void query_destroy(unsigned) override {  }
    void color_write(int) override {  }
    float anisotropy() override { return 0.f; }
    float anisotropy_max() override { return 0.f; }
    void set_anisotropy(float) override {  }
    const char *gpu_scope_name(int) override { return "null"; }   // no scopes without a device
};

NullDevice g_null;

}  // namespace

Device &null_device() { return g_null; }

}  // namespace mare::engine::rhi
