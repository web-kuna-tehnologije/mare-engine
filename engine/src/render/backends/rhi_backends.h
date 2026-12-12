// The render backends (0.23.5; in the engine since 0.23.7, target mare_render_backends).
//
// The RHI interface and its registry live in the engine; GL and the native Vulkan/DX12
// presentation passes register here. The latter deliberately reject unported game operations.
#ifndef MARE_GFX_RHI_BACKENDS_H
#define MARE_GFX_RHI_BACKENDS_H

#include "render/rhi_device.hh"

#include <cstdio>
#include <cstring>
#include <climits>

extern "C" {
#include "core/diag.h"
}

namespace mare::engine::rhi {

Device &gl_device();
Device &vulkan_device();             // rhi_vk.cc
Device &dx12_device();               // rhi_dx12.cc
int vulkan_render_selftest_passed();  // diagnostic; does not imply game rendering support
int vulkan_shadow_sampler_probe();    // 1 passed, 0 failed, -1 unavailable
int vulkan_viewport_probe();
int vulkan_viewport_failure_probe();
int vulkan_resource_idle_failure_probe(int mode);
int vulkan_texture_device_lost_probe(int mode); // simulated allocation loss; image/memory/bind/view/sampler
int vulkan_texture_retention_failure_probe();
int dx12_texture_retention_failure_probe();
int vulkan_arm_texture_frame_retention_failure(int stage);
int dx12_arm_texture_frame_retention_failure(int stage);
int vulkan_frame_device_lost_probe();
int vulkan_swapchain_failure_probe(); // diagnostic injection: 1 passed, 0 failed, -1 unavailable
int vulkan_frame_failure_probe(int present); // diagnostic injection
int vulkan_ui_present_failure_probe(); // diagnostic injection with an open UI frame
int vulkan_out_of_date_probe(int count); // diagnostic injection before acquisition
int vulkan_present_out_of_date_probe(int mode); // after submission: normal 0, zero extent 1, rebuild failure 2
int vulkan_zero_extent_probe(); // diagnostic injection during swapchain rebuild
int vulkan_initial_zero_extent_probe(int width, int height); // diagnostic injection before initialization
int vulkan_shutdown_wait_failure_probe(); // diagnostic injection: 1 passed, 0 failed, -1 unavailable
int vulkan_shutdown_device_lost_probe(); // diagnostic injection after real idle: 1 passed, 0 failed, -1 unavailable
int vulkan_lost_resource_release_probe();
int vulkan_shadow_wait_failure_probe(); // diagnostic injection
int vulkan_selftest_wait_failure_probe(); // diagnostic injection
int vulkan_render_wait_failure_probe(int submission); // diagnostic injection
int vulkan_sky_wait_failure_probe(); // diagnostic injection
int vulkan_transfer_wait_failure_probe(int mode); // diagnostic injection: readback 0, initial upload 1, update 2
int dx12_shadow_sampler_probe();      // 1 passed, 0 failed, -1 unavailable
int dx12_geometry_probe();
int vulkan_geometry_allocation_failure_probe();
int dx12_geometry_allocation_failure_probe();
int vulkan_dynamic_geometry_reuse_probe(bool free_in_frame);
int dx12_dynamic_geometry_reuse_probe(bool free_in_frame);
#ifdef MARE_TEST_NATIVE_GAME_INTEGRATION
int vulkan_test_arm_geometry_allocation_failure(int countdown);
int dx12_test_arm_geometry_allocation_failure(int countdown);
int vulkan_test_arm_texture_allocation_failure(int stage);
int dx12_test_arm_texture_allocation_failure(int stage);
#endif
int gl_backbuffer_capture_read(int width, int height, unsigned char *, size_t); // test probe before swap
int vulkan_backbuffer_capture_record(); // experimental test probe, before presentation
int vulkan_backbuffer_capture_read(unsigned char *, size_t);
int vulkan_backbuffer_submit_failure_probe();
int vulkan_backbuffer_wait_failure_probe();
int dx12_backbuffer_capture_record(); // experimental test probe, before presentation
int dx12_backbuffer_capture_read(unsigned char *, size_t); // after a successfully submitted frame
int dx12_backbuffer_wait_failure_probe(); // simulated device removal during probe read
int dx12_geometry_signal_failure_probe();
int dx12_present_failure_probe();     // diagnostic injection: 1 passed, 0 failed, -1 unavailable
int dx12_device_removed_failure_probe(); // simulated fence removal and reason reporting
int dx12_real_device_removal_probe();    // ID3D12Device5::RemoveDevice: a real removal, then the fence wait
int dx12_texture_device_removed_probe(); // simulated committed-resource allocation removal
int vulkan_target_creation_failure_probe(int mode, bool lost, bool in_frame);
int dx12_target_creation_failure_probe(int mode, bool lost, bool in_frame);
int dx12_signal_failure_probe();      // diagnostic injection: 1 passed, 0 failed, -1 unavailable
int dx12_shutdown_wait_failure_probe(); // diagnostic injection: 1 passed, 0 failed, -1 unavailable
int dx12_shutdown_device_removed_probe(); // simulated removal after real GPU idle
int dx12_removed_resource_release_probe();
int dx12_transfer_wait_failure_probe(const rhi_texture_t *); // diagnostic injection
int dx12_texture_update_failure_probe(rhi_texture_t *, int depth);
int dx12_depth_read_failure_probe();
int dx12_mip_wait_failure_probe(const rhi_texture_t *); // diagnostic injection
int dx12_shadow_wait_failure_probe(); // diagnostic injection
unsigned long long vulkan_native_present_count();
unsigned long long dx12_native_present_count();
int vulkan_texture_readback(const rhi_texture_t *, unsigned char *, size_t);
int vulkan_texture_mip_readback(const rhi_texture_t *, unsigned, unsigned char *, size_t);
int dx12_texture_readback(const rhi_texture_t *, unsigned char *, size_t);
int dx12_texture_mip_readback(const rhi_texture_t *, unsigned, unsigned char *, size_t);
int dx12_debug_errors();
unsigned dx12_mip_pipeline_count();

// Shared honest fallback for native backends: only each backend's implemented pass can draw.
// Unsupported RHI calls return invalid/empty values and emit one clear error, never GL work.
struct UnsupportedDevice : Device {
    rhi_frame_result_t frame_end() override {
        unsupported("native frame end");
        return RHI_FRAME_ERROR;
    }

    int check_errors(const char *where) override {
        int unsupported_count = pending_unsupported_;
        int backend_count = pending_backend_errors_;
        int count = unsupported_count > INT_MAX - backend_count
            ? INT_MAX : unsupported_count + backend_count;
        pending_unsupported_ = 0;
        pending_backend_errors_ = 0;
        if (count)
            LOG_ERROR("rhi", "%s: %d unsupported RHI call(s), %d backend error(s) since the last check at %s",
                      backend_name(), unsupported_count, backend_count, where ? where : "(unknown)");
        return count;
    }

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
    int target_snapshot_depth(const rhi_target_t *, rhi_texture_t *) override { unsupported("depth snapshot"); return 0; }
    void target_free(rhi_target_t *) override { unsupported("target destroy"); }
    void target_begin(const rhi_target_t *, float, float, float) override { unsupported("offscreen target"); }
    void target_resume(const rhi_target_t *) override { unsupported("target resume"); }
    void backbuffer(int, int) override { unsupported("backbuffer bind"); }
    int read_pixels(int, int, int, int, unsigned char *) override { unsupported("pixel readback"); return 0; }
    int target_read_rgba8(const rhi_target_t *, unsigned char *, size_t) override { unsupported("target color readback"); return 0; }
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
    void query_destroy(unsigned) override { }
    void color_write(int) override { unsupported("color mask"); }
    float anisotropy() override { return 1.f; }
    float anisotropy_max() override { return 1.f; }
    void set_anisotropy(float) override { }

protected:
    void *native_window_ = nullptr;
    void *native_instance_ = nullptr;
    struct ErrorCheckpoint { int unsupported, backend; };
    ErrorCheckpoint error_checkpoint() const { return {pending_unsupported_, pending_backend_errors_}; }
    void record_unreported_failure(ErrorCheckpoint before) {
        if (before.unsupported == pending_unsupported_ && before.backend == pending_backend_errors_)
            record_backend_error();
    }
    void record_backend_error() {
        if (pending_backend_errors_ < INT_MAX) ++pending_backend_errors_;
    }
    void unsupported(const char *operation) {
        if (pending_unsupported_ < INT_MAX) ++pending_unsupported_;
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
    int pending_unsupported_ = 0;
    int pending_backend_errors_ = 0;
};

}  // namespace mare::engine::rhi

extern "C" void rhi_register_backends(void);
extern "C" int  rhi_gl_load(void);            // 0.23.7: glad's entry points, once a GL context is current (glad_impl.c); the GL version, 0 on failure   // main.cc, before anything draws

#endif
