// Native D3D12 bring-up pass: one fullscreen triangle to the Win32 DXGI swapchain.
// The rest of the game's RHI is intentionally unsupported until its pipelines/resources are ported.

#include "render/rhi_device.hh"
#include "rhi_backends.h"
#include "anisotropy.hh"
#include "native_geometry_layout.hh"
#include "native_geometry_failure_probe.hh"
#include "native_geometry_reuse.hh"
#include "native_gpu_timing.hh"
#include "native_occlusion_queries.hh"
#include "native_shader_package.hh"
#include "texture_pixels.hh"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <cstdint>
#include <algorithm>
#include <limits>
#include <unordered_map>
#include <vector>
#include <utility>

extern "C" {
#include "core/diag.h"
}

#if defined(_WIN32) && defined(__has_include)
#  if __has_include(<d3d12.h>) && __has_include(<dxgi1_6.h>)
#    define MARE_DX12_HEADERS 1
#  endif
#endif

#ifdef MARE_DX12_HEADERS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_6.h>
#if defined(MARE_DX12_NATIVE_PASS)
#include "dx12_vs.h"
#include "dx12_ps.h"
#include "dx12_mip_vs.h"
#include "dx12_mip_ps.h"
#include "dx12_shadow_probe.h"
#include "dx12_geometry_vs.h"
#include "dx12_geometry_ps.h"
#endif
#ifdef MARE_EXPERIMENTAL_NATIVE_UI
#include "native_ui_shaders.h"
#endif
#ifdef MARE_EXPERIMENTAL_NATIVE_GAME_PASSES
#include "native_game_shaders.h"
#endif
#endif

namespace mare::engine::rhi {

#ifdef MARE_DX12_HEADERS

class Dx12Device final : public UnsupportedDevice {
public:
    const char *backend_name() override { return "dx12"; }
    int tessellation_supported() override {
        return native_ready_ && native_game_tessellation_test_enabled() && tessellation_driver_ok();
    }
#ifdef MARE_EXPERIMENTAL_NATIVE_GAME_PASSES
    // Full game renderer: every game pass has a native pipeline and device recovery covers all owners.
    int gameplay_supported() override { return native_ready_ ? 1 : 0; }
#endif

    void init() override {
        if (!attempted_) bring_up();
    }
    bool init_checked() override {
        init();
        return native_ready_;
    }
    bool device_lost() override { return device_removed_ || (device_ && FAILED(device_removed_reason())); }
    bool recovery_supported() override { return true; }
    float anisotropy() override { return anisotropy_; }
    float anisotropy_max() override { return device_ ? 16.f : 1.f; }
    void set_anisotropy(float level) override {
        if (!std::isfinite(level)) {
            LOG_ERROR("rhi", "dx12: non-finite anisotropy level");
            record_backend_error();
            return;
        }
        anisotropy_ = std::round(std::max(1.f, std::min(anisotropy_max(), level)));
    }

    const char *info() override {
        if (!attempted_) bring_up();
        static char buf[640];
        if (native_ready_)
            snprintf(buf, sizeof buf, "D3D12 %s, feature level %u.%u, native Win32 swapchain triangle pass (%ux%u)%s",
                     adapter_, fl_major_, fl_minor_, width_, height_, native_scope_suffix());
        else
            snprintf(buf, sizeof buf, "D3D12 native pass unavailable (%s); no GL fallback", why_);
        return buf;
    }

    int sky_offscreen(const float *, int, int, unsigned char *) override {
        unsupported("DX12 offscreen sky pass");
        return 0;
    }

    void shutdown() override {
        native_ready_ = false;
        frame_open_ = false;
        if (queue_ && fence_ && !wait_gpu(inject_shutdown_signal_failure_)) {
            const HRESULT reason = device_removed_reason();
            if (SUCCEEDED(reason)) {
                LOG_ERROR("rhi", "dx12: retaining device resources because GPU completion could not be established; retry shutdown");
                return;
            }
            LOG_ERROR("rhi", "dx12: device removed (reason 0x%08lx); releasing device resources",
                      static_cast<unsigned long>(reason));
        }
        collect_retired_targets(0);
        collect_retired_targets(1);
#ifdef MARE_EXPERIMENTAL_NATIVE_UI
        for (auto &entry : cached_native_draws_)
            for (NativeDrawResources &draw : entry.second) free_native_draw(draw);
        cached_native_draws_.clear();
        cached_native_draw_count_ = cached_native_draw_bytes_ = 0;
        free_draw_rings();
#endif
        for (IUnknown *object : failed_submission_objects_) object->Release();
        failed_submission_objects_.clear();
#ifdef MARE_EXPERIMENTAL_NATIVE_GAME_PASSES
        if (probe_backbuffer_) { probe_backbuffer_->Release(); probe_backbuffer_ = nullptr; }
        probe_backbuffer_submitted_ = false;
#endif
        for (auto &entry : offscreen_targets_) {
            if (entry.second.rtv) entry.second.rtv->Release();
            if (entry.second.dsv) entry.second.dsv->Release();
            if (entry.second.shadow_sampler) entry.second.shadow_sampler->Release();
        }
        offscreen_targets_.clear();
        active_target_ = 0;
        scissor_enabled_ = false;
        current_viewport_ = {};
        for (auto &entry : geometries_) {
            free_geometry_buffer(entry.second.vertices);
            free_geometry_buffer(entry.second.indices);
            free_geometry_buffer(entry.second.instances);
        }
        geometries_.clear();
        geometry_memory_.active_vertex_bytes = geometry_memory_.active_index_bytes = geometry_memory_.active_instance_bytes = 0;
        reusable_geometry_.clear([this](GeometryBuffer &buffer) { free_geometry_buffer(buffer); });
#ifdef MARE_EXPERIMENTAL_NATIVE_UI
        for (auto &entry : native_pipelines_) free_native_pipeline(entry.second);
        native_pipelines_.clear();
        bound_native_pipeline_ = 0;
        std::memset(bound_native_textures_, 0, sizeof bound_native_textures_);
        native_pipeline_mode_ = false;
#endif
        for (auto &entry : textures_) free_texture(entry.second);
        textures_.clear();
        for (auto &entry : mip_pipelines_) entry.second->Release();
        mip_pipelines_.clear();
        if (mip_root_) { mip_root_->Release(); mip_root_ = nullptr; }
        for (unsigned i = 0; i < 2; ++i) {
            if (targets_[i]) { targets_[i]->Release(); targets_[i] = nullptr; }
            if (allocators_[i]) { allocators_[i]->Release(); allocators_[i] = nullptr; }
        }
        if (pipeline_) { pipeline_->Release(); pipeline_ = nullptr; }
        if (geometry_probe_pipeline_) { geometry_probe_pipeline_->Release(); geometry_probe_pipeline_ = nullptr; }
        if (root_signature_) { root_signature_->Release(); root_signature_ = nullptr; }
        if (command_list_) { command_list_->Release(); command_list_ = nullptr; }
        if (rtv_heap_) { rtv_heap_->Release(); rtv_heap_ = nullptr; }
        if (swapchain_) { swapchain_->Release(); swapchain_ = nullptr; }
        if (fence_) { fence_->Release(); fence_ = nullptr; }
        if (timer_readback_) { timer_readback_->Release(); timer_readback_ = nullptr; }
        if (timer_heap_) { timer_heap_->Release(); timer_heap_ = nullptr; }
        if (occlusion_readback_) { occlusion_readback_->Release(); occlusion_readback_ = nullptr; }
        if (occlusion_heap_) { occlusion_heap_->Release(); occlusion_heap_ = nullptr; }
        occlusion_.reset();
        occlusion_attempted_ = false;
        color_write_ = true;
        if (queue_) { queue_->Release(); queue_ = nullptr; }
        if (device_) { device_->Release(); device_ = nullptr; }
        if (adapter_obj_) { adapter_obj_->Release(); adapter_obj_ = nullptr; }
        if (factory_) { factory_->Release(); factory_ = nullptr; }
        if (fence_event_) { CloseHandle(fence_event_); fence_event_ = nullptr; }
        if (d3d12_lib_) { FreeLibrary(d3d12_lib_); d3d12_lib_ = nullptr; }
        if (dxgi_lib_) { FreeLibrary(dxgi_lib_); dxgi_lib_ = nullptr; }
        attempted_ = false;
        device_removed_ = false;
        fence_value_ = 0;
        frame_fence_values_[0] = frame_fence_values_[1] = 0;
        present_count_ = 0;
        geometry_stats_ = {};
        anisotropy_ = 1.f;
        timer_state_ = {};
        timer_tick_ms_ = 0.0;
        timers_available_ = false;
        timer_frame_ready_ = false;
    }
    bool shutdown_checked() override {
        shutdown();
        return !attempted_ && !device_ && !queue_ && !fence_;
    }

    rhi_frame_result_t frame_begin(int w, int h, float r, float g, float b) override {
#ifdef MARE_EXPERIMENTAL_NATIVE_GAME_PASSES
        if (probe_backbuffer_) {
            LOG_ERROR("rhi", "dx12: backbuffer probe must be read before beginning another frame");
            record_backend_error();
            return RHI_FRAME_ERROR;
        }
#endif
        if (frame_open_) {
            LOG_ERROR("rhi", "dx12: frame_begin called before frame_end");
            record_backend_error();
            return RHI_FRAME_ERROR;
        }
        if (!native_ready_) {
            record_backend_error();
            LOG_ERROR("rhi", "dx12: frame_begin refused on unavailable device or swapchain: %s", why_);
            return RHI_FRAME_ERROR;
        }
        trace_memory_budget();
        if (w <= 0 || h <= 0) return RHI_FRAME_SKIPPED;
        RECT rect = {};
        if (!GetClientRect((HWND)native_window_, &rect)) {
            fail("GetClientRect failed");
            return RHI_FRAME_ERROR;
        }
        unsigned rw = (unsigned)(rect.right - rect.left);
        unsigned rh = (unsigned)(rect.bottom - rect.top);
        if (w > 0) rw = (unsigned)w;
        if (h > 0) rh = (unsigned)h;
        if (!rw || !rh) return RHI_FRAME_SKIPPED;
        if (rw != width_ || rh != height_) {
            if (!resize(rw, rh)) return RHI_FRAME_ERROR;
        }

        const unsigned index = swapchain_->GetCurrentBackBufferIndex();
        const bool trace_frame = std::getenv("MARE_FRAME_TRACE") != nullptr;
        const double fence_start = trace_frame ? diag_now() : 0.0;
        const bool fence_ready = index < 2 && wait_fence(frame_fence_values_[index]);
        if (trace_frame) metric_set(metric_id("rhi.frame_fence_ms"), (diag_now() - fence_start) * 1000.0);
        if (!fence_ready) {
            if (index >= 2) fail("invalid swapchain backbuffer index");
            return RHI_FRAME_ERROR;
        }
        if (!collect_gpu_timers(index)) return RHI_FRAME_ERROR;
        timer_frame_ready_ = false;
        collect_occlusion_queries(index);
        // the other slot's frame may have retired too: its answers need not wait a frame more
        if (occlusion_.pending(index ^ 1u) && fence_->GetCompletedValue() >= frame_fence_values_[index ^ 1u])
            collect_occlusion_queries(index ^ 1u);
        const double retire_start = trace_frame ? diag_now() : 0.0;
        collect_retired_targets(index);
        if (trace_frame) metric_set(metric_id("rhi.frame_retire_ms"), (diag_now() - retire_start) * 1000.0);
        HRESULT hr = allocators_[index]->Reset();
        if (SUCCEEDED(hr)) hr = command_list_->Reset(allocators_[index], pipeline_);
        if (FAILED(hr)) {
            fail_hresult("command allocator/list reset failed", hr);
            return RHI_FRAME_ERROR;
        }
#ifdef MARE_EXPERIMENTAL_NATIVE_UI
        bound_draw_heaps_[0] = bound_draw_heaps_[1] = nullptr;   // a reset list has no heaps bound
#endif
        if (timers_available_) {
            timer_state_.prepare(index);
            timer_frame_ready_ = true;
        }
        if (occlusion_heap_) occlusion_.prepare(index);

        D3D12_RESOURCE_BARRIER barrier = {};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = targets_[index];
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
        command_list_->ResourceBarrier(1, &barrier);

        D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap_->GetCPUDescriptorHandleForHeapStart();
        rtv.ptr += (SIZE_T)index * rtv_stride_;
        command_list_->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
        const float clear[4] = { r, g, b, 1.f };
        const D3D12_RECT clear_rect = current_scissor(width_, height_);
        if (clear_rect.left < clear_rect.right && clear_rect.top < clear_rect.bottom)
            command_list_->ClearRenderTargetView(rtv, clear, 1, &clear_rect);
        D3D12_VIEWPORT viewport = { 0.f, 0.f, (float)width_, (float)height_, 0.f, 1.f };
        current_viewport_ = viewport;
        command_list_->RSSetViewports(1, &viewport);
        apply_scissor(width_, height_);
#ifdef MARE_EXPERIMENTAL_NATIVE_UI
        if (!native_pipeline_mode_) {
#endif
        command_list_->SetGraphicsRootSignature(root_signature_);
        command_list_->SetPipelineState(pipeline_);
        command_list_->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        if (clear_rect.left < clear_rect.right && clear_rect.top < clear_rect.bottom)
            command_list_->DrawInstanced(3, 1, 0, 0);
#ifdef MARE_EXPERIMENTAL_NATIVE_UI
        }
#endif
        frame_index_ = index;
        frame_open_ = true;
        return RHI_FRAME_READY;
    }

    enum class FrameFailure { none, present, signal };
    rhi_frame_result_t frame_end() override { return finish_frame(FrameFailure::none); }

    rhi_frame_result_t finish_frame(FrameFailure injected_failure) {
        if (!frame_open_) {
            LOG_ERROR("rhi", "dx12: frame_end called without an open frame");
            record_backend_error();
            return RHI_FRAME_ERROR;
        }
        if (!native_ready_) {
            frame_open_ = false;
            timer_frame_ready_ = false;
            occlusion_.finish(false);
            LOG_ERROR("rhi", "dx12: abandoning frame after backend failure; submission suppressed");
            record_backend_error();
            return RHI_FRAME_ERROR;
        }
        if (timer_frame_ready_ && timer_state_.open()) {
            LOG_ERROR("rhi", "dx12: frame_end called with an open GPU timing scope");
            record_backend_error();
            return RHI_FRAME_ERROR;
        }
        if (active_target_) end_target();
        frame_open_ = false;
        const unsigned index = frame_index_;
        timer_frame_ready_ = false;
        D3D12_RESOURCE_BARRIER barrier = {};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = targets_[index];
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
        command_list_->ResourceBarrier(1, &barrier);
        if (timers_available_) {
            const UINT query_base = index * NativeGpuTiming::queries_per_frame;
            for (int scope = 0; scope < timer_state_.count(); ++scope) {
                if (!timer_state_.issued(index, scope)) continue;
                const UINT first_query = query_base + scope * 2;
                command_list_->ResolveQueryData(
                    timer_heap_, D3D12_QUERY_TYPE_TIMESTAMP, first_query, 2,
                    timer_readback_, first_query * sizeof(uint64_t));
            }
        }
        if (occlusion_heap_ && occlusion_.recording()) {
            UINT open_query = 0;
            if (occlusion_.end(&open_query)) {
                command_list_->EndQuery(occlusion_heap_, D3D12_QUERY_TYPE_BINARY_OCCLUSION, open_query);
                LOG_ERROR("rhi", "dx12: frame_end called with an open occlusion query");
                record_backend_error();
            }
            const UINT first_query = NativeOcclusionQueries::global(index, 0);
            if (const UINT count = occlusion_.used(index))
                command_list_->ResolveQueryData(
                    occlusion_heap_, D3D12_QUERY_TYPE_BINARY_OCCLUSION, first_query, count,
                    occlusion_readback_, (UINT64)first_query * sizeof(uint64_t));
        }
        const HRESULT close_result = command_list_->Close();
        if (FAILED(close_result)) {
            fail_hresult("command list close failed", close_result);
            return RHI_FRAME_ERROR;
        }
        ID3D12CommandList *lists[] = { command_list_ };
        queue_->ExecuteCommandLists(1, lists);
        // Track the submitted work even when Present fails.
        if (!signal_gpu(injected_failure == FrameFailure::signal)) return RHI_FRAME_ERROR;
        frame_fence_values_[index] = fence_value_;
        occlusion_.finish(true);
#ifdef MARE_EXPERIMENTAL_NATIVE_GAME_PASSES
        if (probe_backbuffer_) probe_backbuffer_submitted_ = true;
#endif
        const HRESULT present_result = injected_failure == FrameFailure::present
            ? E_FAIL : rhi_swap_interval() ? swapchain_->Present(1, 0)
                     : swapchain_->Present(0, (swapchain_flags_ & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING) ? DXGI_PRESENT_ALLOW_TEARING : 0);
        if (FAILED(present_result)) {
            fail_hresult("IDXGISwapChain::Present failed", present_result);
            return RHI_FRAME_ERROR;
        }
        ++present_count_;
        return RHI_FRAME_READY;
    }

    ~Dx12Device() override { shutdown(); }

    rhi_geometry_t geometry_make(const rhi_layout_t *layout, const void *verts, int nverts,
                                 const unsigned *indices, int nindices) override;
    void geometry_free(rhi_geometry_t *g) override;
    void geometry_update(rhi_geometry_t *g, const void *verts, int nverts) override;
    void geometry_instances(rhi_geometry_t *g, const void *data, int n) override;
    int geometry_instances_checked(rhi_geometry_t *g, const void *data, int n) override;
    rhi_texture_t texture_make(int, int, rhi_format_t, rhi_filter_t, rhi_wrap_t, const void *) override;
    void texture_update(rhi_texture_t *, const void *) override;
    void texture_update_rect(rhi_texture_t *, int, int, int, int, const void *) override;
    int texture_update_rect_checked(rhi_texture_t *, int, int, int, int, const void *) override;
    void texture_destroy(rhi_texture_t *) override;
#ifdef MARE_EXPERIMENTAL_NATIVE_UI
    rhi_pipeline_t pipeline_make(const rhi_pipeline_desc_t *) override;
    void pipeline_destroy(rhi_pipeline_t *) override;
    void pipeline_bind(const rhi_pipeline_t *) override;
    int uniform(const rhi_pipeline_t *, const char *) override;
    void set_f1(int, float) override;
    void set_f2(int, float, float) override;
    void set_f3(int, float, float, float) override;
    void set_f4(int, float, float, float, float) override;
    void set_i1(int, int) override;
    void set_mat4(int, const float *) override;
    void set_f3v(int, const float *, int) override;
    void set_f4v(int, const float *, int) override;
    void set_f1v(int, const float *, int) override;
    void texture_bind(int, const rhi_texture_t *) override;
    void draw(rhi_geometry_t *, int) override;
#endif
    rhi_target_t target_make(int, int, rhi_format_t, int) override;
    rhi_target_t target_depth_make(int, int) override;
    void target_begin(const rhi_target_t *, float, float, float) override;
    void target_resume(const rhi_target_t *) override;
    void target_clear_depth(const rhi_target_t *) override;
    void viewport(int, int, int, int) override;
    void scissor(int, int, int, int) override;
    void scissor_off() override;
    void target_snapshot(const rhi_target_t *, rhi_texture_t *) override;
    int target_snapshot_depth(const rhi_target_t *, rhi_texture_t *) override;
    void target_free(rhi_target_t *) override;
    void backbuffer(int, int) override;
    int read_pixels(int, int, int, int, unsigned char *) override;
    int read_pixels_supported() override { return native_ready_ ? 1 : 0; }
    void read_depth(const rhi_target_t *, float *) override;
    int target_read_rgba8(const rhi_target_t *, unsigned char *, size_t) override;
    int geometry_shader_supported() override {
#ifdef MARE_EXPERIMENTAL_NATIVE_GAME_PASSES
        const char *option = std::getenv("MARE_GEOM");
        return native_ready_ && !(option && !std::atoi(option));
#else
        return 0;
#endif
    }
    int texture_readback(const rhi_texture_t *, unsigned char *, size_t);
    int texture_mip_readback(const rhi_texture_t *, unsigned, unsigned char *, size_t);
#ifdef MARE_EXPERIMENTAL_NATIVE_GAME_PASSES
    int backbuffer_capture_record();
    int backbuffer_capture_read(unsigned char *, size_t);
    int backbuffer_wait_failure_probe();
#endif
    rhi_mem_t memory() override;
    int gpu_timers_supported() override { return native_ready_ && timers_available_; }
    int gpu_scope(const char *name) override {
        const int scope = timer_state_.scope(name);
        if (scope < 0) {
            LOG_ERROR("rhi", "dx12: invalid GPU scope name or scope capacity exceeded");
            record_backend_error();
        }
        return scope;
    }
    const char *gpu_scope_name(int scope) override { return timer_state_.name(scope); }
    int gpu_scope_count() override { return timer_state_.count(); }
    float gpu_ms(int scope) override { return timer_state_.ms(scope); }
    void gpu_begin(int scope) override {
        const int query = frame_open_ && timer_frame_ready_ ? timer_state_.begin(scope) : -1;
        if (query < 0) {
            record_backend_error();
            LOG_ERROR("rhi", "dx12: GPU scope requires an open timestamp-enabled frame and a nonnested, unused scope");
            return;
        }
        command_list_->EndQuery(timer_heap_, D3D12_QUERY_TYPE_TIMESTAMP, (UINT)query);
    }
    void gpu_end() override {
        const int query = frame_open_ && timer_frame_ready_ ? timer_state_.end() : -1;
        if (query < 0) {
            record_backend_error();
            LOG_ERROR("rhi", "dx12: GPU scope end without a matching begin");
            return;
        }
        command_list_->EndQuery(timer_heap_, D3D12_QUERY_TYPE_TIMESTAMP, (UINT)query);
    }
    void gpu_collect() override {}
#ifdef MARE_EXPERIMENTAL_NATIVE_GAME_PASSES
    // Occlusion queries (rhi.h): BINARY_OCCLUSION queries in a per-frame-slot range of one
    // heap, resolved into a readback buffer at frame end and read once the slot's fence
    // retired. Results never block (NativeOcclusionQueries).
    int occlusion_supported() override;
    unsigned query_make() override {
        if (!occlusion_supported()) return 0;
        const unsigned query = occlusion_.make();
        if (!query) {
            LOG_ERROR("rhi", "dx12: occlusion query handle capacity exceeded");
            record_backend_error();
        }
        return query;
    }
    void query_begin(unsigned query) override {
        if (!query) return;
        UINT index = 0;
        switch (occlusion_.begin(query, &index)) {
        case NativeOcclusionQueries::Begin::recorded:
            command_list_->BeginQuery(occlusion_heap_, D3D12_QUERY_TYPE_BINARY_OCCLUSION, index);
            break;
        case NativeOcclusionQueries::Begin::conservative: break;
        case NativeOcclusionQueries::Begin::invalid_handle:
            LOG_ERROR("rhi", "dx12: occlusion query begin with an unknown query");
            record_backend_error();
            break;
        case NativeOcclusionQueries::Begin::nested:
            LOG_ERROR("rhi", "dx12: nested occlusion query begin");
            record_backend_error();
            break;
        }
    }
    void query_end() override {
        UINT index = 0;
        if (occlusion_.end(&index) && occlusion_heap_ && frame_open_)
            command_list_->EndQuery(occlusion_heap_, D3D12_QUERY_TYPE_BINARY_OCCLUSION, index);
    }
    int query_result(unsigned query, int *passed) override { return occlusion_.result(query, passed); }
    void query_destroy(unsigned query) override { occlusion_.destroy(query); }
    void color_write(int on) override { color_write_ = on != 0; }
#endif
    void frame_stats_reset() override { geometry_stats_ = {}; }
    rhi_stats_t frame_stats() override { return geometry_stats_; }
    unsigned long long native_present_count() const { return present_count_; }
    int debug_errors();
    int shadow_sampler_probe(bool inject_signal_failure = false);
    int device_removed_failure_probe() {
        if (!native_ready_ || frame_open_ || !device_ || !fence_) {
            LOG_ERROR("rhi", "dx12: device removal probe requires an idle initialized device");
            return -1;
        }
        inject_device_removed_ = true;
        const bool ok = wait_fence(1);
        inject_device_removed_ = false;
        if (ok || native_ready_ || !std::strstr(why_, "0x887a0006")) {
            LOG_ERROR("rhi", "dx12: device removal reason was not reported");
            return 0;
        }
        return 1;
    }
    // A real removal, not a simulated one: ID3D12Device5::RemoveDevice puts the device in the
    // removed state the way a driver reset or TDR does; the next fence wait sees it.
    int real_device_removal_probe() {
        if (!native_ready_ || frame_open_ || !device_ || !fence_) {
            LOG_ERROR("rhi", "dx12: real device removal requires an idle initialized device");
            return -1;
        }
        ID3D12Device5 *device5 = nullptr;
        if (FAILED(device_->QueryInterface(IID_PPV_ARGS(&device5))) || !device5) {
            LOG_ERROR("rhi", "dx12: ID3D12Device5 unavailable; cannot remove the device");
            return 0;
        }
        device5->RemoveDevice();
        device5->Release();
        const HRESULT reason = device_->GetDeviceRemovedReason();
        LOG_INFO("rhi", "dx12: device removed for real (reason 0x%08lx)", static_cast<unsigned long>(reason));
        const bool ok = wait_fence(fence_value_ + 1);
        if (ok || !device_lost()) {
            LOG_ERROR("rhi", "dx12: real device removal was not observed");
            return 0;
        }
        return 1;
    }
    int shadow_wait_failure_probe() {
        const size_t before = failed_submission_objects_.size();
        const int result = shadow_sampler_probe(true);
        if (result != 0 || native_ready_ || failed_submission_objects_.size() != before + 9) {
            LOG_ERROR("rhi", "dx12: shadow failure did not retain submitted resources");
            return 0;
        }
        return 1;
    }
    int present_failure_probe() {
        if (!frame_open_ || !native_ready_) {
            LOG_ERROR("rhi", "dx12: present failure probe requires an open native frame");
            return -1;
        }
        const unsigned index = frame_index_;
        const UINT64 previous_fence = fence_value_;
        const rhi_frame_result_t end_result = finish_frame(FrameFailure::present);
        if (end_result != RHI_FRAME_ERROR || native_ready_ || frame_open_ || fence_value_ <= previous_fence ||
            frame_fence_values_[index] != fence_value_ || !std::strstr(why_, "0x80004005")) {
            LOG_ERROR("rhi", "dx12: present failure did not preserve the submitted frame fence");
            return 0;
        }
        return 1;
    }
    int signal_failure_probe() {
        if (!frame_open_ || !native_ready_) {
            LOG_ERROR("rhi", "dx12: signal failure probe requires an open native frame");
            return -1;
        }
        const unsigned index = frame_index_;
        const UINT64 previous_frame_fence = frame_fence_values_[index];
        const UINT64 previous_fence = fence_value_;
        const unsigned long long previous_present = present_count_;
        const rhi_frame_result_t end_result = finish_frame(FrameFailure::signal);
        if (end_result != RHI_FRAME_ERROR || native_ready_ || frame_open_ || fence_value_ != previous_fence + 1 ||
            frame_fence_values_[index] != previous_frame_fence || present_count_ != previous_present ||
            !std::strstr(why_, "0x80004005")) {
            LOG_ERROR("rhi", "dx12: signal failure was not handled as an untracked submission");
            return 0;
        }
        return 1;
    }
    int shutdown_wait_failure_probe() {
        if (!device_ || !queue_ || !fence_ || frame_open_) {
            LOG_ERROR("rhi", "dx12: shutdown failure probe requires an idle initialized device");
            return -1;
        }
        const rhi_mem_t before = geometry_memory_;
        ID3D12Device *const device = device_;
#ifdef MARE_EXPERIMENTAL_NATIVE_GAME_PASSES
        ID3D12Resource *const backbuffer_probe = probe_backbuffer_;
        const bool backbuffer_submitted = probe_backbuffer_submitted_;
#endif
        inject_shutdown_signal_failure_ = true;
        const bool shutdown_completed = rhi_shutdown_checked() != 0;
        inject_shutdown_signal_failure_ = false;
        if (shutdown_completed || device_ != device || !attempted_ || native_ready_ ||
#ifdef MARE_EXPERIMENTAL_NATIVE_GAME_PASSES
            probe_backbuffer_ != backbuffer_probe || probe_backbuffer_submitted_ != backbuffer_submitted ||
#endif
            before.ntextures != geometry_memory_.ntextures ||
            before.textures != geometry_memory_.textures ||
            before.nbuffers != geometry_memory_.nbuffers ||
            before.buffers != geometry_memory_.buffers ||
            before.active_vertex_bytes != geometry_memory_.active_vertex_bytes ||
            before.active_index_bytes != geometry_memory_.active_index_bytes ||
            before.active_instance_bytes != geometry_memory_.active_instance_bytes ||
            before.targets != geometry_memory_.targets) {
            LOG_ERROR("rhi", "dx12: shutdown failure did not retain device resources");
            return 0;
        }
        return 1;
    }
    int shutdown_device_removed_probe() {
        if (!device_ || !queue_ || !fence_ || frame_open_) {
            LOG_ERROR("rhi", "dx12: device removal shutdown probe requires an initialized device outside a frame");
            return -1;
        }
        if (!wait_gpu()) {
            LOG_ERROR("rhi", "dx12: device removal shutdown probe could not establish real GPU idle");
            return 0;
        }
        inject_shutdown_signal_failure_ = true;
        inject_device_removed_ = true;
        const bool shutdown_completed = rhi_shutdown_checked() != 0;
        inject_device_removed_ = false;
        inject_shutdown_signal_failure_ = false;
        if (!shutdown_completed || device_ || queue_ || fence_ || attempted_ || native_ready_ ||
            !textures_.empty() || !offscreen_targets_.empty() || !geometries_.empty() ||
            !failed_submission_objects_.empty() || geometry_memory_.ntextures ||
            geometry_memory_.textures || geometry_memory_.nbuffers ||
            geometry_memory_.buffers || geometry_memory_.targets ||
            geometry_memory_.active_vertex_bytes || geometry_memory_.active_index_bytes ||
            geometry_memory_.active_instance_bytes) {
            LOG_ERROR("rhi", "dx12: simulated device removal shutdown did not release all resources");
            return 0;
        }
        return 1;
    }
    int removed_resource_release_probe() {
        if (!native_ready_ || frame_open_) return -1;
        const unsigned char pixels[4] = {23, 42, 63, 84};
        rhi_texture_t texture = texture_make(1, 1, RHI_FMT_RGBA8, RHI_FILTER_NEAREST, RHI_WRAP_CLAMP, pixels);
        rhi_target_t target = target_make(2, 2, RHI_FMT_RGBA8, 0);
        const rhi_attr_t attrs[] = {{"position", 0, 2, 0, 0}};
        const rhi_layout_t layout = {attrs, 1, {2 * sizeof(float), 0}};
        const float vertices[] = {0, 0, 1, 0, 0, 1};
        rhi_geometry_t geometry = geometry_make(&layout, vertices, 3, nullptr, 0);
        if (!texture.id || !target.fbo || !geometry.vao || !wait_gpu()) return 0;
        inject_release_signal_failure_ = true;
        inject_device_removed_ = true;
        texture_destroy(&texture);
        target_free(&target);
        geometry_free(&geometry);
        inject_device_removed_ = false;
        inject_release_signal_failure_ = false;
        return !texture.id && !target.fbo && !geometry.vao && !native_ready_ ? 1 : 0;
    }
    int transfer_wait_failure_probe(const rhi_texture_t *handle) {
        auto it = handle ? textures_.find(handle->id) : textures_.end();
        if (!native_ready_ || frame_open_ || it == textures_.end() ||
            it->second.width != 1 || it->second.height != 1 ||
            it->second.input_pixel_bytes != 4) {
            LOG_ERROR("rhi", "dx12: transfer failure probe requires an idle 1x1 texture");
            return -1;
        }
        const size_t before = failed_submission_objects_.size();
        unsigned char output[4] = {23, 42, 63, 84};
        inject_transfer_signal_failure_ = true;
        const bool ok = transfer_texture(it->second, 0, 0, 1, 1, nullptr, output);
        inject_transfer_signal_failure_ = false;
        if (ok || native_ready_ || failed_submission_objects_.size() != before + 4 ||
            output[0] != 23 || output[1] != 42 || output[2] != 63 || output[3] != 84) {
            LOG_ERROR("rhi", "dx12: transfer failure did not retain submitted resources");
            return 0;
        }
        return 1;
    }
    int texture_update_failure_probe(rhi_texture_t *handle, int mode) {
        const auto texture = handle ? textures_.find(handle->id) : textures_.end();
        if (!native_ready_ || frame_open_ || mode < 0 || mode > 2 || texture == textures_.end() ||
            texture->second.depth || texture->second.width != (mode == 2 ? 2 : 1) ||
            texture->second.height != (mode == 2 ? 2 : 1) ||
            texture->second.input_pixel_bytes != 4 ||
            (mode == 2 && texture->second.mip_levels < 2)) {
            LOG_ERROR("rhi", "dx12: texture update failure probe requires an idle device and valid texture");
            return -1;
        }
        rhi_target_t target = {};
        if (mode == 1) {
            target = target_depth_make(2, 2);
            if (!target.fbo) return 0;
        }
        rhi_texture_t *updated = mode == 1 ? &target.depth : handle;
        const unsigned id = updated->id;
        const uint32_t values[] = {0x12345678, 0x23456789, 0x3456789a, 0x456789ab};
        const size_t before = failed_submission_objects_.size();
        const ErrorCheckpoint errors = error_checkpoint();
        inject_transfer_signal_failure_ = mode != 2;
        inject_mip_signal_failure_ = mode == 2;
        const int first_update = texture_update_rect_checked(updated, 0, 0, mode == 2 ? 2 : 1, mode == 2 ? 2 : 1, values);
        inject_transfer_signal_failure_ = false;
        inject_mip_signal_failure_ = false;
        const ErrorCheckpoint first = error_checkpoint();
        if (first_update || native_ready_ || updated->id != id || textures_.count(id) != 1 ||
            failed_submission_objects_.size() != before + (mode == 2 ? 5 : 4) ||
            first.backend != errors.backend + 1 || first.unsupported != errors.unsupported) {
            LOG_ERROR("rhi", "dx12: failed texture update did not retain submitted resources");
            return 0;
        }
        const int second_update = texture_update_rect_checked(updated, 0, 0, mode == 2 ? 2 : 1, mode == 2 ? 2 : 1, values);
        const ErrorCheckpoint second = error_checkpoint();
        return !second_update && updated->id == id && textures_.count(id) == 1 &&
               second.backend == first.backend + 1 && second.unsupported == first.unsupported;
    }
    int depth_read_failure_probe() {
        if (!native_ready_ || frame_open_) {
            LOG_ERROR("rhi", "dx12: depth read failure probe requires an idle device");
            return -1;
        }
        rhi_target_t target = target_depth_make(2, 2);
        if (!target.fbo) return 0;
        float output[4] = {-1.f, -1.f, -1.f, -1.f};
        const size_t before = failed_submission_objects_.size();
        const ErrorCheckpoint errors = error_checkpoint();
        inject_transfer_signal_failure_ = true;
        read_depth(&target, output);
        inject_transfer_signal_failure_ = false;
        const ErrorCheckpoint first = error_checkpoint();
        if (native_ready_ || failed_submission_objects_.size() != before + 4 ||
            first.backend != errors.backend + 1 || first.unsupported != errors.unsupported ||
            !std::all_of(output, output + 4, [](float value) { return value == -1.f; })) {
            LOG_ERROR("rhi", "dx12: failed depth read did not retain resources or preserve output");
            return 0;
        }
        read_depth(&target, output);
        const ErrorCheckpoint second = error_checkpoint();
        return second.backend == first.backend + 1 && second.unsupported == first.unsupported &&
               std::all_of(output, output + 4, [](float value) { return value == -1.f; });
    }
    int mip_wait_failure_probe(const rhi_texture_t *handle) {
        auto it = handle ? textures_.find(handle->id) : textures_.end();
        if (!native_ready_ || frame_open_ || it == textures_.end() || it->second.mip_levels < 2) {
            LOG_ERROR("rhi", "dx12: mip failure probe requires an idle mipmapped texture");
            return -1;
        }
        const size_t before = failed_submission_objects_.size();
        inject_mip_signal_failure_ = true;
        const bool ok = generate_mips(it->second);
        inject_mip_signal_failure_ = false;
        if (ok || native_ready_ || failed_submission_objects_.size() != before + 5) {
            LOG_ERROR("rhi", "dx12: mip failure did not retain submitted resources");
            return 0;
        }
        return 1;
    }
    unsigned mip_pipeline_count() const { return (unsigned)mip_pipelines_.size(); }
    int geometry_allocation_failure_probe();
    int dynamic_geometry_reuse_probe(bool free_in_frame);
    int texture_device_removed_probe();
    int texture_retention_failure_probe();
    int arm_texture_frame_retention_failure(int stage) {
        if ((!frame_open_ && stage != 6) || !native_ready_ || stage < 1 || stage > 7 ||
            inject_texture_frame_retention_failure_) return 0;
        inject_texture_frame_retention_failure_ = stage;
        return 1;
    }
    int target_creation_failure_probe(int mode, bool lost, bool in_frame);
#ifdef MARE_TEST_NATIVE_GAME_INTEGRATION
    int test_arm_geometry_allocation_failure(int countdown) {
        if (!native_ready_ || countdown < 1 || inject_geometry_allocation_countdown_) return 0;
        inject_geometry_allocation_countdown_ = countdown;
        return 1;
    }
    int test_arm_texture_allocation_failure(int stage) {
        if (!native_ready_ || stage < 1 || stage > 3 || (stage == 3 && !frame_open_) ||
            inject_texture_allocation_failure_) return 0;
        inject_texture_allocation_failure_ = stage;
        return 1;
    }
#endif
    int geometry_probe(bool inject_signal_failure = false);
    int geometry_signal_failure_probe() {
        const size_t geometry_count = geometries_.size();
        const size_t target_count = offscreen_targets_.size();
        const unsigned expected_geometry = next_geometry_;
        const int result = geometry_probe(true);
        if (result != 0 || native_ready_ || frame_open_ ||
            geometries_.size() != geometry_count + 1 ||
            offscreen_targets_.size() != target_count + 1 || !geometry_probe_pipeline_) {
            LOG_ERROR("rhi", "dx12: geometry submission failure did not retain GPU resources");
            return 0;
        }
        rhi_geometry_t geometry = {};
        geometry.vao = expected_geometry;
        const float values[] = {0, 0, 1, 0, 0, 1};
        const ErrorCheckpoint before = error_checkpoint();
        geometry_update(&geometry, values, 3);
        geometry_instances(&geometry, values, 1);
        const ErrorCheckpoint after = error_checkpoint();
        if (geometry.nverts != 0 || geometries_.count(expected_geometry) != 1 ||
            after.unsupported != before.unsupported || after.backend != before.backend + 2) {
            LOG_ERROR("rhi", "dx12: unavailable device accepted geometry updates");
            return 0;
        }
        return 1;
    }

private:
    bool attempted_ = false, native_ready_ = false;
    bool device_removed_ = false;
    bool inject_shutdown_signal_failure_ = false;
    bool inject_release_signal_failure_ = false;
    bool inject_transfer_signal_failure_ = false;
    bool inject_mip_signal_failure_ = false;
    bool inject_device_removed_ = false;
    bool inject_texture_creation_removed_ = false;
    std::vector<IUnknown *> failed_submission_objects_;
    bool frame_open_ = false;
#ifdef MARE_EXPERIMENTAL_NATIVE_GAME_PASSES
    ID3D12Resource *probe_backbuffer_ = nullptr;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT probe_backbuffer_footprint_ = {};
    UINT64 probe_backbuffer_size_ = 0;
    unsigned probe_backbuffer_width_ = 0, probe_backbuffer_height_ = 0, probe_backbuffer_index_ = 0;
    bool probe_backbuffer_submitted_ = false;
#endif
    unsigned frame_index_ = 0;
    unsigned long long present_count_ = 0;
    char why_[192] = "native HWND/HINSTANCE not supplied";
    char adapter_[160] = "";
    unsigned adapter_vendor_ = 0;
    // Driver workaround: on Intel GPUs the DX12 hull/domain path draws the tessellated sea and
    // terrain wrong (flat, misplaced; no debug-layer message) while the same shaders are right on
    // NVIDIA and on Intel through Vulkan. Tessellation stays off there unless
    // MARE_DX12_INTEL_TESSELLATION=1; the untessellated passes draw correctly.
    bool tessellation_driver_ok() const {
        if (adapter_vendor_ != 0x8086) return true;
        const char *force = std::getenv("MARE_DX12_INTEL_TESSELLATION");
        return force && !std::strcmp(force, "1");
    }
    bool memory_trace_ = false;
    double memory_trace_next_ = 0.0;
#ifdef MARE_TEST_NATIVE_GAME_INTEGRATION
    int test_memory_trace_failure_ = 0;
#endif
    unsigned fl_major_ = 0, fl_minor_ = 0, width_ = 0, height_ = 0;
    float anisotropy_ = 1.f;
    unsigned rtv_stride_ = 0;
    UINT64 fence_value_ = 0;
    UINT64 frame_fence_values_[2] = {};
    NativeGpuTiming timer_state_;
    ID3D12QueryHeap *timer_heap_ = nullptr;
    ID3D12Resource *timer_readback_ = nullptr;
    double timer_tick_ms_ = 0.0;
    bool timers_available_ = false, timer_frame_ready_ = false;
    NativeOcclusionQueries occlusion_;
    ID3D12QueryHeap *occlusion_heap_ = nullptr;
    ID3D12Resource *occlusion_readback_ = nullptr;
    bool occlusion_attempted_ = false;
    bool color_write_ = true;   // rhi_color_write: keyed into the native pipeline variants
    void collect_occlusion_queries(unsigned slot) {
        if (!occlusion_.pending(slot)) return;
        const UINT first = NativeOcclusionQueries::global(slot, 0), count = occlusion_.used(slot);
        const D3D12_RANGE read_range = {(SIZE_T)first * sizeof(uint64_t), (SIZE_T)(first + count) * sizeof(uint64_t)};
        void *mapped = nullptr;
        const bool readable = occlusion_.submitted(slot) && occlusion_readback_ &&
                              SUCCEEDED(occlusion_readback_->Map(0, &read_range, &mapped)) && mapped;
        const uint64_t *samples = readable ? static_cast<const uint64_t *>(mapped) : nullptr;
        if (occlusion_.submitted(slot) && !readable)
            LOG_WARN("rhi", "dx12: occlusion query readback map failed; treating answers as visible");
        occlusion_.complete(slot, false, [samples](unsigned index, uint64_t *value) {
            if (!samples) return false;
            *value = samples[index];
            return true;
        });
        if (readable) {
            const D3D12_RANGE written = {0, 0};
            occlusion_readback_->Unmap(0, &written);
        }
    }
    HMODULE d3d12_lib_ = nullptr, dxgi_lib_ = nullptr;
    IDXGIFactory6 *factory_ = nullptr;
    UINT swapchain_flags_ = 0;   // DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING when supported (swap interval 0)
    IDXGIAdapter1 *adapter_obj_ = nullptr;
    ID3D12Device *device_ = nullptr;
    ID3D12CommandQueue *queue_ = nullptr;
    IDXGISwapChain3 *swapchain_ = nullptr;
    ID3D12DescriptorHeap *rtv_heap_ = nullptr;
    ID3D12Resource *targets_[2] = {};
    ID3D12CommandAllocator *allocators_[2] = {};
    ID3D12GraphicsCommandList *command_list_ = nullptr;
    ID3D12RootSignature *root_signature_ = nullptr;
    ID3D12PipelineState *pipeline_ = nullptr;
    ID3D12PipelineState *geometry_probe_pipeline_ = nullptr;
    ID3D12RootSignature *mip_root_ = nullptr;
    std::unordered_map<int, ID3D12PipelineState *> mip_pipelines_;
    ID3D12Fence *fence_ = nullptr;
    HANDLE fence_event_ = nullptr;
    struct GeometryBuffer {
        ID3D12Resource *resource = nullptr;
        void *mapped = nullptr;
        size_t bytes = 0;
        unsigned recycle_owner = 0;
    };
    struct Geometry {
        GeometryBuffer vertices, indices, instances;
        int vertex_stride = 0, instance_stride = 0, instance_capacity = 0, instance_count = 0;
        NativeGeometryLayout layout;
    };
#ifdef MARE_EXPERIMENTAL_NATIVE_UI
    struct NativePipelineVariant {
        DXGI_FORMAT color = DXGI_FORMAT_UNKNOWN, depth = DXGI_FORMAT_UNKNOWN;
        bool framebuffer_origin = false;
        bool depth_test = false, depth_write = false;
        rhi_blend_t blend = RHI_BLEND_NONE;
        bool color_write = true;
        ID3D12PipelineState *pipeline = nullptr;
    };
    struct NativePipeline {
        const NativeShaderPackage *package = nullptr;
        NativeGeometryLayout geometry_layout;
        NativeUniformState uniforms;
        int origin_mask_location = -1, framebuffer_height_location = -1;
        bool depth_test = false, depth_write = false;
        bool cache_draws = false;
        rhi_blend_t blend = RHI_BLEND_NONE;
        ID3D12RootSignature *root = nullptr;
        std::vector<NativePipelineVariant> variants;
    };
    struct NativeDrawResources {
        GeometryBuffer uniforms;
        ID3D12DescriptorHeap *srv = nullptr, *sampler = nullptr;
        unsigned sampler_count = 0;
        bool cacheable = false;
    };
    std::unordered_map<unsigned, NativePipeline> native_pipelines_;
    std::vector<NativePipeline> retired_native_pipelines_[2];
    std::vector<NativeDrawResources> retired_native_draws_[2];
    std::unordered_map<uint64_t, std::vector<NativeDrawResources>> cached_native_draws_;
    size_t cached_native_draw_count_ = 0, cached_native_draw_bytes_ = 0;
    static constexpr size_t native_draw_cache_max_count_ = 2048;
    static constexpr size_t native_draw_cache_max_bytes_ = 8 * 1024 * 1024;
    static uint64_t native_draw_key(size_t uniform_bytes, unsigned sampler_count) {
        return (uint64_t(uniform_bytes) << 32) | sampler_count;
    }
    void free_native_draw(NativeDrawResources &draw) {
        if (draw.srv) draw.srv->Release();
        if (draw.sampler) draw.sampler->Release();
        free_geometry_buffer(draw.uniforms);
        draw = {};
    }
    // Per-frame draw rings (PROPOSALS.md point 6): native draws suballocate their uniforms from
    // one mapped upload buffer and their SRV tables from one shader-visible heap per frame in
    // flight, and share sampler tables from one persistent heap, so a draw no longer binds its
    // own descriptor heaps (SetDescriptorHeaps per draw) or writes its samplers again. A draw
    // that does not fit falls back to the per-draw resources above. MARE_DX12_DRAW_RING=0 off.
    static constexpr size_t draw_ring_uniform_bytes_ = 16u * 1024u * 1024u;
    static constexpr UINT draw_ring_srv_capacity_ = 65536;
    static constexpr UINT draw_ring_sampler_capacity_ = 2048;   // D3D12 shader-visible sampler limit
    GeometryBuffer draw_ring_uniforms_[2];
    size_t draw_ring_uniform_used_[2] = {};
    ID3D12DescriptorHeap *draw_ring_srv_[2] = {};
    UINT draw_ring_srv_used_[2] = {};
    ID3D12DescriptorHeap *draw_ring_samplers_ = nullptr;
    UINT draw_ring_sampler_used_ = 0;
    std::unordered_map<std::string, UINT> draw_ring_sampler_tables_;
    ID3D12DescriptorHeap *bound_draw_heaps_[2] = {};
    int draw_ring_state_ = -1;                  // -1 not read, 0 off, 1 on, 2 failed (fallback only)
    bool draw_ring_ready(unsigned index);
    void free_draw_rings() {
        for (unsigned i = 0; i < 2; ++i) {
            free_geometry_buffer(draw_ring_uniforms_[i]);
            if (draw_ring_srv_[i]) { draw_ring_srv_[i]->Release(); draw_ring_srv_[i] = nullptr; }
            draw_ring_uniform_used_[i] = 0; draw_ring_srv_used_[i] = 0;
        }
        if (draw_ring_samplers_) { draw_ring_samplers_->Release(); draw_ring_samplers_ = nullptr; }
        draw_ring_sampler_used_ = 0;
        draw_ring_sampler_tables_.clear();
        bound_draw_heaps_[0] = bound_draw_heaps_[1] = nullptr;
        if (draw_ring_state_ == 1 || draw_ring_state_ == 2) draw_ring_state_ = -1;
    }
    void bind_draw_heaps(ID3D12DescriptorHeap *srv, ID3D12DescriptorHeap *sampler) {
        if (bound_draw_heaps_[0] == srv && bound_draw_heaps_[1] == sampler) return;
        ID3D12DescriptorHeap *heaps[] = {srv, sampler};
        command_list_->SetDescriptorHeaps(2, heaps);
        bound_draw_heaps_[0] = srv; bound_draw_heaps_[1] = sampler;
    }
    unsigned next_native_pipeline_ = 1, bound_native_pipeline_ = 0;
    unsigned bound_native_textures_[32] = {};
    bool native_pipeline_mode_ = false;
#endif
    struct Texture {
        ID3D12Resource *resource = nullptr;
        int width = 0, height = 0;
        DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
        size_t pixel_bytes = 4;
        size_t input_pixel_bytes = 4;
        size_t bytes = 0;
        unsigned mip_levels = 1;
        rhi_filter_t filter = RHI_FILTER_NEAREST;
        rhi_wrap_t wrap = RHI_WRAP_CLAMP;
        bool depth = false, shadow = false;
        bool target = false, framebuffer_origin = false;
    };
    std::unordered_map<unsigned, Texture> textures_;
    unsigned next_texture_ = 1;
    struct OffscreenTarget {
        rhi_target_t handle = {};
        ID3D12DescriptorHeap *rtv = nullptr, *dsv = nullptr;
        ID3D12DescriptorHeap *shadow_sampler = nullptr;
    };
    struct RetiredTarget {
        OffscreenTarget target;
        Texture color, depth;
    };
    std::vector<RetiredTarget> retired_targets_[2];
    std::vector<Texture> retired_textures_[2];
    std::vector<GeometryBuffer> retired_geometry_[2];
    std::vector<ID3D12Resource *> retired_uploads_[2];
    std::vector<ID3D12DescriptorHeap *> retired_descriptors_[2];
    std::unordered_map<unsigned, OffscreenTarget> offscreen_targets_;
    unsigned next_target_ = 1, active_target_ = 0;
    bool scissor_enabled_ = false;
    int scissor_x_ = 0, scissor_y_ = 0, scissor_w_ = 0, scissor_h_ = 0;
    D3D12_VIEWPORT current_viewport_ = {};
    std::unordered_map<unsigned, Geometry> geometries_;
    unsigned next_geometry_ = 1;
    rhi_mem_t geometry_memory_ = {};
    NativeGeometryReuse<GeometryBuffer> reusable_geometry_;
    unsigned long long geometry_buffer_allocations_ = 0;
    // 1 when geometry buffers use D3D12_HEAP_TYPE_GPU_UPLOAD (CPU-writable VRAM with resizable
    // BAR), 0 for the UPLOAD heap in system memory; -1 until checked. MARE_DX12_GEOMETRY_VRAM=0
    // keeps system memory.
    int geometry_gpu_upload_ = -1;
    bool geometry_gpu_upload_supported();
    int inject_geometry_allocation_countdown_ = 0;
    bool inject_geometry_retirement_failure_ = false;
    bool inject_geometry_registry_failure_ = false;
    int inject_target_heap_stage_ = 0;
    HRESULT inject_target_heap_result_ = S_OK;
    bool inject_texture_retention_failure_ = false;
    int inject_texture_frame_retention_failure_ = 0;
#ifdef MARE_TEST_NATIVE_GAME_INTEGRATION
    int inject_texture_allocation_failure_ = 0;
#endif
    rhi_stats_t geometry_stats_ = {};

    bool make_geometry_buffer(GeometryBuffer &out, size_t bytes, const void *data, bool prefer_vram = false);
    void free_geometry_buffer(GeometryBuffer &buffer);
    bool make_dynamic_geometry_buffer(GeometryBuffer &, unsigned, size_t, const void *);
    void recycle_geometry_buffer(GeometryBuffer &);
    void free_texture(Texture &texture);
    bool transfer_texture(Texture &, int, int, int, int, const void *, unsigned char *, unsigned = 0);
    bool upload_texture_in_frame(Texture &, int, int, int, int, const void *);
    bool upload_depth_rect_in_frame(Texture &, int, int, int, int, const void *);
    bool generate_mips(Texture &);
    bool prepare_mip_descriptors(Texture &, ID3D12DescriptorHeap *&, ID3D12DescriptorHeap *&);
    void record_mip_draws(ID3D12GraphicsCommandList *, Texture &, ID3D12DescriptorHeap *, ID3D12DescriptorHeap *);
    void restore_after_mips();
    bool ensure_mip_pipeline(DXGI_FORMAT);
    rhi_texture_t make_texture(int, int, rhi_format_t, rhi_filter_t, rhi_wrap_t, const void *, bool);
    rhi_target_t make_target(int, int, rhi_format_t, bool, bool);
    void bind_target(const rhi_target_t *, bool, float, float, float);
    D3D12_RECT current_scissor(unsigned width, unsigned height) const;
    void apply_scissor(unsigned width, unsigned height);
    void end_target();
    bool snapshot(const rhi_target_t *, rhi_texture_t *, bool);
    void collect_retired_targets(unsigned);
#ifdef MARE_EXPERIMENTAL_NATIVE_UI
    void free_native_pipeline(NativePipeline &);
    ID3D12PipelineState *native_pipeline_variant(NativePipeline &, DXGI_FORMAT, DXGI_FORMAT, bool);
    void set_float_uniform(int, NativeUniformKind, const float *, int);
    void report_native_hresult(const char *, HRESULT);
#endif

    typedef HRESULT (WINAPI *PFN_D3D12_CREATE_DEVICE)(IUnknown *, D3D_FEATURE_LEVEL, REFIID, void **);
    typedef HRESULT (WINAPI *PFN_CREATE_DXGI_FACTORY2)(UINT, REFIID, void **);
    typedef HRESULT (WINAPI *PFN_D3D12_SERIALIZE_ROOT_SIGNATURE)(
        const D3D12_ROOT_SIGNATURE_DESC *, D3D_ROOT_SIGNATURE_VERSION, ID3DBlob **, ID3DBlob **);

    void fail(const char *message) {
        snprintf(why_, sizeof why_, "%s", message);
        native_ready_ = false;
        occlusion_.finish(false);
        record_backend_error();
        LOG_ERROR("rhi", "dx12 native pass: %s", why_);
    }

    HRESULT device_removed_reason() const {
        return inject_device_removed_ ? DXGI_ERROR_DEVICE_HUNG :
               device_ ? device_->GetDeviceRemovedReason() : S_OK;
    }

    void note_device_removed(const char *operation, HRESULT result) {
        const HRESULT reason = device_removed_reason();
        if (SUCCEEDED(reason)) return;
        device_removed_ = true;
        native_ready_ = false;
        snprintf(why_, sizeof why_, "%s (HRESULT 0x%08lx, device removed reason 0x%08lx)",
                 operation, static_cast<unsigned long>(result), static_cast<unsigned long>(reason));
    }

    void fail_hresult(const char *message, HRESULT result) {
        char detail[192];
        const HRESULT reason = device_removed_reason();
        if (FAILED(reason)) device_removed_ = true;
        if (FAILED(reason))
            snprintf(detail, sizeof detail, "%s (HRESULT 0x%08lx, device removed reason 0x%08lx)",
                     message, static_cast<unsigned long>(result), static_cast<unsigned long>(reason));
        else
            snprintf(detail, sizeof detail, "%s (HRESULT 0x%08lx)",
                     message, static_cast<unsigned long>(result));
        fail(detail);
    }

    void fail_device_removed() {
        const HRESULT reason = device_removed_reason();
        device_removed_ = true;
        char message[128];
        snprintf(message, sizeof message, "device removed during GPU fence wait (reason 0x%08lx)",
                 static_cast<unsigned long>(reason));
        fail(message);
    }

    bool wait_fence(UINT64 value) {
        if (!value) return true;
        const UINT64 completed = inject_device_removed_ ? UINT64_MAX : fence_->GetCompletedValue();
        if (completed == UINT64_MAX) {
            fail_device_removed();
            return false;
        }
        if (completed < value) {
            const HRESULT result = fence_->SetEventOnCompletion(value, fence_event_);
            if (FAILED(result)) {
                fail_hresult("GPU fence event registration failed", result);
                return false;
            }
            if (WaitForSingleObject(fence_event_, INFINITE) != WAIT_OBJECT_0) {
                fail("GPU fence wait failed");
                return false;
            }
            if (fence_->GetCompletedValue() == UINT64_MAX) {
                fail_device_removed();
                return false;
            }
        }
        return true;
    }

    bool collect_gpu_timers(unsigned frame_slot) {
        if (!timers_available_) return true;
        const size_t query_base = frame_slot * NativeGpuTiming::queries_per_frame;
        const D3D12_RANGE read_range = {
            (SIZE_T)(query_base * sizeof(uint64_t)),
            (SIZE_T)((query_base + NativeGpuTiming::queries_per_frame) * sizeof(uint64_t))};
        void *mapped = nullptr;
        const HRESULT result = timer_readback_->Map(0, &read_range, &mapped);
        if (FAILED(result) || !mapped) {
            fail_hresult("timestamp readback map failed", FAILED(result) ? result : E_POINTER);
            return false;
        }
        const uint64_t *timestamps = static_cast<const uint64_t *>(mapped);
        for (int scope = 0; scope < timer_state_.count(); ++scope) {
            if (!timer_state_.issued(frame_slot, scope)) continue;
            const uint64_t start = timestamps[query_base + scope * 2];
            const uint64_t end = timestamps[query_base + scope * 2 + 1];
            if (!timer_state_.complete(scope, start, end, 64, timer_tick_ms_)) {
                timer_readback_->Unmap(0, nullptr);
                fail("invalid completed timestamp scope result");
                return false;
            }
        }
        timer_readback_->Unmap(0, nullptr);
        return true;
    }

    bool wait_gpu(bool inject_signal_failure = false) {
        if (!queue_ || !fence_) return true;
        if (!signal_gpu(inject_signal_failure)) return false;
        return wait_fence(fence_value_);
    }

    bool wait_for_release() {
        if (wait_gpu(inject_release_signal_failure_)) return true;
        if (device_ && FAILED(device_removed_reason())) {
            LOG_ERROR("rhi", "dx12: device removed; releasing resource");
            return true;
        }
        return false;
    }

    bool signal_gpu(bool inject_failure = false) {
        ++fence_value_;
        const HRESULT result = inject_failure ? E_FAIL : queue_->Signal(fence_, fence_value_);
        if (FAILED(result)) {
            fail_hresult("queue signal failed", result);
            return false;
        }
        return true;
    }

    bool refresh_targets() {
        for (unsigned i = 0; i < 2; ++i) {
            if (targets_[i]) { targets_[i]->Release(); targets_[i] = nullptr; }
            const HRESULT result = swapchain_->GetBuffer(i, IID_PPV_ARGS(&targets_[i]));
            if (FAILED(result) || !targets_[i]) {
                fail_hresult("swapchain backbuffer acquisition failed", FAILED(result) ? result : E_FAIL);
                return false;
            }
            D3D12_CPU_DESCRIPTOR_HANDLE handle = rtv_heap_->GetCPUDescriptorHandleForHeapStart();
            handle.ptr += (SIZE_T)i * rtv_stride_;
            device_->CreateRenderTargetView(targets_[i], nullptr, handle);
        }
        return true;
    }

    bool resize(unsigned w, unsigned h) {
        if (!wait_gpu()) return false;
        for (unsigned i = 0; i < 2; ++i) {
            if (targets_[i]) { targets_[i]->Release(); targets_[i] = nullptr; }
        }
        HRESULT hr = swapchain_->ResizeBuffers(2, w, h, DXGI_FORMAT_R8G8B8A8_UNORM, swapchain_flags_);
        if (FAILED(hr)) {
            fail_hresult("swapchain ResizeBuffers failed", hr);
            return false;
        }
        width_ = w;
        height_ = h;
        frame_fence_values_[0] = frame_fence_values_[1] = 0;
        return refresh_targets();
    }

    bool make_pipeline(PFN_D3D12_SERIALIZE_ROOT_SIGNATURE serialize) {
#if !defined(MARE_DX12_NATIVE_PASS)
        (void)serialize;
        snprintf(why_, sizeof why_, "DXC native pass bytecode unavailable at build time");
        return false;
#else
        D3D12_ROOT_SIGNATURE_DESC rsd = {};
        rsd.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
        ID3DBlob *signature = nullptr, *errors = nullptr;
        if (FAILED(serialize(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &signature, &errors)) || !signature) {
            if (errors) errors->Release();
            snprintf(why_, sizeof why_, "root signature serialization failed");
            return false;
        }
        HRESULT hr = device_->CreateRootSignature(0, signature->GetBufferPointer(), signature->GetBufferSize(),
                                                   IID_PPV_ARGS(&root_signature_));
        signature->Release();
        if (errors) errors->Release();
        if (FAILED(hr) || !root_signature_) {
            snprintf(why_, sizeof why_, "CreateRootSignature failed");
            return false;
        }

        D3D12_GRAPHICS_PIPELINE_STATE_DESC pd = {};
        pd.pRootSignature = root_signature_;
        pd.VS = { dx12_vs_dxil, dx12_vs_dxil_size };
        pd.PS = { dx12_ps_dxil, dx12_ps_dxil_size };
        pd.BlendState.AlphaToCoverageEnable = FALSE;
        pd.BlendState.IndependentBlendEnable = FALSE;
        for (unsigned i = 0; i < 8; ++i) {
            pd.BlendState.RenderTarget[i].BlendEnable = FALSE;
            pd.BlendState.RenderTarget[i].LogicOpEnable = FALSE;
            pd.BlendState.RenderTarget[i].SrcBlend = D3D12_BLEND_ONE;
            pd.BlendState.RenderTarget[i].DestBlend = D3D12_BLEND_ZERO;
            pd.BlendState.RenderTarget[i].BlendOp = D3D12_BLEND_OP_ADD;
            pd.BlendState.RenderTarget[i].SrcBlendAlpha = D3D12_BLEND_ONE;
            pd.BlendState.RenderTarget[i].DestBlendAlpha = D3D12_BLEND_ZERO;
            pd.BlendState.RenderTarget[i].BlendOpAlpha = D3D12_BLEND_OP_ADD;
            pd.BlendState.RenderTarget[i].LogicOp = D3D12_LOGIC_OP_NOOP;
            pd.BlendState.RenderTarget[i].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        }
        pd.SampleMask = UINT_MAX;
        pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        pd.RasterizerState.FrontCounterClockwise = FALSE;
        pd.RasterizerState.DepthBias = D3D12_DEFAULT_DEPTH_BIAS;
        pd.RasterizerState.DepthBiasClamp = D3D12_DEFAULT_DEPTH_BIAS_CLAMP;
        pd.RasterizerState.SlopeScaledDepthBias = D3D12_DEFAULT_SLOPE_SCALED_DEPTH_BIAS;
        pd.RasterizerState.DepthClipEnable = TRUE;
        pd.RasterizerState.MultisampleEnable = FALSE;
        pd.RasterizerState.AntialiasedLineEnable = FALSE;
        pd.RasterizerState.ForcedSampleCount = 0;
        pd.RasterizerState.ConservativeRaster = D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF;
        pd.DepthStencilState.DepthEnable = FALSE;
        pd.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
        pd.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        pd.DepthStencilState.StencilEnable = FALSE;
        pd.InputLayout = { nullptr, 0 };
        pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pd.NumRenderTargets = 1;
        pd.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
        pd.SampleDesc.Count = 1;
        hr = device_->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&pipeline_));
        if (FAILED(hr) || !pipeline_) {
            snprintf(why_, sizeof why_, "CreateGraphicsPipelineState failed");
            return false;
        }
        return true;
#endif
    }

    void trace_memory_budget() {
        if (!memory_trace_) return;
        const double now = diag_now();
        if (now < memory_trace_next_) return;
        memory_trace_next_ = now + 1.0;
        IDXGIAdapter3 *adapter = nullptr;
        HRESULT hr;
#ifdef MARE_TEST_NATIVE_GAME_INTEGRATION
        if (test_memory_trace_failure_ == 1) hr = E_FAIL;
        else
#endif
            hr = adapter_obj_->QueryInterface(IID_PPV_ARGS(&adapter));
        if (FAILED(hr) || !adapter) {
            LOG_WARN("rhi", "dx12: process memory trace unavailable: IDXGIAdapter3 query failed (0x%08lx)",
                     static_cast<unsigned long>(hr));
            memory_trace_ = false;
            return;
        }
        DXGI_QUERY_VIDEO_MEMORY_INFO local = {}, nonlocal = {};
#ifdef MARE_TEST_NATIVE_GAME_INTEGRATION
        if (test_memory_trace_failure_ == 2) hr = E_FAIL;
        else
#endif
        hr = adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &local);
        if (SUCCEEDED(hr)) {
#ifdef MARE_TEST_NATIVE_GAME_INTEGRATION
            if (test_memory_trace_failure_ == 3) hr = E_FAIL;
            else
#endif
                hr = adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &nonlocal);
        }
        adapter->Release();
        if (FAILED(hr)) {
            LOG_WARN("rhi", "dx12: process memory trace stopped: QueryVideoMemoryInfo failed (0x%08lx)",
                     static_cast<unsigned long>(hr));
            memory_trace_ = false;
            return;
        }
        LOG_INFO("rhi", "dx12 process memory node=0 nodes=%u local_usage=%llu local_budget=%llu nonlocal_usage=%llu nonlocal_budget=%llu",
                 device_->GetNodeCount(), static_cast<unsigned long long>(local.CurrentUsage),
                 static_cast<unsigned long long>(local.Budget), static_cast<unsigned long long>(nonlocal.CurrentUsage),
                 static_cast<unsigned long long>(nonlocal.Budget));
    }

    void bring_up() {
        attempted_ = true;
        const char *trace = std::getenv("MARE_DX12_MEMORY_TRACE");
        memory_trace_ = trace && std::strcmp(trace, "1") == 0;
        memory_trace_next_ = 0.0;
#ifdef MARE_TEST_NATIVE_GAME_INTEGRATION
        const char *test_failure = std::getenv("MARE_TEST_DX12_MEMORY_TRACE_FAILURE");
        test_memory_trace_failure_ = test_failure ? std::atoi(test_failure) : 0;
#endif
        if (!native_window_ || !native_instance_) {
            snprintf(why_, sizeof why_, "rhi_set_native_window must receive HWND and HINSTANCE before rhi_init");
            LOG_ERROR("rhi", "dx12: %s", why_);
            return;
        }

        d3d12_lib_ = LoadLibraryA("d3d12.dll");
        dxgi_lib_ = LoadLibraryA("dxgi.dll");
        if (!d3d12_lib_ || !dxgi_lib_) {
            snprintf(why_, sizeof why_, "d3d12.dll or dxgi.dll is not present");
            return;
        }
        if (std::getenv("MARE_DX12_DEBUG")) {
            typedef HRESULT (WINAPI *GetDebugInterface)(REFIID, void **);
            GetDebugInterface get_debug = (GetDebugInterface)GetProcAddress(d3d12_lib_, "D3D12GetDebugInterface");
            ID3D12Debug *debug = nullptr;
            if (!get_debug || FAILED(get_debug(IID_PPV_ARGS(&debug))) || !debug) {
                snprintf(why_, sizeof why_, "D3D12 debug layer requested but unavailable");
                LOG_ERROR("rhi", "dx12: %s", why_);
                return;
            }
            debug->EnableDebugLayer();
            debug->Release();
        }
        PFN_D3D12_CREATE_DEVICE create_device =
            (PFN_D3D12_CREATE_DEVICE)GetProcAddress(d3d12_lib_, "D3D12CreateDevice");
        PFN_CREATE_DXGI_FACTORY2 create_factory =
            (PFN_CREATE_DXGI_FACTORY2)GetProcAddress(dxgi_lib_, "CreateDXGIFactory2");
        PFN_D3D12_SERIALIZE_ROOT_SIGNATURE serialize =
            (PFN_D3D12_SERIALIZE_ROOT_SIGNATURE)GetProcAddress(d3d12_lib_, "D3D12SerializeRootSignature");
        if (!create_device || !create_factory || !serialize) {
            snprintf(why_, sizeof why_, "required D3D12/DXGI entry point missing");
            return;
        }
        if (FAILED(create_factory(0, IID_PPV_ARGS(&factory_))) || !factory_) {
            snprintf(why_, sizeof why_, "CreateDXGIFactory2 failed");
            return;
        }
        static const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_12_2, D3D_FEATURE_LEVEL_12_1,
            D3D_FEATURE_LEVEL_12_0, D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
#ifdef MARE_TEST_NATIVE_GAME_INTEGRATION
        const char *test_adapter = std::getenv("MARE_TEST_DX12_ADAPTER");
        if (test_adapter && !*test_adapter) test_adapter = nullptr;
#endif
        // MARE_GPU=integrated orders adapters by minimum power (the integrated GPU first).
        const char *gpu_option = std::getenv("MARE_GPU");
        const DXGI_GPU_PREFERENCE gpu_preference = gpu_option && !std::strcmp(gpu_option, "integrated")
            ? DXGI_GPU_PREFERENCE_MINIMUM_POWER : DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE;
        for (UINT index = 0; ; ++index) {
            IDXGIAdapter1 *candidate = nullptr;
            HRESULT enumerated = factory_->EnumAdapterByGpuPreference(
                index, gpu_preference, IID_PPV_ARGS(&candidate));
            if (enumerated == DXGI_ERROR_NOT_FOUND) break;
            if (FAILED(enumerated) || !candidate) {
                snprintf(why_, sizeof why_, "DXGI adapter enumeration failed");
                LOG_ERROR("rhi", "dx12: %s (0x%08lx)", why_, (unsigned long)enumerated);
                return;
            }
            DXGI_ADAPTER_DESC1 desc = {};
            HRESULT described = candidate->GetDesc1(&desc);
            if (FAILED(described)) {
                LOG_WARN("rhi", "dx12: failed to query adapter %u (0x%08lx)",
                         index, (unsigned long)described);
                candidate->Release();
                continue;
            }
#ifdef MARE_TEST_NATIVE_GAME_INTEGRATION
            if (test_adapter) {
                char candidate_name[sizeof adapter_] = {};
                if (!WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1,
                                         candidate_name, (int)sizeof candidate_name, nullptr, nullptr)) {
                    LOG_WARN("rhi", "dx12: cannot convert adapter %u name to UTF-8", index);
                    candidate->Release();
                    continue;
                }
                if (std::strcmp(candidate_name, test_adapter)) {
                    candidate->Release();
                    continue;
                }
            }
#endif
            if (!(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
                for (D3D_FEATURE_LEVEL level : levels) {
                    if (SUCCEEDED(create_device(candidate, level, IID_PPV_ARGS(&device_))) && device_) {
                        fl_major_ = (unsigned)(level >> 12) & 0xF;
                        fl_minor_ = (unsigned)(level >> 8) & 0xF;
                        break;
                    }
                }
            }
            if (device_) {
                adapter_obj_ = candidate;
                WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, adapter_, (int)sizeof adapter_, nullptr, nullptr);
                adapter_vendor_ = desc.VendorId;
                break;
            }
            candidate->Release();
        }
        if (!device_) {
#ifdef MARE_TEST_NATIVE_GAME_INTEGRATION
            if (test_adapter) {
                snprintf(why_, sizeof why_, "requested test adapter unavailable or does not support D3D12");
                LOG_ERROR("rhi", "dx12: %s: %s", why_, test_adapter);
                return;
            }
#endif
            snprintf(why_, sizeof why_, "no hardware adapter supports D3D12");
            LOG_ERROR("rhi", "dx12: %s", why_);
            return;
        }
        if (!parse_anisotropy(std::getenv("MARE_ANISO"), 16.f, anisotropy_)) {
            anisotropy_ = 16.f;
            LOG_WARN("rhi", "dx12: invalid MARE_ANISO; using %.0fx", anisotropy_);
        }
        anisotropy_ = std::round(anisotropy_);
        LOG_INFO("rhi", "dx12: anisotropy %.0fx of 16x", anisotropy_);
        D3D12_COMMAND_QUEUE_DESC qd = {};
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        if (FAILED(device_->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue_))) || !queue_) {
            snprintf(why_, sizeof why_, "CreateCommandQueue failed");
            return;
        }

        RECT rect = {};
        if (!GetClientRect((HWND)native_window_, &rect)) {
            snprintf(why_, sizeof why_, "GetClientRect failed");
            return;
        }
        width_ = (unsigned)(rect.right - rect.left);
        height_ = (unsigned)(rect.bottom - rect.top);
        if (!width_ || !height_) {
            snprintf(why_, sizeof why_, "window client area has zero size");
            return;
        }
        DXGI_SWAP_CHAIN_DESC1 sd = {};
        sd.Width = width_;
        sd.Height = height_;
        sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sd.SampleDesc.Count = 1;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.BufferCount = 2;
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        // Tearing lets Present(0) return without waiting for a free buffer at vertical blank, so
        // the game's own frame cap paces DX12 as it paces Vulkan (MAILBOX/IMMEDIATE) and GL.
        {
            BOOL tearing = FALSE;
            swapchain_flags_ = SUCCEEDED(factory_->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING,
                                                                       &tearing, sizeof tearing)) && tearing
                ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
            sd.Flags = swapchain_flags_;
        }
        IDXGISwapChain1 *swap1 = nullptr;
        HRESULT hr = factory_->CreateSwapChainForHwnd(queue_, (HWND)native_window_, &sd, nullptr, nullptr, &swap1);
        if (FAILED(hr) || !swap1 || FAILED(swap1->QueryInterface(IID_PPV_ARGS(&swapchain_)))) {
            if (swap1) swap1->Release();
            snprintf(why_, sizeof why_, "CreateSwapChainForHwnd failed");
            return;
        }
        swap1->Release();
        factory_->MakeWindowAssociation((HWND)native_window_, DXGI_MWA_NO_ALT_ENTER);

        D3D12_DESCRIPTOR_HEAP_DESC hd = {};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        hd.NumDescriptors = 2;
        if (FAILED(device_->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rtv_heap_)))) {
            snprintf(why_, sizeof why_, "RTV descriptor heap creation failed");
            return;
        }
        rtv_stride_ = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        for (unsigned i = 0; i < 2; ++i)
            if (FAILED(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocators_[i])))) {
                snprintf(why_, sizeof why_, "command allocator creation failed");
                return;
            }
        if (FAILED(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocators_[0], nullptr,
                                             IID_PPV_ARGS(&command_list_))) ||
            FAILED(command_list_->Close())) {
            snprintf(why_, sizeof why_, "graphics command list creation failed");
            return;
        }
        if (FAILED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_))) ||
            !(fence_event_ = CreateEventA(nullptr, FALSE, FALSE, nullptr))) {
            snprintf(why_, sizeof why_, "fence/event creation failed");
            return;
        }
        UINT64 frequency = 0;
        if (SUCCEEDED(queue_->GetTimestampFrequency(&frequency)) && frequency > 0) {
            D3D12_QUERY_HEAP_DESC query = {};
            query.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
            query.Count = NativeGpuTiming::queries_per_frame * NativeGpuTiming::frame_slots;
            if (SUCCEEDED(device_->CreateQueryHeap(&query, IID_PPV_ARGS(&timer_heap_))) && timer_heap_) {
                D3D12_HEAP_PROPERTIES heap = {};
                heap.Type = D3D12_HEAP_TYPE_READBACK;
                D3D12_RESOURCE_DESC buffer = {};
                buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
                buffer.Width = query.Count * sizeof(uint64_t);
                buffer.Height = 1;
                buffer.DepthOrArraySize = 1;
                buffer.MipLevels = 1;
                buffer.SampleDesc.Count = 1;
                buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
                if (SUCCEEDED(device_->CreateCommittedResource(
                        &heap, D3D12_HEAP_FLAG_NONE, &buffer,
                        D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&timer_readback_))) &&
                    timer_readback_) {
                    timers_available_ = true;
                    timer_tick_ms_ = 1000.0 / static_cast<double>(frequency);
                }
            }
        }
        if (!timers_available_)
            LOG_WARN("rhi", "dx12: GPU timestamp queries unavailable; per-pass GPU times will read 0");
        if (!make_pipeline(serialize) || !refresh_targets()) return;

        native_ready_ = true;
        snprintf(why_, sizeof why_, "ready");
        LOG_INFO("rhi", "dx12: native swapchain triangle pass ready on %s (%ux%u)%s",
                 adapter_, width_, height_, native_scope_suffix());
        if (!tessellation_driver_ok())
            LOG_WARN("rhi", "dx12: tessellation off on this Intel GPU (driver workaround; MARE_DX12_INTEL_TESSELLATION=1 forces it)");
    }
};

int Dx12Device::debug_errors() {
    if (!device_) {
        LOG_ERROR("rhi", "dx12: debug message check without a device");
        return -1;
    }
    ID3D12InfoQueue *info = nullptr;
    if (FAILED(device_->QueryInterface(IID_PPV_ARGS(&info))) || !info) {
        LOG_ERROR("rhi", "dx12: debug info queue unavailable");
        return -1;
    }
    int failures = 0;
    UINT64 count = info->GetNumStoredMessagesAllowedByRetrievalFilter();
    for (UINT64 i = 0; i < count; ++i) {
        SIZE_T size = 0;
        if (FAILED(info->GetMessage(i, nullptr, &size)) || !size) {
            ++failures;
            continue;
        }
        std::vector<unsigned char> storage(size);
        D3D12_MESSAGE *message = reinterpret_cast<D3D12_MESSAGE *>(storage.data());
        if (FAILED(info->GetMessage(i, message, &size))) {
            ++failures;
            continue;
        }
        if (message->Severity == D3D12_MESSAGE_SEVERITY_CORRUPTION ||
            message->Severity == D3D12_MESSAGE_SEVERITY_ERROR ||
            message->Severity == D3D12_MESSAGE_SEVERITY_WARNING) {
            if (message->Severity == D3D12_MESSAGE_SEVERITY_WARNING &&
                (message->ID == D3D12_MESSAGE_ID_CLEARRENDERTARGETVIEW_MISMATCHINGCLEARVALUE ||
                 message->ID == D3D12_MESSAGE_ID_CLEARDEPTHSTENCILVIEW_MISMATCHINGCLEARVALUE)) {
                LOG_WARN("rhi", "dx12 validation performance: %s", message->pDescription);
                continue;
            }
            LOG_ERROR("rhi", "dx12 validation: %s", message->pDescription);
            ++failures;
        }
    }
    info->ClearStoredMessages();
    info->Release();
    return failures;
}

bool Dx12Device::geometry_gpu_upload_supported() {
    if (geometry_gpu_upload_ >= 0) return geometry_gpu_upload_ == 1;
    geometry_gpu_upload_ = 0;
    const char *setting = std::getenv("MARE_DX12_GEOMETRY_VRAM");
    if (setting && !std::strcmp(setting, "0")) {
        LOG_INFO("rhi", "dx12: geometry buffers in the upload heap (MARE_DX12_GEOMETRY_VRAM=0)");
        return false;
    }
#ifdef NTDDI_WIN11_GE
    D3D12_FEATURE_DATA_D3D12_OPTIONS16 options = {};
    if (device_ && SUCCEEDED(device_->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS16, &options, sizeof options)) &&
        options.GPUUploadHeapSupported)
        geometry_gpu_upload_ = 1;
#endif
    LOG_INFO("rhi", "dx12: geometry buffers in %s", geometry_gpu_upload_ ? "the GPU upload heap (VRAM)" :
             "the upload heap (GPU upload heap unsupported)");
    return geometry_gpu_upload_ == 1;
}

bool Dx12Device::make_geometry_buffer(GeometryBuffer &out, size_t bytes, const void *data, bool prefer_vram) {
    if (inject_geometry_allocation_countdown_ > 0 && --inject_geometry_allocation_countdown_ == 0) {
        LOG_ERROR("rhi", "dx12: injected geometry buffer allocation failure");
        return false;
    }
    if (!device_ || !bytes) {
        LOG_ERROR("rhi", "dx12: geometry buffer allocation unavailable");
        return false;
    }
    D3D12_HEAP_PROPERTIES heap = {};
    heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    heap.CreationNodeMask = 1;
    heap.VisibleNodeMask = 1;
    D3D12_RESOURCE_DESC desc = {};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = bytes;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    HRESULT result = E_FAIL;
#ifdef NTDDI_WIN11_GE
    // CPU-written, GPU-read every frame: VRAM through resizable BAR when the runtime offers it,
    // so vertex fetch (three shadow cascades of it) does not cross PCIe. Falls back on failure.
    // Static vertex and index data only: per-frame instances and per-draw uniforms are
    // short-lived, and creating and retiring them in the GPU upload heap cost more CPU per
    // frame than the GPU saved.
    if (prefer_vram && geometry_gpu_upload_supported()) {
        D3D12_HEAP_PROPERTIES vram = heap;
        vram.Type = D3D12_HEAP_TYPE_GPU_UPLOAD;
        // Buffers in COMMON are implicitly promoted for vertex and index reads.
        result = device_->CreateCommittedResource(&vram, D3D12_HEAP_FLAG_NONE, &desc,
                                                  D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                  IID_PPV_ARGS(&out.resource));
        if (FAILED(result) || !out.resource)
            LOG_WARN("rhi", "dx12: GPU upload geometry allocation failed (HRESULT 0x%08lx); using upload heap",
                     static_cast<unsigned long>(result));
        if (FAILED(result) && out.resource) { out.resource->Release(); out.resource = nullptr; }
    }
#endif
    if (FAILED(result) || !out.resource)
        result = device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                  D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                  IID_PPV_ARGS(&out.resource));
    if (FAILED(result) || !out.resource) {
        const HRESULT failure = FAILED(result) ? result : E_FAIL;
        note_device_removed("geometry buffer creation failed", failure);
        LOG_ERROR("rhi", "dx12: geometry buffer creation failed (HRESULT 0x%08lx)", static_cast<unsigned long>(failure));
        if (out.resource) { out.resource->Release(); out.resource = nullptr; }
        return false;
    }
    D3D12_RANGE read_range = {0, 0};
    result = out.resource->Map(0, &read_range, &out.mapped);
    if (FAILED(result) || !out.mapped) {
        note_device_removed("geometry buffer mapping failed", FAILED(result) ? result : E_FAIL);
        LOG_ERROR("rhi", "dx12: geometry buffer mapping failed (HRESULT 0x%08lx)",
                  static_cast<unsigned long>(FAILED(result) ? result : E_FAIL));
        free_geometry_buffer(out);
        return false;
    }
    out.bytes = bytes;
    if (data) memcpy(out.mapped, data, bytes);
    geometry_memory_.buffers += bytes;
    ++geometry_memory_.nbuffers;
    ++geometry_buffer_allocations_;
    return true;
}

bool Dx12Device::make_dynamic_geometry_buffer(GeometryBuffer &out, unsigned owner,
                                              size_t bytes, const void *data) {
    // Sizes round up to steps of 2^k and 1.5 * 2^k, so a buffer whose contents vary a little
    // from frame to frame is reused from the cache instead of created again (PROPOSALS.md 6).
    const size_t alloc = mare::engine::rhi::native_dynamic_bytes(bytes);
    if (!inject_geometry_allocation_countdown_ && reusable_geometry_.take(owner, alloc, out)) {
        if (data) memcpy(out.mapped, data, bytes);
        return true;
    }
    if (!make_geometry_buffer(out, alloc, nullptr)) return false;
    if (data) memcpy(out.mapped, data, bytes);
    return true;
}

void Dx12Device::recycle_geometry_buffer(GeometryBuffer &buffer) {
    auto owner = geometries_.find(buffer.recycle_owner);
    if (owner != geometries_.end() &&
        reusable_geometry_.put_evicting(buffer.recycle_owner, buffer,
                                        [this](GeometryBuffer &evicted) { free_geometry_buffer(evicted); })) {
        buffer = {};
    } else free_geometry_buffer(buffer);
}

void Dx12Device::free_geometry_buffer(GeometryBuffer &buffer) {
    if (buffer.mapped) buffer.resource->Unmap(0, nullptr);
    if (buffer.resource) buffer.resource->Release();
    if (buffer.bytes) {
        geometry_memory_.buffers -= buffer.bytes;
        --geometry_memory_.nbuffers;
    }
    buffer = {};
}

void Dx12Device::free_texture(Texture &texture) {
    if (texture.resource) texture.resource->Release();
    if (texture.bytes) {
        if (texture.target) geometry_memory_.targets -= texture.bytes;
        else {
            geometry_memory_.textures -= texture.bytes;
            --geometry_memory_.ntextures;
        }
    }
    texture = {};
}

int Dx12Device::geometry_probe(bool inject_signal_failure) {
#if !defined(MARE_DX12_NATIVE_PASS)
    (void)inject_signal_failure;
    LOG_WARN("rhi", "dx12: geometry probe shaders unavailable");
    return -1;
#else
    if (!native_ready_ || frame_open_) {
        LOG_ERROR("rhi", "dx12: geometry probe requires an idle native device");
        return -1;
    }
    rhi_attr_t attrs[] = {{"position", 0, 2, 0, 0}, {"offset", 1, 4, 0, 1}};
    rhi_layout_t layout = {attrs, 2, {2 * sizeof(float), 4 * sizeof(float)}};
    const float vertices[] = {0, 0, -1, -1, 1, -1, -1, 3};
    const unsigned indices[] = {1, 2, 3};
    const float instances[] = {0, 0, 19, 23, 1, 0, 29, 31};
    rhi_geometry_t geometry = geometry_make(&layout, vertices, 4, indices, 3);
    if (!geometry.vao) return 0;
    const ErrorCheckpoint before_instances = error_checkpoint();
    geometry_instances(&geometry, instances, 2);
    const ErrorCheckpoint after_instances = error_checkpoint();
    if (!native_ready_ || before_instances.unsupported != after_instances.unsupported ||
        before_instances.backend != after_instances.backend) {
        if (native_ready_) geometry_free(&geometry);
        return 0;
    }
    attrs[0].components = 1;
    attrs[1].offset = 4;
    layout.stride[0] = layout.stride[1] = 4;
    const Geometry &stored = geometries_.at(geometry.vao);
    rhi_target_t target = target_make(64, 64, RHI_FMT_RGBA8, 0);
    if (!target.fbo) { geometry_free(&geometry); return 0; }
    if (!geometry_probe_pipeline_) {
        const DXGI_FORMAT formats[] = {DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32G32_FLOAT,
                                       DXGI_FORMAT_R32G32B32_FLOAT, DXGI_FORMAT_R32G32B32A32_FLOAT};
        std::vector<D3D12_INPUT_ELEMENT_DESC> input;
        for (size_t i = 0; i < stored.layout.attributes.size(); ++i) {
            const NativeAttribute &attr = stored.layout.attributes[i];
            D3D12_INPUT_ELEMENT_DESC element = {};
            element.SemanticName = "TEXCOORD";
            element.SemanticIndex = (UINT)i;
            element.Format = formats[attr.components];
            element.InputSlot = (UINT)attr.buffer;
            element.AlignedByteOffset = (UINT)attr.offset;
            element.InputSlotClass = attr.divisor ? D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA :
                                                    D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
            element.InstanceDataStepRate = (UINT)attr.divisor;
            input.push_back(element);
        }
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pd = {};
        pd.pRootSignature = root_signature_;
        pd.VS = {dx12_geometry_vs_dxil, dx12_geometry_vs_dxil_size};
        pd.PS = {dx12_geometry_ps_dxil, dx12_geometry_ps_dxil_size};
        pd.InputLayout = {input.data(), (UINT)input.size()};
        pd.BlendState.RenderTarget[0].SrcBlend = D3D12_BLEND_ONE;
        pd.BlendState.RenderTarget[0].DestBlend = D3D12_BLEND_ZERO;
        pd.BlendState.RenderTarget[0].BlendOp = D3D12_BLEND_OP_ADD;
        pd.BlendState.RenderTarget[0].SrcBlendAlpha = D3D12_BLEND_ONE;
        pd.BlendState.RenderTarget[0].DestBlendAlpha = D3D12_BLEND_ZERO;
        pd.BlendState.RenderTarget[0].BlendOpAlpha = D3D12_BLEND_OP_ADD;
        pd.BlendState.RenderTarget[0].LogicOp = D3D12_LOGIC_OP_NOOP;
        pd.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        pd.SampleMask = UINT_MAX;
        pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        pd.RasterizerState.DepthClipEnable = TRUE;
        pd.DepthStencilState.DepthEnable = FALSE;
        pd.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
        pd.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pd.NumRenderTargets = 1;
        pd.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
        pd.SampleDesc.Count = 1;
        if (FAILED(device_->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&geometry_probe_pipeline_)))) {
            LOG_ERROR("rhi", "dx12: geometry probe pipeline creation failed");
            record_backend_error();
            target_free(&target);
            geometry_free(&geometry);
            return 0;
        }
    }
    if (frame_begin((int)width_, (int)height_, 0, 0, 0) != RHI_FRAME_READY) {
        if (native_ready_) { target_free(&target); geometry_free(&geometry); }
        return 0;
    }
    target_begin(&target, 0, 0, 0);
    D3D12_VERTEX_BUFFER_VIEW views[2] = {};
    views[0] = {stored.vertices.resource->GetGPUVirtualAddress(), (UINT)stored.vertices.bytes,
                (UINT)stored.layout.stride[0]};
    views[1] = {stored.instances.resource->GetGPUVirtualAddress(), (UINT)stored.instances.bytes,
                (UINT)stored.layout.stride[1]};
    D3D12_INDEX_BUFFER_VIEW index = {stored.indices.resource->GetGPUVirtualAddress(),
                                     (UINT)stored.indices.bytes, DXGI_FORMAT_R32_UINT};
    command_list_->SetGraphicsRootSignature(root_signature_);
    command_list_->SetPipelineState(geometry_probe_pipeline_);
    command_list_->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    command_list_->IASetVertexBuffers(0, 2, views);
    command_list_->IASetIndexBuffer(&index);
    command_list_->DrawIndexedInstanced(3, 2, 0, 0, 0);
    if (finish_frame(inject_signal_failure ? FrameFailure::signal : FrameFailure::none) != RHI_FRAME_READY) return 0;
    std::vector<unsigned char> pixels(64 * 64 * 4);
    bool ok = texture_readback(&target.color, pixels.data(), pixels.size()) != 0;
    if (ok) {
        for (size_t i = 0; i < 64 * 64; ++i)
            if (pixels[i * 4 + 2] < 250 || pixels[i * 4 + 3] < 250) ok = false;
        ok = ok && pixels[63 * 4] > pixels[0] + 100 &&
             pixels[1] > pixels[(63 * 64) * 4 + 1] + 100;
    }
    if (ok) {
        const unsigned char mip_pixels[16] = {255, 0, 0, 255, 255, 0, 0, 255,
                                               255, 0, 0, 255, 255, 0, 0, 255};
        rhi_texture_t mip_texture = texture_make(2, 2, RHI_FMT_RGBA8, RHI_FILTER_MIPMAP,
                                                 RHI_WRAP_CLAMP, mip_pixels);
        if (!mip_texture.id) {
            if (native_ready_) { target_free(&target); geometry_free(&geometry); }
            return 0;
        }
        if (frame_begin((int)width_, (int)height_, 0, 0, 0) != RHI_FRAME_READY) {
            if (native_ready_) { texture_destroy(&mip_texture); target_free(&target); geometry_free(&geometry); }
            return 0;
        }
        target_begin(&target, 0, 0, 0);
        viewport(12, 8, 32, 32);
        scissor(24, 11, 8, 21);
        const ErrorCheckpoint before_state_changes = error_checkpoint();
        rhi_texture_t snapshot = {};
        target_snapshot(&target, &snapshot);
        command_list_->SetGraphicsRootSignature(root_signature_);
        command_list_->SetPipelineState(geometry_probe_pipeline_);
        command_list_->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        command_list_->IASetVertexBuffers(0, 2, views);
        command_list_->DrawInstanced(3, 2, 1, 0);
        scissor(32, 11, 8, 21);
        texture_update(&mip_texture, mip_pixels);
        const ErrorCheckpoint after_state_changes = error_checkpoint();
        ok = snapshot.id && before_state_changes.unsupported == after_state_changes.unsupported &&
             before_state_changes.backend == after_state_changes.backend;
        texture_destroy(&mip_texture);
        if (snapshot.id) texture_destroy(&snapshot);
        command_list_->SetGraphicsRootSignature(root_signature_);
        command_list_->SetPipelineState(geometry_probe_pipeline_);
        command_list_->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        command_list_->IASetVertexBuffers(0, 2, views);
        command_list_->DrawInstanced(3, 2, 1, 0);
        scissor_off();
        if (frame_end() != RHI_FRAME_READY) return 0;
        ok = texture_readback(&target.color, pixels.data(), pixels.size()) != 0 && ok;
        for (int y = 0; ok && y < 64; ++y) {
            for (int x = 0; x < 64; ++x) {
                const unsigned char *p = &pixels[(y * 64 + x) * 4];
                const bool inside = x >= 24 && x < 40 && y >= 32 && y < 53;
                const int red = (int)(((x + 0.5f - 12.f) / 32.f) * 255.f + 0.5f);
                const int green = (int)((1.f - (y + 0.5f - 24.f) / 32.f) * 255.f + 0.5f);
                if ((inside && (p[2] < 250 || std::abs((int)p[0] - red) > 2 ||
                                std::abs((int)p[1] - green) > 2)) ||
                    (!inside && (p[0] || p[1] || p[2])) || p[3] < 250) {
                    LOG_ERROR("rhi", "dx12: geometry probe pixel (%d,%d) = %u,%u,%u,%u; expected %s",
                              x, y, (unsigned)p[0], (unsigned)p[1], (unsigned)p[2], (unsigned)p[3],
                              inside ? "viewport gradient" : "clear color");
                    ok = false;
                    break;
                }
            }
        }
    }
    if (ok) {
        const std::vector<unsigned char> previous = pixels;
        if (frame_begin((int)width_, (int)height_, 0, 0, 0) != RHI_FRAME_READY) {
            if (native_ready_) { target_free(&target); geometry_free(&geometry); }
            return 0;
        }
        target_resume(&target);
        scissor(-4, 3, 12, 9);
        target_resume(&target);
        target_begin(&target, 1, 0, 0);
        scissor(0, 0, 0, 8);
        target_begin(&target, 0, 1, 0);
        scissor_off();
        if (frame_end() != RHI_FRAME_READY) return 0;
        ok = texture_readback(&target.color, pixels.data(), pixels.size()) != 0;
        for (int y = 0; ok && y < 64; ++y) {
            for (int x = 0; x < 64; ++x) {
                const size_t i = (size_t)(y * 64 + x) * 4;
                const bool inside = x < 8 && y >= 52 && y < 61;
                if (inside ? (pixels[i] != 255 || pixels[i + 1] || pixels[i + 2] || pixels[i + 3] != 255)
                           : std::memcmp(&pixels[i], &previous[i], 4) != 0) {
                    LOG_ERROR("rhi", "dx12: clipped target clear mismatch at (%d,%d)", x, y);
                    ok = false;
                    break;
                }
            }
        }
    }
    if (ok) {
        const std::vector<unsigned char> previous = pixels;
        scissor(60, 60, 10, 10);
        if (frame_begin((int)width_, (int)height_, 0, 0, 0) != RHI_FRAME_READY) {
            if (native_ready_) { scissor_off(); target_free(&target); geometry_free(&geometry); }
            return 0;
        }
        target_begin(&target, 0, 0, 1);
        scissor_off();
        if (frame_end() != RHI_FRAME_READY) return 0;
        ok = texture_readback(&target.color, pixels.data(), pixels.size()) != 0;
        for (int y = 0; ok && y < 64; ++y) {
            for (int x = 0; x < 64; ++x) {
                const size_t i = (size_t)(y * 64 + x) * 4;
                const bool inside = x >= 60 && y < 4;
                if (inside ? (pixels[i] || pixels[i + 1] || pixels[i + 2] != 255 || pixels[i + 3] != 255)
                           : std::memcmp(&pixels[i], &previous[i], 4) != 0) {
                    LOG_ERROR("rhi", "dx12: persistent scissor clear mismatch at (%d,%d)", x, y);
                    ok = false;
                    break;
                }
            }
        }
    }
    if (!ok) LOG_ERROR("rhi", "dx12: geometry probe readback or rasterization failed");
    if (native_ready_) { target_free(&target); geometry_free(&geometry); }
    return ok ? 1 : 0;
#endif
}

bool Dx12Device::ensure_mip_pipeline(DXGI_FORMAT format) {
#if !defined(MARE_DX12_NATIVE_PASS)
    (void)format;
    unsupported("DX12 mipmap shaders unavailable");
    return false;
#else
    if (mip_pipelines_.find((int)format) != mip_pipelines_.end()) return true;
    ID3D12PipelineState *pipeline = nullptr;
    ID3DBlob *signature = nullptr, *errors = nullptr;
    bool ok = false;
    do {
        if (!mip_root_) {
            PFN_D3D12_SERIALIZE_ROOT_SIGNATURE serialize =
                (PFN_D3D12_SERIALIZE_ROOT_SIGNATURE)GetProcAddress(d3d12_lib_, "D3D12SerializeRootSignature");
            if (!serialize) break;
            D3D12_DESCRIPTOR_RANGE range = {};
            range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            range.NumDescriptors = 1;
            D3D12_ROOT_PARAMETER parameter = {};
            parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            parameter.DescriptorTable = {1, &range};
            parameter.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            D3D12_STATIC_SAMPLER_DESC sampler = {};
            sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
            sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
            sampler.MaxLOD = D3D12_FLOAT32_MAX;
            sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            D3D12_ROOT_SIGNATURE_DESC root_desc = {};
            root_desc.NumParameters = 1;
            root_desc.pParameters = &parameter;
            root_desc.NumStaticSamplers = 1;
            root_desc.pStaticSamplers = &sampler;
            if (FAILED(serialize(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1, &signature, &errors)) || !signature ||
                FAILED(device_->CreateRootSignature(0, signature->GetBufferPointer(), signature->GetBufferSize(),
                                                    IID_PPV_ARGS(&mip_root_)))) break;
        }
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pd = {};
        pd.pRootSignature = mip_root_;
        pd.VS = {dx12_mip_vs_dxil, dx12_mip_vs_dxil_size};
        pd.PS = {dx12_mip_ps_dxil, dx12_mip_ps_dxil_size};
        pd.BlendState.RenderTarget[0].SrcBlend = D3D12_BLEND_ONE;
        pd.BlendState.RenderTarget[0].DestBlend = D3D12_BLEND_ZERO;
        pd.BlendState.RenderTarget[0].BlendOp = D3D12_BLEND_OP_ADD;
        pd.BlendState.RenderTarget[0].SrcBlendAlpha = D3D12_BLEND_ONE;
        pd.BlendState.RenderTarget[0].DestBlendAlpha = D3D12_BLEND_ZERO;
        pd.BlendState.RenderTarget[0].BlendOpAlpha = D3D12_BLEND_OP_ADD;
        pd.BlendState.RenderTarget[0].LogicOp = D3D12_LOGIC_OP_NOOP;
        pd.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        pd.SampleMask = UINT_MAX;
        pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        pd.RasterizerState.DepthClipEnable = TRUE;
        pd.DepthStencilState.DepthEnable = FALSE;
        pd.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
        pd.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pd.NumRenderTargets = 1;
        pd.RTVFormats[0] = format;
        pd.SampleDesc.Count = 1;
        if (FAILED(device_->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&pipeline)))) break;
        mip_pipelines_.emplace((int)format, pipeline);
        pipeline = nullptr;
        ok = true;
    } while (0);
    if (!ok) {
        if (errors && errors->GetBufferPointer())
            LOG_ERROR("rhi", "dx12: mip root signature: %s", (const char *)errors->GetBufferPointer());
        LOG_ERROR("rhi", "dx12: mip pipeline creation failed for format %d", (int)format);
    }
    if (errors) errors->Release();
    if (signature) signature->Release();
    if (pipeline) pipeline->Release();
    return ok;
#endif
}

bool Dx12Device::prepare_mip_descriptors(Texture &texture, ID3D12DescriptorHeap *&srv_heap,
                                         ID3D12DescriptorHeap *&rtv_heap) {
#if !defined(MARE_DX12_NATIVE_PASS)
    (void)texture; (void)srv_heap; (void)rtv_heap;
    unsupported("DX12 mipmap shaders unavailable");
    return false;
#else
    if (!ensure_mip_pipeline(texture.format)) return false;
    D3D12_DESCRIPTOR_HEAP_DESC heap = {};
    heap.NumDescriptors = texture.mip_levels - 1;
    heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(device_->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&srv_heap)))) {
        LOG_ERROR("rhi", "dx12: mip shader descriptor allocation failed");
        return false;
    }
    heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    if (FAILED(device_->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&rtv_heap)))) {
        LOG_ERROR("rhi", "dx12: mip render descriptor allocation failed");
        srv_heap->Release();
        srv_heap = nullptr;
        return false;
    }
    const UINT srv_stride = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    const UINT rtv_stride = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    for (unsigned mip = 1; mip < texture.mip_levels; ++mip) {
        D3D12_SHADER_RESOURCE_VIEW_DESC srv = {};
        srv.Format = texture.format;
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Texture2D.MostDetailedMip = mip - 1;
        srv.Texture2D.MipLevels = 1;
        D3D12_CPU_DESCRIPTOR_HANDLE srv_cpu = srv_heap->GetCPUDescriptorHandleForHeapStart();
        srv_cpu.ptr += (SIZE_T)(mip - 1) * srv_stride;
        device_->CreateShaderResourceView(texture.resource, &srv, srv_cpu);
        D3D12_RENDER_TARGET_VIEW_DESC rtv = {};
        rtv.Format = texture.format;
        rtv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
        rtv.Texture2D.MipSlice = mip;
        D3D12_CPU_DESCRIPTOR_HANDLE rtv_cpu = rtv_heap->GetCPUDescriptorHandleForHeapStart();
        rtv_cpu.ptr += (SIZE_T)(mip - 1) * rtv_stride;
        device_->CreateRenderTargetView(texture.resource, &rtv, rtv_cpu);
    }
    return true;
#endif
}

void Dx12Device::record_mip_draws(ID3D12GraphicsCommandList *list, Texture &texture,
                                  ID3D12DescriptorHeap *srv_heap, ID3D12DescriptorHeap *rtv_heap) {
        const UINT srv_stride = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        const UINT rtv_stride = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        list->SetPipelineState(mip_pipelines_.at((int)texture.format));
        list->SetGraphicsRootSignature(mip_root_);
        ID3D12DescriptorHeap *heaps[] = {srv_heap};
        list->SetDescriptorHeaps(1, heaps);
#ifdef MARE_EXPERIMENTAL_NATIVE_UI
        if (list == command_list_) bound_draw_heaps_[0] = bound_draw_heaps_[1] = nullptr;
#endif
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        const D3D12_RESOURCE_STATES shader_state =
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        for (unsigned mip = 1; mip < texture.mip_levels; ++mip) {
            D3D12_RESOURCE_BARRIER barrier = {};
            barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            barrier.Transition.pResource = texture.resource;
            barrier.Transition.Subresource = mip;
            barrier.Transition.StateBefore = shader_state;
            barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
            list->ResourceBarrier(1, &barrier);
            const int w = texture.width >> mip ? texture.width >> mip : 1;
            const int h = texture.height >> mip ? texture.height >> mip : 1;
            D3D12_VIEWPORT viewport = {0, 0, (float)w, (float)h, 0, 1};
            D3D12_RECT scissor = {0, 0, w, h};
            list->RSSetViewports(1, &viewport);
            list->RSSetScissorRects(1, &scissor);
            D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
            rtv.ptr += (SIZE_T)(mip - 1) * rtv_stride;
            list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
            D3D12_GPU_DESCRIPTOR_HANDLE srv = srv_heap->GetGPUDescriptorHandleForHeapStart();
            srv.ptr += (UINT64)(mip - 1) * srv_stride;
            list->SetGraphicsRootDescriptorTable(0, srv);
            list->DrawInstanced(3, 1, 0, 0);
            barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
            barrier.Transition.StateAfter = shader_state;
            list->ResourceBarrier(1, &barrier);
        }
}

void Dx12Device::restore_after_mips() {
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = {}, dsv = {};
    unsigned w = width_, h = height_;
    bool has_rtv = true, has_dsv = false;
    if (active_target_) {
        const OffscreenTarget &target = offscreen_targets_.at(active_target_);
        w = (unsigned)target.handle.w;
        h = (unsigned)target.handle.h;
        has_rtv = target.rtv != nullptr;
        has_dsv = target.dsv != nullptr;
        if (has_rtv) rtv = target.rtv->GetCPUDescriptorHandleForHeapStart();
        if (has_dsv) dsv = target.dsv->GetCPUDescriptorHandleForHeapStart();
    } else {
        rtv = rtv_heap_->GetCPUDescriptorHandleForHeapStart();
        rtv.ptr += (SIZE_T)frame_index_ * rtv_stride_;
    }
    command_list_->OMSetRenderTargets(has_rtv ? 1 : 0, has_rtv ? &rtv : nullptr, FALSE,
                                      has_dsv ? &dsv : nullptr);
    command_list_->RSSetViewports(1, &current_viewport_);
    apply_scissor(w, h);
    command_list_->SetGraphicsRootSignature(root_signature_);
    command_list_->SetPipelineState(pipeline_);
    command_list_->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
}

bool Dx12Device::generate_mips(Texture &texture) {
    if (frame_open_ || !native_ready_ || !wait_gpu()) {
        LOG_ERROR("rhi", "dx12: cannot generate mipmaps outside a valid frame");
        return false;
    }
    ID3D12DescriptorHeap *srv_heap = nullptr, *rtv_heap = nullptr;
    ID3D12CommandAllocator *allocator = nullptr;
    ID3D12GraphicsCommandList *list = nullptr;
    bool ok = false;
    do {
        if (!prepare_mip_descriptors(texture, srv_heap, rtv_heap)) break;
        if (FAILED(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))) ||
            FAILED(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator,
                                               mip_pipelines_.at((int)texture.format), IID_PPV_ARGS(&list)))) break;
        record_mip_draws(list, texture, srv_heap, rtv_heap);
        if (FAILED(list->Close())) break;
        ID3D12CommandList *lists[] = {list};
        failed_submission_objects_.reserve(failed_submission_objects_.size() + 5);
        queue_->ExecuteCommandLists(1, lists);
        if (!wait_gpu(inject_mip_signal_failure_)) {
            texture.resource->AddRef();
            failed_submission_objects_.push_back(texture.resource);
            failed_submission_objects_.push_back(srv_heap);
            failed_submission_objects_.push_back(rtv_heap);
            failed_submission_objects_.push_back(allocator);
            failed_submission_objects_.push_back(list);
            srv_heap = nullptr;
            rtv_heap = nullptr;
            allocator = nullptr;
            list = nullptr;
            break;
        }
        ok = true;
    } while (0);
    if (!ok) LOG_ERROR("rhi", "dx12: mipmap generation failed");
    if (list) list->Release();
    if (allocator) allocator->Release();
    if (rtv_heap) rtv_heap->Release();
    if (srv_heap) srv_heap->Release();
    return ok;
}

int Dx12Device::shadow_sampler_probe(bool inject_signal_failure) {
#if !defined(MARE_DX12_NATIVE_PASS)
    (void)inject_signal_failure;
    LOG_WARN("rhi", "dx12: shadow sampler probe unavailable without compiled shader");
    return -1;
#else
    if (!native_ready_ || frame_open_) {
        LOG_WARN("rhi", "dx12: shadow sampler probe unavailable without a device or during a frame");
        return -1;
    }
    rhi_target_t target = target_depth_make(2, 2);
    if (!target.fbo) return 0;
    const uint32_t values[] = {UINT32_MAX / 4, UINT32_MAX / 4 * 3,
                               UINT32_MAX / 4 * 3, UINT32_MAX / 4};
    if (!transfer_texture(textures_.at(target.depth.id), 0, 0, 2, 2, values, nullptr)) {
        target_free(&target);
        return 0;
    }
    ID3D12DescriptorHeap *srv_heap = nullptr, *sampler_heap = nullptr;
    ID3D12RootSignature *root = nullptr;
    ID3D12PipelineState *pipeline = nullptr;
    ID3D12Resource *output = nullptr, *readback = nullptr;
    ID3D12CommandAllocator *allocator = nullptr;
    ID3D12GraphicsCommandList *list = nullptr;
    ID3DBlob *signature = nullptr, *errors = nullptr;
    bool ok = false;
    bool submitted_without_completion = false;
    const char *stage = "descriptors";
    do {
        D3D12_DESCRIPTOR_HEAP_DESC hd = {};
        hd.NumDescriptors = 1;
        hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        if (FAILED(device_->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&srv_heap)))) break;
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;
        if (FAILED(device_->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&sampler_heap)))) break;
        D3D12_SHADER_RESOURCE_VIEW_DESC srv = {};
        srv.Format = DXGI_FORMAT_R32_FLOAT;
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Texture2D.MipLevels = 1;
        device_->CreateShaderResourceView(textures_.at(target.depth.id).resource, &srv,
                                          srv_heap->GetCPUDescriptorHandleForHeapStart());
        device_->CopyDescriptorsSimple(1, sampler_heap->GetCPUDescriptorHandleForHeapStart(),
            offscreen_targets_.at(target.fbo).shadow_sampler->GetCPUDescriptorHandleForHeapStart(),
            D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
        D3D12_DESCRIPTOR_RANGE ranges[2] = {};
        ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
        ranges[0].NumDescriptors = ranges[1].NumDescriptors = 1;
        D3D12_ROOT_PARAMETER params[3] = {};
        for (int i = 0; i < 2; ++i) {
            params[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[i].DescriptorTable = {1, &ranges[i]};
            params[i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        }
        params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
        params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        D3D12_ROOT_SIGNATURE_DESC rd = {};
        rd.NumParameters = 3;
        rd.pParameters = params;
        auto serialize = (PFN_D3D12_SERIALIZE_ROOT_SIGNATURE)
            GetProcAddress(d3d12_lib_, "D3D12SerializeRootSignature");
        stage = "root signature";
        if (!serialize || FAILED(serialize(&rd, D3D_ROOT_SIGNATURE_VERSION_1, &signature, &errors)) ||
            !signature || FAILED(device_->CreateRootSignature(0, signature->GetBufferPointer(),
                signature->GetBufferSize(), IID_PPV_ARGS(&root)))) break;
        D3D12_COMPUTE_PIPELINE_STATE_DESC pd = {};
        pd.pRootSignature = root;
        pd.CS = {dx12_shadow_probe_dxil, dx12_shadow_probe_dxil_size};
        stage = "compute pipeline";
        if (FAILED(device_->CreateComputePipelineState(&pd, IID_PPV_ARGS(&pipeline)))) break;
        D3D12_HEAP_PROPERTIES heap = {};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        heap.CreationNodeMask = heap.VisibleNodeMask = 1;
        D3D12_RESOURCE_DESC buffer = {};
        buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        buffer.Width = 5 * sizeof(float);
        buffer.Height = 1;
        buffer.DepthOrArraySize = buffer.MipLevels = 1;
        buffer.SampleDesc.Count = 1;
        buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        buffer.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        stage = "result buffers";
        if (FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
            D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&output)))) break;
        heap.Type = D3D12_HEAP_TYPE_READBACK;
        buffer.Flags = D3D12_RESOURCE_FLAG_NONE;
        if (FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback)))) break;
        stage = "command list";
        if (FAILED(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))) ||
            FAILED(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, pipeline,
                                               IID_PPV_ARGS(&list)))) break;
        ID3D12DescriptorHeap *heaps[] = {srv_heap, sampler_heap};
        D3D12_RESOURCE_BARRIER barrier = {};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = output;
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        list->ResourceBarrier(1, &barrier);
        list->SetDescriptorHeaps(2, heaps);
        list->SetComputeRootSignature(root);
        list->SetComputeRootDescriptorTable(0, srv_heap->GetGPUDescriptorHandleForHeapStart());
        list->SetComputeRootDescriptorTable(1, sampler_heap->GetGPUDescriptorHandleForHeapStart());
        list->SetComputeRootUnorderedAccessView(2, output->GetGPUVirtualAddress());
        list->Dispatch(1, 1, 1);
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
        list->ResourceBarrier(1, &barrier);
        list->CopyBufferRegion(readback, 0, output, 0, buffer.Width);
        if (FAILED(list->Close())) break;
        ID3D12CommandList *lists[] = {list};
        stage = "submission";
        failed_submission_objects_.reserve(failed_submission_objects_.size() + 9);
        queue_->ExecuteCommandLists(1, lists);
        if (!wait_gpu(inject_signal_failure)) {
            ID3D12Resource *depth = textures_.at(target.depth.id).resource;
            depth->AddRef();
            failed_submission_objects_.push_back(depth);
            failed_submission_objects_.push_back(srv_heap);
            failed_submission_objects_.push_back(sampler_heap);
            failed_submission_objects_.push_back(root);
            failed_submission_objects_.push_back(pipeline);
            failed_submission_objects_.push_back(output);
            failed_submission_objects_.push_back(readback);
            failed_submission_objects_.push_back(allocator);
            failed_submission_objects_.push_back(list);
            srv_heap = nullptr; sampler_heap = nullptr; root = nullptr; pipeline = nullptr;
            output = nullptr; readback = nullptr; allocator = nullptr; list = nullptr;
            submitted_without_completion = true;
            break;
        }
        void *mapped = nullptr;
        D3D12_RANGE read_range = {0, 5 * sizeof(float)};
        stage = "readback";
        if (FAILED(readback->Map(0, &read_range, &mapped)) || !mapped) break;
        const float *result = static_cast<const float *>(mapped);
        stage = "comparison results";
        ok = std::fabs(result[0] - 1.f) < 0.01f && std::fabs(result[1] - 0.5f) < 0.01f &&
             std::fabs(result[2]) < 0.01f && std::fabs(result[3] - 1.f) < 0.01f &&
             std::fabs(result[4]) < 0.01f;
        if (!ok) LOG_ERROR("rhi", "dx12: shadow probe returned %.3f, %.3f, %.3f, %.3f, %.3f",
                           result[0], result[1], result[2], result[3], result[4]);
        D3D12_RANGE no_write = {0, 0};
        readback->Unmap(0, &no_write);
    } while (0);
    if (!ok) {
        if (errors && errors->GetBufferPointer())
            LOG_ERROR("rhi", "dx12: shadow probe root signature: %s", (const char *)errors->GetBufferPointer());
        LOG_ERROR("rhi", "dx12: shadow sampler probe failed at %s", stage);
    }
    if (list) list->Release();
    if (allocator) allocator->Release();
    if (readback) readback->Release();
    if (output) output->Release();
    if (pipeline) pipeline->Release();
    if (root) root->Release();
    if (errors) errors->Release();
    if (signature) signature->Release();
    if (sampler_heap) sampler_heap->Release();
    if (srv_heap) srv_heap->Release();
    if (!submitted_without_completion) target_free(&target);
    return ok ? 1 : 0;
#endif
}

rhi_target_t Dx12Device::make_target(int w, int h, rhi_format_t format, bool with_depth, bool depth_only) {
    if (!native_ready_ || !next_target_) {
        LOG_ERROR("rhi", "dx12: cannot create render target without a device");
        return {};
    }
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    if (!depth_only && format == RHI_FMT_DEPTH24) {
        LOG_ERROR("rhi", "dx12: depth format cannot be used as a color attachment");
        return {};
    }
    OffscreenTarget target;
    target.handle.w = w;
    target.handle.h = h;
    if (!depth_only) {
        target.handle.color = make_texture(w, h, format, RHI_FILTER_LINEAR, RHI_WRAP_CLAMP, nullptr, true);
        if (!target.handle.color.id) return {};
    }
    if (with_depth) {
        target.handle.depth = make_texture(w, h, RHI_FMT_DEPTH24,
                                           depth_only ? RHI_FILTER_LINEAR : RHI_FILTER_NEAREST,
                                           RHI_WRAP_CLAMP, nullptr, true);
        if (target.handle.depth.id) textures_.at(target.handle.depth.id).shadow = depth_only;
    }
    bool ok = !with_depth || target.handle.depth.id;
    HRESULT status = S_OK;
    D3D12_DESCRIPTOR_HEAP_DESC heap = {};
    heap.NumDescriptors = 1;
    const auto make_heap = [&](int stage, ID3D12DescriptorHeap **out) {
        status = inject_target_heap_stage_ == stage ? inject_target_heap_result_ :
            device_->CreateDescriptorHeap(&heap, IID_PPV_ARGS(out));
        if (SUCCEEDED(status) && !*out) status = E_FAIL;
        return SUCCEEDED(status);
    };
    if (ok && !depth_only) {
        Texture &color = textures_.at(target.handle.color.id);
        D3D12_FEATURE_DATA_FORMAT_SUPPORT support = {};
        support.Format = color.format;
        status = device_->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof support);
        if (SUCCEEDED(status) && !(support.Support1 & D3D12_FORMAT_SUPPORT1_RENDER_TARGET))
            status = E_NOTIMPL;
        ok = SUCCEEDED(status);
        heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        if (ok) ok = make_heap(1, &target.rtv);
        if (ok) {
            D3D12_RENDER_TARGET_VIEW_DESC view = {};
            view.Format = color.format;
            view.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
            device_->CreateRenderTargetView(color.resource, &view, target.rtv->GetCPUDescriptorHandleForHeapStart());
        }
    }
    if (ok && with_depth) {
        heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
        ok = make_heap(2, &target.dsv);
        if (ok) {
            D3D12_DEPTH_STENCIL_VIEW_DESC view = {};
            view.Format = DXGI_FORMAT_D32_FLOAT;
            view.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
            device_->CreateDepthStencilView(textures_.at(target.handle.depth.id).resource, &view,
                                            target.dsv->GetCPUDescriptorHandleForHeapStart());
        }
    }
    if (ok && depth_only) {
        D3D12_FEATURE_DATA_FORMAT_SUPPORT support = {};
        support.Format = DXGI_FORMAT_R32_FLOAT;
        status = device_->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof support);
        if (SUCCEEDED(status) && !(support.Support1 & D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE_COMPARISON))
            status = E_NOTIMPL;
        ok = SUCCEEDED(status);
        heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;
        if (ok) ok = make_heap(3, &target.shadow_sampler);
        if (ok) {
            D3D12_SAMPLER_DESC sampler = {};
            sampler.Filter = D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
            sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
            sampler.MaxAnisotropy = 1;
            sampler.MaxLOD = 0.f;
            device_->CreateSampler(&sampler, target.shadow_sampler->GetCPUDescriptorHandleForHeapStart());
        }
    }
    if (!ok) {
        if (FAILED(status)) {
            note_device_removed("render target creation failed", status);
            LOG_ERROR("rhi", "dx12: render target creation failed for %dx%d format %d (HRESULT 0x%08lx)",
                      w, h, format, static_cast<unsigned long>(status));
        } else LOG_ERROR("rhi", "dx12: render target depth attachment creation failed for %dx%d format %d",
                        w, h, format);
        if (target.rtv) target.rtv->Release();
        if (target.dsv) target.dsv->Release();
        if (target.shadow_sampler) target.shadow_sampler->Release();
        for (unsigned id : {target.handle.color.id, target.handle.depth.id}) {
            auto it = textures_.find(id);
            if (it != textures_.end()) { free_texture(it->second); textures_.erase(it); }
        }
        return {};
    }
    target.handle.fbo = next_target_++;
    offscreen_targets_.emplace(target.handle.fbo, target);
    return target.handle;
}

rhi_target_t Dx12Device::target_make(int w, int h, rhi_format_t format, int with_depth) {
    const ErrorCheckpoint before = error_checkpoint();
    rhi_target_t result = make_target(w, h, format, with_depth != 0, false);
    if (!result.fbo) record_unreported_failure(before);
    return result;
}

rhi_target_t Dx12Device::target_depth_make(int w, int h) {
    const ErrorCheckpoint before = error_checkpoint();
    rhi_target_t result = make_target(w, h, RHI_FMT_DEPTH24, true, true);
    if (!result.fbo) record_unreported_failure(before);
    return result;
}

void Dx12Device::end_target() {
    OffscreenTarget &target = offscreen_targets_.at(active_target_);
    const D3D12_RESOURCE_STATES shader_state =
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    for (unsigned id : {target.handle.color.id, target.handle.depth.id}) {
        if (!id) continue;
        Texture &texture = textures_.at(id);
        D3D12_RESOURCE_BARRIER barrier = {};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = texture.resource;
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = texture.depth ? D3D12_RESOURCE_STATE_DEPTH_WRITE : D3D12_RESOURCE_STATE_RENDER_TARGET;
        barrier.Transition.StateAfter = shader_state;
        command_list_->ResourceBarrier(1, &barrier);
    }
    active_target_ = 0;
}

D3D12_RECT Dx12Device::current_scissor(unsigned width, unsigned height) const {
    if (!scissor_enabled_) return {0, 0, (LONG)width, (LONG)height};
    const int64_t left = (std::max)(int64_t(0), (std::min)(int64_t(width), int64_t(scissor_x_)));
    const int64_t right = (std::max)(int64_t(0), (std::min)(int64_t(width), int64_t(scissor_x_) + scissor_w_));
    const int64_t bottom = (std::max)(int64_t(0), (std::min)(int64_t(height), int64_t(scissor_y_)));
    const int64_t top = (std::max)(int64_t(0), (std::min)(int64_t(height), int64_t(scissor_y_) + scissor_h_));
    return {(LONG)left, (LONG)(height - top), (LONG)right, (LONG)(height - bottom)};
}

void Dx12Device::apply_scissor(unsigned width, unsigned height) {
    const D3D12_RECT rect = current_scissor(width, height);
    command_list_->RSSetScissorRects(1, &rect);
}

void Dx12Device::viewport(int x, int y, int w, int h) {
    const int target_height = active_target_ ? offscreen_targets_.at(active_target_).handle.h : (int)height_;
    const double top = double(target_height) - double(y) - double(h);
    if (!native_ready_ || w < 0 || h < 0 ||
        double(x) < D3D12_VIEWPORT_BOUNDS_MIN || double(x) + w > D3D12_VIEWPORT_BOUNDS_MAX ||
        top < D3D12_VIEWPORT_BOUNDS_MIN || top + h > D3D12_VIEWPORT_BOUNDS_MAX) {
        LOG_ERROR("rhi", "dx12: invalid viewport or unavailable device");
        record_backend_error();
        return;
    }
    current_viewport_ = {(float)x, (float)top, (float)w, (float)h, 0, 1};
    if (frame_open_) command_list_->RSSetViewports(1, &current_viewport_);
}

void Dx12Device::scissor(int x, int y, int w, int h) {
    if (!native_ready_ || w < 0 || h < 0) {
        LOG_ERROR("rhi", "dx12: invalid scissor or unavailable device");
        record_backend_error();
        return;
    }
    scissor_enabled_ = true;
    scissor_x_ = x; scissor_y_ = y; scissor_w_ = w; scissor_h_ = h;
    if (frame_open_) {
        const rhi_target_t *target = active_target_ ? &offscreen_targets_.at(active_target_).handle : nullptr;
        apply_scissor(target ? (unsigned)target->w : width_, target ? (unsigned)target->h : height_);
    }
}

void Dx12Device::scissor_off() {
    if (!native_ready_) {
        LOG_ERROR("rhi", "dx12: scissor disable requires an available device");
        record_backend_error();
        return;
    }
    scissor_enabled_ = false;
    if (frame_open_) {
        const rhi_target_t *target = active_target_ ? &offscreen_targets_.at(active_target_).handle : nullptr;
        apply_scissor(target ? (unsigned)target->w : width_, target ? (unsigned)target->h : height_);
    }
}

void Dx12Device::bind_target(const rhi_target_t *handle, bool clear, float r, float g, float b) {
    auto it = handle ? offscreen_targets_.find(handle->fbo) : offscreen_targets_.end();
    if (!frame_open_ || it == offscreen_targets_.end()) {
        LOG_ERROR("rhi", "dx12: invalid render target or no open frame");
        record_backend_error();
        return;
    }
    if (active_target_) end_target();
    OffscreenTarget &target = it->second;
    const D3D12_RESOURCE_STATES shader_state =
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    for (unsigned id : {target.handle.color.id, target.handle.depth.id}) {
        if (!id) continue;
        Texture &texture = textures_.at(id);
        D3D12_RESOURCE_BARRIER barrier = {};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = texture.resource;
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = shader_state;
        barrier.Transition.StateAfter = texture.depth ? D3D12_RESOURCE_STATE_DEPTH_WRITE : D3D12_RESOURCE_STATE_RENDER_TARGET;
        command_list_->ResourceBarrier(1, &barrier);
    }
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = {}, dsv = {};
    if (target.rtv) rtv = target.rtv->GetCPUDescriptorHandleForHeapStart();
    if (target.dsv) dsv = target.dsv->GetCPUDescriptorHandleForHeapStart();
    command_list_->OMSetRenderTargets(target.rtv ? 1 : 0, target.rtv ? &rtv : nullptr, FALSE,
                                      target.dsv ? &dsv : nullptr);
    if (clear) {
        const float color[] = {r, g, b, 1.f};
        const D3D12_RECT rect = current_scissor((unsigned)target.handle.w, (unsigned)target.handle.h);
        if (rect.left < rect.right && rect.top < rect.bottom) {
            if (target.rtv) command_list_->ClearRenderTargetView(rtv, color, 1, &rect);
            if (target.dsv) command_list_->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 1.f, 0, 1, &rect);
        }
    }
    D3D12_VIEWPORT viewport = {0, 0, (float)target.handle.w, (float)target.handle.h, 0, 1};
    current_viewport_ = viewport;
    command_list_->RSSetViewports(1, &viewport);
    apply_scissor((unsigned)target.handle.w, (unsigned)target.handle.h);
    active_target_ = target.handle.fbo;
}

void Dx12Device::target_begin(const rhi_target_t *target, float r, float g, float b) {
    bind_target(target, true, r, g, b);
}
void Dx12Device::target_resume(const rhi_target_t *target) { bind_target(target, false, 0, 0, 0); }
void Dx12Device::target_clear_depth(const rhi_target_t *target) {
    auto it = target ? offscreen_targets_.find(target->fbo) : offscreen_targets_.end();
    if (it == offscreen_targets_.end() || it->second.rtv || !it->second.dsv) {
        LOG_ERROR("rhi", "dx12: clear_depth requires a depth-only target");
        record_backend_error();
        return;
    }
    bind_target(target, true, 0, 0, 0);
}

void Dx12Device::target_snapshot(const rhi_target_t *target, rhi_texture_t *dst) {
    snapshot(target, dst, false);
}
int Dx12Device::target_snapshot_depth(const rhi_target_t *target, rhi_texture_t *dst) {
    return snapshot(target, dst, true) ? 1 : 0;
}

bool Dx12Device::snapshot(const rhi_target_t *handle, rhi_texture_t *dst, bool depth) {
    auto target = handle ? offscreen_targets_.find(handle->fbo) : offscreen_targets_.end();
    if (!frame_open_ || !dst || target == offscreen_targets_.end() || active_target_ != handle->fbo) {
        LOG_ERROR("rhi", "dx12: snapshot requires an active offscreen target");
        record_backend_error();
        return false;
    }
    const rhi_target_t source_target = target->second.handle;
    const rhi_texture_t source = depth ? source_target.depth : source_target.color;
    if (!source.id) {
        LOG_ERROR("rhi", "dx12: snapshot source attachment is missing");
        record_backend_error();
        return false;
    }
    auto old = dst->id ? textures_.find(dst->id) : textures_.end();
    if (dst->id && (old == textures_.end() || old->second.target)) {
        LOG_ERROR("rhi", "dx12: snapshot destination is invalid or target-owned");
        record_backend_error();
        return false;
    }
    const Texture &source_texture = textures_.at(source.id);
    bool fresh = !dst->id || dst->fmt != source.fmt || old->second.width != source.w ||
                 old->second.height != source.h || old->second.format != source_texture.format ||
                 old->second.mip_levels != 1;
    if (fresh) {
        const ErrorCheckpoint before = error_checkpoint();
        rhi_texture_t replacement = make_texture(source.w, source.h, source.fmt,
            depth ? RHI_FILTER_NEAREST : RHI_FILTER_LINEAR, RHI_WRAP_CLAMP,
            nullptr, false);
        if (!replacement.id) {
            record_unreported_failure(before);
            return false;
        }
        if (dst->id) texture_destroy(dst);
        *dst = replacement;
    }
    ID3D12Resource *src = textures_.at(source.id).resource;
    ID3D12Resource *out = textures_.at(dst->id).resource;
    end_target();
    const D3D12_RESOURCE_STATES shader_state =
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    D3D12_RESOURCE_BARRIER barriers[2] = {};
    for (int i = 0; i < 2; ++i) {
        barriers[i].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barriers[i].Transition.pResource = i == 0 ? src : out;
        barriers[i].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barriers[i].Transition.StateBefore = shader_state;
        barriers[i].Transition.StateAfter = i == 0 ? D3D12_RESOURCE_STATE_COPY_SOURCE : D3D12_RESOURCE_STATE_COPY_DEST;
    }
    command_list_->ResourceBarrier(2, barriers);
    D3D12_TEXTURE_COPY_LOCATION src_location = {}, dst_location = {};
    src_location.pResource = src;
    src_location.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dst_location.pResource = out;
    dst_location.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    command_list_->CopyTextureRegion(&dst_location, 0, 0, 0, &src_location, nullptr);
    textures_.at(dst->id).framebuffer_origin = true;
    for (auto &barrier : barriers) {
        barrier.Transition.StateBefore = barrier.Transition.StateAfter;
        barrier.Transition.StateAfter = shader_state;
    }
    command_list_->ResourceBarrier(2, barriers);
    const D3D12_VIEWPORT previous_viewport = current_viewport_;
    bind_target(&source_target, false, 0, 0, 0);
    current_viewport_ = previous_viewport;
    command_list_->RSSetViewports(1, &current_viewport_);
    return true;
}

void Dx12Device::backbuffer(int w, int h) {
    if (!frame_open_ || w <= 0 || h <= 0) {
        LOG_ERROR("rhi", "dx12: invalid backbuffer bind or no open frame");
        record_backend_error();
        return;
    }
    if (active_target_) end_target();
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap_->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += (SIZE_T)frame_index_ * rtv_stride_;
    command_list_->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    D3D12_VIEWPORT viewport = {0, 0, (float)w, (float)h, 0, 1};
    current_viewport_ = viewport;
    command_list_->RSSetViewports(1, &viewport);
    apply_scissor(width_, height_);
}

rhi_mem_t Dx12Device::memory() {
    rhi_mem_t result = geometry_memory_;
    result.geometry_breakdown_supported = 1;
    result.cached_geometry_bytes = reusable_geometry_.bytes();
    result.cached_geometry_count = static_cast<int>(reusable_geometry_.count());
    for (const auto &frame : retired_geometry_) {
        for (const GeometryBuffer &buffer : frame) {
            result.pending_dynamic_bytes += buffer.bytes;
            if (buffer.bytes) ++result.pending_dynamic_count;
        }
    }
#ifdef MARE_EXPERIMENTAL_NATIVE_UI
    result.cached_draw_bytes = cached_native_draw_bytes_;
    result.cached_draw_count = static_cast<int>(cached_native_draw_count_);
    for (const auto &frame : retired_native_draws_) {
        for (const NativeDrawResources &draw : frame) {
            result.pending_dynamic_bytes += draw.uniforms.bytes;
            if (draw.uniforms.bytes) ++result.pending_dynamic_count;
        }
    }
#endif
    return result;
}

void Dx12Device::collect_retired_targets(unsigned index) {
    // MARE_DX12_RETIRE_TRACE: what the per-frame retirement spends its time on, once a second
    static const bool retire_trace = std::getenv("MARE_DX12_RETIRE_TRACE") != nullptr;
    static double rt_next = 0.0, rt_ms[6] = {};
    static size_t rt_n[6] = {};
    double rt_t = retire_trace ? diag_now() : 0.0;
    auto rt_mark = [&](int k, size_t n) {
        if (!retire_trace) return;
        const double now = diag_now();
        rt_ms[k] += (now - rt_t) * 1000.0; rt_n[k] += n; rt_t = now;
    };
    rt_mark(0, 0);
    const size_t n_targets = retired_targets_[index].size(), n_textures = retired_textures_[index].size(),
                 n_geometry = retired_geometry_[index].size(), n_uploads = retired_uploads_[index].size();
    for (RetiredTarget &retired : retired_targets_[index]) {
        if (retired.target.rtv) retired.target.rtv->Release();
        if (retired.target.dsv) retired.target.dsv->Release();
        if (retired.target.shadow_sampler) retired.target.shadow_sampler->Release();
        free_texture(retired.color);
        free_texture(retired.depth);
    }
    retired_targets_[index].clear();
    rt_mark(0, n_targets);
    for (Texture &texture : retired_textures_[index]) free_texture(texture);
    retired_textures_[index].clear();
    rt_mark(1, n_textures);
    for (GeometryBuffer &buffer : retired_geometry_[index]) recycle_geometry_buffer(buffer);
    retired_geometry_[index].clear();
    rt_mark(2, n_geometry);
    for (ID3D12Resource *upload : retired_uploads_[index]) upload->Release();
    retired_uploads_[index].clear();
    rt_mark(3, n_uploads);
    for (ID3D12DescriptorHeap *heap : retired_descriptors_[index]) heap->Release();
    retired_descriptors_[index].clear();
#ifdef MARE_EXPERIMENTAL_NATIVE_UI
    // The corresponding backbuffer fence, or the shutdown GPU wait, protects reuse.
    for (NativeDrawResources &draw : retired_native_draws_[index]) {
        if (draw.cacheable && cached_native_draw_count_ < native_draw_cache_max_count_ &&
            draw.uniforms.bytes <= native_draw_cache_max_bytes_ - cached_native_draw_bytes_) {
            cached_native_draws_[native_draw_key(draw.uniforms.bytes, draw.sampler_count)].push_back(draw);
            ++cached_native_draw_count_;
            cached_native_draw_bytes_ += draw.uniforms.bytes;
        } else {
            free_native_draw(draw);
        }
    }
    retired_native_draws_[index].clear();
    if (index < 2) { draw_ring_uniform_used_[index] = 0; draw_ring_srv_used_[index] = 0; }
    for (NativePipeline &pipeline : retired_native_pipelines_[index]) free_native_pipeline(pipeline);
    retired_native_pipelines_[index].clear();
#endif
    rt_mark(4, 0);
    if (retire_trace && diag_now() >= rt_next) {
        LOG_INFO("rhi", "dx12 retire 1s: targets %.2f ms/%zu textures %.2f ms/%zu geometry %.2f ms/%zu uploads %.2f ms/%zu draws+other %.2f ms",
                 rt_ms[0], rt_n[0], rt_ms[1], rt_n[1], rt_ms[2], rt_n[2], rt_ms[3], rt_n[3], rt_ms[4]);
        for (int k = 0; k < 6; ++k) { rt_ms[k] = 0.0; rt_n[k] = 0; }
        rt_next = diag_now() + 1.0;
    }
}

void Dx12Device::target_free(rhi_target_t *handle) {
    if (!handle || !handle->fbo) return;
    auto it = offscreen_targets_.find(handle->fbo);
    if (it == offscreen_targets_.end()) {
        LOG_ERROR("rhi", "dx12: invalid render target handle");
        record_backend_error();
        return;
    }
    if (frame_open_) {
        const bool inject_failure = std::exchange(inject_texture_frame_retention_failure_, 0) == 5;
        if (!texture_reserve_additional(retired_targets_[frame_index_], 1, inject_failure)) {
            LOG_ERROR("rhi", "dx12: cannot reserve in-frame target destruction retention");
            record_backend_error();
            return;
        }
        if (active_target_ == handle->fbo) backbuffer((int)width_, (int)height_);
        RetiredTarget retired = {};
        retired.target = it->second;
        auto color = textures_.find(it->second.handle.color.id);
        auto depth = textures_.find(it->second.handle.depth.id);
        if (color != textures_.end()) retired.color = color->second;
        if (depth != textures_.end()) retired.depth = depth->second;
        retired_targets_[frame_index_].push_back(retired);
        if (color != textures_.end()) textures_.erase(color);
        if (depth != textures_.end()) textures_.erase(depth);
        offscreen_targets_.erase(it);
        *handle = {};
        return;
    }
    if (!wait_for_release()) {
        LOG_ERROR("rhi", "dx12: cannot destroy render target after a device failure");
        return;
    }
    OffscreenTarget &target = it->second;
    if (target.rtv) target.rtv->Release();
    if (target.dsv) target.dsv->Release();
    if (target.shadow_sampler) target.shadow_sampler->Release();
    for (unsigned id : {target.handle.color.id, target.handle.depth.id}) {
        auto texture = textures_.find(id);
        if (texture != textures_.end()) { free_texture(texture->second); textures_.erase(texture); }
    }
    offscreen_targets_.erase(it);
    *handle = {};
}

rhi_texture_t Dx12Device::texture_make(int w, int h, rhi_format_t format, rhi_filter_t filter,
                                       rhi_wrap_t wrap, const void *data) {
    const ErrorCheckpoint before = error_checkpoint();
    rhi_texture_t result = make_texture(w, h, format, filter, wrap, data, false);
    if (!result.id) record_unreported_failure(before);
    return result;
}

rhi_texture_t Dx12Device::make_texture(int w, int h, rhi_format_t format, rhi_filter_t filter,
                                       rhi_wrap_t wrap, const void *data, bool target) {
#ifdef MARE_TEST_NATIVE_GAME_INTEGRATION
    if (inject_texture_allocation_failure_ == 1) {
        inject_texture_allocation_failure_ = 0;
        LOG_ERROR("rhi", "dx12: injected texture allocation failure");
        return {};
    }
#endif
    if (!native_ready_ || w <= 0 || h <= 0 ||
        (size_t)w > std::numeric_limits<size_t>::max() / 8 / (size_t)h || !next_texture_) {
        LOG_ERROR("rhi", "dx12: invalid texture dimensions or device unavailable");
        return {};
    }
    if ((format != RHI_FMT_RGBA8 && format != RHI_FMT_SRGB8_A8 &&
         format != RHI_FMT_RGB8 && format != RHI_FMT_SRGB8 &&
         format != RHI_FMT_R32F && format != RHI_FMT_RGBA16F && format != RHI_FMT_DEPTH24) ||
        (filter != RHI_FILTER_NEAREST && filter != RHI_FILTER_LINEAR && filter != RHI_FILTER_MIPMAP) ||
        (wrap != RHI_WRAP_CLAMP && wrap != RHI_WRAP_REPEAT)) {
        unsupported("texture format or mipmaps");
        return {};
    }
    Texture texture;
    texture.width = w;
    texture.height = h;
    texture.filter = filter;
    texture.wrap = wrap;
    texture.depth = format == RHI_FMT_DEPTH24;
    if (texture.depth && filter == RHI_FILTER_MIPMAP) {
        unsupported("depth mipmaps");
        return {};
    }
    texture.format = DXGI_FORMAT_R8G8B8A8_UNORM;
    if (format == RHI_FMT_SRGB8_A8 || format == RHI_FMT_SRGB8)
        texture.format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    if (format == RHI_FMT_RGB8 || format == RHI_FMT_SRGB8) texture.input_pixel_bytes = 3;
    if (format == RHI_FMT_R32F) texture.format = DXGI_FORMAT_R32_FLOAT;
    if (texture.depth) {
        D3D12_FEATURE_DATA_FORMAT_SUPPORT depth_support = {};
        depth_support.Format = DXGI_FORMAT_D32_FLOAT;
        D3D12_FEATURE_DATA_FORMAT_SUPPORT sample_support = {};
        sample_support.Format = DXGI_FORMAT_R32_FLOAT;
        if (FAILED(device_->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &depth_support, sizeof depth_support)) ||
            !(depth_support.Support1 & D3D12_FORMAT_SUPPORT1_DEPTH_STENCIL) ||
            FAILED(device_->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &sample_support, sizeof sample_support)) ||
            !(sample_support.Support1 & D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE)) {
            LOG_ERROR("rhi", "dx12: device does not support D32 depth textures");
            return {};
        }
        texture.format = DXGI_FORMAT_R32_TYPELESS;
    }
    if (format == RHI_FMT_RGBA16F) {
        texture.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        texture.pixel_bytes = texture.input_pixel_bytes = 8;
    }
    if (filter == RHI_FILTER_MIPMAP) {
#if !defined(MARE_DX12_NATIVE_PASS)
        unsupported("DX12 mipmap shaders unavailable");
        return {};
#else
        D3D12_FEATURE_DATA_FORMAT_SUPPORT support = {};
        support.Format = texture.format;
        const D3D12_FORMAT_SUPPORT1 required = D3D12_FORMAT_SUPPORT1_TEXTURE2D |
            D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE | D3D12_FORMAT_SUPPORT1_RENDER_TARGET;
        if (FAILED(device_->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof support)) ||
            (support.Support1 & required) != required) {
            LOG_ERROR("rhi", "dx12: texture format %d cannot generate mipmaps", format);
            return {};
        }
        for (int dimension = w > h ? w : h; dimension > 1; dimension /= 2)
            ++texture.mip_levels;
#endif
    }
    size_t texture_bytes = 0;
    for (unsigned level = 0; level < texture.mip_levels; ++level) {
        const size_t level_bytes = (size_t)(w >> level ? w >> level : 1) *
                                   (size_t)(h >> level ? h >> level : 1) * texture.pixel_bytes;
        if (texture_bytes > std::numeric_limits<size_t>::max() - level_bytes) {
            LOG_ERROR("rhi", "dx12: texture mip chain size overflow");
            return {};
        }
        texture_bytes += level_bytes;
    }
    const bool inject_creation_retention_failure = inject_texture_frame_retention_failure_ == 7;
    if (inject_creation_retention_failure) inject_texture_frame_retention_failure_ = 0;
    if (frame_open_ && !texture_reserve_additional(retired_textures_[frame_index_], 1, inject_creation_retention_failure)) {
        LOG_ERROR("rhi", "dx12: cannot reserve failed in-frame texture creation retention");
        return {};
    }
    D3D12_HEAP_PROPERTIES heap = {};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    heap.CreationNodeMask = heap.VisibleNodeMask = 1;
    D3D12_RESOURCE_DESC desc = {};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = (UINT64)w;
    desc.Height = (UINT)h;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = (UINT16)texture.mip_levels;
    desc.Format = texture.format;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    if (texture.mip_levels > 1 || (target && !texture.depth)) desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    if (texture.depth) desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    const D3D12_RESOURCE_STATES state =
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    D3D12_CLEAR_VALUE clear = {};
    if (target) {
        clear.Format = texture.depth ? DXGI_FORMAT_D32_FLOAT : texture.format;
        if (texture.depth) clear.DepthStencil.Depth = 1.f;
        else clear.Color[3] = 1.f;
    }
    const HRESULT allocation_result = inject_texture_creation_removed_ ? DXGI_ERROR_DEVICE_REMOVED :
        device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
            state, target ? &clear : nullptr, IID_PPV_ARGS(&texture.resource));
    if (FAILED(allocation_result) || !texture.resource) {
        const HRESULT failure = FAILED(allocation_result) ? allocation_result : E_FAIL;
        note_device_removed("texture creation failed", failure);
        LOG_ERROR("rhi", "dx12: texture creation failed (HRESULT 0x%08lx)", static_cast<unsigned long>(failure));
        if (texture.resource) free_texture(texture);
        return {};
    }
#ifdef MARE_TEST_NATIVE_GAME_INTEGRATION
    if (inject_texture_allocation_failure_ == 2) {
        inject_texture_allocation_failure_ = 0;
        LOG_ERROR("rhi", "dx12: injected texture allocation failure after resource creation");
        free_texture(texture);
        return {};
    }
#endif
    if (data && !(frame_open_ ? upload_texture_in_frame(texture, 0, 0, w, h, data)
                              : transfer_texture(texture, 0, 0, w, h, data, nullptr))) {
        free_texture(texture);
        return {};
    }
    if (data && !frame_open_ && texture.mip_levels > 1 && !generate_mips(texture)) {
        free_texture(texture);
        return {};
    }
#ifdef MARE_TEST_NATIVE_GAME_INTEGRATION
    if (inject_texture_allocation_failure_ == 3) {
        inject_texture_allocation_failure_ = 0;
        LOG_ERROR("rhi", "dx12: injected texture allocation failure after upload commands");
        if (frame_open_) retired_textures_[frame_index_].push_back(texture);
        else free_texture(texture);
        return {};
    }
#endif
    texture.target = target;
    texture.framebuffer_origin = target;
    const unsigned id = next_texture_;
    try {
        if (inject_texture_frame_retention_failure_ == 6) {
            inject_texture_frame_retention_failure_ = 0;
            throw std::bad_alloc();
        }
        if (!textures_.emplace(id, texture).second) {
            LOG_ERROR("rhi", "dx12: duplicate texture handle");
            if (frame_open_) retired_textures_[frame_index_].push_back(texture);
            else free_texture(texture);
            return {};
        }
    } catch (const std::bad_alloc &) {
        LOG_ERROR("rhi", "dx12: cannot register texture");
        if (frame_open_) retired_textures_[frame_index_].push_back(texture);
        else free_texture(texture);
        return {};
    }
    ++next_texture_;
    textures_.at(id).bytes = texture_bytes;
    if (target) geometry_memory_.targets += texture_bytes;
    else {
        geometry_memory_.textures += texture_bytes;
        ++geometry_memory_.ntextures;
    }
    return {id, w, h, format};
}

bool Dx12Device::upload_depth_rect_in_frame(Texture &texture, int x, int y, int w, int h, const void *data) {
    if (!frame_open_ || !native_ready_ || !data) {
        LOG_ERROR("rhi", "dx12: invalid in-frame depth patch");
        record_backend_error();
        return false;
    }
    if (active_target_) {
        const rhi_target_t &active = offscreen_targets_.at(active_target_).handle;
        if (active.depth.id && textures_.at(active.depth.id).resource == texture.resource) {
            LOG_ERROR("rhi", "dx12: cannot upload an active render target attachment");
            record_backend_error();
            return false;
        }
    }
    const bool inject_failure = std::exchange(inject_texture_frame_retention_failure_, 0) == 3;
    if (!texture_reserve_additional(retired_uploads_[frame_index_], 2, inject_failure)) {
        LOG_ERROR("rhi", "dx12: cannot reserve in-frame depth patch retention");
        return false;
    }
    D3D12_RESOURCE_DESC desc = texture.resource->GetDesc();
    desc.Flags = D3D12_RESOURCE_FLAG_NONE;
    D3D12_RESOURCE_DESC patch_desc = desc;
    patch_desc.Width = (UINT64)w;
    patch_desc.Height = (UINT)h;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint = {};
    UINT rows = 0;
    UINT64 row_bytes = 0, total = 0;
    device_->GetCopyableFootprints(&patch_desc, 0, 1, 0, &footprint, &rows, &row_bytes, &total);
    if (!total || rows != (UINT)h || row_bytes != (UINT64)w * 4) {
        LOG_ERROR("rhi", "dx12: invalid depth patch footprint");
        record_backend_error();
        return false;
    }
    D3D12_HEAP_PROPERTIES heap = {};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    heap.CreationNodeMask = heap.VisibleNodeMask = 1;
    ID3D12Resource *intermediate = nullptr, *upload = nullptr;
    if (FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
        D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&intermediate)))) {
        LOG_ERROR("rhi", "dx12: depth patch intermediate allocation failed");
        record_backend_error();
        return false;
    }
    D3D12_RESOURCE_DESC buffer = {};
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width = total;
    buffer.Height = 1;
    buffer.DepthOrArraySize = buffer.MipLevels = 1;
    buffer.SampleDesc.Count = 1;
    buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    if (FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
        D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&upload)))) {
        LOG_ERROR("rhi", "dx12: depth patch staging allocation failed");
        intermediate->Release();
        record_backend_error();
        return false;
    }
    void *mapped = nullptr;
    D3D12_RANGE no_read = {0, 0};
    if (FAILED(upload->Map(0, &no_read, &mapped)) || !mapped) {
        LOG_ERROR("rhi", "dx12: depth patch staging map failed");
        upload->Release();
        intermediate->Release();
        record_backend_error();
        return false;
    }
    for (int row = 0; row < h; ++row)
        depth_upload_row((unsigned char *)mapped + (size_t)row * footprint.Footprint.RowPitch,
                         (const unsigned char *)data + (size_t)row * w * 4, (size_t)w);
    upload->Unmap(0, nullptr);
    retired_uploads_[frame_index_].push_back(intermediate);
    retired_uploads_[frame_index_].push_back(upload);
    const D3D12_RESOURCE_STATES shader_state =
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    D3D12_RESOURCE_BARRIER barriers[2] = {};
    for (auto &barrier : barriers) {
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.Subresource = 0;
    }
    barriers[0].Transition.pResource = texture.resource;
    barriers[0].Transition.StateBefore = shader_state;
    barriers[0].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    command_list_->ResourceBarrier(1, barriers);
    D3D12_TEXTURE_COPY_LOCATION depth = {}, temp = {}, staging = {};
    depth.pResource = texture.resource;
    depth.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    temp.pResource = intermediate;
    temp.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    staging.pResource = upload;
    staging.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    staging.PlacedFootprint = footprint;
    command_list_->CopyTextureRegion(&temp, 0, 0, 0, &depth, nullptr);
    barriers[1].Transition.pResource = intermediate;
    barriers[1].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    barriers[1].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    command_list_->ResourceBarrier(1, &barriers[1]);
    barriers[1].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
    barriers[1].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
    command_list_->ResourceBarrier(1, &barriers[1]);
    command_list_->CopyTextureRegion(&temp, (UINT)x, (UINT)y, 0, &staging, nullptr);
    barriers[0].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
    barriers[0].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
    barriers[1].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    barriers[1].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    command_list_->ResourceBarrier(2, barriers);
    command_list_->CopyTextureRegion(&depth, 0, 0, 0, &temp, nullptr);
    barriers[0].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    barriers[0].Transition.StateAfter = shader_state;
    command_list_->ResourceBarrier(1, barriers);
    return true;
}

bool Dx12Device::upload_texture_in_frame(Texture &texture, int x, int y, int w, int h, const void *data) {
    if (!frame_open_ || !native_ready_ || !data) {
        LOG_ERROR("rhi", "dx12: invalid in-frame texture upload");
        return false;
    }
    if (texture.depth && (x != 0 || y != 0 || w != texture.width || h != texture.height)) {
        LOG_ERROR("rhi", "dx12: partial depth uploads during a frame are not supported");
        return false;
    }
    if (active_target_) {
        const rhi_target_t &active = offscreen_targets_.at(active_target_).handle;
        if ((active.color.id && textures_.at(active.color.id).resource == texture.resource) ||
            (active.depth.id && textures_.at(active.depth.id).resource == texture.resource)) {
            LOG_ERROR("rhi", "dx12: cannot upload an active render target attachment");
            record_backend_error();
            return false;
        }
    }
    const int inject_failure = inject_texture_frame_retention_failure_;
    if (inject_failure == 1 || inject_failure == 2) inject_texture_frame_retention_failure_ = 0;
    if (!texture_reserve_additional(retired_uploads_[frame_index_], 1, inject_failure == 1) ||
        (texture.mip_levels > 1 &&
         !texture_reserve_additional(retired_descriptors_[frame_index_], 2, inject_failure == 2))) {
        LOG_ERROR("rhi", "dx12: cannot reserve in-frame texture upload retention");
        return false;
    }
    D3D12_RESOURCE_DESC image = texture.resource->GetDesc();
    image.Width = (UINT64)w;
    image.Height = (UINT)h;
    image.MipLevels = 1;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint = {};
    UINT rows = 0;
    UINT64 row_bytes = 0, total = 0;
    device_->GetCopyableFootprints(&image, 0, 1, 0, &footprint, &rows, &row_bytes, &total);
    if (!total || rows != (UINT)h || row_bytes != (UINT64)w * texture.pixel_bytes) {
        LOG_ERROR("rhi", "dx12: invalid in-frame texture upload footprint");
        return false;
    }
    D3D12_HEAP_PROPERTIES heap = {};
    heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    heap.CreationNodeMask = heap.VisibleNodeMask = 1;
    D3D12_RESOURCE_DESC buffer = {};
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width = total;
    buffer.Height = 1;
    buffer.DepthOrArraySize = buffer.MipLevels = 1;
    buffer.SampleDesc.Count = 1;
    buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource *staging = nullptr;
    if (FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
        D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&staging)))) {
        LOG_ERROR("rhi", "dx12: in-frame texture staging allocation failed");
        return false;
    }
    void *mapped = nullptr;
    D3D12_RANGE no_read = {0, 0};
    if (FAILED(staging->Map(0, &no_read, &mapped)) || !mapped) {
        LOG_ERROR("rhi", "dx12: in-frame texture staging map failed");
        staging->Release();
        return false;
    }
    for (int row = 0; row < h; ++row) {
        unsigned char *dst = (unsigned char *)mapped + (size_t)row * footprint.Footprint.RowPitch;
        const unsigned char *src = (const unsigned char *)data + (size_t)row * w * texture.input_pixel_bytes;
        if (texture.depth) depth_upload_row(dst, src, (size_t)w);
        else texture_upload_row(dst, src, (size_t)w, texture.pixel_bytes, texture.input_pixel_bytes == 3);
    }
    staging->Unmap(0, nullptr);
    ID3D12DescriptorHeap *srv_heap = nullptr, *rtv_heap = nullptr;
    if (texture.mip_levels > 1 && !prepare_mip_descriptors(texture, srv_heap, rtv_heap)) {
        staging->Release();
        return false;
    }
    retired_uploads_[frame_index_].push_back(staging);
    if (srv_heap) {
        retired_descriptors_[frame_index_].push_back(srv_heap);
        retired_descriptors_[frame_index_].push_back(rtv_heap);
    }
    const D3D12_RESOURCE_STATES shader_state =
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    D3D12_RESOURCE_BARRIER barrier = {};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = texture.resource;
    barrier.Transition.Subresource = 0;
    barrier.Transition.StateBefore = shader_state;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
    command_list_->ResourceBarrier(1, &barrier);
    D3D12_TEXTURE_COPY_LOCATION dst = {}, src = {};
    dst.pResource = texture.resource;
    dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    src.pResource = staging;
    src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    src.PlacedFootprint = footprint;
    command_list_->CopyTextureRegion(&dst, (UINT)x, (UINT)y, 0, &src, nullptr);
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    barrier.Transition.StateAfter = shader_state;
    command_list_->ResourceBarrier(1, &barrier);
    if (srv_heap) {
        record_mip_draws(command_list_, texture, srv_heap, rtv_heap);
        restore_after_mips();
    }
    return true;
}

bool Dx12Device::transfer_texture(Texture &texture, int x, int y, int w, int h,
                                  const void *data, unsigned char *output, unsigned level) {
    if (frame_open_ || !native_ready_) {
        LOG_ERROR("rhi", "dx12: texture transfer during an open frame or unavailable device");
        return false;
    }
    const bool inject_retention_failure = std::exchange(inject_texture_retention_failure_, false);
    if (!texture_reserve_additional(failed_submission_objects_, 4, inject_retention_failure)) {
        LOG_ERROR("rhi", "dx12: cannot reserve texture transfer retention");
        return false;
    }
    if (!wait_gpu()) return false;
    D3D12_RESOURCE_DESC image = texture.resource->GetDesc();
    image.Width = (UINT64)w;
    image.Height = (UINT)h;
    image.MipLevels = 1;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint = {};
    UINT rows = 0;
    UINT64 row_bytes = 0, total = 0;
    device_->GetCopyableFootprints(&image, 0, 1, 0, &footprint, &rows, &row_bytes, &total);
    D3D12_HEAP_PROPERTIES heap = {};
    heap.Type = output ? D3D12_HEAP_TYPE_READBACK : D3D12_HEAP_TYPE_UPLOAD;
    heap.CreationNodeMask = heap.VisibleNodeMask = 1;
    D3D12_RESOURCE_DESC buffer = {};
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width = total;
    buffer.Height = 1;
    buffer.DepthOrArraySize = buffer.MipLevels = 1;
    buffer.SampleDesc.Count = 1;
    buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource *staging = nullptr;
    ID3D12CommandAllocator *allocator = nullptr;
    ID3D12GraphicsCommandList *list = nullptr;
    void *mapped = nullptr;
    bool ok = false;
    do {
        if (!total || rows != (UINT)h || row_bytes != (UINT64)w * texture.pixel_bytes ||
            FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
                output ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_GENERIC_READ,
                nullptr, IID_PPV_ARGS(&staging)))) break;
        if (data) {
            D3D12_RANGE no_read = {0, 0};
            if (FAILED(staging->Map(0, &no_read, &mapped)) || !mapped) break;
            for (int row = 0; row < h; ++row) {
                unsigned char *dst = (unsigned char *)mapped + (size_t)row * footprint.Footprint.RowPitch;
                const unsigned char *src = (const unsigned char *)data + (size_t)row * w * texture.input_pixel_bytes;
                if (texture.depth) depth_upload_row(dst, src, (size_t)w);
                else texture_upload_row(dst, src, (size_t)w, texture.pixel_bytes, texture.input_pixel_bytes == 3);
            }
            staging->Unmap(0, nullptr);
            mapped = nullptr;
        }
        if (FAILED(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))) ||
            FAILED(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr,
                                               IID_PPV_ARGS(&list)))) break;
        const D3D12_RESOURCE_STATES shader_state =
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        D3D12_RESOURCE_BARRIER barrier = {};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = texture.resource;
        barrier.Transition.Subresource = level;
        barrier.Transition.StateBefore = shader_state;
        barrier.Transition.StateAfter = output ? D3D12_RESOURCE_STATE_COPY_SOURCE : D3D12_RESOURCE_STATE_COPY_DEST;
        list->ResourceBarrier(1, &barrier);
        D3D12_TEXTURE_COPY_LOCATION image_location = {};
        image_location.pResource = texture.resource;
        image_location.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        image_location.SubresourceIndex = level;
        D3D12_TEXTURE_COPY_LOCATION buffer_location = {};
        buffer_location.pResource = staging;
        buffer_location.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        buffer_location.PlacedFootprint = footprint;
        if (output) {
            D3D12_BOX box = {(UINT)x, (UINT)y, 0, (UINT)(x + w), (UINT)(y + h), 1};
            list->CopyTextureRegion(&buffer_location, 0, 0, 0, &image_location, texture.depth ? nullptr : &box);
        } else {
            list->CopyTextureRegion(&image_location, (UINT)x, (UINT)y, 0, &buffer_location, nullptr);
        }
        barrier.Transition.StateBefore = barrier.Transition.StateAfter;
        barrier.Transition.StateAfter = shader_state;
        list->ResourceBarrier(1, &barrier);
        if (FAILED(list->Close())) break;
        ID3D12CommandList *lists[] = {list};
        queue_->ExecuteCommandLists(1, lists);
        if (!wait_gpu(inject_transfer_signal_failure_)) {
            texture.resource->AddRef();
            failed_submission_objects_.push_back(texture.resource);
            failed_submission_objects_.push_back(staging);
            failed_submission_objects_.push_back(allocator);
            failed_submission_objects_.push_back(list);
            staging = nullptr;
            allocator = nullptr;
            list = nullptr;
            break;
        }
        if (output) {
            D3D12_RANGE read_range = {0, (SIZE_T)total};
            if (FAILED(staging->Map(0, &read_range, &mapped)) || !mapped) break;
            for (int row = 0; row < h; ++row) {
                unsigned char *dst = output + (size_t)row * w * texture.input_pixel_bytes;
                const unsigned char *src = (const unsigned char *)mapped + (size_t)row * footprint.Footprint.RowPitch;
                if (texture.depth) depth_readback_row(dst, src, (size_t)w);
                else texture_readback_row(dst, src, (size_t)w, texture.pixel_bytes, texture.input_pixel_bytes == 3);
            }
            D3D12_RANGE no_write = {0, 0};
            staging->Unmap(0, &no_write);
            mapped = nullptr;
        }
        ok = true;
    } while (0);
    if (mapped && staging) staging->Unmap(0, nullptr);
    if (list) list->Release();
    if (allocator) allocator->Release();
    if (staging) staging->Release();
    if (!ok) LOG_ERROR("rhi", "dx12: texture upload or readback failed");
    return ok;
}

void Dx12Device::texture_update_rect(rhi_texture_t *handle, int x, int y, int w, int h, const void *data) {
    texture_update_rect_checked(handle, x, y, w, h, data);
}

int Dx12Device::texture_retention_failure_probe() {
    if (!native_ready_ || frame_open_) return -1;
    const rhi_mem_t baseline = geometry_memory_;
    const unsigned char initial[] = {7, 11, 13, 17}, replacement[] = {19, 23, 29, 31};
    unsigned char actual[4] = {};
    const ErrorCheckpoint before = error_checkpoint();
    inject_texture_retention_failure_ = true;
    rhi_texture_t failed = texture_make(1, 1, RHI_FMT_RGBA8, RHI_FILTER_NEAREST, RHI_WRAP_CLAMP, initial);
    rhi_texture_t texture = texture_make(1, 1, RHI_FMT_RGBA8, RHI_FILTER_NEAREST, RHI_WRAP_CLAMP, initial);
    if (!texture.id || failed.id) {
        texture_destroy(&texture);
        texture_destroy(&failed);
        return 0;
    }
    inject_texture_retention_failure_ = true;
    const int rejected = texture_update_rect_checked(&texture, 0, 0, 1, 1, replacement);
    const ErrorCheckpoint errors = error_checkpoint();
    const bool unchanged = texture_readback(&texture, actual, sizeof actual) &&
                           !std::memcmp(actual, initial, sizeof actual);
    const bool retried = texture_update_rect_checked(&texture, 0, 0, 1, 1, replacement) &&
                         texture_readback(&texture, actual, sizeof actual) &&
                         !std::memcmp(actual, replacement, sizeof actual);
    texture_destroy(&texture);
    return !rejected && unchanged && retried && !texture.id &&
           errors.backend == before.backend + 2 && errors.unsupported == before.unsupported &&
           geometry_memory_.ntextures == baseline.ntextures && geometry_memory_.textures == baseline.textures;
}

int Dx12Device::texture_update_rect_checked(rhi_texture_t *handle, int x, int y, int w, int h, const void *data) {
    auto it = handle ? textures_.find(handle->id) : textures_.end();
    if (it == textures_.end() || !data || x < 0 || y < 0 || w <= 0 || h <= 0 ||
        x > it->second.width || y > it->second.height ||
        w > it->second.width - x || h > it->second.height - y) {
        LOG_ERROR("rhi", "dx12: invalid texture update");
        record_backend_error();
        return 0;
    }
    std::vector<unsigned char> reversed;
    if (!texture_upload_origin(it->second.framebuffer_origin, it->second.height, y,
                               w, h, it->second.input_pixel_bytes, data, reversed)) {
        LOG_ERROR("rhi", "dx12: cannot allocate texture origin conversion buffer");
        record_backend_error();
        return 0;
    }
    const ErrorCheckpoint before = error_checkpoint();
    bool ok = false;
    if (it->second.depth && (x != 0 || y != 0 || w != it->second.width || h != it->second.height)) {
        if (frame_open_) {
            ok = upload_depth_rect_in_frame(it->second, x, y, w, h, data);
        } else {
            std::vector<unsigned char> pixels;
            size_t bytes = 0;
            if (!texture_buffer_bytes(it->second.width, it->second.height, 4, bytes) ||
                !texture_resize_buffer(pixels, bytes)) {
                LOG_ERROR("rhi", "dx12: cannot allocate depth update buffer");
                record_backend_error();
                return 0;
            }
            ok = transfer_texture(it->second, 0, 0, it->second.width, it->second.height, nullptr, pixels.data());
            if (ok) {
                for (int row = 0; row < h; ++row)
                    memcpy(pixels.data() + ((size_t)(y + row) * it->second.width + x) * 4,
                           (const unsigned char *)data + (size_t)row * w * 4, (size_t)w * 4);
                ok = transfer_texture(it->second, 0, 0, it->second.width, it->second.height, pixels.data(), nullptr);
            }
        }
    } else if (frame_open_) {
        ok = upload_texture_in_frame(it->second, x, y, w, h, data);
    } else {
        ok = transfer_texture(it->second, x, y, w, h, data, nullptr);
        if (ok && it->second.mip_levels > 1) ok = generate_mips(it->second);
    }
    if (!ok) record_unreported_failure(before);
    return ok ? 1 : 0;
}

void Dx12Device::texture_update(rhi_texture_t *handle, const void *data) {
    auto it = handle ? textures_.find(handle->id) : textures_.end();
    if (it == textures_.end()) {
        LOG_ERROR("rhi", "dx12: invalid texture handle");
        record_backend_error();
        return;
    }
    texture_update_rect(handle, 0, 0, it->second.width, it->second.height, data);
}

void Dx12Device::texture_destroy(rhi_texture_t *handle) {
    if (!handle || !handle->id) return;
    auto it = textures_.find(handle->id);
    if (it == textures_.end()) {
        LOG_ERROR("rhi", "dx12: invalid texture handle");
        record_backend_error();
        return;
    }
    if (it->second.target) {
        LOG_ERROR("rhi", "dx12: target-owned texture must be released with its render target");
        record_backend_error();
        return;
    }
    if (frame_open_) {
        const bool inject_failure = std::exchange(inject_texture_frame_retention_failure_, 0) == 4;
        if (!texture_reserve_additional(retired_textures_[frame_index_], 1, inject_failure)) {
            LOG_ERROR("rhi", "dx12: cannot reserve in-frame texture destruction retention");
            record_backend_error();
            return;
        }
        retired_textures_[frame_index_].push_back(it->second);
        textures_.erase(it);
        *handle = {};
        return;
    }
    if (!wait_for_release()) {
        LOG_ERROR("rhi", "dx12: cannot destroy texture after a failed device wait");
        return;
    }
    free_texture(it->second);
    textures_.erase(it);
    *handle = {};
}

// rhi_read_pixels: copy the bound colour resource (backbuffer or RGBA8 target) into a readback
// buffer, execute the frame's list so far and wait for it, then reopen the list and restore
// the render targets, viewport and scissor. Resources are stored top-down (the viewport flips
// y), so rows are reversed into GL's bottom-up order.
int Dx12Device::read_pixels(int x, int y, int w, int h, unsigned char *output) {
    if (!native_ready_ || device_removed_ || !frame_open_ || !output ||
        x < 0 || y < 0 || w <= 0 || h <= 0 || frame_index_ >= 2) {
        LOG_ERROR("rhi", "dx12: pixel readback requires an available device, an open frame and a valid rectangle");
        record_backend_error();
        return 0;
    }
    ID3D12Resource *source = nullptr;
    if (active_target_) {
        const OffscreenTarget &target = offscreen_targets_.at(active_target_);
        auto color = target.handle.color.id ? textures_.find(target.handle.color.id) : textures_.end();
        if (color == textures_.end() || color->second.depth) {
            LOG_ERROR("rhi", "dx12: pixel readback needs an RGBA8 colour target bound");
            record_backend_error();
            return 0;
        }
        source = color->second.resource;
    } else source = targets_[frame_index_];
    if (!source) {
        LOG_ERROR("rhi", "dx12: pixel readback source is missing");
        record_backend_error();
        return 0;
    }
    const D3D12_RESOURCE_DESC image = source->GetDesc();
    if ((image.Format != DXGI_FORMAT_R8G8B8A8_UNORM && image.Format != DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) ||
        image.SampleDesc.Count != 1 || image.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D) {
        LOG_ERROR("rhi", "dx12: unsupported pixel readback source format");
        record_backend_error();
        return 0;
    }
    if ((uint64_t)x + (uint64_t)w > image.Width || (uint64_t)y + (uint64_t)h > image.Height) {
        LOG_ERROR("rhi", "dx12: pixel readback rectangle %d,%d %dx%d outside the %llux%u image",
                  x, y, w, h, (unsigned long long)image.Width, (unsigned)image.Height);
        record_backend_error();
        return 0;
    }
    D3D12_RESOURCE_DESC region = image;
    region.Width = (UINT64)w;
    region.Height = (UINT)h;
    region.MipLevels = 1;
    region.DepthOrArraySize = 1;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint = {};
    UINT rows = 0;
    UINT64 row_bytes = 0, total = 0;
    device_->GetCopyableFootprints(&region, 0, 1, 0, &footprint, &rows, &row_bytes, &total);
    if (!total || total > std::numeric_limits<size_t>::max() || rows != (UINT)h || row_bytes != (UINT64)w * 4) {
        LOG_ERROR("rhi", "dx12: invalid pixel readback footprint");
        record_backend_error();
        return 0;
    }
    D3D12_HEAP_PROPERTIES heap = {};
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    heap.CreationNodeMask = heap.VisibleNodeMask = 1;
    D3D12_RESOURCE_DESC buffer = {};
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width = total;
    buffer.Height = 1;
    buffer.DepthOrArraySize = buffer.MipLevels = 1;
    buffer.SampleDesc.Count = 1;
    buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource *readback = nullptr;
    HRESULT result = device_->CreateCommittedResource(
        &heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback));
    if (FAILED(result) || !readback) {
        if (readback) readback->Release();
        if (FAILED(device_removed_reason())) fail_hresult("pixel readback buffer creation failed", result);
        else {
            LOG_ERROR("rhi", "dx12: cannot create pixel readback buffer (HRESULT 0x%08lx)",
                      static_cast<unsigned long>(result));
            record_backend_error();
        }
        return 0;
    }
    // Nothing has been recorded yet: every failure above leaves the frame usable.
    D3D12_RESOURCE_BARRIER barrier = {};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = source;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    command_list_->ResourceBarrier(1, &barrier);
    D3D12_TEXTURE_COPY_LOCATION src = {}, dst = {};
    src.pResource = source;
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dst.pResource = readback;
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint = footprint;
    const UINT top = (UINT)image.Height - (UINT)y - (UINT)h;
    const D3D12_BOX box = {(UINT)x, top, 0, (UINT)x + (UINT)w, top + (UINT)h, 1};
    command_list_->CopyTextureRegion(&dst, 0, 0, 0, &src, &box);
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    command_list_->ResourceBarrier(1, &barrier);
    // From here a failure abandons the frame: frame_end sees !native_ready_ and suppresses
    // the submission, and the device recovery path takes over.
    result = command_list_->Close();
    if (FAILED(result)) {
        readback->Release();   // never submitted
        fail_hresult("pixel readback command list close failed", result);
        return 0;
    }
    ID3D12CommandList *lists[] = { command_list_ };
    queue_->ExecuteCommandLists(1, lists);
    if (!signal_gpu() || !wait_fence(fence_value_)) {
        retired_uploads_[frame_index_].push_back(readback);   // the GPU may still write it
        return 0;
    }
    void *mapped = nullptr;
    const D3D12_RANGE read_range = {0, (SIZE_T)total};
    result = readback->Map(0, &read_range, &mapped);
    if (FAILED(result) || !mapped) {
        readback->Release();
        fail_hresult("pixel readback map failed", FAILED(result) ? result : E_POINTER);
        return 0;
    }
    const auto *pixels = static_cast<const unsigned char *>(mapped) + footprint.Offset;
    for (int row = 0; row < h; ++row)
        std::memcpy(output + (size_t)row * w * 4,
                    pixels + (size_t)(h - 1 - row) * footprint.Footprint.RowPitch, (size_t)w * 4);
    const D3D12_RANGE no_write = {0, 0};
    readback->Unmap(0, &no_write);
    readback->Release();
    // The GPU has finished the list, so its allocator may be reused for the rest of the frame.
    result = command_list_->Reset(allocators_[frame_index_], pipeline_);
    if (FAILED(result)) {
        fail_hresult("pixel readback could not reopen the frame command list", result);
        return 0;
    }
#ifdef MARE_EXPERIMENTAL_NATIVE_UI
    bound_draw_heaps_[0] = bound_draw_heaps_[1] = nullptr;   // a reset list has no heaps bound
#endif
    restore_after_mips();   // render targets, viewport, scissor, root signature and pipeline
    return 1;
}

int Dx12Device::texture_readback(const rhi_texture_t *handle, unsigned char *output, size_t bytes) {
    return texture_mip_readback(handle, 0, output, bytes);
}

#ifdef MARE_EXPERIMENTAL_NATIVE_GAME_PASSES
int Dx12Device::backbuffer_capture_record() {
    if (!native_ready_ || !frame_open_ || active_target_ || probe_backbuffer_ ||
        frame_index_ >= 2 || !targets_[frame_index_] || !width_ || !height_ ||
        (size_t)width_ > std::numeric_limits<size_t>::max() / 4 / (size_t)height_) {
        LOG_ERROR("rhi", "dx12: backbuffer probe requires an open frame with the backbuffer bound");
        record_backend_error();
        return 0;
    }
    const D3D12_RESOURCE_DESC image = targets_[frame_index_]->GetDesc();
    if (image.Format != DXGI_FORMAT_R8G8B8A8_UNORM || image.Width != width_ ||
        image.Height != height_ || image.SampleDesc.Count != 1) {
        LOG_ERROR("rhi", "dx12: unsupported backbuffer format or dimensions for probe");
        record_backend_error();
        return 0;
    }
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint = {};
    UINT rows = 0;
    UINT64 row_bytes = 0, total = 0;
    device_->GetCopyableFootprints(&image, 0, 1, 0, &footprint, &rows, &row_bytes, &total);
    if (!total || total > std::numeric_limits<size_t>::max() || rows != height_ ||
        row_bytes != (UINT64)width_ * 4) {
        LOG_ERROR("rhi", "dx12: invalid backbuffer probe footprint");
        record_backend_error();
        return 0;
    }
    D3D12_HEAP_PROPERTIES heap = {};
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    heap.CreationNodeMask = heap.VisibleNodeMask = 1;
    D3D12_RESOURCE_DESC buffer = {};
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width = total;
    buffer.Height = 1;
    buffer.DepthOrArraySize = buffer.MipLevels = 1;
    buffer.SampleDesc.Count = 1;
    buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    const HRESULT result = device_->CreateCommittedResource(
        &heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST,
        nullptr, IID_PPV_ARGS(&probe_backbuffer_));
    if (FAILED(result) || !probe_backbuffer_) {
        if (probe_backbuffer_) { probe_backbuffer_->Release(); probe_backbuffer_ = nullptr; }
        LOG_ERROR("rhi", "dx12: cannot create backbuffer probe buffer (HRESULT 0x%08lx)",
                  static_cast<unsigned long>(result));
        record_backend_error();
        return 0;
    }
    probe_backbuffer_footprint_ = footprint;
    probe_backbuffer_size_ = total;
    probe_backbuffer_width_ = width_;
    probe_backbuffer_height_ = height_;
    probe_backbuffer_index_ = frame_index_;
    probe_backbuffer_submitted_ = false;
    D3D12_RESOURCE_BARRIER barrier = {};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = targets_[frame_index_];
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    command_list_->ResourceBarrier(1, &barrier);
    D3D12_TEXTURE_COPY_LOCATION src = {}, dst = {};
    src.pResource = targets_[frame_index_];
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dst.pResource = probe_backbuffer_;
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint = footprint;
    command_list_->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    command_list_->ResourceBarrier(1, &barrier);
    return 1;
}

int Dx12Device::backbuffer_capture_read(unsigned char *output, size_t bytes) {
    const size_t count = (size_t)probe_backbuffer_width_ * probe_backbuffer_height_ * 4;
    if (!native_ready_ || frame_open_ || !probe_backbuffer_ || !probe_backbuffer_submitted_ ||
        !output || bytes < count || !count || probe_backbuffer_index_ >= 2) {
        LOG_ERROR("rhi", "dx12: invalid or unsubmitted backbuffer probe read");
        record_backend_error();
        return 0;
    }
    if (!wait_fence(frame_fence_values_[probe_backbuffer_index_])) return 0;
    void *mapped = nullptr;
    const D3D12_RANGE read_range = {0, (SIZE_T)probe_backbuffer_size_};
    const HRESULT result = probe_backbuffer_->Map(0, &read_range, &mapped);
    if (FAILED(result) || !mapped) {
        LOG_ERROR("rhi", "dx12: cannot map backbuffer probe (HRESULT 0x%08lx)",
                  static_cast<unsigned long>(result));
        record_backend_error();
        return 0;
    }
    const auto *pixels = static_cast<const unsigned char *>(mapped) + probe_backbuffer_footprint_.Offset;
    for (unsigned y = 0; y < probe_backbuffer_height_; ++y)
        std::memcpy(output + (size_t)y * probe_backbuffer_width_ * 4,
                    pixels + (size_t)y * probe_backbuffer_footprint_.Footprint.RowPitch,
                    (size_t)probe_backbuffer_width_ * 4);
    const D3D12_RANGE no_write = {0, 0};
    probe_backbuffer_->Unmap(0, &no_write);
    probe_backbuffer_->Release();
    probe_backbuffer_ = nullptr;
    probe_backbuffer_submitted_ = false;
    return 1;
}

int Dx12Device::backbuffer_wait_failure_probe() {
    if (!native_ready_ || frame_open_ || !probe_backbuffer_ || !probe_backbuffer_submitted_) {
        LOG_ERROR("rhi", "dx12: wait failure probe requires a submitted backbuffer capture");
        return -1;
    }
    ID3D12Resource *const resource = probe_backbuffer_;
    std::vector<unsigned char> output((size_t)probe_backbuffer_width_ * probe_backbuffer_height_ * 4, 17);
    inject_device_removed_ = true;
    const int result = backbuffer_capture_read(output.data(), output.size());
    inject_device_removed_ = false;
    if (result || native_ready_ || probe_backbuffer_ != resource || !probe_backbuffer_submitted_ ||
        !std::all_of(output.begin(), output.end(), [](unsigned char p) { return p == 17; })) {
        LOG_ERROR("rhi", "dx12: failed backbuffer wait did not retain the capture and output");
        return 0;
    }
    return 1;
}
#endif

int Dx12Device::target_read_rgba8(const rhi_target_t *handle, unsigned char *output, size_t bytes) {
    auto it = handle ? offscreen_targets_.find(handle->fbo) : offscreen_targets_.end();
    if (frame_open_ || !native_ready_ || it == offscreen_targets_.end() || !output ||
        !it->second.handle.color.id || it->second.handle.color.fmt != RHI_FMT_RGBA8) {
        LOG_ERROR("rhi", "dx12: RGBA8 target readback requires an available device, closed frame and color target");
        record_backend_error();
        return 0;
    }
    const rhi_texture_t &color = it->second.handle.color;
    if (color.w <= 0 || color.h <= 0 ||
        (size_t)color.w > std::numeric_limits<size_t>::max() / 4 / (size_t)color.h) {
        LOG_ERROR("rhi", "dx12: invalid RGBA8 target dimensions");
        record_backend_error();
        return 0;
    }
    const size_t count = (size_t)color.w * (size_t)color.h * 4;
    if (bytes < count) {
        LOG_ERROR("rhi", "dx12: RGBA8 target readback buffer is too small");
        record_backend_error();
        return 0;
    }
    std::vector<unsigned char> pixels(count);
    const ErrorCheckpoint before = error_checkpoint();
    if (!texture_readback(&color, pixels.data(), pixels.size())) {
        record_unreported_failure(before);
        return 0;
    }
    std::memcpy(output, pixels.data(), count);
    return 1;
}

void Dx12Device::read_depth(const rhi_target_t *handle, float *output) {
    auto it = handle ? offscreen_targets_.find(handle->fbo) : offscreen_targets_.end();
    if (it == offscreen_targets_.end() || !it->second.handle.depth.id || !output) {
        LOG_ERROR("rhi", "dx12: invalid depth target readback");
        record_backend_error();
        return;
    }
    if (frame_open_) {
        LOG_ERROR("rhi", "dx12: depth target readback during an open frame is not yet supported");
        record_backend_error();
        return;
    }
    const rhi_texture_t &depth = it->second.handle.depth;
    const size_t count = (size_t)depth.w * depth.h;
    std::vector<uint32_t> values(count);
    const ErrorCheckpoint before = error_checkpoint();
    if (!texture_readback(&depth, reinterpret_cast<unsigned char *>(values.data()), count * sizeof(uint32_t))) {
        record_unreported_failure(before);
        return;
    }
    target_depth_to_float(output, values.data(), depth.w, depth.h);
}

int Dx12Device::texture_mip_readback(const rhi_texture_t *handle, unsigned level, unsigned char *output, size_t bytes) {
    auto it = handle ? textures_.find(handle->id) : textures_.end();
    if (it == textures_.end() || !output || level >= it->second.mip_levels) {
        LOG_ERROR("rhi", "dx12: invalid texture readback");
        return 0;
    }
    const int w = it->second.width >> level ? it->second.width >> level : 1;
    const int h = it->second.height >> level ? it->second.height >> level : 1;
    if (bytes < (size_t)w * h * it->second.input_pixel_bytes) {
        LOG_ERROR("rhi", "dx12: texture readback buffer too small");
        return 0;
    }
    return transfer_texture(it->second, 0, 0, w, h, nullptr, output, level) ? 1 : 0;
}

int Dx12Device::geometry_allocation_failure_probe() {
    if (!native_ready_ || frame_open_) return -1;
    return mare::engine::rhi::geometry_allocation_failure_probe(*this, inject_geometry_allocation_countdown_,
                                                                inject_geometry_retirement_failure_,
                                                                inject_geometry_registry_failure_);
}

int Dx12Device::dynamic_geometry_reuse_probe(bool free_in_frame) {
    if (!native_ready_ || frame_open_) return -1;
    const auto reused = reusable_geometry_.reuses();
    const int result = mare::engine::rhi::dynamic_geometry_reuse_probe(
        *this, geometry_buffer_allocations_, inject_geometry_allocation_countdown_,
        inject_geometry_retirement_failure_, free_in_frame,
        [this](const rhi_geometry_t &g) {
            const auto &geometry = geometries_.at(g.vao);
            return std::make_pair(geometry.vertices.mapped, geometry.instances.mapped);
        });
    return result == 1 && reusable_geometry_.reuses() >= reused + 320 &&
           reusable_geometry_.count() == 0 && reusable_geometry_.bytes() == 0 ? 1 : 0;
}

int Dx12Device::texture_device_removed_probe() {
    if (!native_ready_ || frame_open_) return -1;
    const unsigned char pixels[4] = {23, 42, 63, 84};
    const rhi_texture_t retained = texture_make(1, 1, RHI_FMT_RGBA8, RHI_FILTER_NEAREST, RHI_WRAP_CLAMP, pixels);
    if (!retained.id || check_errors("before texture removal injection")) return 0;
    const rhi_mem_t before = memory();
    inject_device_removed_ = inject_texture_creation_removed_ = true;
    const rhi_texture_t failed = texture_make(1, 1, RHI_FMT_RGBA8, RHI_FILTER_NEAREST, RHI_WRAP_CLAMP, pixels);
    inject_device_removed_ = inject_texture_creation_removed_ = false;
    const rhi_mem_t after = memory();
    if (failed.id || native_ready_ || !std::strstr(why_, "device removed reason") ||
        textures_.count(retained.id) != 1 || after.textures != before.textures ||
        after.ntextures != before.ntextures || after.targets != before.targets ||
        after.buffers != before.buffers || after.nbuffers != before.nbuffers ||
        check_errors("expected texture allocation device removal") != 1) {
        LOG_ERROR("rhi", "dx12: texture removal violated fail-stop or retention");
        return 0;
    }
    return 1;
}

int Dx12Device::target_creation_failure_probe(int mode, bool lost, bool in_frame) {
    if (!native_ready_ || frame_open_ || mode < 1 || mode > 3) return -1;
    rhi_target_t retained = target_make(4, 4, RHI_FMT_RGBA8, 1);
    if (!retained.fbo || check_errors("before target creation failure")) return 0;
    if (in_frame) {
        if (frame_begin(640, 360, 0, 0, 0) != RHI_FRAME_READY) return 0;
        target_begin(&retained, 0.1f, 0.2f, 0.3f);
    }
    const rhi_mem_t before = memory();
    const size_t targets = offscreen_targets_.size(), textures = textures_.size();
    const unsigned active = active_target_;
    inject_target_heap_stage_ = mode;
    inject_target_heap_result_ = lost ? DXGI_ERROR_DEVICE_REMOVED : E_OUTOFMEMORY;
    inject_device_removed_ = lost;
    const rhi_target_t rejected = mode == 3 ? target_depth_make(8, 8) :
        target_make(8, 8, RHI_FMT_RGBA8, 1);
    inject_target_heap_stage_ = 0;
    inject_target_heap_result_ = S_OK;
    inject_device_removed_ = false;
    const rhi_mem_t after = memory();
    bool passed = !rejected.fbo && !rejected.color.id && !rejected.depth.id &&
        offscreen_targets_.size() == targets && textures_.size() == textures &&
        offscreen_targets_.count(retained.fbo) == 1 && active_target_ == active &&
        before.textures == after.textures && before.ntextures == after.ntextures &&
        before.targets == after.targets && before.buffers == after.buffers &&
        before.nbuffers == after.nbuffers && check_errors("expected target creation failure") == 1;
    if (lost) {
        passed = passed && !native_ready_ && std::strstr(why_, "device removed reason");
        if (in_frame) {
            const unsigned long long presents = present_count_;
            const UINT64 fence = fence_value_;
            const rhi_frame_result_t end_result = frame_end();
            passed = passed && end_result == RHI_FRAME_ERROR && !frame_open_ &&
                present_count_ == presents && fence_value_ == fence &&
                check_errors("expected abandoned frame") == 1;
        }
    } else {
        passed = passed && native_ready_;
        rhi_target_t retry = mode == 3 ? target_depth_make(8, 8) :
            target_make(8, 8, RHI_FMT_RGBA8, 1);
        passed = passed && retry.fbo && active_target_ == active;
        if (!in_frame && frame_begin(640, 360, 0, 0, 0) != RHI_FRAME_READY) passed = false;
        if (passed) {
            target_begin(&retry, 1, 0, 1);
            target_begin(&retained, 0, 1, 0);
        }
        if (frame_open_ && frame_end() != RHI_FRAME_READY) passed = false;
        if (passed) {
            unsigned char rgba[4 * 4 * 4] = {};
            passed = target_read_rgba8(&retained, rgba, sizeof rgba) == 1;
            for (size_t i = 0; i < sizeof rgba; i += 4)
                if (rgba[i] || rgba[i + 1] != 255 || rgba[i + 2] || rgba[i + 3] != 255) passed = false;
            float depth[8 * 8] = {};
            read_depth(&retry, depth);
            for (float value : depth) if (value != 1.f) passed = false;
            if (retry.color.id) {
                unsigned char pixels[8 * 8 * 4] = {};
                passed = target_read_rgba8(&retry, pixels, sizeof pixels) == 1 && passed;
                for (size_t i = 0; i < sizeof pixels; i += 4)
                    if (pixels[i] != 255 || pixels[i + 1] || pixels[i + 2] != 255 ||
                        pixels[i + 3] != 255) passed = false;
            }
        }
        if (retry.fbo) target_free(&retry);
        target_free(&retained);
        if (check_errors("target creation retry and cleanup")) passed = false;
    }
    if (!passed)
        LOG_ERROR("rhi", "dx12: target creation failure probe failed (stage %d, lost %d, frame %d)",
                  mode, lost, in_frame);
    return passed ? 1 : 0;
}

rhi_geometry_t Dx12Device::geometry_make(const rhi_layout_t *layout, const void *verts, int nverts,
                                         const unsigned *indices, int nindices) {
    NativeGeometryLayout saved_layout;
    if (!native_ready_ || !copy_native_geometry_layout(layout, saved_layout) ||
        nverts <= 0 || nindices < 0 || (nindices > 0 && !indices) ||
        (size_t)nverts > std::numeric_limits<size_t>::max() / (size_t)layout->stride[0] ||
        (size_t)nindices > std::numeric_limits<size_t>::max() / sizeof(unsigned) ||
        (size_t)layout->stride[1] > std::numeric_limits<size_t>::max() / 256 ||
        next_geometry_ == 0) {
        LOG_ERROR("rhi", "dx12: invalid geometry description or device unavailable");
        record_backend_error();
        return {};
    }
    Geometry geometry;
    geometry.layout = std::move(saved_layout);
    geometry.vertex_stride = layout->stride[0];
    geometry.instance_stride = layout->stride[1];
    geometry.instance_capacity = layout->stride[1] ? 256 : 0;
    const size_t vertex_bytes = (size_t)nverts * layout->stride[0];
    const size_t index_bytes = (size_t)nindices * sizeof(unsigned);
    const size_t instance_bytes = (size_t)geometry.instance_capacity * layout->stride[1];
    if (!make_geometry_buffer(geometry.vertices, vertex_bytes, verts, true) ||
        (index_bytes && !make_geometry_buffer(geometry.indices, index_bytes, indices, true)) ||
        (instance_bytes && !make_geometry_buffer(geometry.instances, instance_bytes, nullptr))) {
        free_geometry_buffer(geometry.vertices);
        free_geometry_buffer(geometry.indices);
        free_geometry_buffer(geometry.instances);
        record_backend_error();
        return {};
    }
    const unsigned id = next_geometry_;
    try {
        if (inject_geometry_registry_failure_) {
            inject_geometry_registry_failure_ = false;
            throw std::bad_alloc();
        }
        geometries_.emplace(id, geometry);
    } catch (const std::bad_alloc &) {
        LOG_ERROR("rhi", "dx12: cannot register geometry; releasing unpublished buffers");
        free_geometry_buffer(geometry.vertices);
        free_geometry_buffer(geometry.indices);
        free_geometry_buffer(geometry.instances);
        record_backend_error();
        return {};
    }
    ++next_geometry_;
    geometry_memory_.active_vertex_bytes += geometry.vertices.bytes;
    geometry_memory_.active_index_bytes += geometry.indices.bytes;
    geometry_memory_.active_instance_bytes += geometry.instances.bytes;
    rhi_geometry_t result = {};
    result.vao = result.vbo = id;
    result.ebo = index_bytes ? id : 0;
    result.ibo = instance_bytes ? id : 0;
    result.nverts = nverts;
    result.nindices = nindices;
    result.vstride = layout->stride[0];
    result.inst_stride = layout->stride[1];
    result.inst_capacity = geometry.instance_capacity;
    return result;
}

void Dx12Device::geometry_free(rhi_geometry_t *g) {
    if (!g || !g->vao) return;
    auto it = geometries_.find(g->vao);
    if (it == geometries_.end()) {
        LOG_ERROR("rhi", "dx12: invalid geometry handle %u", g->vao);
        record_backend_error();
        return;
    }
    if (frame_open_) {
        size_t count = 0;
        for (GeometryBuffer *buffer : {&it->second.vertices, &it->second.indices, &it->second.instances})
            count += buffer->resource != nullptr;
        const bool inject = inject_geometry_retirement_failure_;
        inject_geometry_retirement_failure_ = false;
        if (!texture_reserve_additional(retired_geometry_[frame_index_], count, inject)) {
            LOG_ERROR("rhi", "dx12: cannot reserve geometry retirement; retaining geometry for retry");
            record_backend_error();
            return;
        }
        reusable_geometry_.erase(g->vao, [this](GeometryBuffer &buffer) { free_geometry_buffer(buffer); });
        geometry_memory_.active_vertex_bytes -= it->second.vertices.bytes;
        geometry_memory_.active_index_bytes -= it->second.indices.bytes;
        geometry_memory_.active_instance_bytes -= it->second.instances.bytes;
        for (GeometryBuffer *buffer : {&it->second.vertices, &it->second.indices, &it->second.instances})
            if (buffer->resource) retired_geometry_[frame_index_].push_back(*buffer);
        geometries_.erase(it);
        *g = {};
        return;
    }
    if (!wait_for_release()) return;
    reusable_geometry_.erase(g->vao, [this](GeometryBuffer &buffer) { free_geometry_buffer(buffer); });
    geometry_memory_.active_vertex_bytes -= it->second.vertices.bytes;
    geometry_memory_.active_index_bytes -= it->second.indices.bytes;
    geometry_memory_.active_instance_bytes -= it->second.instances.bytes;
    free_geometry_buffer(it->second.vertices);
    free_geometry_buffer(it->second.indices);
    free_geometry_buffer(it->second.instances);
    geometries_.erase(it);
    *g = {};
}

void Dx12Device::geometry_update(rhi_geometry_t *g, const void *verts, int nverts) {
    auto it = g ? geometries_.find(g->vao) : geometries_.end();
    if (!native_ready_ || it == geometries_.end() || !verts || nverts <= 0 ||
        (size_t)nverts > std::numeric_limits<size_t>::max() / (size_t)it->second.vertex_stride) {
        LOG_ERROR("rhi", "dx12: invalid geometry vertex update");
        record_backend_error();
        return;
    }
    if (!frame_open_ && !wait_gpu()) return;
    size_t bytes = (size_t)nverts * it->second.vertex_stride;
    GeometryBuffer &buffer = it->second.vertices;
    if (frame_open_ || bytes > buffer.bytes) {
        if (frame_open_) {
            const bool inject = inject_geometry_retirement_failure_;
            inject_geometry_retirement_failure_ = false;
            if (!texture_reserve_additional(retired_geometry_[frame_index_], 1, inject)) {
                LOG_ERROR("rhi", "dx12: cannot reserve vertex retirement; retaining geometry for retry");
                record_backend_error();
                return;
            }
        }
        GeometryBuffer replacement;
        if (!make_dynamic_geometry_buffer(replacement, g->vao, bytes, verts)) {
            record_backend_error();
            return;
        }
        geometry_memory_.active_vertex_bytes -= buffer.bytes;
        geometry_memory_.active_vertex_bytes += replacement.bytes;
        if (frame_open_) {
            buffer.recycle_owner = g->vao;
            retired_geometry_[frame_index_].push_back(buffer);
        }
        else free_geometry_buffer(buffer);
        buffer = replacement;
    } else memcpy(buffer.mapped, verts, bytes);
    g->nverts = nverts;
    geometry_stats_.upload_bytes += bytes;
}

void Dx12Device::geometry_instances(rhi_geometry_t *g, const void *data, int n) {
    (void)geometry_instances_checked(g, data, n);
}

int Dx12Device::geometry_instances_checked(rhi_geometry_t *g, const void *data, int n) {
    if (n == 0) return 1;
    auto it = g ? geometries_.find(g->vao) : geometries_.end();
    if (!native_ready_ || it == geometries_.end() || !data || n < 0 || it->second.instance_stride <= 0 ||
        (size_t)n > std::numeric_limits<size_t>::max() / (size_t)it->second.instance_stride) {
        LOG_ERROR("rhi", "dx12: invalid geometry instance update");
        record_backend_error();
        return 0;
    }
    if (!frame_open_ && !wait_gpu()) return 0;
    Geometry &geometry = it->second;
    size_t bytes = (size_t)n * geometry.instance_stride;
    if (frame_open_ || n > geometry.instance_capacity) {
        if (frame_open_) {
            const bool inject = inject_geometry_retirement_failure_;
            inject_geometry_retirement_failure_ = false;
            if (!texture_reserve_additional(retired_geometry_[frame_index_], 1, inject)) {
                LOG_ERROR("rhi", "dx12: cannot reserve instance retirement; retaining geometry for retry");
                record_backend_error();
                return 0;
            }
        }
        int capacity = n > geometry.instance_capacity ? n : geometry.instance_capacity;
        GeometryBuffer replacement;
        if (!make_dynamic_geometry_buffer(replacement, g->vao,
                                          (size_t)capacity * geometry.instance_stride, nullptr)) {
            record_backend_error();
            return 0;
        }
        memcpy(replacement.mapped, data, bytes);
        geometry_memory_.active_instance_bytes -= geometry.instances.bytes;
        geometry_memory_.active_instance_bytes += replacement.bytes;
        if (frame_open_) {
            geometry.instances.recycle_owner = g->vao;
            retired_geometry_[frame_index_].push_back(geometry.instances);
        }
        else free_geometry_buffer(geometry.instances);
        geometry.instances = replacement;
        capacity = (int)std::min<size_t>(replacement.bytes / (size_t)geometry.instance_stride, (size_t)INT_MAX);
        geometry.instance_capacity = capacity;
        g->inst_capacity = capacity;
    } else memcpy(geometry.instances.mapped, data, bytes);
    geometry.instance_count = n;
    geometry_stats_.upload_bytes += bytes;
    return 1;
}

#ifdef MARE_EXPERIMENTAL_NATIVE_UI
void Dx12Device::report_native_hresult(const char *operation, HRESULT result) {
    if (FAILED(device_removed_reason())) {
        fail_hresult(operation, result);
    } else {
        LOG_ERROR("rhi", "dx12: %s (HRESULT 0x%08lx)", operation, static_cast<unsigned long>(result));
        record_backend_error();
    }
}

void Dx12Device::free_native_pipeline(NativePipeline &pipeline) {
    for (const NativePipelineVariant &variant : pipeline.variants)
        if (variant.pipeline) variant.pipeline->Release();
    if (pipeline.root) pipeline.root->Release();
    pipeline = {};
}

rhi_pipeline_t Dx12Device::pipeline_make(const rhi_pipeline_desc_t *desc) {
    const NativeShaderPackage *package = find_native_shader_package(
        native_ui_packages, sizeof(native_ui_packages) / sizeof(native_ui_packages[0]), desc);
    bool cache_draws = false;
#ifdef MARE_EXPERIMENTAL_NATIVE_GAME_PASSES
    if (!package) {
        package = find_native_shader_package(
            native_game_packages, sizeof(native_game_packages) / sizeof(native_game_packages[0]), desc);
        cache_draws = package != nullptr;
    }
#endif
    if (!package) return UnsupportedDevice::pipeline_make(desc);
    NativePipeline pipeline;
    if (!native_ready_ || !next_native_pipeline_ || (frame_open_ && !native_pipeline_mode_) ||
        desc->blend != package->blend ||
        (desc->lines != 0) != package->lines ||
        (package->patch_vertices &&
         (!package->control_shader.dxil || !package->control_shader.dxil_bytes ||
          !package->evaluation_shader.dxil || !package->evaluation_shader.dxil_bytes)) ||
        (package->geometry_shader.source &&
         (!geometry_shader_supported() || !package->geometry_shader.dxil || !package->geometry_shader.dxil_bytes)) ||
        !copy_native_geometry_layout(desc->layout, pipeline.geometry_layout) ||
        !package->vertex_dxil || !package->vertex_dxil_bytes ||
        !package->fragment_dxil || !package->fragment_dxil_bytes ||
        !package->depth_shader.dxil || !package->depth_shader.dxil_bytes ||
        (package->sampler_count && !package->origin_mask &&
         (!package->fragment_flipped_dxil || !package->fragment_flipped_dxil_bytes ||
          !package->depth_shader.flipped_dxil || !package->depth_shader.flipped_dxil_bytes)) ||
        package->uniform_bytes > D3D12_REQ_CONSTANT_BUFFER_ELEMENT_COUNT * 16u ||
        !pipeline.uniforms.init(*package) ||
        !init_native_sampler_state(*package, pipeline.uniforms, pipeline.origin_mask_location) ||
        !init_native_framebuffer_height(*package, pipeline.uniforms, pipeline.framebuffer_height_location)) {
        LOG_ERROR("rhi", "dx12: invalid or unavailable experimental native pipeline");
        record_backend_error();
        return {};
    }
    PFN_D3D12_SERIALIZE_ROOT_SIGNATURE serialize =
        (PFN_D3D12_SERIALIZE_ROOT_SIGNATURE)GetProcAddress(d3d12_lib_, "D3D12SerializeRootSignature");
    if (!serialize) {
        LOG_ERROR("rhi", "dx12: native root signature serialization is unavailable");
        record_backend_error();
        return {};
    }
    std::vector<D3D12_DESCRIPTOR_RANGE> ranges(2 * package->sampler_count);
    D3D12_ROOT_PARAMETER parameters[3] = {};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    parameters[0].Descriptor.ShaderRegister = package->uniform_binding;
    parameters[0].ShaderVisibility = package->uniform_stages == NATIVE_STAGE_VERTEX ?
        D3D12_SHADER_VISIBILITY_VERTEX : package->uniform_stages == NATIVE_STAGE_FRAGMENT ?
        D3D12_SHADER_VISIBILITY_PIXEL : D3D12_SHADER_VISIBILITY_ALL;
    if (package->sampler_count) {
        for (size_t i = 0; i < package->sampler_count; ++i) {
            D3D12_DESCRIPTOR_RANGE &srv = ranges[i], &sampler = ranges[package->sampler_count + i];
            srv.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            srv.NumDescriptors = 1;
            srv.BaseShaderRegister = package->samplers[i].binding;
            srv.OffsetInDescriptorsFromTableStart = (UINT)i;
            sampler.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
            sampler.NumDescriptors = 1;
            sampler.BaseShaderRegister = package->samplers[i].binding;
            sampler.OffsetInDescriptorsFromTableStart = (UINT)i;
        }
        parameters[1].ParameterType = parameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        parameters[1].DescriptorTable = {(UINT)package->sampler_count, ranges.data()};
        parameters[2].DescriptorTable = {(UINT)package->sampler_count, ranges.data() + package->sampler_count};
        bool non_fragment_sampler = false;
        for (size_t i = 0; i < package->sampler_count; ++i)
            non_fragment_sampler = non_fragment_sampler ||
                (package->samplers[i].stages & (NATIVE_STAGE_VERTEX | NATIVE_STAGE_GEOMETRY |
                                               NATIVE_STAGE_CONTROL | NATIVE_STAGE_EVALUATION));
        parameters[1].ShaderVisibility = parameters[2].ShaderVisibility =
            non_fragment_sampler ? D3D12_SHADER_VISIBILITY_ALL : D3D12_SHADER_VISIBILITY_PIXEL;
    }
    D3D12_ROOT_SIGNATURE_DESC root = {};
    root.NumParameters = package->sampler_count ? 3 : 1;
    root.pParameters = parameters;
    root.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    ID3DBlob *signature = nullptr, *errors = nullptr;
    HRESULT result = serialize(&root, D3D_ROOT_SIGNATURE_VERSION_1, &signature, &errors);
    if (SUCCEEDED(result) && !signature) result = E_FAIL;
    if (SUCCEEDED(result))
        result = device_->CreateRootSignature(0, signature->GetBufferPointer(), signature->GetBufferSize(),
                                               IID_PPV_ARGS(&pipeline.root));
    if (FAILED(result) && errors && errors->GetBufferPointer())
        LOG_ERROR("rhi", "dx12: native root signature: %s", (const char *)errors->GetBufferPointer());
    if (errors) errors->Release();
    if (signature) signature->Release();
    if (FAILED(result) || !pipeline.root) {
        free_native_pipeline(pipeline);
        report_native_hresult("experimental native root signature creation failed", FAILED(result) ? result : E_FAIL);
        return {};
    }
    pipeline.package = package;
    pipeline.cache_draws = cache_draws;
    pipeline.depth_test = desc->depth_test != 0;
    pipeline.depth_write = desc->depth_write != 0;
    pipeline.blend = desc->blend;
    const unsigned id = next_native_pipeline_++;
    native_pipelines_.emplace(id, std::move(pipeline));
    native_pipeline_mode_ = true;
    rhi_pipeline_t handle = {};
    handle.id = id;
    handle.blend = desc->blend;
    handle.depth_test = desc->depth_test;
    handle.depth_write = desc->depth_write;
    handle.lines = desc->lines;
    handle.patches = desc->patch_verts;
    for (int i = 0; desc->uniforms && desc->uniforms[i] && i < 24; ++i) {
        handle.names[i] = desc->uniforms[i];
        handle.locs[i] = native_pipelines_.at(id).uniforms.location(desc->uniforms[i]);
        ++handle.nuniforms;
    }
    return handle;
}

void Dx12Device::pipeline_destroy(rhi_pipeline_t *handle) {
    if (!handle || !handle->id) return;
    auto it = native_pipelines_.find(handle->id);
    if (it == native_pipelines_.end()) {
        LOG_ERROR("rhi", "dx12: invalid UI pipeline handle");
        record_backend_error();
        return;
    }
    if (frame_open_) {
        retired_native_pipelines_[frame_index_].push_back(std::move(it->second));
    } else {
        if (!wait_for_release()) return;
        free_native_pipeline(it->second);
    }
    if (bound_native_pipeline_ == handle->id) bound_native_pipeline_ = 0;
    native_pipelines_.erase(it);
    *handle = {};
}

void Dx12Device::pipeline_bind(const rhi_pipeline_t *handle) {
    auto it = handle ? native_pipelines_.find(handle->id) : native_pipelines_.end();
    if (!native_ready_ || it == native_pipelines_.end() ||
        (handle->lines != 0) != it->second.package->lines ||
        handle->patches != it->second.package->patch_vertices ||
        (handle->blend != RHI_BLEND_NONE && handle->blend != RHI_BLEND_ALPHA && handle->blend != RHI_BLEND_MAX)) {
        bound_native_pipeline_ = 0;
        LOG_ERROR("rhi", "dx12: invalid or unsupported native pipeline bind");
        record_backend_error();
        return;
    }
    it->second.depth_test = handle->depth_test != 0;
    it->second.depth_write = handle->depth_write != 0;
    it->second.blend = handle->blend;
    bound_native_pipeline_ = handle->id;
}

int Dx12Device::uniform(const rhi_pipeline_t *handle, const char *name) {
    auto it = handle ? native_pipelines_.find(handle->id) : native_pipelines_.end();
    if (!name || it == native_pipelines_.end()) {
        LOG_ERROR("rhi", "dx12: invalid UI uniform lookup");
        record_backend_error();
        return -1;
    }
    return it->second.uniforms.location(name);
}

void Dx12Device::set_float_uniform(int location, NativeUniformKind kind, const float *values, int count) {
    if (location == -1) return;
    auto it = native_pipelines_.find(bound_native_pipeline_);
    if (it == native_pipelines_.end() || !it->second.uniforms.set_values(location, kind, values, count)) {
        const NativeShaderUniform *expected = it == native_pipelines_.end() ? nullptr :
            it->second.uniforms.uniform_info(location);
        LOG_ERROR("rhi", "dx12: invalid native float uniform update: pipeline %u, location %d, kind %d, count %d; bound uniform %s, kind %d, count %u",
                  bound_native_pipeline_, location, (int)kind, count, expected ? expected->name : "<none>",
                  expected ? (int)expected->kind : -1, expected ? expected->count : 0);
        record_backend_error();
    }
}

void Dx12Device::set_f1(int loc, float x) { set_float_uniform(loc, NativeUniformKind::f1, &x, 1); }
void Dx12Device::set_f2(int loc, float x, float y) {
    const float values[] = {x, y}; set_float_uniform(loc, NativeUniformKind::f2, values, 1);
}
void Dx12Device::set_f3(int loc, float x, float y, float z) {
    const float values[] = {x, y, z}; set_float_uniform(loc, NativeUniformKind::f3, values, 1);
}
void Dx12Device::set_f4(int loc, float x, float y, float z, float w) {
    const float values[] = {x, y, z, w}; set_float_uniform(loc, NativeUniformKind::f4, values, 1);
}
void Dx12Device::set_mat4(int loc, const float *values) { set_float_uniform(loc, NativeUniformKind::mat4, values, 1); }
void Dx12Device::set_f3v(int loc, const float *values, int count) { set_float_uniform(loc, NativeUniformKind::f3, values, count); }
void Dx12Device::set_f4v(int loc, const float *values, int count) { set_float_uniform(loc, NativeUniformKind::f4, values, count); }
void Dx12Device::set_f1v(int loc, const float *values, int count) { set_float_uniform(loc, NativeUniformKind::f1, values, count); }

void Dx12Device::set_i1(int location, int slot) {
    if (location == -1) return;
    auto it = native_pipelines_.find(bound_native_pipeline_);
    if (it == native_pipelines_.end() ||
        !it->second.uniforms.set_integer(location, slot, sizeof(bound_native_textures_) / sizeof(bound_native_textures_[0]))) {
        LOG_ERROR("rhi", "dx12: invalid native integer or sampler uniform update");
        record_backend_error();
    }
}

void Dx12Device::texture_bind(int slot, const rhi_texture_t *handle) {
    const bool valid_slot = slot >= 0 && slot < (int)(sizeof(bound_native_textures_) / sizeof(bound_native_textures_[0]));
    if (!native_ready_ || !valid_slot ||
        !handle || textures_.find(handle->id) == textures_.end()) {
        if (valid_slot) bound_native_textures_[slot] = 0;
        LOG_ERROR("rhi", "dx12: invalid native texture bind");
        record_backend_error();
        return;
    }
    bound_native_textures_[slot] = handle->id;
}

#ifdef MARE_EXPERIMENTAL_NATIVE_GAME_PASSES
int Dx12Device::occlusion_supported() {
    if (!native_ready_) return 0;
    if (occlusion_attempted_) return occlusion_heap_ && occlusion_readback_;
    occlusion_attempted_ = true;
    if (!native_occlusion_env_enabled()) {
        LOG_INFO("rhi", "dx12: native occlusion queries disabled (MARE_NATIVE_OCCLUSION=0)");
        return 0;
    }
    D3D12_QUERY_HEAP_DESC query = {};
    query.Type = D3D12_QUERY_HEAP_TYPE_OCCLUSION;
    query.Count = NativeOcclusionQueries::queries_per_frame * NativeOcclusionQueries::frame_slots;
    HRESULT result = device_->CreateQueryHeap(&query, IID_PPV_ARGS(&occlusion_heap_));
    if (SUCCEEDED(result) && occlusion_heap_) {
        D3D12_HEAP_PROPERTIES heap = {};
        heap.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC buffer = {};
        buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        buffer.Width = query.Count * sizeof(uint64_t);
        buffer.Height = 1;
        buffer.DepthOrArraySize = 1;
        buffer.MipLevels = 1;
        buffer.SampleDesc.Count = 1;
        buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        result = device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&occlusion_readback_));
    }
    if (FAILED(result) || !occlusion_heap_ || !occlusion_readback_) {
        if (occlusion_readback_) { occlusion_readback_->Release(); occlusion_readback_ = nullptr; }
        if (occlusion_heap_) { occlusion_heap_->Release(); occlusion_heap_ = nullptr; }
        note_device_removed("occlusion query heap creation", FAILED(result) ? result : E_FAIL);
        LOG_WARN("rhi", "dx12: occlusion query heap unavailable (HRESULT 0x%08lx); buildings stay unculled",
                 static_cast<unsigned long>(FAILED(result) ? result : E_FAIL));
        return 0;
    }
    LOG_INFO("rhi", "dx12: native occlusion queries available (%u per frame)", NativeOcclusionQueries::queries_per_frame);
    return 1;
}
#endif

ID3D12PipelineState *Dx12Device::native_pipeline_variant(NativePipeline &pipeline, DXGI_FORMAT color,
                                                         DXGI_FORMAT depth, bool framebuffer_origin) {
    for (const NativePipelineVariant &variant : pipeline.variants)
        if (variant.color == color && variant.depth == depth && variant.framebuffer_origin == framebuffer_origin &&
            variant.depth_test == pipeline.depth_test && variant.depth_write == pipeline.depth_write &&
            variant.blend == pipeline.blend && variant.color_write == color_write_)
            return variant.pipeline;
    if (color != DXGI_FORMAT_UNKNOWN && pipeline.blend != RHI_BLEND_NONE) {
        D3D12_FEATURE_DATA_FORMAT_SUPPORT support = {};
        support.Format = color;
        const HRESULT result = device_->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof support);
        if (FAILED(result)) {
            report_native_hresult("native blend format query failed", result);
            return nullptr;
        }
        if (!(support.Support1 & D3D12_FORMAT_SUPPORT1_BLENDABLE)) {
            LOG_ERROR("rhi", "dx12: color format does not support native blending");
            record_backend_error();
            return nullptr;
        }
    }
    const DXGI_FORMAT formats[] = {DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32G32_FLOAT,
                                   DXGI_FORMAT_R32G32B32_FLOAT, DXGI_FORMAT_R32G32B32A32_FLOAT};
    std::vector<D3D12_INPUT_ELEMENT_DESC> input;
    for (size_t i = 0; i < pipeline.geometry_layout.attributes.size(); ++i) {
        const NativeAttribute &attribute = pipeline.geometry_layout.attributes[i];
        D3D12_INPUT_ELEMENT_DESC element = {};
        element.SemanticName = "TEXCOORD";
        element.SemanticIndex = (UINT)i;
        element.Format = formats[attribute.components];
        element.InputSlot = (UINT)attribute.buffer;
        element.AlignedByteOffset = (UINT)attribute.offset;
        element.InputSlotClass = attribute.divisor ? D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA :
                                                    D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
        element.InstanceDataStepRate = (UINT)attribute.divisor;
        input.push_back(element);
    }
    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = {};
    desc.pRootSignature = pipeline.root;
    desc.VS = {pipeline.package->vertex_dxil, pipeline.package->vertex_dxil_bytes};
    if (pipeline.package->geometry_shader.source)
        desc.GS = {pipeline.package->geometry_shader.dxil, pipeline.package->geometry_shader.dxil_bytes};
    if (pipeline.package->patch_vertices) {
        desc.HS = {pipeline.package->control_shader.dxil, pipeline.package->control_shader.dxil_bytes};
        desc.DS = {pipeline.package->evaluation_shader.dxil, pipeline.package->evaluation_shader.dxil_bytes};
    }
    if (color == DXGI_FORMAT_UNKNOWN) {
        desc.PS = framebuffer_origin ?
            D3D12_SHADER_BYTECODE{pipeline.package->depth_shader.flipped_dxil, pipeline.package->depth_shader.flipped_dxil_bytes} :
            D3D12_SHADER_BYTECODE{pipeline.package->depth_shader.dxil, pipeline.package->depth_shader.dxil_bytes};
    } else {
        desc.PS = framebuffer_origin ?
            D3D12_SHADER_BYTECODE{pipeline.package->fragment_flipped_dxil, pipeline.package->fragment_flipped_dxil_bytes} :
            D3D12_SHADER_BYTECODE{pipeline.package->fragment_dxil, pipeline.package->fragment_dxil_bytes};
    }
    D3D12_RENDER_TARGET_BLEND_DESC &blend = desc.BlendState.RenderTarget[0];
    blend.BlendEnable = pipeline.blend != RHI_BLEND_NONE;
    if (pipeline.blend == RHI_BLEND_MAX) {
        blend.SrcBlend = blend.SrcBlendAlpha = D3D12_BLEND_ONE;
        blend.DestBlend = blend.DestBlendAlpha = D3D12_BLEND_ONE;
        blend.BlendOp = blend.BlendOpAlpha = D3D12_BLEND_OP_MAX;
    } else {
        blend.SrcBlend = blend.SrcBlendAlpha = D3D12_BLEND_SRC_ALPHA;
        blend.DestBlend = blend.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
        blend.BlendOp = blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    }
    blend.LogicOp = D3D12_LOGIC_OP_NOOP;
    blend.RenderTargetWriteMask = color_write_ ? D3D12_COLOR_WRITE_ENABLE_ALL : 0;
    desc.SampleMask = UINT_MAX;
    desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    desc.RasterizerState.FrontCounterClockwise = TRUE;
    desc.RasterizerState.DepthClipEnable = TRUE;
    desc.DepthStencilState.DepthEnable = pipeline.depth_test;
    desc.DepthStencilState.DepthWriteMask = pipeline.depth_test && pipeline.depth_write ?
        D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
    desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
    desc.InputLayout = {input.data(), (UINT)input.size()};
    desc.PrimitiveTopologyType = pipeline.package->patch_vertices ? D3D12_PRIMITIVE_TOPOLOGY_TYPE_PATCH :
                                pipeline.package->lines ? D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE :
                                                           D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    desc.NumRenderTargets = color == DXGI_FORMAT_UNKNOWN ? 0 : 1;
    desc.RTVFormats[0] = color;
    desc.DSVFormat = depth;
    desc.SampleDesc.Count = 1;
    ID3D12PipelineState *created = nullptr;
    const HRESULT result = device_->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&created));
    if (FAILED(result) || !created) {
        if (created) created->Release();
        report_native_hresult("experimental native graphics pipeline creation failed", FAILED(result) ? result : E_FAIL);
        return nullptr;
    }
    pipeline.variants.push_back({color, depth, framebuffer_origin, pipeline.depth_test,
                                 pipeline.depth_write, pipeline.blend, color_write_, created});
    return created;
}

#ifdef MARE_EXPERIMENTAL_NATIVE_UI
bool Dx12Device::draw_ring_ready(unsigned index) {
    if (draw_ring_state_ < 0) {
        const char *setting = std::getenv("MARE_DX12_DRAW_RING");
        draw_ring_state_ = setting && !std::strcmp(setting, "0") ? 0 : 1;
        if (draw_ring_state_ == 1) {
            bool ok = true;
            D3D12_DESCRIPTOR_HEAP_DESC heap = {};
            heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
            for (unsigned i = 0; i < 2 && ok; ++i) {
                ok = make_geometry_buffer(draw_ring_uniforms_[i], draw_ring_uniform_bytes_, nullptr) &&
                     draw_ring_uniforms_[i].mapped;
                heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
                heap.NumDescriptors = draw_ring_srv_capacity_;
                ok = ok && SUCCEEDED(device_->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&draw_ring_srv_[i])));
            }
            heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;
            heap.NumDescriptors = draw_ring_sampler_capacity_;
            ok = ok && SUCCEEDED(device_->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&draw_ring_samplers_)));
            if (!ok) {
                LOG_WARN("rhi", "dx12: per-frame draw rings unavailable; native draws use per-draw resources");
                free_draw_rings();
                draw_ring_state_ = 2;
            } else {
                LOG_INFO("rhi", "dx12: per-frame draw rings (%zu MiB uniforms, %u SRV, %u sampler descriptors per frame)",
                         draw_ring_uniform_bytes_ >> 20, draw_ring_srv_capacity_, draw_ring_sampler_capacity_);
            }
        }
    }
    return draw_ring_state_ == 1 && index < 2;
}
#endif

void Dx12Device::draw(rhi_geometry_t *handle, int ninstances) {
#ifdef MARE_EXPERIMENTAL_NATIVE_GAME_PASSES
    if (probe_backbuffer_ && frame_open_) {
        LOG_ERROR("rhi", "dx12: cannot draw after recording a backbuffer probe");
        record_backend_error();
        return;
    }
#endif
    auto pipeline_it = native_pipelines_.find(bound_native_pipeline_);
    auto geometry_it = handle ? geometries_.find(handle->vao) : geometries_.end();
    const bool uses_instances = geometry_it != geometries_.end() &&
        native_geometry_uses_instances(geometry_it->second.layout);
    const int requested_instances = ninstances ? ninstances : 1;
    if (!native_ready_ || !frame_open_ || pipeline_it == native_pipelines_.end() ||
        geometry_it == geometries_.end() || ninstances < 0 || handle->nverts <= 0 ||
        handle->nindices < 0 ||
        (size_t)handle->nverts > geometry_it->second.vertices.bytes / (size_t)geometry_it->second.vertex_stride ||
        (size_t)handle->nindices > geometry_it->second.indices.bytes / sizeof(unsigned) ||
        geometry_it->second.vertices.bytes > UINT_MAX || geometry_it->second.indices.bytes > UINT_MAX ||
        (uses_instances && (!geometry_it->second.instances.resource ||
                            geometry_it->second.instances.bytes > UINT_MAX ||
                            geometry_it->second.instance_count < requested_instances)) ||
        !same_native_geometry_layout(pipeline_it->second.geometry_layout, geometry_it->second.layout)) {
        LOG_ERROR("rhi", "dx12: invalid experimental native draw or geometry layout");
        record_backend_error();
        return;
    }
    NativePipeline &pipeline = pipeline_it->second;
    if (!pipeline.uniforms.valid_required_vec2()) {
        LOG_ERROR("rhi", "dx12: native draw has an invalid required uniform");
        record_backend_error();
        return;
    }
    DXGI_FORMAT color = DXGI_FORMAT_R8G8B8A8_UNORM, depth = DXGI_FORMAT_UNKNOWN;
    const OffscreenTarget *target = nullptr;
    if (active_target_) {
        target = &offscreen_targets_.at(active_target_);
        if (!target->handle.color.id && !target->handle.depth.id) {
            LOG_ERROR("rhi", "dx12: native draw requires an attachment");
            record_backend_error();
            return;
        }
        color = target->handle.color.id ? textures_.at(target->handle.color.id).format : DXGI_FORMAT_UNKNOWN;
        if (target->handle.depth.id) depth = DXGI_FORMAT_D32_FLOAT;
    }
    if (pipeline.depth_test && depth == DXGI_FORMAT_UNKNOWN) {
        LOG_ERROR("rhi", "dx12: native depth-tested draw requires a depth attachment");
        record_backend_error();
        return;
    }
    std::vector<const Texture *> sampled;
    unsigned origin_mask = 0;
    for (size_t i = 0; i < pipeline.package->sampler_count; ++i) {
        const int slot = pipeline.uniforms.sampler_slot(i);
        const unsigned id = bound_native_textures_[slot];
        auto it = textures_.find(id);
        const char *reason = nullptr;
        if (it == textures_.end()) reason = "unbound or retired texture";
        else if (it->second.shadow != pipeline.package->samplers[i].shadow) reason = "sampler type mismatch";
        else if ((pipeline.package->samplers[i].stages & NATIVE_STAGE_VERTEX) && it->second.framebuffer_origin &&
                 !(pipeline.package->vertex_origin_mask & (1u << i))) reason = "unsupported vertex texture origin";
        else if ((pipeline.package->samplers[i].stages & NATIVE_STAGE_GEOMETRY) && it->second.framebuffer_origin)
            reason = "unsupported geometry texture origin";
        else if ((pipeline.package->samplers[i].stages & NATIVE_STAGE_CONTROL) && it->second.framebuffer_origin)
            reason = "unsupported control texture origin";
        else if ((pipeline.package->samplers[i].stages & NATIVE_STAGE_EVALUATION) && it->second.framebuffer_origin &&
                 !(pipeline.package->evaluation_origin_mask & (1u << i)))
            reason = "unsupported evaluation texture origin";
        else if (target && (target->handle.color.id == id || target->handle.depth.id == id))
            reason = "active attachment feedback";
        if (reason) {
            LOG_ERROR("rhi", "dx12: sampler '%s' slot %d texture %u: %s",
                      pipeline.package->samplers[i].name, slot, id, reason);
            record_backend_error();
            return;
        }
        sampled.push_back(&it->second);
        if (it->second.framebuffer_origin) origin_mask |= 1u << i;
    }
    if (pipeline.origin_mask_location >= 0 &&
        !pipeline.uniforms.set_integer(pipeline.origin_mask_location, (int)origin_mask, 0)) {
        LOG_ERROR("rhi", "dx12: invalid native sampler-origin uniform");
        record_backend_error();
        return;
    }
    if (pipeline.framebuffer_height_location >= 0) {
        const float target_height = (float)(target ? target->handle.h : height_);
        if (!pipeline.uniforms.set_values(pipeline.framebuffer_height_location, NativeUniformKind::f1,
                                          &target_height, 1)) {
            LOG_ERROR("rhi", "dx12: invalid native fragment-coordinate uniform");
            record_backend_error();
            return;
        }
    }
    const D3D12_RECT clip = current_scissor(target ? (unsigned)target->handle.w : width_,
                                              target ? (unsigned)target->handle.h : height_);
    if (clip.left >= clip.right || clip.top >= clip.bottom) return;
    const bool framebuffer_origin = pipeline.origin_mask_location < 0 && origin_mask != 0;
    ID3D12PipelineState *native = native_pipeline_variant(pipeline, color, depth, framebuffer_origin);
    if (!native) return;
    const size_t uniform_bytes = (pipeline.package->uniform_bytes + size_t(255)) & ~size_t(255);
    const unsigned sampler_count = (unsigned)pipeline.package->sampler_count;
    auto sampler_desc = [&](const Texture *texture) {
        D3D12_SAMPLER_DESC sampler = {};
        sampler.Filter = texture->shadow ? D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT :
                         texture->filter == RHI_FILTER_MIPMAP && anisotropy_ > 1.f ? D3D12_FILTER_ANISOTROPIC :
                         texture->filter == RHI_FILTER_NEAREST ? D3D12_FILTER_MIN_MAG_MIP_POINT :
                         texture->filter == RHI_FILTER_MIPMAP ? D3D12_FILTER_MIN_MAG_MIP_LINEAR :
                                                               D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
        sampler.AddressU = sampler.AddressV = sampler.AddressW = texture->wrap == RHI_WRAP_REPEAT ?
            D3D12_TEXTURE_ADDRESS_MODE_WRAP : D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.MaxAnisotropy = texture->filter == RHI_FILTER_MIPMAP && !texture->shadow ?
                                (UINT)anisotropy_ : 1;
        sampler.ComparisonFunc = texture->shadow ? D3D12_COMPARISON_FUNC_LESS_EQUAL :
                                                   D3D12_COMPARISON_FUNC_NEVER;
        sampler.MaxLOD = (float)(texture->mip_levels - 1);
        return sampler;
    };
    auto srv_desc = [](const Texture *texture) {
        D3D12_SHADER_RESOURCE_VIEW_DESC srv = {};
        srv.Format = texture->depth ? DXGI_FORMAT_R32_FLOAT : texture->format;
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Texture2D.MipLevels = texture->mip_levels;
        return srv;
    };
    D3D12_GPU_VIRTUAL_ADDRESS uniform_address = 0;
    D3D12_GPU_DESCRIPTOR_HANDLE srv_table = {}, sampler_table = {};
    bool ringed = false;
    if (pipeline.cache_draws && draw_ring_ready(frame_index_) &&
        draw_ring_uniform_used_[frame_index_] + uniform_bytes <= draw_ring_uniform_bytes_ &&
        draw_ring_srv_used_[frame_index_] + sampler_count <= draw_ring_srv_capacity_) {
        // the sampler table: shared by every draw with the same sampler states, written once
        bool samplers_ok = true;
        if (sampler_count) {
            std::string key;
            key.reserve(sampled.size() * sizeof(D3D12_SAMPLER_DESC));
            for (const Texture *texture : sampled) {
                const D3D12_SAMPLER_DESC d = sampler_desc(texture);
                key.append(reinterpret_cast<const char *>(&d), sizeof d);
            }
            const UINT sampler_step = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
            auto found = draw_ring_sampler_tables_.find(key);
            if (found == draw_ring_sampler_tables_.end()) {
                if (draw_ring_sampler_used_ + sampler_count > draw_ring_sampler_capacity_) {
                    samplers_ok = false;
                } else {
                    D3D12_CPU_DESCRIPTOR_HANDLE cpu = draw_ring_samplers_->GetCPUDescriptorHandleForHeapStart();
                    cpu.ptr += (SIZE_T)draw_ring_sampler_used_ * sampler_step;
                    for (const Texture *texture : sampled) {
                        const D3D12_SAMPLER_DESC d = sampler_desc(texture);
                        device_->CreateSampler(&d, cpu);
                        cpu.ptr += sampler_step;
                    }
                    found = draw_ring_sampler_tables_.emplace(std::move(key), draw_ring_sampler_used_).first;
                    draw_ring_sampler_used_ += sampler_count;
                }
            }
            if (samplers_ok) {
                sampler_table = draw_ring_samplers_->GetGPUDescriptorHandleForHeapStart();
                sampler_table.ptr += (UINT64)found->second * sampler_step;
            }
        }
        if (samplers_ok) {
            GeometryBuffer &ring = draw_ring_uniforms_[frame_index_];
            const size_t offset = draw_ring_uniform_used_[frame_index_];
            unsigned char *dst = static_cast<unsigned char *>(ring.mapped) + offset;
            std::memcpy(dst, pipeline.uniforms.data(), pipeline.package->uniform_bytes);
            if (uniform_bytes > pipeline.package->uniform_bytes)
                std::memset(dst + pipeline.package->uniform_bytes, 0, uniform_bytes - pipeline.package->uniform_bytes);
            uniform_address = ring.resource->GetGPUVirtualAddress() + offset;
            draw_ring_uniform_used_[frame_index_] += uniform_bytes;
            if (sampler_count) {
                const UINT srv_step = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
                ID3D12DescriptorHeap *heap = draw_ring_srv_[frame_index_];
                D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap->GetCPUDescriptorHandleForHeapStart();
                cpu.ptr += (SIZE_T)draw_ring_srv_used_[frame_index_] * srv_step;
                srv_table = heap->GetGPUDescriptorHandleForHeapStart();
                srv_table.ptr += (UINT64)draw_ring_srv_used_[frame_index_] * srv_step;
                for (const Texture *texture : sampled) {
                    const D3D12_SHADER_RESOURCE_VIEW_DESC d = srv_desc(texture);
                    device_->CreateShaderResourceView(texture->resource, &d, cpu);
                    cpu.ptr += srv_step;
                }
                draw_ring_srv_used_[frame_index_] += sampler_count;
                bind_draw_heaps(heap, draw_ring_samplers_);
            }
            ringed = true;
        }
    }
    if (!ringed) {
    NativeDrawResources draw_resources;
    const uint64_t cache_key = native_draw_key(uniform_bytes, sampler_count);
    auto cached = pipeline.cache_draws ? cached_native_draws_.find(cache_key) : cached_native_draws_.end();
    if (cached != cached_native_draws_.end() && !cached->second.empty()) {
        draw_resources = cached->second.back();
        cached->second.pop_back();
        --cached_native_draw_count_;
        cached_native_draw_bytes_ -= draw_resources.uniforms.bytes;
    } else {
        draw_resources.sampler_count = sampler_count;
        draw_resources.cacheable = pipeline.cache_draws;
        if (!make_geometry_buffer(draw_resources.uniforms, uniform_bytes, nullptr)) {
            record_backend_error();
            return;
        }
    }
    std::memset(draw_resources.uniforms.mapped, 0, uniform_bytes);
    std::memcpy(draw_resources.uniforms.mapped, pipeline.uniforms.data(), pipeline.package->uniform_bytes);
    if (sampler_count && !draw_resources.srv) {
        D3D12_DESCRIPTOR_HEAP_DESC heap = {};
        heap.NumDescriptors = (UINT)sampled.size();
        heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        HRESULT result = device_->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&draw_resources.srv));
        if (SUCCEEDED(result)) {
            heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;
            result = device_->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&draw_resources.sampler));
        }
        if (FAILED(result) || !draw_resources.srv || !draw_resources.sampler) {
            free_native_draw(draw_resources);
            report_native_hresult("native descriptor allocation failed", FAILED(result) ? result : E_FAIL);
            return;
        }
    }
    ID3D12DescriptorHeap *srv_heap = draw_resources.srv, *sampler_heap = draw_resources.sampler;
    if (sampler_count) {
        D3D12_CPU_DESCRIPTOR_HANDLE srv_handle = srv_heap->GetCPUDescriptorHandleForHeapStart();
        D3D12_CPU_DESCRIPTOR_HANDLE sampler_handle = sampler_heap->GetCPUDescriptorHandleForHeapStart();
        const UINT srv_step = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        const UINT sampler_step = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
        for (const Texture *texture : sampled) {
            const D3D12_SHADER_RESOURCE_VIEW_DESC srv = srv_desc(texture);
            device_->CreateShaderResourceView(texture->resource, &srv, srv_handle);
            const D3D12_SAMPLER_DESC sampler = sampler_desc(texture);
            device_->CreateSampler(&sampler, sampler_handle);
            srv_handle.ptr += srv_step;
            sampler_handle.ptr += sampler_step;
        }
        bind_draw_heaps(srv_heap, sampler_heap);
        srv_table = srv_heap->GetGPUDescriptorHandleForHeapStart();
        sampler_table = sampler_heap->GetGPUDescriptorHandleForHeapStart();
    }
    retired_native_draws_[frame_index_].push_back(draw_resources);
    uniform_address = draw_resources.uniforms.resource->GetGPUVirtualAddress();
    }
    command_list_->SetGraphicsRootSignature(pipeline.root);
    command_list_->SetPipelineState(native);
    command_list_->SetGraphicsRootConstantBufferView(0, uniform_address);
    if (pipeline.package->sampler_count) {
        command_list_->SetGraphicsRootDescriptorTable(1, srv_table);
        command_list_->SetGraphicsRootDescriptorTable(2, sampler_table);
    }
    command_list_->IASetPrimitiveTopology(pipeline.package->patch_vertices ?
        static_cast<D3D_PRIMITIVE_TOPOLOGY>(D3D_PRIMITIVE_TOPOLOGY_1_CONTROL_POINT_PATCHLIST +
                                          pipeline.package->patch_vertices - 1) :
        pipeline.package->lines ? D3D_PRIMITIVE_TOPOLOGY_LINELIST : D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const Geometry &geometry = geometry_it->second;
    D3D12_VERTEX_BUFFER_VIEW vertices[2] = {};
    vertices[0] = {geometry.vertices.resource->GetGPUVirtualAddress(),
                   (UINT)geometry.vertices.bytes, (UINT)geometry.vertex_stride};
    if (uses_instances)
        vertices[1] = {geometry.instances.resource->GetGPUVirtualAddress(),
                       (UINT)geometry.instances.bytes, (UINT)geometry.instance_stride};
    command_list_->IASetVertexBuffers(0, uses_instances ? 2 : 1, vertices);
    const UINT instances = ninstances ? (UINT)ninstances : 1;
    if (handle->nindices) {
        D3D12_INDEX_BUFFER_VIEW indices = {geometry.indices.resource->GetGPUVirtualAddress(),
                                           (UINT)geometry.indices.bytes, DXGI_FORMAT_R32_UINT};
        command_list_->IASetIndexBuffer(&indices);
        command_list_->DrawIndexedInstanced((UINT)handle->nindices, instances, 0, 0, 0);
    } else {
        command_list_->DrawInstanced((UINT)handle->nverts, instances, 0, 0);
    }
    ++geometry_stats_.draws;
    geometry_stats_.instances += (int)instances;
    geometry_stats_.tris += (handle->nindices ? handle->nindices : handle->nverts) /
                            (pipeline.package->lines ? 1 : 3) * (int)instances;
}
#endif

#else

class Dx12Device final : public UnsupportedDevice {
public:
    const char *backend_name() override { return "dx12"; }
    void init() override { LOG_ERROR("rhi", "dx12: this build has no Direct3D 12 headers; no GL fallback"); }
    const char *info() override { return "D3D12 native pass unavailable (Windows SDK headers not found); no GL fallback"; }
    rhi_frame_result_t frame_begin(int, int, float, float, float) override { unsupported("native swapchain pass (no Windows SDK headers)"); return RHI_FRAME_ERROR; }
};

#endif

Device &dx12_device() { static Dx12Device d; return d; }

int dx12_shadow_sampler_probe() {
#ifdef MARE_DX12_HEADERS
    return static_cast<Dx12Device &>(dx12_device()).shadow_sampler_probe();
#else
    return -1;
#endif
}

int dx12_present_failure_probe() {
#ifdef MARE_DX12_HEADERS
    return static_cast<Dx12Device &>(dx12_device()).present_failure_probe();
#else
    return -1;
#endif
}
int dx12_real_device_removal_probe() {
#ifdef MARE_DX12_HEADERS
    return static_cast<Dx12Device &>(dx12_device()).real_device_removal_probe();
#else
    return -1;
#endif
}
int dx12_device_removed_failure_probe() {
#ifdef MARE_DX12_HEADERS
    return static_cast<Dx12Device &>(dx12_device()).device_removed_failure_probe();
#else
    return -1;
#endif
}

int dx12_signal_failure_probe() {
#ifdef MARE_DX12_HEADERS
    return static_cast<Dx12Device &>(dx12_device()).signal_failure_probe();
#else
    return -1;
#endif
}

int dx12_shutdown_wait_failure_probe() {
#ifdef MARE_DX12_HEADERS
    return static_cast<Dx12Device &>(dx12_device()).shutdown_wait_failure_probe();
#else
    return -1;
#endif
}
int dx12_shutdown_device_removed_probe() {
#ifdef MARE_DX12_HEADERS
    return static_cast<Dx12Device &>(dx12_device()).shutdown_device_removed_probe();
#else
    return -1;
#endif
}
int dx12_removed_resource_release_probe() {
#ifdef MARE_DX12_HEADERS
    return static_cast<Dx12Device &>(dx12_device()).removed_resource_release_probe();
#else
    return -1;
#endif
}

int dx12_transfer_wait_failure_probe(const rhi_texture_t *texture) {
#ifdef MARE_DX12_HEADERS
    return static_cast<Dx12Device &>(dx12_device()).transfer_wait_failure_probe(texture);
#else
    (void)texture;
    return -1;
#endif
}
int dx12_texture_update_failure_probe(rhi_texture_t *texture, int mode) {
#ifdef MARE_DX12_HEADERS
    return static_cast<Dx12Device &>(dx12_device()).texture_update_failure_probe(texture, mode);
#else
    (void)texture; (void)mode;
    return -1;
#endif
}
int dx12_depth_read_failure_probe() {
#ifdef MARE_DX12_HEADERS
    return static_cast<Dx12Device &>(dx12_device()).depth_read_failure_probe();
#else
    return -1;
#endif
}

int dx12_mip_wait_failure_probe(const rhi_texture_t *texture) {
#ifdef MARE_DX12_HEADERS
    return static_cast<Dx12Device &>(dx12_device()).mip_wait_failure_probe(texture);
#else
    (void)texture;
    return -1;
#endif
}

int dx12_shadow_wait_failure_probe() {
#ifdef MARE_DX12_HEADERS
    return static_cast<Dx12Device &>(dx12_device()).shadow_wait_failure_probe();
#else
    return -1;
#endif
}

unsigned long long dx12_native_present_count() {
#ifdef MARE_DX12_HEADERS
    return static_cast<Dx12Device &>(dx12_device()).native_present_count();
#else
    return 0;
#endif
}
int dx12_texture_readback(const rhi_texture_t *texture, unsigned char *output, size_t bytes) {
#ifdef MARE_DX12_HEADERS
    return static_cast<Dx12Device &>(dx12_device()).texture_readback(texture, output, bytes);
#else
    (void)texture; (void)output; (void)bytes;
    return 0;
#endif
}
int dx12_texture_mip_readback(const rhi_texture_t *texture, unsigned level, unsigned char *output, size_t bytes) {
#ifdef MARE_DX12_HEADERS
    return static_cast<Dx12Device &>(dx12_device()).texture_mip_readback(texture, level, output, bytes);
#else
    (void)texture; (void)level; (void)output; (void)bytes;
    return 0;
#endif
}
int dx12_debug_errors() {
#ifdef MARE_DX12_HEADERS
    return static_cast<Dx12Device &>(dx12_device()).debug_errors();
#else
    return -1;
#endif
}
unsigned dx12_mip_pipeline_count() {
#ifdef MARE_DX12_HEADERS
    return static_cast<Dx12Device &>(dx12_device()).mip_pipeline_count();
#else
    return 0;
#endif
}
int dx12_geometry_probe() {
#ifdef MARE_DX12_HEADERS
    return static_cast<Dx12Device &>(dx12_device()).geometry_probe();
#else
    return -1;
#endif
}
int dx12_geometry_allocation_failure_probe() {
#ifdef MARE_DX12_HEADERS
    return static_cast<Dx12Device &>(dx12_device()).geometry_allocation_failure_probe();
#else
    return -1;
#endif
}
int dx12_dynamic_geometry_reuse_probe(bool free_in_frame) {
#ifdef MARE_DX12_HEADERS
    return static_cast<Dx12Device &>(dx12_device()).dynamic_geometry_reuse_probe(free_in_frame);
#else
    (void)free_in_frame;
    return -1;
#endif
}
int dx12_texture_device_removed_probe() {
#ifdef MARE_DX12_HEADERS
    return static_cast<Dx12Device &>(dx12_device()).texture_device_removed_probe();
#else
    return -1;
#endif
}
int dx12_texture_retention_failure_probe() {
#ifdef MARE_DX12_HEADERS
    return static_cast<Dx12Device &>(dx12_device()).texture_retention_failure_probe();
#else
    return -1;
#endif
}
int dx12_arm_texture_frame_retention_failure(int stage) {
#ifdef MARE_DX12_HEADERS
    return static_cast<Dx12Device &>(dx12_device()).arm_texture_frame_retention_failure(stage);
#else
    (void)stage;
    return 0;
#endif
}
int dx12_target_creation_failure_probe(int mode, bool lost, bool in_frame) {
#ifdef MARE_DX12_HEADERS
    return static_cast<Dx12Device &>(dx12_device()).target_creation_failure_probe(mode, lost, in_frame);
#else
    (void)mode; (void)lost; (void)in_frame;
    return -1;
#endif
}
#ifdef MARE_TEST_NATIVE_GAME_INTEGRATION
int dx12_test_arm_geometry_allocation_failure(int countdown) {
#ifdef MARE_DX12_HEADERS
    return static_cast<Dx12Device &>(dx12_device()).test_arm_geometry_allocation_failure(countdown);
#else
    (void)countdown;
    return 0;
#endif
}
int dx12_test_arm_texture_allocation_failure(int stage) {
#ifdef MARE_DX12_HEADERS
    return static_cast<Dx12Device &>(dx12_device()).test_arm_texture_allocation_failure(stage);
#else
    (void)stage;
    return 0;
#endif
}
#endif
int dx12_backbuffer_capture_record() {
#if defined(MARE_DX12_HEADERS) && defined(MARE_EXPERIMENTAL_NATIVE_GAME_PASSES)
    return static_cast<Dx12Device &>(dx12_device()).backbuffer_capture_record();
#else
    return -1;
#endif
}
int dx12_backbuffer_capture_read(unsigned char *output, size_t bytes) {
#if defined(MARE_DX12_HEADERS) && defined(MARE_EXPERIMENTAL_NATIVE_GAME_PASSES)
    return static_cast<Dx12Device &>(dx12_device()).backbuffer_capture_read(output, bytes);
#else
    (void)output;
    (void)bytes;
    return -1;
#endif
}
int dx12_backbuffer_wait_failure_probe() {
#if defined(MARE_DX12_HEADERS) && defined(MARE_EXPERIMENTAL_NATIVE_GAME_PASSES)
    return static_cast<Dx12Device &>(dx12_device()).backbuffer_wait_failure_probe();
#else
    return -1;
#endif
}
int dx12_geometry_signal_failure_probe() {
#ifdef MARE_DX12_HEADERS
    return static_cast<Dx12Device &>(dx12_device()).geometry_signal_failure_probe();
#else
    return -1;
#endif
}

} // namespace mare::engine::rhi
