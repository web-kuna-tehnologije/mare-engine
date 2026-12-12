#include "platform/platform.hh"
#include "render/rhi.h"
#include "render/backends/rhi_backends.h"
#include "render/backends/texture_pixels.hh"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h> // portability-ok: guarded Win32 GPU probe window controls
#endif

static unsigned long long present_count(const char *backend) {
    if (std::strcmp(backend, "vulkan") == 0) return mare::engine::rhi::vulkan_native_present_count();
    if (std::strcmp(backend, "dx12") == 0) return mare::engine::rhi::dx12_native_present_count();
    return 0;
}

static int texture_readback(const char *backend, const rhi_texture_t *texture,
                            unsigned char *output, size_t size) {
    if (std::strcmp(backend, "vulkan") == 0)
        return mare::engine::rhi::vulkan_texture_readback(texture, output, size);
    if (std::strcmp(backend, "dx12") == 0)
        return mare::engine::rhi::dx12_texture_readback(texture, output, size);
    return 0;
}
static int texture_mip_readback(const char *backend, const rhi_texture_t *texture, unsigned level,
                                unsigned char *output, size_t size) {
    if (std::strcmp(backend, "vulkan") == 0)
        return mare::engine::rhi::vulkan_texture_mip_readback(texture, level, output, size);
    if (std::strcmp(backend, "dx12") == 0)
        return mare::engine::rhi::dx12_texture_mip_readback(texture, level, output, size);
    return 0;
}

static bool frame_retention_failure_probe(const char *backend, int width, int height) {
    const bool dx12 = std::strcmp(backend, "dx12") == 0;
    for (int stage = 1; stage <= (dx12 ? 3 : 1); ++stage) {
        unsigned char initial[64] = {}, actual[64] = {};
        const unsigned char color[] = {255, 255, 255, 255};
        const uint32_t depth = UINT32_MAX;
        const bool depth_patch = stage == 3;
        rhi_texture_t texture = rhi_texture_make(4, 4, depth_patch ? RHI_FMT_DEPTH24 : RHI_FMT_RGBA8,
            stage == 2 ? RHI_FILTER_MIPMAP : RHI_FILTER_NEAREST, RHI_WRAP_CLAMP, initial);
        if (!texture.id) return false;
        const void *patch = depth_patch ? static_cast<const void *>(&depth) : static_cast<const void *>(color);
        bool ok = rhi_frame_begin(width, height, 0, 0, 0) == RHI_FRAME_READY;
        if (ok) {
            const int armed = dx12 ? mare::engine::rhi::dx12_arm_texture_frame_retention_failure(stage)
                                   : mare::engine::rhi::vulkan_arm_texture_frame_retention_failure(stage);
            const int accepted = rhi_texture_update_rect_checked(&texture, 0, 0, 1, 1, patch);
            const int ended = rhi_frame_end();
            ok = armed == 1 && accepted == 0 && ended == RHI_FRAME_READY &&
                 rhi_check_errors("expected in-frame retention failure") == 1;
        }
        if (ok) ok = texture_readback(backend, &texture, actual, sizeof actual) &&
                     !std::memcmp(actual, initial, sizeof actual);
        if (ok) {
            ok = rhi_frame_begin(width, height, 0, 0, 0) == RHI_FRAME_READY;
            if (ok) {
                const int accepted = rhi_texture_update_rect_checked(&texture, 0, 0, 1, 1, patch);
                const int ended = rhi_frame_end();
                ok = accepted == 1 && ended == RHI_FRAME_READY;
            }
        }
        if (ok) {
            std::memcpy(initial, patch, 4);
            ok = texture_readback(backend, &texture, actual, sizeof actual) &&
                 !std::memcmp(actual, initial, sizeof actual) &&
                 rhi_check_errors("in-frame retention retry") == 0;
        }
        rhi_texture_destroy(&texture);
        if (!ok || texture.id) return false;
    }
    const rhi_mem_t baseline = rhi_memory();
    const unsigned char pixels[4] = {3, 5, 7, 11};
    unsigned char actual[4] = {};
    rhi_texture_t texture = rhi_texture_make(1, 1, RHI_FMT_RGBA8, RHI_FILTER_NEAREST, RHI_WRAP_CLAMP, pixels);
    if (!texture.id) return false;
    const unsigned original_id = texture.id;
    bool ok = rhi_frame_begin(width, height, 0, 0, 0) == RHI_FRAME_READY;
    if (ok) {
        const int armed = dx12 ? mare::engine::rhi::dx12_arm_texture_frame_retention_failure(4)
                               : mare::engine::rhi::vulkan_arm_texture_frame_retention_failure(4);
        rhi_texture_destroy(&texture);
        const int ended = rhi_frame_end();
        ok = armed == 1 && texture.id == original_id && ended == RHI_FRAME_READY &&
             rhi_check_errors("expected texture destruction retention failure") == 1;
    }
    if (ok) ok = texture_readback(backend, &texture, actual, sizeof actual) &&
                 !std::memcmp(actual, pixels, sizeof pixels);
    if (ok) {
        ok = rhi_frame_begin(width, height, 0, 0, 0) == RHI_FRAME_READY;
        if (ok) {
            rhi_texture_destroy(&texture);
            const int ended = rhi_frame_end();
            ok = !texture.id && ended == RHI_FRAME_READY;
        }
    }
    for (int i = 0; ok && i < 3; ++i) {
        ok = rhi_frame_begin(width, height, 0, 0, 0) == RHI_FRAME_READY;
        if (ok) ok = rhi_frame_end() == RHI_FRAME_READY;
    }
    if (texture.id) rhi_texture_destroy(&texture);
    const rhi_mem_t after = rhi_memory();
    if (!ok || texture.id || after.ntextures != baseline.ntextures ||
        after.textures != baseline.textures || rhi_check_errors("texture destruction retry") != 0) return false;
    rhi_target_t target = rhi_target_make(4, 4, RHI_FMT_RGBA8, 1);
    if (!target.fbo) return false;
    const unsigned original_fbo = target.fbo;
    ok = rhi_frame_begin(width, height, 0, 0, 0) == RHI_FRAME_READY;
    if (ok) {
        rhi_target_begin(&target, 0, 0, 0);
        const int armed = dx12 ? mare::engine::rhi::dx12_arm_texture_frame_retention_failure(5)
                               : mare::engine::rhi::vulkan_arm_texture_frame_retention_failure(5);
        rhi_target_free(&target);
        const int rejected = rhi_texture_update_rect_checked(&target.color, 0, 0, 1, 1, pixels);
        const int errors = rhi_check_errors("expected target retention and active attachment failures");
        ok = armed == 1 && target.fbo == original_fbo && rejected == 0 && errors == 2;
        if (ok) rhi_target_free(&target);
        const int ended = rhi_frame_end();
        ok = ok && !target.fbo && ended == RHI_FRAME_READY;
    }
    for (int i = 0; ok && i < 3; ++i) {
        ok = rhi_frame_begin(width, height, 0, 0, 0) == RHI_FRAME_READY;
        if (ok) ok = rhi_frame_end() == RHI_FRAME_READY;
    }
    if (target.fbo) rhi_target_free(&target);
    const rhi_mem_t final = rhi_memory();
    if (!ok || target.fbo || final.targets != baseline.targets ||
        rhi_check_errors("target destruction retry") != 0) return false;
    for (int stage : {6, 7}) for (bool with_data : {true, false}) {
        ok = rhi_frame_begin(width, height, 0, 0, 0) == RHI_FRAME_READY;
        if (!ok) return false;
        const int armed = dx12 ? mare::engine::rhi::dx12_arm_texture_frame_retention_failure(stage)
                               : mare::engine::rhi::vulkan_arm_texture_frame_retention_failure(stage);
        rhi_texture_t failed = rhi_texture_make(1, 1, RHI_FMT_RGBA8, RHI_FILTER_NEAREST,
                                               RHI_WRAP_CLAMP, with_data ? pixels : nullptr);
        const bool rejected = !failed.id;
        const int ended = rhi_frame_end();
        if (failed.id) rhi_texture_destroy(&failed);
        if (armed != 1 || !rejected || ended != RHI_FRAME_READY ||
            rhi_check_errors("expected texture registration failure") != 1) return false;
        ok = rhi_frame_begin(width, height, 0, 0, 0) == RHI_FRAME_READY;
        if (!ok) return false;
        rhi_texture_t retry = rhi_texture_make(1, 1, RHI_FMT_RGBA8, RHI_FILTER_NEAREST,
                                              RHI_WRAP_CLAMP, pixels);
        const int retry_end = rhi_frame_end();
        ok = retry.id && retry_end == RHI_FRAME_READY &&
             texture_readback(backend, &retry, actual, sizeof actual) &&
             !std::memcmp(actual, pixels, sizeof pixels);
        rhi_texture_destroy(&retry);
        if (!ok || retry.id || rhi_check_errors("texture registration retry") != 0) return false;
    }
    const int armed = dx12 ? mare::engine::rhi::dx12_arm_texture_frame_retention_failure(6)
                           : mare::engine::rhi::vulkan_arm_texture_frame_retention_failure(6);
    rhi_texture_t failed = rhi_texture_make(1, 1, RHI_FMT_RGBA8, RHI_FILTER_NEAREST, RHI_WRAP_CLAMP, pixels);
    const bool rejected = !failed.id;
    if (failed.id) rhi_texture_destroy(&failed);
    if (armed != 1 || !rejected || rhi_check_errors("expected closed-frame registration failure") != 1) return false;
    rhi_texture_t retry = rhi_texture_make(1, 1, RHI_FMT_RGBA8, RHI_FILTER_NEAREST, RHI_WRAP_CLAMP, pixels);
    ok = retry.id && texture_readback(backend, &retry, actual, sizeof actual) &&
         !std::memcmp(actual, pixels, sizeof pixels);
    rhi_texture_destroy(&retry);
    return ok && !retry.id && rhi_check_errors("closed-frame registration retry") == 0 &&
           rhi_memory().ntextures == baseline.ntextures && rhi_memory().textures == baseline.textures;
}

int main(int argc, char **argv) {
    const char *backend = argc > 1 ? argv[1] : "vulkan";
    const bool test_gl_checked_texture = std::strcmp(backend, "gl-checked-texture") == 0;
    const bool test_vk_retention = std::strcmp(backend, "vulkan-texture-retention-failure") == 0;
    const bool test_dx12_retention = std::strcmp(backend, "dx12-texture-retention-failure") == 0;
    const bool test_vk_frame_retention = std::strcmp(backend, "vulkan-frame-texture-retention-failure") == 0;
    const bool test_dx12_frame_retention = std::strcmp(backend, "dx12-frame-texture-retention-failure") == 0;
    if (test_gl_checked_texture) backend = "gl";
    if (test_vk_retention) backend = "vulkan";
    if (test_dx12_retention) backend = "dx12";
    if (test_vk_frame_retention) backend = "vulkan";
    if (test_dx12_frame_retention) backend = "dx12";
    const bool test_vk_window_lifecycle = std::strcmp(backend, "vulkan-window-lifecycle") == 0;
    const bool test_vk_geometry_alloc = std::strcmp(backend, "vulkan-geometry-allocation-failure") == 0;
    const bool test_dx12_geometry_alloc = std::strcmp(backend, "dx12-geometry-allocation-failure") == 0;
    const bool test_vk_geometry_reuse = std::strcmp(backend, "vulkan-dynamic-geometry-reuse") == 0;
    const bool test_dx12_geometry_reuse = std::strcmp(backend, "dx12-dynamic-geometry-reuse") == 0;
    const bool test_vk_target_failure = std::strcmp(backend, "vulkan-target-creation-failure") == 0;
    const bool test_dx12_target_failure = std::strcmp(backend, "dx12-target-creation-failure") == 0;
    const bool test_vk_timing_frame = std::strcmp(backend, "vulkan-timing-frame") == 0;
    const bool test_dx12_timing_frame = std::strcmp(backend, "dx12-timing-frame") == 0;
#ifndef _WIN32
    if (test_vk_window_lifecycle) {
        std::fprintf(stderr, "Vulkan window lifecycle smoke mode requires Win32\n");
        return 2;
    }
#endif
    if (test_vk_window_lifecycle) backend = "vulkan";
    if (test_vk_geometry_alloc) backend = "vulkan";
    if (test_dx12_geometry_alloc) backend = "dx12";
    if (test_vk_geometry_reuse) backend = "vulkan";
    if (test_dx12_geometry_reuse) backend = "dx12";
    if (test_vk_target_failure) backend = "vulkan";
    if (test_dx12_target_failure) backend = "dx12";
    if (test_vk_timing_frame) backend = "vulkan";
    if (test_dx12_timing_frame) backend = "dx12";
    const bool inject_signal_failure = std::strcmp(backend, "dx12-signal") == 0;
    const bool inject_transfer_failure = std::strcmp(backend, "dx12-transfer") == 0;
    const bool inject_mip_failure = std::strcmp(backend, "dx12-mip-failure") == 0;
    const bool inject_shadow_failure = std::strcmp(backend, "dx12-shadow-failure") == 0;
    const bool inject_geometry_failure = std::strcmp(backend, "dx12-geometry-failure") == 0;
    const bool inject_device_removed = std::strcmp(backend, "dx12-device-removed") == 0;
    const bool inject_dx12_lost_shutdown = std::strcmp(backend, "dx12-lost-shutdown") == 0;
    const bool inject_dx12_update = std::strcmp(backend, "dx12-update-failure") == 0;
    const bool inject_dx12_depth_update = std::strcmp(backend, "dx12-depth-update-failure") == 0;
    const bool inject_dx12_depth_read = std::strcmp(backend, "dx12-depth-read-failure") == 0;
    const bool inject_dx12_update_mip = std::strcmp(backend, "dx12-update-mip-failure") == 0;
    const bool inject_vk_transfer = std::strcmp(backend, "vulkan-transfer-failure") == 0;
    const bool inject_vk_initial = std::strcmp(backend, "vulkan-initial-failure") == 0;
    const bool inject_vk_update = std::strcmp(backend, "vulkan-update-failure") == 0;
    const bool inject_vk_shadow = std::strcmp(backend, "vulkan-shadow-failure") == 0;
    const bool inject_vk_selftest = std::strcmp(backend, "vulkan-selftest-failure") == 0;
    const bool inject_vk_render1 = std::strcmp(backend, "vulkan-render1-failure") == 0;
    const bool inject_vk_render2 = std::strcmp(backend, "vulkan-render2-failure") == 0;
    const bool inject_vk_sky = std::strcmp(backend, "vulkan-sky-failure") == 0;
    const bool inject_vk_acquire = std::strcmp(backend, "vulkan-acquire-failure") == 0;
    const bool inject_vk_present = std::strcmp(backend, "vulkan-present-failure") == 0;
    const bool inject_vk_viewport = std::strcmp(backend, "vulkan-viewport-failure") == 0;
    const bool inject_vk_lost_shutdown = std::strcmp(backend, "vulkan-lost-shutdown") == 0;
    const bool inject_vk_lost_frame = std::strcmp(backend, "vulkan-lost-frame") == 0;
    const bool test_vk_texture_lost = std::strcmp(backend, "vulkan-texture-device-lost") == 0;
    const bool test_dx12_texture_removed = std::strcmp(backend, "dx12-texture-device-removed") == 0;
    const char *idle_modes[] = {"vulkan-texture-idle-failure", "vulkan-destroy-idle-failure",
        "vulkan-target-idle-failure", "vulkan-geometry-update-idle-failure",
        "vulkan-instance-idle-failure", "vulkan-geometry-free-idle-failure", "vulkan-resize-idle-failure"};
    int inject_vk_idle = -1;
    for (int i = 0; i < 7; ++i) if (std::strcmp(backend, idle_modes[i]) == 0) inject_vk_idle = i;
    if (inject_vk_transfer || inject_vk_initial || inject_vk_update || inject_vk_shadow ||
        inject_vk_selftest || inject_vk_render1 || inject_vk_render2 || inject_vk_sky ||
        inject_vk_acquire || inject_vk_present || inject_vk_viewport || inject_vk_lost_shutdown || inject_vk_lost_frame ||
        inject_vk_idle >= 0 || test_vk_texture_lost) backend = "vulkan";
    if (inject_signal_failure || inject_transfer_failure || inject_mip_failure || inject_shadow_failure ||
        inject_device_removed || inject_geometry_failure || inject_dx12_lost_shutdown ||
        inject_dx12_update || inject_dx12_depth_update || inject_dx12_depth_read || inject_dx12_update_mip ||
        test_dx12_texture_removed) backend = "dx12";
    if (std::strcmp(backend, "vulkan-headless") == 0) {
        rhi_register_backends();
        rhi_select("vulkan");
        rhi_init();
        const int passed = mare::engine::rhi::vulkan_render_selftest_passed();
        if (!passed) std::fprintf(stderr, "headless Vulkan geometry render/readback self-test failed\n");
        rhi_shutdown();
        return passed ? 0 : 10;
    }
    mare::platform::WindowDesc desc;
    desc.title = "Mare native RHI smoke test";
    desc.width = 640;
    desc.height = 360;
    desc.no_client_api = !test_gl_checked_texture;
    std::unique_ptr<mare::platform::Window> window = mare::platform::create_window(desc);
    if (!window) {
        std::fprintf(stderr, "window creation failed\n");
        return 2;
    }

    rhi_register_backends();
    rhi_select(backend);
    if (test_gl_checked_texture) {
        window->make_current();
        if (!rhi_gl_load()) return 2;
    }
    rhi_set_native_window(window->native_window_handle(), window->native_instance_handle());
    rhi_init();
    if (test_vk_frame_retention || test_dx12_frame_retention) {
        const bool ok = frame_retention_failure_probe(backend, desc.width, desc.height);
        const int debug_errors = test_dx12_frame_retention && std::getenv("MARE_DX12_DEBUG")
            ? mare::engine::rhi::dx12_debug_errors() : 0;
        const int shutdown = rhi_shutdown_checked();
        if (!ok || debug_errors || !shutdown) {
            std::fprintf(stderr, "%s in-frame texture retention failure probe failed\n", backend);
            return 1;
        }
        std::printf("%s in-frame texture retention failure and retry passed\n", backend);
        return 0;
    }
    if (test_vk_retention || test_dx12_retention) {
        const int probe = test_vk_retention ? mare::engine::rhi::vulkan_texture_retention_failure_probe()
                                            : mare::engine::rhi::dx12_texture_retention_failure_probe();
        const int errors = rhi_check_errors("expected texture retention allocation failures");
        const int debug_errors = test_dx12_retention && std::getenv("MARE_DX12_DEBUG")
            ? mare::engine::rhi::dx12_debug_errors() : 0;
        const int shutdown = rhi_shutdown_checked();
        if (probe != 1 || errors != 2 || debug_errors || !shutdown) {
            std::fprintf(stderr, "%s texture retention failure and retry probe failed\n", backend);
            return 1;
        }
        std::printf("%s texture retention failure and retry passed\n", backend);
        return 0;
    }
    if (test_gl_checked_texture) {
        const unsigned char pixels[16] = {};
        rhi_texture_t texture = rhi_texture_make(2, 2, RHI_FMT_RGBA8, RHI_FILTER_NEAREST, RHI_WRAP_CLAMP, pixels);
        const int valid = rhi_texture_update_rect_checked(&texture, 0, 0, 2, 2, pixels);
        const int invalid_bounds = rhi_texture_update_rect_checked(&texture, 1, 0, 2, 1, pixels);
        const int invalid_data = rhi_texture_update_rect_checked(&texture, 0, 0, 1, 1, nullptr);
        const int errors = rhi_check_errors("expected invalid checked texture updates");
        const int retried = rhi_texture_update_rect_checked(&texture, 1, 1, 1, 1, pixels);
        const int retry_errors = rhi_check_errors("checked texture retry");
        rhi_texture_destroy(&texture);
        rhi_shutdown();
        if (!valid || invalid_bounds || invalid_data || errors != 2 || !retried || retry_errors || texture.id) {
            std::fprintf(stderr, "GL checked texture update contract failed\n");
            return 1;
        }
        std::printf("GL checked texture update and retry passed\n");
        return 0;
    }

    if (test_vk_timing_frame || test_dx12_timing_frame) {
        bool passed = rhi_gpu_timers_supported() != 0;
        const int null_scope = rhi_gpu_scope(nullptr);
        const int empty_scope = rhi_gpu_scope("");
        const int scope_errors = rhi_check_errors("expected invalid GPU scope names");
        const int scope = rhi_gpu_scope("timing-frame-test");
        passed = passed && null_scope == -1 && empty_scope == -1 && scope_errors == 2 && scope >= 0;
        for (int frame = 0; frame < 4 && passed; ++frame) {
            if (rhi_frame_begin(desc.width, desc.height, 0, 0, 0) != RHI_FRAME_READY) {
                passed = false;
                break;
            }
            rhi_gpu_begin(scope);
            const auto before = present_count(backend);
            const auto rejected = rhi_frame_end();
            const auto rejected_again = rhi_frame_end();
            const int error = rhi_check_errors("expected open GPU scope");
            const auto after_rejection = present_count(backend);
            rhi_gpu_begin(scope);
            const int nested_error = rhi_check_errors("expected nested GPU scope");
            rhi_gpu_end();
            rhi_gpu_end();
            const int unpaired_error = rhi_check_errors("expected unpaired GPU scope end");
            const auto finished = rhi_frame_end();
            passed = rejected == RHI_FRAME_ERROR && rejected_again == RHI_FRAME_ERROR &&
                     error == 2 && nested_error == 1 && unpaired_error == 1 &&
                     after_rejection == before && finished == RHI_FRAME_READY &&
                     present_count(backend) == before + 1 &&
                     rhi_check_errors("GPU scope frame retry") == 0;
        }
        for (int i = 1; i < RHI_GPU_SCOPES && passed; ++i) {
            char name[32];
            std::snprintf(name, sizeof name, "timing-frame-%d", i);
            passed = rhi_gpu_scope(name) >= 0;
        }
        if (passed)
            passed = rhi_gpu_scope("timing-frame-overflow") == -1 &&
                     rhi_check_errors("expected GPU scope capacity") == 1;
        if (passed && rhi_frame_begin(desc.width, desc.height, 0, 0, 0) == RHI_FRAME_READY) {
            rhi_gpu_begin(scope);
            passed = rhi_frame_end() == RHI_FRAME_ERROR &&
                     rhi_check_errors("expected open GPU scope before shutdown") == 1;
        } else {
            passed = false;
        }
        const int debug_errors = test_dx12_timing_frame && std::getenv("MARE_DX12_DEBUG")
            ? mare::engine::rhi::dx12_debug_errors() : 0;
        rhi_shutdown();
        const rhi_mem_t remaining = rhi_memory();
        if (!passed || debug_errors || remaining.buffers || remaining.nbuffers ||
            remaining.textures || remaining.ntextures || remaining.targets ||
            rhi_check_errors("GPU scope shutdown")) {
            std::fprintf(stderr, "%s GPU timing frame contract failed\n", backend);
            return 1;
        }
        rhi_init();
        const int next_scope = rhi_gpu_timers_supported() ? rhi_gpu_scope("timing-frame-restart") : -1;
        passed = next_scope >= 0 && rhi_frame_begin(desc.width, desc.height, 0, 0, 0) == RHI_FRAME_READY;
        if (passed) {
            rhi_gpu_begin(next_scope);
            rhi_gpu_end();
            passed = rhi_frame_end() == RHI_FRAME_READY && rhi_check_errors("GPU scope restart") == 0;
        }
        const int restart_debug_errors = test_dx12_timing_frame && std::getenv("MARE_DX12_DEBUG")
            ? mare::engine::rhi::dx12_debug_errors() : 0;
        rhi_shutdown();
        const rhi_mem_t after_restart = rhi_memory();
        if (!passed || restart_debug_errors || after_restart.buffers || after_restart.nbuffers ||
            after_restart.textures || after_restart.ntextures || after_restart.targets ||
            rhi_check_errors("GPU scope restart shutdown")) {
            std::fprintf(stderr, "%s GPU timing frame restart failed\n", backend);
            return 1;
        }
        std::printf("%s GPU timing frame rejection, retry and shutdown passed\n", backend);
        return 0;
    }

    if (test_vk_target_failure || test_dx12_target_failure) {
        for (int scenario = 0; scenario < 12; ++scenario) {
            const int mode = scenario % 3 + 1;
            const bool lost = (scenario / 3) % 2 != 0, in_frame = scenario >= 6;
            const int passed = test_vk_target_failure
                ? mare::engine::rhi::vulkan_target_creation_failure_probe(mode, lost, in_frame)
                : mare::engine::rhi::dx12_target_creation_failure_probe(mode, lost, in_frame);
            const int debug_errors = test_dx12_target_failure && std::getenv("MARE_DX12_DEBUG")
                ? mare::engine::rhi::dx12_debug_errors() : 0;
            rhi_shutdown();
            const rhi_mem_t remaining = rhi_memory();
            if (passed != 1 || debug_errors || remaining.textures || remaining.ntextures ||
                remaining.targets || remaining.buffers || remaining.nbuffers ||
                rhi_check_errors("target creation failure shutdown")) {
                std::fprintf(stderr, "%s target creation stage %d, lost %d, frame %d failed\n",
                             backend, mode, lost, in_frame);
                return 1;
            }
            if (scenario < 11) rhi_init();
        }
        std::printf("%s: all 12 target creation failure/retry/cleanup scenarios passed\n", backend);
        return 0;
    }

    if (test_vk_geometry_reuse || test_dx12_geometry_reuse) {
        bool passed = true;
        for (int cycle = 0; cycle < 2; ++cycle) {
            const int result = test_vk_geometry_reuse
                ? mare::engine::rhi::vulkan_dynamic_geometry_reuse_probe(cycle != 0)
                : mare::engine::rhi::dx12_dynamic_geometry_reuse_probe(cycle != 0);
            if (result != 1) { passed = false; break; }
        }
        const int debug_errors = test_dx12_geometry_reuse && std::getenv("MARE_DX12_DEBUG")
            ? mare::engine::rhi::dx12_debug_errors() : 0;
        rhi_shutdown();
        const rhi_mem_t remaining = rhi_memory();
        if (!passed || debug_errors || remaining.buffers || remaining.nbuffers ||
            rhi_check_errors("dynamic geometry reuse shutdown")) {
            std::fprintf(stderr, "%s dynamic geometry reuse or shutdown failed\n", backend);
            return 1;
        }
        return 0;
    }

    if (test_vk_texture_lost) {
        for (int mode = 0; mode < 29; ++mode) {
            const int passed = mare::engine::rhi::vulkan_texture_device_lost_probe(mode);
            rhi_shutdown();
            const rhi_mem_t remaining = rhi_memory();
            if (passed != 1 || remaining.textures || remaining.ntextures || remaining.targets ||
                remaining.buffers || remaining.nbuffers || rhi_check_errors("texture device-loss shutdown")) {
                std::fprintf(stderr, "Vulkan texture device-loss mode %d failed\n", mode);
                return 1;
            }
            if (mode < 28) rhi_init();
        }
        std::printf("Vulkan device-loss fail-stop and cleanup passed for texture transfer and swapchain creation\n");
        return 0;
    }

    if (test_dx12_texture_removed) {
        const int passed = mare::engine::rhi::dx12_texture_device_removed_probe();
        const int debug_errors = std::getenv("MARE_DX12_DEBUG") ? mare::engine::rhi::dx12_debug_errors() : 0;
        rhi_shutdown();
        const rhi_mem_t remaining = rhi_memory();
        if (passed != 1 || debug_errors || remaining.textures || remaining.ntextures || remaining.targets ||
            remaining.buffers || remaining.nbuffers || rhi_check_errors("texture removal shutdown")) {
            std::fprintf(stderr, "DX12 texture allocation removal fail-stop or cleanup failed\n");
            return 1;
        }
        std::printf("DX12 texture allocation removal fail-stop and cleanup passed\n");
        return 0;
    }

    if (test_vk_geometry_alloc || test_dx12_geometry_alloc) {
        const int probe = test_vk_geometry_alloc
            ? mare::engine::rhi::vulkan_geometry_allocation_failure_probe()
            : mare::engine::rhi::dx12_geometry_allocation_failure_probe();
        const int debug_errors = test_dx12_geometry_alloc && std::getenv("MARE_DX12_DEBUG")
            ? mare::engine::rhi::dx12_debug_errors() : 0;
        rhi_shutdown();
        const rhi_mem_t remaining = rhi_memory();
        const int shutdown_errors = rhi_check_errors("geometry allocation probe shutdown");
        if (probe != 1 || debug_errors || shutdown_errors || remaining.buffers || remaining.nbuffers) {
            std::fprintf(stderr, "%s geometry allocation failure probe failed (%d), debug errors=%d, shutdown errors=%d, buffers=%d/%zu\n",
                         backend, probe, debug_errors, shutdown_errors, remaining.nbuffers, remaining.buffers);
            return 1;
        }
        std::printf("%s geometry allocation failures and retry passed\n", backend);
        return 0;
    }

    int result = 0;
    const char *info = rhi_info();
    std::printf("%s\n", info ? info : "(no backend info)");
    if (!info || std::strstr(info, "unavailable")) {
        result = 3;
    } else {
        if (std::strcmp(backend, "vulkan") == 0 &&
            !mare::engine::rhi::vulkan_render_selftest_passed()) {
            std::fprintf(stderr, "Vulkan geometry render/readback self-test failed\n");
            result = 10;
        }
        if (std::strcmp(backend, "vulkan") == 0) {
            rhi_viewport(0, 0, -1, 1);
            rhi_scissor(0, 0, 1, -1);
            if (rhi_check_errors("Vulkan invalid viewport and scissor") != 2 ||
                rhi_check_errors("Vulkan viewport and scissor errors cleared") != 0) {
                std::fprintf(stderr, "Vulkan viewport/scissor validation failed\n");
                result = 80;
            }
            if (mare::engine::rhi::vulkan_viewport_probe() != 1) {
                std::fprintf(stderr, "Vulkan RHI viewport/scissor GPU probe failed\n");
                result = 80;
            } else {
                std::printf("Vulkan RHI viewport/scissor GPU probe passed\n");
            }
            const int shadow_probe = mare::engine::rhi::vulkan_shadow_sampler_probe();
            if (shadow_probe == 0) {
                std::fprintf(stderr, "Vulkan shadow sampler GPU probe failed\n");
                result = 80;
            } else if (shadow_probe < 0) {
                std::fprintf(stderr, "Vulkan shadow sampler GPU probe unavailable; not verified\n");
            } else {
                std::printf("Vulkan shadow sampler GPU probe passed (lit, PCF, shadow, equality)\n");
            }
        }
        if (std::strcmp(backend, "dx12") == 0) {
            rhi_viewport(0, 0, 1, 1);
            rhi_scissor(0, 0, 1, 1);
            rhi_scissor_off();
            rhi_viewport(0, 0, -1, 1);
            rhi_scissor(0, 0, 1, -1);
            rhi_viewport(32767, 0, 2, 1);
            if (rhi_check_errors("DX12 invalid viewport and scissor") != 3 ||
                rhi_check_errors("DX12 viewport and scissor errors cleared") != 0) {
                std::fprintf(stderr, "DX12 viewport/scissor frame validation failed\n");
                result = 80;
            }
            const int geometry_probe = mare::engine::rhi::dx12_geometry_probe();
            if (geometry_probe != 1) {
                std::fprintf(stderr, "DX12 geometry GPU probe failed or unavailable (%d)\n", geometry_probe);
                result = 80;
            } else {
                std::printf("DX12 geometry GPU probe passed (instancing, RHI viewport/scissor, clipped clears, state restore)\n");
            }
            const int shadow_probe = mare::engine::rhi::dx12_shadow_sampler_probe();
            if (shadow_probe == 0) {
                std::fprintf(stderr, "DX12 shadow sampler GPU probe failed\n");
                result = 80;
            } else if (shadow_probe < 0) {
                std::fprintf(stderr, "DX12 shadow sampler GPU probe unavailable; not verified\n");
            } else {
                std::printf("DX12 shadow sampler GPU probe passed (lit, PCF, shadow, equality)\n");
            }
        }
        if (!result && (std::strcmp(backend, "dx12") == 0 || std::strcmp(backend, "vulkan") == 0)) {
            rhi_target_t depth = rhi_target_depth_make(4, 4);
            uint32_t initial[16];
            std::fill(initial, initial + 16, UINT32_C(0x40000000));
            if (!depth.fbo) {
                std::fprintf(stderr, "%s scissored depth test target creation failed\n", backend);
                result = 80;
            } else {
                rhi_texture_update(&depth.depth, initial);
                if (rhi_frame_begin(desc.width, desc.height, 0, 0, 0) != RHI_FRAME_READY) {
                    std::fprintf(stderr, "%s scissored depth test frame failed\n", backend);
                    result = 80;
                } else {
                    rhi_scissor(1, 0, 2, 1);
                    rhi_target_clear_depth(&depth);
                    rhi_scissor_off();
                    if (rhi_frame_end() != RHI_FRAME_READY) {
                        std::fprintf(stderr, "%s scissored depth test submission failed\n", backend);
                        result = 80;
                    } else {
                        float pixels[16] = {};
                        rhi_read_depth(&depth, pixels);
                        for (int y = 0; y < 4; ++y)
                            for (int x = 0; x < 4; ++x) {
                                const float expected = y == 0 && x >= 1 && x < 3 ? 1.f : 0.25f;
                                if (std::fabs(pixels[y * 4 + x] - expected) > 0.001f) result = 80;
                            }
                        if (result) std::fprintf(stderr, "%s scissored depth clear contents failed\n", backend);
                    }
                }
                rhi_target_free(&depth);
                rhi_viewport(0, 0, 1, 1);
                rhi_scissor_off();
                if (rhi_check_errors("viewport after target destruction") != 0) {
                    std::fprintf(stderr, "%s viewport state after target destruction failed\n", backend);
                    result = 80;
                }
            }
        }
        rhi_pipeline_desc_t pipeline = {};
        if (rhi_pipeline_make(&pipeline).id != 0) {
            std::fprintf(stderr, "unsupported game resources returned successful handles\n");
            result = 4;
        }
        if (rhi_check_errors("native smoke unsupported resources") != 1 ||
            rhi_check_errors("native smoke cleared errors") != 0) {
            std::fprintf(stderr, "unsupported resource errors were not reported and cleared\n");
            result = 6;
        }
        if (result == 0 && std::strcmp(backend, "vulkan") == 0) {
            if (mare::engine::rhi::vulkan_out_of_date_probe(1) != 1 ||
                mare::engine::rhi::vulkan_out_of_date_probe(2) != 1 ||
                mare::engine::rhi::vulkan_present_out_of_date_probe(0) != 1 ||
                mare::engine::rhi::vulkan_present_out_of_date_probe(1) != 1 ||
                mare::engine::rhi::vulkan_zero_extent_probe() != 1 ||
                rhi_check_errors("out-of-date acquisition recovery") != 0) {
                std::fprintf(stderr, "Vulkan bounded out-of-date recovery failed\n");
                result = 81;
            }
            if (result == 0 && std::strcmp(backend, "vulkan") == 0 &&
                (mare::engine::rhi::vulkan_present_out_of_date_probe(2) != 1 ||
                 rhi_check_errors("out-of-date presentation rebuild failure") != 1 ||
                 rhi_check_errors("out-of-date presentation rebuild failure cleared") != 0)) {
                std::fprintf(stderr, "Vulkan presentation rebuild failure status failed\n");
                result = 96;
            }
            if (result == 0 && mare::engine::rhi::vulkan_viewport_probe() != 1) {
                std::fprintf(stderr, "Vulkan viewport probe after swapchain recreation failed\n");
                result = 80;
            }
        }
        if (result == 0) {
            int w = 0, h = 0;
            window->framebuffer_size(&w, &h);
            if (rhi_frame_end() != RHI_FRAME_ERROR ||
                rhi_check_errors("frame end without begin") != 1 ||
                rhi_frame_begin(w, h, 0, 0, 0) != RHI_FRAME_READY ||
                rhi_frame_end() != RHI_FRAME_READY ||
                rhi_check_errors("frame end status") != 0) {
                std::fprintf(stderr, "%s frame end status contract failed\n", backend);
                result = 95;
            }
        }
#ifdef _WIN32
        if (result == 0 && test_vk_window_lifecycle) {
            HWND hwnd = static_cast<HWND>(window->native_window_handle());
            const unsigned long long before = present_count(backend);
            if (!hwnd) {
                std::fprintf(stderr, "Vulkan window has no Win32 handle\n");
                result = 92;
            } else {
                ShowWindow(hwnd, SW_MINIMIZE);
                window->poll();
            }
            if (hwnd && !IsIconic(hwnd)) {
                std::fprintf(stderr, "Vulkan window did not minimize\n");
                result = 92;
            } else if (hwnd) {
                int w = 0, h = 0;
                window->framebuffer_size(&w, &h);
                std::printf("Minimized framebuffer: %dx%d\n", w, h);
                const rhi_frame_result_t minimized = rhi_frame_begin(w, h, 0, 0, 0);
                if (minimized == RHI_FRAME_READY) rhi_frame_end();
                if ((w <= 0 || h <= 0) && minimized != RHI_FRAME_SKIPPED) {
                    std::fprintf(stderr, "Vulkan did not skip a zero-sized frame\n");
                    result = 92;
                } else if (minimized == RHI_FRAME_ERROR) {
                    std::fprintf(stderr, "Vulkan failed to begin a minimized frame\n");
                    result = 92;
                }
                if ((w <= 0 || h <= 0) && present_count(backend) != before) {
                    std::fprintf(stderr, "Vulkan presented a zero-sized frame\n");
                    result = 92;
                }
            }
            if (hwnd) {
                ShowWindow(hwnd, SW_RESTORE);
                window->poll();
            }
            if (hwnd && IsIconic(hwnd)) {
                std::fprintf(stderr, "Vulkan window did not restore\n");
                result = 92;
            }
            int w = 0, h = 0;
            window->framebuffer_size(&w, &h);
            if (w <= 0 || h <= 0) {
                std::fprintf(stderr, "Vulkan restored framebuffer has invalid size\n");
                result = 92;
            } else {
                const unsigned long long before_restored = present_count(backend);
                const rhi_frame_result_t restored = rhi_frame_begin(w, h, 0, 0, 0);
                if (restored == RHI_FRAME_READY) rhi_frame_end();
                if (restored != RHI_FRAME_READY || present_count(backend) != before_restored + 1 ||
                    before_restored < before || rhi_check_errors("window minimize/restore") != 0) {
                    std::fprintf(stderr, "Vulkan presentation after window restore failed\n");
                    result = 92;
                }
            }
        }
#endif
        if (result == 0 && std::strcmp(backend, "vulkan") == 0) {
            const unsigned long long before = present_count(backend);
            if (mare::engine::rhi::vulkan_swapchain_failure_probe() != 1 ||
                rhi_check_errors("injected swapchain failure") != 3 ||
                rhi_check_errors("injected swapchain failure cleared") != 0) {
                std::fprintf(stderr, "Vulkan swapchain failure reporting or recovery failed\n");
                result = 81;
            } else {
                int w = 0, h = 0;
                window->framebuffer_size(&w, &h);
                rhi_frame_begin(w, h, 0, 0, 0);
                rhi_frame_end();
                if (present_count(backend) != before + 1 ||
                    rhi_check_errors("after swapchain recovery") != 0) {
                    std::fprintf(stderr, "Vulkan presentation after swapchain recovery failed\n");
                    result = 81;
                }
            }
        }
        if (result == 0 && (std::strcmp(backend, "dx12") == 0 || std::strcmp(backend, "vulkan") == 0)) {
            rhi_mem_t baseline = rhi_memory();
            const rhi_target_t invalid_color = rhi_target_make(4, 4, RHI_FMT_DEPTH24, 0);
            const rhi_target_t invalid_format = rhi_target_make(4, 4, (rhi_format_t)-1, 0);
            const rhi_texture_t invalid_size = rhi_texture_make(0, 4, RHI_FMT_RGBA8, RHI_FILTER_NEAREST,
                                                                RHI_WRAP_CLAMP, nullptr);
            const rhi_texture_t invalid_texture = rhi_texture_make(4, 4, (rhi_format_t)-1, RHI_FILTER_NEAREST,
                                                                   RHI_WRAP_CLAMP, nullptr);
            const rhi_texture_t invalid_mips = rhi_texture_make(4, 4, RHI_FMT_DEPTH24, RHI_FILTER_MIPMAP,
                                                                RHI_WRAP_CLAMP, nullptr);
            const rhi_mem_t rejected_memory = rhi_memory();
            if (invalid_color.fbo || invalid_format.fbo || invalid_size.id || invalid_texture.id || invalid_mips.id ||
                rhi_check_errors("invalid texture and target creation") != 5 ||
                rhi_check_errors("resource creation errors cleared") != 0 ||
                baseline.targets != rejected_memory.targets || baseline.textures != rejected_memory.textures ||
                baseline.ntextures != rejected_memory.ntextures) {
                std::fprintf(stderr, "%s invalid target or texture creation was not reported safely\n", backend);
                result = 51;
            }
            rhi_target_t color_depth = rhi_target_make(16, 8, RHI_FMT_RGBA8, 1);
            rhi_target_t depth_only = rhi_target_depth_make(7, 5);
            rhi_mem_t created = rhi_memory();
            if (!color_depth.fbo || !color_depth.color.id || !color_depth.depth.id ||
                !depth_only.fbo || depth_only.color.id || !depth_only.depth.id ||
                created.targets != baseline.targets + (16 * 8 * 2 + 7 * 5) * 4 ||
                created.textures != baseline.textures || created.ntextures != baseline.ntextures) {
                std::fprintf(stderr, "%s target creation/accounting failed\n", backend);
                result = 51;
            } else {
                rhi_texture_t invalid_snapshot = {};
                rhi_target_begin(&color_depth, 0, 0, 0);
                rhi_target_resume(&color_depth);
                rhi_target_snapshot(&color_depth, &invalid_snapshot);
                rhi_backbuffer(desc.width, desc.height);
                if (rhi_check_errors("target operations outside frame") != 4 ||
                    rhi_check_errors("target operation errors cleared") != 0 || invalid_snapshot.id) {
                    std::fprintf(stderr, "%s did not report target operations outside a frame\n", backend);
                    result = 59;
                }
                const rhi_frame_result_t first_frame = rhi_frame_begin(desc.width, desc.height, 0, 0, 0);
                rhi_target_begin(&color_depth, 0.25f, 0.5f, 0.75f);
                rhi_target_t invalid_target = color_depth;
                invalid_target.fbo = UINT32_MAX;
                rhi_target_begin(&invalid_target, 1, 0, 0);
                rhi_target_resume(&invalid_target);
                rhi_target_clear_depth(&color_depth);
                rhi_target_snapshot(&invalid_target, &invalid_snapshot);
                const int invalid_depth_snapshot = rhi_target_snapshot_depth(&color_depth, nullptr);
                rhi_backbuffer(0, desc.height);
                rhi_target_free(&invalid_target);
                rhi_target_snapshot(&depth_only, &invalid_snapshot);
                rhi_texture_t target_owned_snapshot = color_depth.color;
                rhi_target_snapshot(&color_depth, &target_owned_snapshot);
                if (rhi_check_errors("invalid target operations") != 9 ||
                    rhi_check_errors("invalid target operation errors cleared") != 0 ||
                    invalid_depth_snapshot != 0 || invalid_target.fbo != UINT32_MAX || invalid_snapshot.id ||
                    target_owned_snapshot.id != color_depth.color.id) {
                    std::fprintf(stderr, "%s invalid target operation reporting or ownership failed\n", backend);
                    result = 59;
                }
                const rhi_frame_result_t nested_frame = rhi_frame_begin(desc.width, desc.height, 1, 0, 0);
                if (first_frame != RHI_FRAME_READY || nested_frame != RHI_FRAME_ERROR ||
                    rhi_check_errors("nested frame rejection") != 1 ||
                    rhi_check_errors("nested frame error cleared") != 0) {
                    std::fprintf(stderr, "%s nested frame was not rejected\n", backend);
                    result = 59;
                }
                const unsigned char invalid_pixel[] = {0, 0, 0, 0};
                rhi_texture_t owned = color_depth.color;
                rhi_texture_t invalid = owned;
                invalid.id = UINT32_MAX;
                const int rejected_update = rhi_texture_update_rect_checked(&owned, 15, 7, 2, 1, invalid_pixel);
                rhi_texture_update(&owned, nullptr);
                rhi_texture_update(&invalid, invalid_pixel);
                rhi_texture_destroy(&owned);
                rhi_texture_destroy(&invalid);
                if (rhi_check_errors("invalid texture operations") != 5 ||
                    rhi_check_errors("texture operation errors cleared") != 0 ||
                    rejected_update != 0 || owned.id != color_depth.color.id || invalid.id != UINT32_MAX) {
                    std::fprintf(stderr, "%s invalid texture operation reporting or ownership failed\n", backend);
                    result = 59;
                }
                const uint32_t rejected_depth[] = {0};
                rhi_texture_update_rect(&color_depth.color, 0, 0, 1, 1, invalid_pixel);
                rhi_texture_update_rect(&color_depth.depth, 0, 0, 1, 1, rejected_depth);
                if (rhi_check_errors("active target update rejection") != 2 ||
                    rhi_check_errors("active target update errors cleared") != 0) {
                    std::fprintf(stderr, "%s active target updates were not rejected\n", backend);
                    result = 59;
                }
                std::vector<float> rejected(7 * 5, -1.f);
                rhi_read_depth(&depth_only, rejected.data());
                if (rhi_check_errors("in-frame depth read rejection") != 1 ||
                    rhi_check_errors("depth read error cleared") != 0 ||
                    std::any_of(rejected.begin(), rejected.end(), [](float value) { return value != -1.f; })) {
                    std::fprintf(stderr, "%s in-frame depth read rejection not reported safely\n", backend);
                    result = 59;
                }
                rhi_target_clear_depth(&depth_only);
                rhi_target_snapshot(&depth_only, &invalid_snapshot);
                if (rhi_check_errors("missing snapshot attachment") != 1 ||
                    rhi_check_errors("snapshot attachment error cleared") != 0 || invalid_snapshot.id) {
                    std::fprintf(stderr, "%s missing snapshot attachment was not reported safely\n", backend);
                    result = 59;
                }
                rhi_target_resume(&color_depth);
                rhi_backbuffer(desc.width, desc.height);
                rhi_frame_end();
                rhi_read_depth(nullptr, rejected.data());
                if (rhi_check_errors("invalid depth read rejection") != 1 ||
                    rhi_check_errors("invalid depth read error cleared") != 0 ||
                    std::any_of(rejected.begin(), rejected.end(), [](float value) { return value != -1.f; })) {
                    std::fprintf(stderr, "%s invalid depth read rejection not reported safely\n", backend);
                    result = 59;
                }
                std::vector<unsigned char> color(16 * 8 * 4);
                std::vector<uint32_t> depth(16 * 8), shadow(7 * 5);
                if (!texture_readback(backend, &color_depth.color, color.data(), color.size()) ||
                    !texture_readback(backend, &color_depth.depth, (unsigned char *)depth.data(), depth.size() * 4) ||
                    !texture_readback(backend, &depth_only.depth, (unsigned char *)shadow.data(), shadow.size() * 4)) {
                    std::fprintf(stderr, "%s target readback failed\n", backend);
                    result = 52;
                } else {
                    for (size_t i = 0; i < depth.size(); ++i) {
                        if (color[i * 4] < 63 || color[i * 4] > 64 ||
                            color[i * 4 + 1] < 127 || color[i * 4 + 1] > 128 ||
                            color[i * 4 + 2] < 191 || color[i * 4 + 2] > 192 ||
                            color[i * 4 + 3] != 255 || depth[i] != UINT32_MAX) {
                            std::fprintf(stderr, "%s target clear/resume contents incorrect\n", backend);
                            result = 53;
                            break;
                        }
                    }
                    for (uint32_t value : shadow) if (value != UINT32_MAX) {
                        std::fprintf(stderr, "%s depth-only target clear incorrect\n", backend);
                        result = 54;
                        break;
                    }
                    std::vector<uint32_t> input(shadow.size());
                    for (size_t i = 0; i < input.size(); ++i)
                        input[i] = (uint32_t)((uint64_t)i * UINT32_MAX / (input.size() - 1));
                    rhi_texture_update(&depth_only.depth, input.data());
                    std::vector<float> depths(input.size() + 2, -1.0f);
                    rhi_read_depth(&depth_only, depths.data() + 1);
                    for (size_t i = 0; i < input.size(); ++i) {
                        const float expected = (float)((double)input[i] / 4294967295.0);
                        if (std::abs(depths[i + 1] - expected) > 0.000001f) result = 59;
                    }
                    if (depths.front() != -1.0f || depths.back() != -1.0f ||
                        rhi_check_errors("depth target readback") != 0) result = 59;
                    if (result == 59)
                        std::fprintf(stderr, "%s game RHI depth target readback failed\n", backend);
                }
            }
            rhi_target_free(&color_depth);
            rhi_target_free(&depth_only);
            rhi_mem_t freed = rhi_memory();
            if (color_depth.fbo || depth_only.fbo || freed.targets != baseline.targets ||
                freed.textures != baseline.textures || freed.ntextures != baseline.ntextures) {
                std::fprintf(stderr, "%s target cleanup/accounting failed\n", backend);
                result = 55;
            }
            if (!result) {
                for (rhi_format_t format : {RHI_FMT_RGBA16F, RHI_FMT_R32F}) {
                    rhi_target_t target = rhi_target_make(3, 2, format, 0);
                    if (!target.fbo || !target.color.id || target.depth.id) {
                        std::fprintf(stderr, "%s HDR target creation failed for format %d\n", backend, format);
                        result = 56;
                    } else {
                        rhi_frame_begin(desc.width, desc.height, 0, 0, 0);
                        rhi_target_begin(&target, 0.5f, 0.25f, 0.75f);
                        rhi_frame_end();
                        rhi_frame_begin(desc.width, desc.height, 0, 0, 0);
                        rhi_target_resume(&target);
                        rhi_frame_end();
                        unsigned char contents[3 * 2 * 8] = {};
                        const size_t bpp = format == RHI_FMT_RGBA16F ? 8 : 4;
                        if (!texture_readback(backend, &target.color, contents, 3 * 2 * bpp)) {
                            result = 57;
                        } else {
                            const uint16_t half[] = {0x3800, 0x3400, 0x3a00, 0x3c00};
                            const float scalar = 0.5f;
                            const void *expected = format == RHI_FMT_RGBA16F ? (const void *)half : (const void *)&scalar;
                            for (int i = 0; i < 6; ++i)
                                if (std::memcmp(contents + i * bpp, expected, bpp)) result = 57;
                        }
                        if (result) std::fprintf(stderr, "%s HDR target contents failed for format %d\n", backend, format);
                    }
                    rhi_target_free(&target);
                    if (target.fbo || rhi_memory().targets != baseline.targets) result = 58;
                    if (result) break;
                }
            }
            if (!result) {
                rhi_frame_begin(desc.width, desc.height, 0, 0, 0);
                rhi_target_t target = rhi_target_make(4, 3, RHI_FMT_RGBA8, 1);
                if (target.fbo) rhi_target_begin(&target, 0.25f, 0.5f, 0.75f);
                rhi_target_t shadow = rhi_target_depth_make(4, 3);
                if (!target.fbo || !shadow.fbo) {
                    std::fprintf(stderr, "%s in-frame target creation failed\n", backend);
                    result = 60;
                } else {
                    rhi_target_clear_depth(&shadow);
                    rhi_target_resume(&target);
                    rhi_backbuffer(desc.width, desc.height);
                }
                rhi_frame_end();
                if (!result) {
                    unsigned char color[4 * 3 * 4] = {};
                    float depth[4 * 3] = {};
                    if (!texture_readback(backend, &target.color, color, sizeof color)) result = 61;
                    rhi_read_depth(&shadow, depth);
                    for (int i = 0; i < 12; ++i) {
                        if (color[i * 4] < 63 || color[i * 4] > 64 ||
                            color[i * 4 + 1] < 127 || color[i * 4 + 1] > 128 ||
                            color[i * 4 + 2] < 191 || color[i * 4 + 2] > 192 ||
                            color[i * 4 + 3] != 255 || depth[i] != 1.f) result = 61;
                    }
                    if (result) std::fprintf(stderr, "%s in-frame target contents failed\n", backend);
                }
                rhi_target_free(&target);
                rhi_target_free(&shadow);
                if (rhi_memory().targets != baseline.targets) {
                    std::fprintf(stderr, "%s in-frame target cleanup failed\n", backend);
                    result = 62;
                }
            }
            if (!result) {
                rhi_texture_t color_copy = {}, depth_copy = {};
                for (int pass = 0; pass < 4 && !result; ++pass) {
                    const int width = pass >= 2 ? 3 : 4, height = 3;
                    const bool rgb = pass == 3;
                    const size_t channels = rgb ? 3 : 4;
                    rhi_target_t target = rhi_target_make(width, height, rgb ? RHI_FMT_RGB8 : RHI_FMT_RGBA8, 1);
                    if (!target.fbo) {
                        std::fprintf(stderr, "%s snapshot target creation failed\n", backend);
                        result = 76;
                        break;
                    }
                    rhi_frame_begin(desc.width, desc.height, 0, 0, 0);
                    rhi_target_begin(&target, pass == 1 ? 0.75f : 0.25f, 0.5f, 0.75f);
                    rhi_backbuffer(desc.width, desc.height);
                    rhi_frame_end();
                    std::vector<uint32_t> expected_depth((size_t)width * height);
                    for (size_t i = 0; i < expected_depth.size(); ++i)
                        expected_depth[i] = (uint32_t)((uint64_t)i * UINT32_MAX / (expected_depth.size() - 1));
                    rhi_texture_update(&target.depth, expected_depth.data());
                    rhi_frame_begin(desc.width, desc.height, 0, 0, 0);
                    rhi_target_resume(&target);
                    rhi_target_snapshot(&target, &color_copy);
                    const int depth_snapshot_ok = rhi_target_snapshot_depth(&target, &depth_copy);
                    rhi_target_begin(&target, 1.f, 0.f, 0.f);
                    rhi_backbuffer(desc.width, desc.height);
                    rhi_frame_end();
                    std::vector<unsigned char> color((size_t)width * height * channels);
                    std::vector<uint32_t> depth((size_t)width * height);
                    if (!depth_snapshot_ok || !color_copy.id || !depth_copy.id || color_copy.w != width || color_copy.fmt != target.color.fmt ||
                        depth_copy.w != width ||
                        !texture_readback(backend, &color_copy, color.data(), color.size()) ||
                        !texture_readback(backend, &depth_copy, (unsigned char *)depth.data(), depth.size() * 4)) {
                        std::fprintf(stderr, "%s snapshot readback failed\n", backend);
                        result = 77;
                    } else {
                        for (size_t i = 0; i < depth.size(); ++i) {
                            const unsigned red = pass == 1 ? 191 : 63;
                            // The diagnostic texture readback is in native image order, not RHI depth order.
                            const size_t source = ((size_t)height - 1 - i / width) * width + i % width;
                            const uint32_t expected = expected_depth[source];
                            const uint64_t delta = depth[i] > expected
                                ? (uint64_t)depth[i] - expected
                                : (uint64_t)expected - depth[i];
                            if (color[i * channels] < red || color[i * channels] > red + 1 ||
                                color[i * channels + 1] < 127 || color[i * channels + 1] > 128 ||
                                color[i * channels + 2] < 191 || color[i * channels + 2] > 192 ||
                                (!rgb && color[i * channels + 3] != 255) || delta > 256) {
                                std::fprintf(stderr, "%s snapshot contents failed\n", backend);
                                result = 78;
                                break;
                            }
                        }
                    }
                    rhi_target_free(&target);
                }
                rhi_texture_destroy(&color_copy);
                rhi_texture_destroy(&depth_copy);
                for (int i = 0; i < 4; ++i) {
                    rhi_frame_begin(desc.width, desc.height, 0, 0, 0);
                    rhi_frame_end();
                }
                const rhi_mem_t freed = rhi_memory();
                if (freed.targets != baseline.targets || freed.textures != baseline.textures ||
                    freed.ntextures != baseline.ntextures) {
                    std::fprintf(stderr, "%s snapshot cleanup failed\n", backend);
                    result = 79;
                }
            }
            if (!result) {
                for (int i = 0; i < 6 && !result; ++i) {
                    rhi_frame_begin(desc.width, desc.height, 0, 0, 0);
                    rhi_target_t target = rhi_target_make(4, 3, RHI_FMT_RGBA8, 1);
                    rhi_target_t shadow = rhi_target_depth_make(4, 3);
                    if (!target.fbo || !shadow.fbo) {
                        std::fprintf(stderr, "%s deferred target creation failed\n", backend);
                        result = 63;
                    } else {
                        rhi_target_begin(&target, 0.25f, 0.5f, 0.75f);
                        rhi_target_clear_depth(&shadow);
                        rhi_target_free(&target);
                        rhi_target_free(&shadow);
                        if (target.fbo || shadow.fbo || rhi_memory().targets < baseline.targets + 4 * 3 * 12) {
                            std::fprintf(stderr, "%s deferred target retirement failed\n", backend);
                            result = 64;
                        }
                    }
                    rhi_frame_end();
                }
                for (int i = 0; i < 4; ++i) {
                    rhi_frame_begin(desc.width, desc.height, 0, 0, 0);
                    rhi_frame_end();
                }
                if (rhi_memory().targets != baseline.targets) {
                    std::fprintf(stderr, "%s deferred target collection failed\n", backend);
                    result = 65;
                }
            }
            if (!result) {
                const unsigned char pixels[4 * 4 * 4] = {};
                rhi_texture_t color = rhi_texture_make(4, 4, RHI_FMT_RGBA8, RHI_FILTER_MIPMAP,
                                                       RHI_WRAP_CLAMP, pixels);
                rhi_texture_t rgb = rhi_texture_make(4, 4, RHI_FMT_RGB8, RHI_FILTER_NEAREST,
                                                     RHI_WRAP_CLAMP, pixels);
                rhi_texture_t depth = rhi_texture_make(4, 4, RHI_FMT_DEPTH24, RHI_FILTER_NEAREST,
                                                       RHI_WRAP_CLAMP, nullptr);
                const rhi_mem_t allocated = rhi_memory();
                if (!color.id || !rgb.id || !depth.id || allocated.ntextures != baseline.ntextures + 3) {
                    std::fprintf(stderr, "%s deferred texture creation failed\n", backend);
                    result = 67;
                } else {
                    rhi_frame_begin(desc.width, desc.height, 0, 0, 0);
                    rhi_texture_destroy(&color);
                    rhi_texture_destroy(&rgb);
                    rhi_texture_destroy(&depth);
                    const rhi_mem_t retired = rhi_memory();
                    if (color.id || rgb.id || depth.id || retired.ntextures != allocated.ntextures ||
                        retired.textures != allocated.textures) {
                        std::fprintf(stderr, "%s deferred texture retirement failed\n", backend);
                        result = 68;
                    }
                    rhi_frame_end();
                    for (int i = 0; i < 4; ++i) {
                        rhi_frame_begin(desc.width, desc.height, 0, 0, 0);
                        rhi_frame_end();
                    }
                    const rhi_mem_t freed_textures = rhi_memory();
                    if (freed_textures.ntextures != baseline.ntextures ||
                        freed_textures.textures != baseline.textures) {
                        std::fprintf(stderr, "%s deferred texture collection failed\n", backend);
                        result = 69;
                    }
                }
                rhi_texture_destroy(&color);
                rhi_texture_destroy(&rgb);
                rhi_texture_destroy(&depth);
            }
        }
        if (result == 0 && (std::strcmp(backend, "dx12") == 0 || std::strcmp(backend, "vulkan") == 0)) {
            const rhi_mem_t baseline = rhi_memory();
            unsigned char pixels[4 * 3 * 3];
            for (size_t i = 0; i < sizeof pixels; ++i) pixels[i] = (unsigned char)(i * 3);
            const unsigned char patch[] = {201, 202, 203, 204, 205, 206};
            unsigned char expected[sizeof pixels];
            std::memcpy(expected, pixels, sizeof pixels);
            std::memcpy(expected + (1 * 4 + 1) * 3, patch, sizeof patch);
            unsigned char initial[sizeof pixels] = {};
            rhi_target_t target = rhi_target_make(4, 3, RHI_FMT_RGBA8, 0);
            rhi_frame_begin(desc.width, desc.height, 0, 0, 0);
            rhi_target_begin(&target, 0.25f, 0.5f, 0.75f);
            rhi_texture_t texture = rhi_texture_make(4, 3, RHI_FMT_RGB8, RHI_FILTER_LINEAR,
                                                     RHI_WRAP_CLAMP, initial);
            rhi_texture_update(&texture, pixels);
            const int accepted_update = rhi_texture_update_rect_checked(&texture, 1, 1, 2, 1, patch);
            rhi_texture_t retired = rhi_texture_make(4, 3, RHI_FMT_RGB8, RHI_FILTER_NEAREST,
                                                     RHI_WRAP_CLAMP, pixels);
            const uint32_t depth_values[] = {0, UINT32_MAX / 4, UINT32_MAX / 2, UINT32_MAX};
            const uint32_t depth_patch[] = {UINT32_MAX / 3, (uint32_t)(UINT32_MAX * 2ull / 3)};
            const uint32_t depth_expected[] = {0, depth_patch[0], UINT32_MAX / 2, depth_patch[1]};
            rhi_texture_t depth = rhi_texture_make(2, 2, RHI_FMT_DEPTH24, RHI_FILTER_NEAREST,
                                                   RHI_WRAP_CLAMP, depth_values);
            rhi_texture_update_rect(&depth, 1, 0, 1, 2, depth_patch);
            rhi_texture_destroy(&retired);
            rhi_frame_end();
            unsigned char actual[sizeof pixels] = {};
            uint32_t depth_actual[4] = {};
            unsigned char target_actual[4 * 3 * 4] = {};
            if (!target.fbo || !texture.id || !depth.id || retired.id || !accepted_update ||
                !texture_readback(backend, &texture, actual, sizeof actual) ||
                std::memcmp(actual, expected, sizeof pixels) != 0 ||
                !texture_readback(backend, &depth, (unsigned char *)depth_actual, sizeof depth_actual) ||
                !texture_readback(backend, &target.color, target_actual, sizeof target_actual)) {
                std::fprintf(stderr, "%s in-frame texture upload/readback failed\n", backend);
                result = 81;
            }
            for (size_t i = 0; i < sizeof target_actual; i += 4) {
                if (target_actual[i] < 63 || target_actual[i] > 64 ||
                    target_actual[i + 1] < 127 || target_actual[i + 1] > 128 ||
                    target_actual[i + 2] < 191 || target_actual[i + 2] > 192 ||
                    target_actual[i + 3] != 255) {
                    std::fprintf(stderr, "%s target contents lost during in-frame upload\n", backend);
                    result = 81;
                    break;
                }
            }
            for (size_t i = 0; i < 4; ++i) {
                const uint64_t a = depth_actual[i], b = depth_expected[i];
                if ((a > b ? a - b : b - a) > 256) {
                    std::fprintf(stderr, "%s in-frame depth upload/readback failed\n", backend);
                    result = 81;
                }
            }
            for (int frame = 0; frame < 6; ++frame) {
                for (size_t i = 0; i < sizeof pixels; ++i)
                    pixels[i] = (unsigned char)(frame * 17 + i);
                rhi_frame_begin(desc.width, desc.height, 0, 0, 0);
                rhi_texture_update(&texture, pixels);
                rhi_frame_end();
            }
            if (!texture_readback(backend, &texture, actual, sizeof actual) ||
                std::memcmp(actual, pixels, sizeof pixels) != 0) {
                std::fprintf(stderr, "%s repeated in-frame texture uploads failed\n", backend);
                result = 81;
            }
            rhi_texture_destroy(&texture);
            rhi_texture_destroy(&depth);
            rhi_target_free(&target);
            for (int i = 0; i < 4; ++i) {
                rhi_frame_begin(desc.width, desc.height, 0, 0, 0);
                rhi_frame_end();
            }
            const rhi_mem_t after = rhi_memory();
            if (after.textures != baseline.textures || after.ntextures != baseline.ntextures ||
                after.targets != baseline.targets || after.buffers != baseline.buffers ||
                after.nbuffers != baseline.nbuffers) {
                std::fprintf(stderr, "%s in-frame texture retirement failed\n", backend);
                result = 82;
            }
        }
        if (result == 0 && (std::strcmp(backend, "dx12") == 0 || std::strcmp(backend, "vulkan") == 0)) {
            const int width = 67, height = 5;
            std::vector<uint32_t> expected((size_t)width * height, UINT32_MAX / 4);
            std::vector<uint32_t> actual(expected.size());
            rhi_texture_t depth = rhi_texture_make(width, height, RHI_FMT_DEPTH24, RHI_FILTER_NEAREST,
                                                    RHI_WRAP_CLAMP, expected.data());
            for (int frame = 0; frame < 5; ++frame) {
                uint32_t patch[] = {0, UINT32_MAX, UINT32_MAX / 2, UINT32_MAX / 3,
                                    UINT32_MAX / 4, (uint32_t)(UINT32_MAX * 2ull / 3)};
                patch[0] = (uint32_t)frame * (UINT32_MAX / 8);
                const uint32_t overlap[] = {UINT32_MAX / 2, UINT32_MAX};
                rhi_frame_begin(desc.width, desc.height, 0, 0, 0);
                rhi_texture_update_rect(&depth, 63, 1, 3, 2, patch);
                rhi_texture_update_rect(&depth, 64, 2, 2, 1, overlap);
                rhi_frame_end();
                for (int row = 0; row < 2; ++row)
                    std::memcpy(expected.data() + (row + 1) * width + 63, patch + row * 3, 3 * sizeof(uint32_t));
                std::memcpy(expected.data() + 2 * width + 64, overlap, sizeof overlap);
            }
            if (!depth.id || !texture_readback(backend, &depth,
                reinterpret_cast<unsigned char *>(actual.data()), actual.size() * sizeof(uint32_t))) {
                std::fprintf(stderr, "%s repeated partial depth upload readback failed\n", backend);
                result = 91;
            } else {
                for (size_t i = 0; i < actual.size(); ++i) {
                    const uint64_t a = actual[i], b = expected[i];
                    if ((a > b ? a - b : b - a) > 256) {
                        std::fprintf(stderr, "%s partial depth patch mismatch at %zu\n", backend, i);
                        result = 91;
                        break;
                    }
                }
            }
            if (rhi_check_errors("in-frame partial depth uploads") != 0) result = 91;
            rhi_texture_destroy(&depth);

            rhi_target_t target = rhi_target_depth_make(4, 4);
            rhi_frame_begin(desc.width, desc.height, 0, 0, 0);
            rhi_target_clear_depth(&target);
            const uint32_t target_patch[] = {0, UINT32_MAX / 2};
            rhi_texture_update_rect(&target.depth, 0, 0, 1, 1, target_patch);
            if (rhi_check_errors("active depth target patch rejection") != 1 ||
                rhi_check_errors("active depth target patch rejection cleared") != 0) {
                std::fprintf(stderr, "%s active depth target patch was not rejected\n", backend);
                result = 91;
            }
            rhi_backbuffer(desc.width, desc.height);
            rhi_texture_update_rect(&target.depth, 2, 1, 2, 1, target_patch);
            rhi_frame_end();
            uint32_t target_values[16] = {};
            if (!target.fbo || !texture_readback(backend, &target.depth,
                reinterpret_cast<unsigned char *>(target_values), sizeof target_values)) {
                std::fprintf(stderr, "%s depth target partial upload readback failed\n", backend);
                result = 91;
            } else {
                for (int i = 0; i < 16; ++i) {
                    uint32_t wanted = i == 10 ? target_patch[0] : i == 11 ? target_patch[1] : UINT32_MAX;
                    uint64_t a = target_values[i], b = wanted;
                    if ((a > b ? a - b : b - a) > 256) {
                        std::fprintf(stderr, "%s depth target partial patch mismatch at %d\n", backend, i);
                        result = 91;
                        break;
                    }
                }
            }
            if (rhi_check_errors("in-frame depth target patch") != 0) result = 91;
            rhi_target_free(&target);

            depth = rhi_texture_make(width, height, RHI_FMT_DEPTH24, RHI_FILTER_NEAREST,
                                     RHI_WRAP_CLAMP, expected.data());
            rhi_frame_begin(desc.width, desc.height, 0, 0, 0);
            rhi_texture_update_rect(&depth, 63, 1, 2, 1, target_patch);
            rhi_texture_destroy(&depth);
            rhi_frame_end();
            if (depth.id || rhi_check_errors("retired partial depth upload") != 0) result = 91;
        }
        if (result == 0 && (std::strcmp(backend, "vulkan") == 0 || std::strcmp(backend, "dx12") == 0)) {
            for (rhi_format_t format : {RHI_FMT_RGBA8, RHI_FMT_SRGB8_A8}) {
                unsigned char white[4 * 4 * 4], black[2 * 4 * 4] = {};
                std::memset(white, 255, sizeof white);
                for (int i = 0; i < 8; ++i) black[i * 4 + 3] = 255;
                rhi_target_t target = rhi_target_make(4, 4, RHI_FMT_RGBA8, 1);
                rhi_texture_t snapshot = {};
                rhi_frame_begin(desc.width, desc.height, 0, 0, 0);
                rhi_target_begin(&target, 0.25f, 0.5f, 0.75f);
                rhi_texture_t texture = rhi_texture_make(4, 4, format, RHI_FILTER_MIPMAP,
                                                         RHI_WRAP_CLAMP, white);
                rhi_texture_update_rect(&texture, 0, 0, 2, 4, black);
                rhi_target_snapshot(&target, &snapshot);
                rhi_frame_end();
                unsigned char mip[4] = {};
                unsigned char target_pixels[4 * 4 * 4] = {};
                const int expected = format == RHI_FMT_SRGB8_A8 ? 188 : 128;
                if (!target.fbo || !snapshot.id ||
                    !texture_readback(backend, &snapshot, target_pixels, sizeof target_pixels) ||
                    !texture.id || !texture_mip_readback(backend, &texture, 2, mip, sizeof mip) ||
                    mip[0] < expected - 2 || mip[0] > expected + 2 ||
                    mip[1] < expected - 2 || mip[1] > expected + 2 ||
                    mip[2] < expected - 2 || mip[2] > expected + 2 || mip[3] != 255) {
                    std::fprintf(stderr, "%s in-frame mip generation failed for format %d\n", backend, format);
                    result = 83;
                }
                for (size_t i = 0; i < sizeof target_pixels; i += 4) {
                    if (target_pixels[i] < 63 || target_pixels[i] > 64 ||
                        target_pixels[i + 1] < 127 || target_pixels[i + 1] > 128 ||
                        target_pixels[i + 2] < 191 || target_pixels[i + 2] > 192 ||
                        target_pixels[i + 3] != 255) {
                        std::fprintf(stderr, "%s mip pass disturbed active target\n", backend);
                        result = 83;
                        break;
                    }
                }
                for (int frame = 0; frame < 3; ++frame) {
                    rhi_frame_begin(desc.width, desc.height, 0, 0, 0);
                    rhi_texture_update(&texture, white);
                    rhi_frame_end();
                }
                if (!texture_mip_readback(backend, &texture, 2, mip, sizeof mip) ||
                    mip[0] != 255 || mip[1] != 255 || mip[2] != 255 || mip[3] != 255) {
                    std::fprintf(stderr, "%s repeated in-frame mip regeneration failed\n", backend);
                    result = 83;
                }
                rhi_texture_destroy(&texture);
                rhi_texture_destroy(&snapshot);
                rhi_target_free(&target);
                if (result) break;
            }
            if (!result) {
                float values[15];
                for (int y = 0; y < 5; ++y)
                    for (int x = 0; x < 3; ++x) values[y * 3 + x] = (float)(y * 10 + x);
                rhi_frame_begin(desc.width, desc.height, 0, 0, 0);
                rhi_texture_t texture = rhi_texture_make(3, 5, RHI_FMT_R32F, RHI_FILTER_MIPMAP,
                                                         RHI_WRAP_CLAMP, nullptr);
                rhi_frame_end();
                float mip = -1.f;
                if (!texture.id || (std::strcmp(backend, "vulkan") == 0 &&
                    (!texture_mip_readback(backend, &texture, 2, (unsigned char *)&mip, sizeof mip) ||
                     mip != 0.f))) {
                    std::fprintf(stderr, "%s in-frame empty mip initialization failed\n", backend);
                    result = 84;
                }
                rhi_frame_begin(desc.width, desc.height, 0, 0, 0);
                rhi_texture_update(&texture, values);
                rhi_frame_end();
                if (!texture_mip_readback(backend, &texture, 2, (unsigned char *)&mip, sizeof mip) ||
                    mip < 20.99f || mip > 21.01f) {
                    std::fprintf(stderr, "%s in-frame non-power-of-two mip failed (%f)\n", backend, mip);
                    result = 84;
                }
                rhi_texture_destroy(&texture);
            }
        }
        if (result == 0 && std::strcmp(backend, "dx12") == 0) {
            for (int i = 0; i < 4; ++i) {
                rhi_frame_begin(desc.width, desc.height, 0, 0, 0);
                rhi_frame_end();
            }
            const rhi_mem_t baseline = rhi_memory();
            unsigned char pixels[8 * 8 * 4];
            std::memset(pixels, 255, sizeof pixels);
            for (int frame = 0; frame < 6; ++frame) {
                rhi_frame_begin(desc.width, desc.height, 0, 0, 0);
                rhi_texture_t texture = rhi_texture_make(8, 8, RHI_FMT_RGBA8, RHI_FILTER_MIPMAP,
                                                         RHI_WRAP_CLAMP, pixels);
                if (!texture.id) {
                    std::fprintf(stderr, "DX12 shader-referenced texture creation failed\n");
                    result = 85;
                } else {
                    rhi_texture_update(&texture, pixels);
                    rhi_texture_destroy(&texture);
                    const rhi_mem_t retired = rhi_memory();
                    if (texture.id || retired.ntextures <= baseline.ntextures ||
                        retired.textures <= baseline.textures) {
                        std::fprintf(stderr, "DX12 shader-referenced texture was not deferred\n");
                        result = 85;
                    }
                }
                rhi_frame_end();
            }
            for (int i = 0; i < 4; ++i) {
                rhi_frame_begin(desc.width, desc.height, 0, 0, 0);
                rhi_frame_end();
            }
            const rhi_mem_t after = rhi_memory();
            if (after.ntextures != baseline.ntextures || after.textures != baseline.textures) {
                std::fprintf(stderr, "DX12 shader-referenced texture retirement leaked\n");
                result = 85;
            }
        }
        if (result == 0 && (std::strcmp(backend, "vulkan") == 0 || std::strcmp(backend, "dx12") == 0)) {
            const unsigned char pixels[] = {1, 2, 3, 4, 5, 6, 7, 8,
                                            9, 10, 11, 12, 13, 14, 15, 16};
            const unsigned char patch[] = {101, 102, 103, 104};
            unsigned char actual[sizeof pixels] = {};
            unsigned char expected[sizeof pixels];
            std::memcpy(expected, pixels, sizeof pixels);
            std::memcpy(expected + 12, patch, sizeof patch);
            rhi_mem_t baseline = rhi_memory();
            if (result == 0) {
                const int width = 67, height = 3;
                std::vector<uint32_t> pixels(width * height), actual(pixels.size());
                for (rhi_filter_t filter : {RHI_FILTER_NEAREST, RHI_FILTER_LINEAR}) {
                    for (size_t i = 0; i < pixels.size(); ++i)
                        pixels[i] = (uint32_t)((uint64_t)i * UINT32_MAX / (pixels.size() - 1));
                    rhi_texture_t texture = rhi_texture_make(width, height, RHI_FMT_DEPTH24, filter,
                                                             RHI_WRAP_CLAMP, pixels.data());
                    rhi_mem_t created = rhi_memory();
                    auto matches = [&]() {
                        if (!texture_readback(backend, &texture, (unsigned char *)actual.data(), actual.size() * 4))
                            return false;
                        for (size_t i = 0; i < pixels.size(); ++i) {
                            uint64_t a = actual[i], b = pixels[i];
                            if ((a > b ? a - b : b - a) > 256) return false;
                        }
                        return true;
                    };
                    if (!texture.id || created.ntextures != baseline.ntextures + 1 ||
                        created.textures != baseline.textures + pixels.size() * 4 || !matches()) {
                        std::fprintf(stderr, "%s depth texture creation/readback failed\n", backend);
                        result = 45;
                    } else {
                        const uint32_t patch[] = {0, UINT32_MAX, UINT32_MAX / 4, UINT32_MAX / 2};
                        rhi_texture_update_rect(&texture, 63, 1, 2, 2, patch);
                        for (int row = 0; row < 2; ++row)
                            std::memcpy(pixels.data() + (row + 1) * width + 63, patch + row * 2, 2 * sizeof(uint32_t));
                        if (!matches()) {
                            std::fprintf(stderr, "%s depth texture rectangle update failed\n", backend);
                            result = 46;
                        }
                        std::fill(pixels.begin(), pixels.end(), UINT32_MAX / 3);
                        rhi_texture_update(&texture, pixels.data());
                        if (!matches()) {
                            std::fprintf(stderr, "%s depth texture full update failed\n", backend);
                            result = 47;
                        }
                    }
                    rhi_texture_destroy(&texture);
                    rhi_mem_t freed = rhi_memory();
                    if (texture.id || freed.ntextures != baseline.ntextures || freed.textures != baseline.textures) {
                        std::fprintf(stderr, "%s depth texture cleanup failed\n", backend);
                        result = 48;
                    }
                    if (result) break;
                }
            }
            if (result == 0) {
                rhi_texture_t texture = rhi_texture_make(3, 2, RHI_FMT_DEPTH24, RHI_FILTER_NEAREST,
                                                         RHI_WRAP_CLAMP, nullptr);
                const uint32_t values[] = {0, 1, 0x7fffffffu, 0x80000000u, 0xfffffffeu, UINT32_MAX};
                uint32_t actual[6] = {};
                if (!texture.id) {
                    std::fprintf(stderr, "%s empty depth texture creation failed\n", backend);
                    result = 49;
                } else {
                    rhi_texture_update(&texture, values);
                    if (!texture_readback(backend, &texture, (unsigned char *)actual, sizeof actual)) {
                        result = 49;
                    } else {
                        for (size_t i = 0; i < 6; ++i) {
                            uint64_t a = actual[i], b = values[i];
                            if ((a > b ? a - b : b - a) > 256) result = 49;
                        }
                    }
                    if (result) std::fprintf(stderr, "%s depth boundary values failed\n", backend);
                }
                rhi_texture_destroy(&texture);
                rhi_mem_t freed = rhi_memory();
                if (texture.id || freed.ntextures != baseline.ntextures || freed.textures != baseline.textures) {
                    std::fprintf(stderr, "%s empty depth texture cleanup failed\n", backend);
                    result = 50;
                }
            }
            const rhi_format_t formats[] = {RHI_FMT_RGBA8, RHI_FMT_SRGB8_A8};
            for (rhi_format_t format : formats) {
                rhi_texture_t texture = rhi_texture_make(2, 2, format,
                    format == RHI_FMT_RGBA8 ? RHI_FILTER_LINEAR : RHI_FILTER_NEAREST,
                    format == RHI_FMT_RGBA8 ? RHI_WRAP_REPEAT : RHI_WRAP_CLAMP, pixels);
                rhi_mem_t created = rhi_memory();
                if (!texture.id || created.ntextures != baseline.ntextures + 1 ||
                    created.textures != baseline.textures + sizeof pixels ||
                    !texture_readback(backend, &texture, actual, sizeof actual) ||
                    std::memcmp(actual, pixels, sizeof pixels)) {
                    std::fprintf(stderr, "%s texture upload/readback failed\n", backend);
                    result = 19;
                } else {
                    rhi_texture_update_rect(&texture, 1, 1, 1, 1, patch);
                    if (!texture_readback(backend, &texture, actual, sizeof actual) ||
                        std::memcmp(actual, expected, sizeof expected)) {
                        std::fprintf(stderr, "%s texture rectangle update failed\n", backend);
                        result = 20;
                    }
                    rhi_texture_update(&texture, pixels);
                    if (!texture_readback(backend, &texture, actual, sizeof actual) ||
                        std::memcmp(actual, pixels, sizeof pixels)) {
                        std::fprintf(stderr, "%s texture full update failed\n", backend);
                        result = 21;
                    }
                }
                rhi_texture_destroy(&texture);
                rhi_mem_t freed = rhi_memory();
                if (texture.id || freed.ntextures != baseline.ntextures || freed.textures != baseline.textures) {
                    std::fprintf(stderr, "%s texture cleanup failed\n", backend);
                    result = 22;
                }
                if (result != 0) break;
            }
            if (result == 0) {
                const int width = 67, height = 3;
                std::vector<unsigned char> original(width * height * 4);
                std::vector<unsigned char> actual_large(original.size());
                for (size_t i = 0; i < original.size(); ++i)
                    original[i] = (unsigned char)((i * 37 + 11) & 255);
                rhi_texture_t texture = rhi_texture_make(width, height, RHI_FMT_RGBA8,
                                                         RHI_FILTER_NEAREST, RHI_WRAP_CLAMP, original.data());
                if (!texture.id || !texture_readback(backend, &texture, actual_large.data(), actual_large.size()) ||
                    actual_large != original) {
                    std::fprintf(stderr, "%s multi-row texture upload/readback failed\n", backend);
                    result = 23;
                } else {
                    const unsigned char block[] = {
                        31, 32, 33, 34, 41, 42, 43, 44,
                        51, 52, 53, 54, 61, 62, 63, 64
                    };
                    for (int row = 0; row < 2; ++row)
                        std::memcpy(original.data() + ((row + 1) * width + 63) * 4, block + row * 8, 8);
                    rhi_texture_update_rect(&texture, 63, 1, 2, 2, block);
                    if (!texture_readback(backend, &texture, actual_large.data(), actual_large.size()) ||
                        actual_large != original) {
                        std::fprintf(stderr, "%s multi-row texture rectangle update failed\n", backend);
                        result = 24;
                    }
                }
                rhi_texture_destroy(&texture);
                rhi_mem_t freed = rhi_memory();
                if (texture.id || freed.ntextures != baseline.ntextures || freed.textures != baseline.textures) {
                    std::fprintf(stderr, "%s multi-row texture cleanup failed\n", backend);
                    result = 25;
                }
            }
            if (result == 0) {
                const rhi_format_t formats[] = {RHI_FMT_RGBA8, RHI_FMT_SRGB8_A8, RHI_FMT_RGB8, RHI_FMT_SRGB8};
                for (rhi_format_t format : formats) {
                    const bool rgb = format == RHI_FMT_RGB8 || format == RHI_FMT_SRGB8;
                    const bool srgb = format == RHI_FMT_SRGB8 || format == RHI_FMT_SRGB8_A8;
                    const int channels = rgb ? 3 : 4;
                    unsigned char pixels[4 * 4 * 4] = {};
                    for (int i = 0; i < 16; ++i) {
                        const unsigned char color = (i % 2) ? 255 : 0;
                        for (int c = 0; c < 3; ++c) pixels[i * channels + c] = color;
                        if (!rgb) pixels[i * channels + 3] = 255;
                    }
                    rhi_texture_t texture = rhi_texture_make(4, 4, format, RHI_FILTER_MIPMAP,
                                                             RHI_WRAP_REPEAT, pixels);
                    rhi_mem_t created = rhi_memory();
                    unsigned char mip[4 * 4] = {};
                    const int expected = srgb ? 188 : 128;
                    if (!texture.id || created.ntextures != baseline.ntextures + 1 ||
                        created.textures != baseline.textures + (4 * 4 + 2 * 2 + 1) * 4 ||
                        !texture_mip_readback(backend, &texture, 1, mip, (size_t)4 * channels)) {
                        std::fprintf(stderr, "%s: mip generation/readback failed for format %d\n", backend, format);
                        result = 33;
                    } else {
                        for (int i = 0; i < 4; ++i) {
                            for (int c = 0; c < 3; ++c)
                                if (mip[i * channels + c] < expected - 2 || mip[i * channels + c] > expected + 2)
                                    result = 34;
                            if (!rgb && mip[i * channels + 3] != 255) result = 34;
                        }
                        if (!texture_mip_readback(backend, &texture, 2, mip, (size_t)channels) ||
                            mip[0] < expected - 2 || mip[0] > expected + 2)
                            result = 34;
                        unsigned char white[4 * 4 * 4];
                        std::memset(white, 255, sizeof white);
                        rhi_texture_update(&texture, white);
                        if (!texture_mip_readback(backend, &texture, 2, mip, (size_t)channels) ||
                            mip[0] != 255 || mip[1] != 255 || mip[2] != 255)
                            result = 34;
                        unsigned char black[2 * 4 * 4] = {};
                        if (!rgb) for (int i = 0; i < 8; ++i) black[i * channels + 3] = 255;
                        rhi_texture_update_rect(&texture, 0, 0, 2, 4, black);
                        if (!texture_mip_readback(backend, &texture, 2, mip, (size_t)channels) ||
                            mip[0] < expected - 2 || mip[0] > expected + 2)
                            result = 34;
                        if (result) std::fprintf(stderr, "%s: incorrect mip pixels for format %d\n", backend, format);
                    }
                    rhi_texture_destroy(&texture);
                    rhi_mem_t freed = rhi_memory();
                    if (texture.id || freed.ntextures != baseline.ntextures || freed.textures != baseline.textures) {
                        std::fprintf(stderr, "%s: mip texture cleanup failed\n", backend);
                        result = 35;
                    }
                    if (result) break;
                }
            }
            if (result == 0) {
                for (rhi_format_t format : {RHI_FMT_R32F, RHI_FMT_RGBA16F}) {
                    float floats[15];
                    unsigned short halves[15 * 4];
                    for (int i = 0; i < 15; ++i) floats[i] = 0.5f;
                    for (int i = 0; i < 15 * 4; ++i) halves[i] = 0x3800;
                    const void *input = format == RHI_FMT_R32F ? (const void *)floats : (const void *)halves;
                    const size_t pixel_bytes = format == RHI_FMT_R32F ? 4 : 8;
                    rhi_texture_t texture = rhi_texture_make(3, 5, format, RHI_FILTER_MIPMAP,
                                                             RHI_WRAP_CLAMP, input);
                    rhi_mem_t created = rhi_memory();
                    unsigned short output[8] = {};
                    if (!texture.id || created.ntextures != baseline.ntextures + 1 ||
                        created.textures != baseline.textures + (15 + 2 + 1) * pixel_bytes ||
                        !texture_mip_readback(backend, &texture, 1, (unsigned char *)output, 2 * pixel_bytes) ||
                        std::memcmp(output, input, 2 * pixel_bytes) ||
                        !texture_mip_readback(backend, &texture, 2, (unsigned char *)output, pixel_bytes) ||
                        std::memcmp(output, input, pixel_bytes)) {
                        std::fprintf(stderr, "%s: non-power-of-two floating mip failed for format %d\n", backend, format);
                        result = 36;
                    }
                    rhi_texture_destroy(&texture);
                    rhi_mem_t freed = rhi_memory();
                    if (texture.id || freed.ntextures != baseline.ntextures || freed.textures != baseline.textures) {
                        std::fprintf(stderr, "%s: floating mip texture cleanup failed\n", backend);
                        result = 37;
                    }
                    if (result) break;
                }
            }
            if (result == 0) {
                float pixels[15];
                for (int y = 0; y < 5; ++y)
                    for (int x = 0; x < 3; ++x) pixels[y * 3 + x] = (float)(y * 10 + x);
                rhi_texture_t texture = rhi_texture_make(3, 5, RHI_FMT_R32F, RHI_FILTER_MIPMAP,
                                                         RHI_WRAP_CLAMP, pixels);
                float mip[2] = {};
                if (!texture.id ||
                    !texture_mip_readback(backend, &texture, 1, (unsigned char *)mip, sizeof mip) ||
                    mip[0] < 8.49f || mip[0] > 8.51f || mip[1] < 33.49f || mip[1] > 33.51f ||
                    !texture_mip_readback(backend, &texture, 2, (unsigned char *)mip, sizeof(float)) ||
                    mip[0] < 20.99f || mip[0] > 21.01f) {
                    std::fprintf(stderr, "%s: incorrect non-power-of-two mip filtering (%f, %f)\n",
                                 backend, mip[0], mip[1]);
                    result = 40;
                }
                rhi_texture_destroy(&texture);
                rhi_mem_t freed = rhi_memory();
                if (texture.id || freed.ntextures != baseline.ntextures || freed.textures != baseline.textures) {
                    std::fprintf(stderr, "%s: non-power-of-two mip cleanup failed\n", backend);
                    result = 41;
                }
            }
            if (result == 0) {
                rhi_texture_t texture = rhi_texture_make(1, 7, RHI_FMT_RGBA8, RHI_FILTER_MIPMAP,
                                                         RHI_WRAP_CLAMP, nullptr);
                unsigned char pixels[1 * 7 * 4], last[4] = {};
                std::memset(pixels, 96, sizeof pixels);
                if (!texture.id) {
                    std::fprintf(stderr, "%s: empty narrow mip texture creation failed\n", backend);
                    result = 38;
                } else {
                    unsigned char zero[4] = {};
                    if (std::strcmp(backend, "vulkan") == 0 &&
                        (!texture_mip_readback(backend, &texture, 2, last, sizeof last) ||
                         std::memcmp(last, zero, sizeof last))) {
                        std::fprintf(stderr, "vulkan: empty mip texture initialization failed\n");
                        result = 38;
                    }
                    rhi_texture_update(&texture, pixels);
                    if (!texture_mip_readback(backend, &texture, 2, last, sizeof last) ||
                        std::memcmp(last, pixels, sizeof last)) {
                        std::fprintf(stderr, "%s: narrow mip texture update failed\n", backend);
                        result = 38;
                    }
                }
                rhi_texture_destroy(&texture);
                rhi_mem_t freed = rhi_memory();
                if (texture.id || freed.ntextures != baseline.ntextures || freed.textures != baseline.textures) {
                    std::fprintf(stderr, "%s: narrow mip texture cleanup failed\n", backend);
                    result = 39;
                }
            }
            if (result == 0) {
                const rhi_format_t formats[] = {RHI_FMT_R32F, RHI_FMT_RGBA16F};
                for (rhi_format_t format : formats) {
                    const size_t pixel_bytes = format == RHI_FMT_R32F ? 4 : 8;
                    std::vector<unsigned char> original(5 * 3 * pixel_bytes);
                    std::vector<unsigned char> actual_float(original.size());
                    std::vector<unsigned char> patch(2 * 2 * pixel_bytes);
                    for (size_t i = 0; i < original.size(); ++i)
                        original[i] = (unsigned char)((i * 13 + 19) & 255);
                    for (size_t i = 0; i < patch.size(); ++i)
                        patch[i] = (unsigned char)((i * 17 + 3) & 255);
                    rhi_texture_t texture = rhi_texture_make(5, 3, format, RHI_FILTER_NEAREST,
                                                             RHI_WRAP_CLAMP, original.data());
                    if (!texture.id || !texture_readback(backend, &texture, actual_float.data(), actual_float.size()) ||
                        original != actual_float) {
                        std::fprintf(stderr, "%s float texture upload/readback failed for format %d\n", backend, format);
                        result = 26;
                    } else {
                        for (int row = 0; row < 2; ++row)
                            std::memcpy(original.data() + ((row + 1) * 5 + 2) * pixel_bytes,
                                        patch.data() + row * 2 * pixel_bytes, 2 * pixel_bytes);
                        rhi_texture_update_rect(&texture, 2, 1, 2, 2, patch.data());
                        if (!texture_readback(backend, &texture, actual_float.data(), actual_float.size()) ||
                            original != actual_float) {
                            std::fprintf(stderr, "%s float texture update failed for format %d\n", backend, format);
                            result = 27;
                        }
                    }
                    rhi_texture_destroy(&texture);
                    rhi_mem_t freed = rhi_memory();
                    if (texture.id || freed.ntextures != baseline.ntextures || freed.textures != baseline.textures) {
                        std::fprintf(stderr, "%s float texture cleanup failed\n", backend);
                        result = 28;
                    }
                    if (result != 0) break;
                }
            }
            if (result == 0) {
                const int width = 67, height = 3;
                const size_t size = (size_t)width * height * 3;
                std::vector<unsigned char> original(size), actual(size + 2, 0xA5);
                std::vector<unsigned char> replacement(size), patch(2 * 2 * 3);
                for (size_t i = 0; i < size; ++i) {
                    original[i] = (unsigned char)((i * 13 + 19) & 255);
                    replacement[i] = (unsigned char)((i * 29 + 7) & 255);
                }
                for (size_t i = 0; i < patch.size(); ++i) patch[i] = (unsigned char)(i * 7 + 1);
                unsigned char rgba[8] = {};
                mare::engine::rhi::texture_upload_row(rgba, original.data(), 2, 4, true);
                if (rgba[3] != 255 || rgba[7] != 255 ||
                    std::memcmp(rgba, original.data(), 3) ||
                    std::memcmp(rgba + 4, original.data() + 3, 3)) {
                    std::fprintf(stderr, "RGB to RGBA conversion failed\n");
                    result = 29;
                }
                const rhi_format_t formats[] = {RHI_FMT_RGB8, RHI_FMT_SRGB8};
                for (rhi_format_t format : formats) {
                    if (result) break;
                    rhi_texture_t texture = rhi_texture_make(width, height, format, RHI_FILTER_LINEAR,
                                                             RHI_WRAP_REPEAT, original.data());
                    rhi_mem_t created = rhi_memory();
                    if (!texture.id || created.ntextures != baseline.ntextures + 1 ||
                        created.textures != baseline.textures + (size_t)width * height * 4 ||
                        !texture_readback(backend, &texture, actual.data() + 1, size) ||
                        std::memcmp(actual.data() + 1, original.data(), size) ||
                        actual.front() != 0xA5 || actual.back() != 0xA5) {
                        std::fprintf(stderr, "%s RGB texture upload/readback failed for format %d"
                                     " (id %u, count %zu/%zu, bytes %zu/%zu)\n", backend, format, texture.id,
                                     (size_t)created.ntextures, (size_t)baseline.ntextures,
                                     (size_t)created.textures, (size_t)baseline.textures);
                        result = 30;
                    } else {
                        rhi_texture_update(&texture, replacement.data());
                        for (int row = 0; row < 2; ++row)
                            std::memcpy(replacement.data() + ((row + 1) * width + 63) * 3,
                                        patch.data() + row * 2 * 3, 2 * 3);
                        rhi_texture_update_rect(&texture, 63, 1, 2, 2, patch.data());
                        if (!texture_readback(backend, &texture, actual.data() + 1, size) ||
                            std::memcmp(actual.data() + 1, replacement.data(), size) ||
                            actual.front() != 0xA5 || actual.back() != 0xA5) {
                            std::fprintf(stderr, "%s RGB texture update failed for format %d\n", backend, format);
                            result = 31;
                        }
                        for (size_t i = 0; i < size; ++i) replacement[i] = (unsigned char)((i * 29 + 7) & 255);
                    }
                    rhi_texture_destroy(&texture);
                    rhi_mem_t freed = rhi_memory();
                    if (texture.id || freed.ntextures != baseline.ntextures || freed.textures != baseline.textures) {
                        std::fprintf(stderr, "%s RGB texture cleanup failed\n", backend);
                        result = 32;
                    }
                }
            }
        }
        if (result == 0 && (std::strcmp(backend, "vulkan") == 0 || std::strcmp(backend, "dx12") == 0)) {
            const rhi_attr_t attrs[] = {{"position", 0, 2, 0, 0}, {"instance", 1, 2, 0, 1}};
            const rhi_layout_t layout = {attrs, 2, {2 * sizeof(float), 2 * sizeof(float)}};
            const float vertices[] = {0, 0, 1, 0, 0, 1, 1, 1};
            const unsigned indices[] = {0, 1, 2};
            float instances[300 * 2] = {};
            const unsigned long long before = present_count(backend);
            rhi_frame_begin(desc.width, desc.height, 0.02f, 0.03f, 0.05f);
            if (present_count(backend) != before) {
                std::fprintf(stderr, "%s presented before frame end\n", backend);
                result = 17;
            }
            rhi_frame_end();
            if (present_count(backend) != before + 1) {
                std::fprintf(stderr, "%s did not present at frame end\n", backend);
                result = 18;
            }
            rhi_mem_t baseline = rhi_memory();
            rhi_geometry_t invalid_geometry = rhi_geometry_make(nullptr, vertices, 3, indices, 3);
            rhi_layout_t invalid_layout = layout;
            invalid_layout.stride[0] = 0;
            rhi_geometry_t invalid_stride = rhi_geometry_make(&invalid_layout, vertices, 3, indices, 3);
            rhi_geometry_t invalid_indices = rhi_geometry_make(&layout, vertices, 3, nullptr, 3);
            const rhi_attr_t bad_attrs[] = {{"position", 0, 4, 0, 0}};
            const rhi_layout_t bad_layout = {bad_attrs, 1, {2 * sizeof(float), 0}};
            rhi_geometry_t invalid_attr = rhi_geometry_make(&bad_layout, vertices, 3, indices, 3);
            if (invalid_geometry.vao || invalid_stride.vao || invalid_indices.vao || invalid_attr.vao ||
                rhi_check_errors("invalid geometry creation") != 4 ||
                rhi_check_errors("geometry creation errors cleared") != 0) {
                std::fprintf(stderr, "%s invalid geometry creation was not reported\n", backend);
                result = 7;
            }
            rhi_geometry_t geometry = rhi_geometry_make(&layout, vertices, 3, indices, 3);
            rhi_mem_t created = rhi_memory();
            if (!geometry.vao || created.nbuffers != baseline.nbuffers + 3 ||
                created.buffers != baseline.buffers + 3 * 2 * sizeof(float) +
                                   3 * sizeof(unsigned) + 256 * 2 * sizeof(float)) {
                std::fprintf(stderr, "%s geometry creation or memory accounting failed\n", backend);
                result = 7;
            } else {
                rhi_frame_stats_reset();
                rhi_geometry_t invalid_handle = geometry;
                invalid_handle.vao = UINT32_MAX;
                rhi_geometry_free(&invalid_handle);
                rhi_geometry_update(&geometry, nullptr, 3);
                rhi_geometry_update(&invalid_handle, vertices, 3);
                rhi_geometry_instances(&geometry, nullptr, 1);
                rhi_geometry_instances(&geometry, instances, -1);
                rhi_geometry_instances(&invalid_handle, instances, 1);
                rhi_geometry_instances(&geometry, nullptr, 0);
                const rhi_mem_t after_rejection = rhi_memory();
                const rhi_stats_t rejected_stats = rhi_frame_stats();
                if (rhi_check_errors("invalid geometry operations") != 6 ||
                    rhi_check_errors("geometry operation errors cleared") != 0 ||
                    invalid_handle.vao != UINT32_MAX || geometry.nverts != 3 ||
                    geometry.inst_capacity != 256 || rejected_stats.upload_bytes != 0 ||
                    after_rejection.buffers != created.buffers || after_rejection.nbuffers != created.nbuffers) {
                    std::fprintf(stderr, "%s invalid geometry operations changed state or were not reported\n", backend);
                    result = 8;
                }
                rhi_geometry_update(&geometry, vertices, 4);
                rhi_geometry_instances(&geometry, instances, 300);
                rhi_geometry_update(&geometry, vertices, 2);
                rhi_geometry_instances(&geometry, instances, 1);
                rhi_mem_t updated = rhi_memory();
                rhi_stats_t stats = rhi_frame_stats();
                if (geometry.nverts != 2 || geometry.inst_capacity < 300 ||
                    stats.upload_bytes != 307 * 2 * sizeof(float) ||
                    updated.buffers != baseline.buffers + 4 * 2 * sizeof(float) +
                                       3 * sizeof(unsigned) + 300 * 2 * sizeof(float)) {
                    std::fprintf(stderr, "%s geometry update or growth failed\n", backend);
                    result = 8;
                }
            }
            rhi_geometry_free(&geometry);
            rhi_mem_t freed = rhi_memory();
            if (geometry.vao || freed.nbuffers != baseline.nbuffers || freed.buffers != baseline.buffers) {
                std::fprintf(stderr, "%s geometry cleanup failed\n", backend);
                result = 9;
            }
            if (!result) {
                geometry = rhi_geometry_make(&layout, vertices, 3, indices, 3);
                if (!geometry.vao) {
                    std::fprintf(stderr, "%s in-frame geometry creation failed\n", backend);
                    result = 72;
                } else {
                    rhi_frame_begin(desc.width, desc.height, 0, 0, 0);
                    rhi_frame_stats_reset();
                    rhi_geometry_update(&geometry, vertices, 4);
                    rhi_geometry_instances(&geometry, instances, 300);
                    rhi_geometry_update(&geometry, vertices, 2);
                    rhi_geometry_instances(&geometry, instances, 1);
                    rhi_mem_t updated = rhi_memory();
                    rhi_stats_t stats = rhi_frame_stats();
                    const size_t expected_bytes = 3 * 2 * sizeof(float) + 3 * sizeof(unsigned) +
                        256 * 2 * sizeof(float) + 4 * 2 * sizeof(float) +
                        300 * 2 * sizeof(float) + 2 * 2 * sizeof(float) +
                        300 * 2 * sizeof(float);
                    if (geometry.nverts != 2 || geometry.inst_capacity != 300 ||
                        stats.upload_bytes != 307 * 2 * sizeof(float) ||
                        updated.nbuffers != baseline.nbuffers + 7 ||
                        updated.buffers != baseline.buffers + expected_bytes) {
                        std::fprintf(stderr, "%s in-frame geometry replacement failed\n", backend);
                        result = 73;
                    }
                    rhi_geometry_free(&geometry);
                    rhi_mem_t retired = rhi_memory();
                    if (geometry.vao || retired.nbuffers != updated.nbuffers || retired.buffers != updated.buffers) {
                        std::fprintf(stderr, "%s in-frame geometry retirement failed\n", backend);
                        result = 74;
                    }
                    rhi_frame_end();
                    for (int i = 0; i < 4; ++i) {
                        rhi_frame_begin(desc.width, desc.height, 0, 0, 0);
                        rhi_frame_end();
                    }
                    freed = rhi_memory();
                    if (freed.nbuffers != baseline.nbuffers || freed.buffers != baseline.buffers) {
                        std::fprintf(stderr, "%s in-frame geometry collection failed\n", backend);
                        result = 75;
                    }
                }
                rhi_geometry_free(&geometry);
            }
        }
        for (int i = 0; i < 90 && result == 0 && !window->should_close(); ++i) {
            window->poll();
            int w = 0, h = 0;
            window->framebuffer_size(&w, &h);
            rhi_frame_begin(w, h, 0.02f, 0.03f, 0.05f);
            rhi_frame_end();
        }
#ifdef _WIN32
        const int sizes[][2] = {{800, 500}, {500, 300}, {640, 360}};
        for (const auto &size : sizes) {
            if (result != 0) break;
            rhi_mem_t baseline = rhi_memory();
            const unsigned char pixel[4] = {1, 2, 3, 4};
            rhi_texture_t texture = rhi_texture_make(1, 1, RHI_FMT_RGBA8, RHI_FILTER_NEAREST,
                                                     RHI_WRAP_CLAMP, pixel);
            int previous_w = 0, previous_h = 0;
            window->framebuffer_size(&previous_w, &previous_h);
            rhi_frame_begin(previous_w, previous_h, 0, 0, 0);
            rhi_target_t target = rhi_target_make(4, 3, RHI_FMT_RGBA8, 1);
            if (!texture.id || !target.fbo) {
                std::fprintf(stderr, "%s retirement before resize creation failed\n", backend);
                result = 70;
            } else {
                rhi_target_begin(&target, 0, 0, 0);
                rhi_target_free(&target);
                rhi_texture_destroy(&texture);
            }
            rhi_frame_end();
            if (result) break;
            if (!SetWindowPos((HWND)window->native_window_handle(), nullptr, 0, 0, size[0], size[1],
                              SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE)) {
                std::fprintf(stderr, "%s window resize failed\n", backend);
                result = 11;
                break;
            }
            window->poll();
            int w = 0, h = 0;
            window->framebuffer_size(&w, &h);
            if (w <= 0 || h <= 0) {
                std::fprintf(stderr, "%s window has invalid framebuffer dimensions\n", backend);
                result = 11;
                break;
            }
            if (rhi_frame_begin(0, 0, 0.02f, 0.03f, 0.05f) != RHI_FRAME_SKIPPED ||
                rhi_frame_begin(w, h, 0.02f, 0.03f, 0.05f) != RHI_FRAME_READY) {
                std::fprintf(stderr, "%s frame status after resize failed\n", backend);
                result = 94;
                break;
            }
            rhi_frame_end();
            for (int i = 0; i < 3; ++i) {
                rhi_frame_begin(w, h, 0.02f, 0.03f, 0.05f);
                rhi_frame_end();
            }
            rhi_mem_t freed = rhi_memory();
            if (freed.targets != baseline.targets || freed.textures != baseline.textures ||
                freed.ntextures != baseline.ntextures) {
                std::fprintf(stderr, "%s deferred resource cleanup after resize failed\n", backend);
                result = 71;
            }
            char dimensions[48];
            std::snprintf(dimensions, sizeof dimensions, "(%dx%d)", w, h);
            info = rhi_info();
            if (!info || !std::strstr(info, dimensions)) {
                std::fprintf(stderr, "%s swapchain resize failed: %s\n", backend, info ? info : "(null)");
                result = 12;
            }
        }
#endif
        info = rhi_info();
        std::printf("after frames: %s\n", info ? info : "(no backend info)");
        if (!info || std::strstr(info, "unavailable")) result = 5;
    }

    rhi_geometry_t previous_geometry = {};
    rhi_texture_t previous_texture = {};
    rhi_target_t previous_target = {};
    if (result == 0) {
        const rhi_attr_t attrs[] = {{"position", 0, 2, 0, 0}};
        const rhi_layout_t layout = {attrs, 1, {2 * sizeof(float), 0}};
        const float vertices[] = {0, 0, 1, 0, 0, 1};
        previous_geometry = rhi_geometry_make(&layout, vertices, 3, nullptr, 0);
        if (!previous_geometry.vao) {
            std::fprintf(stderr, "%s geometry creation before shutdown failed\n", backend);
            result = 15;
        }
    }
    if (result == 0) {
        const unsigned char pixels[4] = {23, 45, 67, 255};
        previous_texture = rhi_texture_make(1, 1, RHI_FMT_RGBA8, RHI_FILTER_NEAREST,
                                            RHI_WRAP_CLAMP, pixels);
        previous_target = rhi_target_make(2, 2, RHI_FMT_RGBA8, 1);
        if (!previous_texture.id || !previous_target.fbo) {
            std::fprintf(stderr, "%s restart handle fixture failed\n", backend);
            result = 93;
        }
    }
    if (result == 0) {
        int w = 0, h = 0;
        const unsigned char pixels[4] = {1, 2, 3, 4};
        rhi_texture_t texture = rhi_texture_make(1, 1, RHI_FMT_RGBA8, RHI_FILTER_NEAREST,
                                                 RHI_WRAP_CLAMP, pixels);
        window->framebuffer_size(&w, &h);
        rhi_frame_begin(w, h, 0, 0, 0);
        rhi_target_t target = rhi_target_make(4, 3, RHI_FMT_RGBA8, 1);
        if (!target.fbo || !texture.id) {
            std::fprintf(stderr, "%s retirement before shutdown creation failed\n", backend);
            result = 66;
        } else {
            rhi_target_begin(&target, 0, 0, 0);
            rhi_target_free(&target);
            rhi_texture_destroy(&texture);
            if (target.fbo || texture.id || rhi_memory().targets == 0 || rhi_memory().ntextures == 0) {
                std::fprintf(stderr, "%s retirement before shutdown failed\n", backend);
                result = 66;
            }
        }
        rhi_frame_end();
    }
    if (std::strcmp(backend, "dx12") == 0 && std::getenv("MARE_DX12_DEBUG") &&
        mare::engine::rhi::dx12_debug_errors() != 0) {
        std::fprintf(stderr, "D3D12 debug layer reported errors or warnings\n");
        result = 42;
    }
    if (result == 0 && std::strcmp(backend, "dx12") == 0 &&
        mare::engine::rhi::dx12_mip_pipeline_count() != 4) {
        std::fprintf(stderr, "D3D12 mip pipeline cache did not reuse format pipelines\n");
        result = 43;
    }
    if (result == 0 && std::strcmp(backend, "dx12") == 0) {
        int w = 0, h = 0;
        const unsigned char pixels[] = {1, 2, 3, 4};
        const unsigned char mip_pixels[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
        const bool mip_texture = inject_mip_failure || inject_dx12_update_mip;
        rhi_texture_t texture = rhi_texture_make(mip_texture ? 2 : 1, mip_texture ? 2 : 1,
            RHI_FMT_RGBA8, mip_texture ? RHI_FILTER_MIPMAP : RHI_FILTER_NEAREST,
            RHI_WRAP_CLAMP, mip_texture ? mip_pixels : pixels);
        const bool created = texture.id != 0;
        const rhi_mem_t before = rhi_memory();
        int probe = 0;
        if (inject_transfer_failure || inject_mip_failure || inject_shadow_failure || inject_device_removed || inject_dx12_lost_shutdown ||
            inject_dx12_update || inject_dx12_depth_update || inject_dx12_depth_read || inject_dx12_update_mip ||
            inject_geometry_failure) {
            if (inject_dx12_depth_read)
                probe = mare::engine::rhi::dx12_depth_read_failure_probe();
            else if (inject_dx12_update || inject_dx12_depth_update || inject_dx12_update_mip)
                probe = mare::engine::rhi::dx12_texture_update_failure_probe(&texture,
                    inject_dx12_depth_update ? 1 : inject_dx12_update_mip ? 2 : 0);
            else if (inject_device_removed)
                probe = mare::engine::rhi::dx12_device_removed_failure_probe();
            else if (inject_geometry_failure)
                probe = mare::engine::rhi::dx12_geometry_signal_failure_probe();
            else if (inject_shadow_failure)
                probe = mare::engine::rhi::dx12_shadow_wait_failure_probe();
            else
                probe = inject_mip_failure ? mare::engine::rhi::dx12_mip_wait_failure_probe(&texture) :
                                             mare::engine::rhi::dx12_transfer_wait_failure_probe(&texture);
        } else {
            window->framebuffer_size(&w, &h);
            rhi_frame_begin(w, h, 0, 0, 0);
            rhi_texture_destroy(&texture);
            probe = inject_signal_failure ? mare::engine::rhi::dx12_signal_failure_probe() :
                                            mare::engine::rhi::dx12_present_failure_probe();
        }
        if (!created || (!inject_transfer_failure && !inject_dx12_lost_shutdown && !inject_dx12_update &&
                         !inject_dx12_depth_update && !inject_dx12_depth_read && !inject_dx12_update_mip &&
                         !inject_mip_failure && !inject_shadow_failure &&
                         !inject_device_removed && !inject_geometry_failure && texture.id) ||
            rhi_memory().ntextures != before.ntextures ||
            probe != 1 || rhi_check_errors("injected frame failure") !=
                (inject_geometry_failure ? 3 :
                 (inject_dx12_update || inject_dx12_depth_update || inject_dx12_depth_read || inject_dx12_update_mip) ? 2 : 1) ||
            rhi_check_errors("injected frame failure cleared") != 0) {
            std::fprintf(stderr, "D3D12 frame failure fence or error reporting failed\n");
            result = 82;
        }
        if (result == 0 && inject_signal_failure &&
            (mare::engine::rhi::dx12_shutdown_wait_failure_probe() != 1 ||
             rhi_memory().ntextures != before.ntextures ||
             rhi_check_errors("injected shutdown wait failure") != 1 ||
             rhi_check_errors("injected shutdown wait failure cleared") != 0)) {
            std::fprintf(stderr, "D3D12 failed shutdown did not retain resources\n");
            result = 83;
        }
        if (result == 0 && inject_signal_failure) {
            rhi_init();
            if (rhi_check_errors("rejected D3D12 restart") != 1 ||
                rhi_memory().ntextures != before.ntextures) {
                std::fprintf(stderr, "D3D12 restart was not rejected after failed shutdown\n");
                result = 83;
            }
        }
        if (std::getenv("MARE_DX12_DEBUG") && mare::engine::rhi::dx12_debug_errors() != 0)
            result = 42;
        if (result == 0 && inject_dx12_lost_shutdown &&
            (mare::engine::rhi::dx12_shutdown_device_removed_probe() != 1 ||
             rhi_check_errors("simulated D3D12 device removal shutdown") != 1 ||
             rhi_check_errors("simulated D3D12 device removal shutdown cleared") != 0)) {
            std::fprintf(stderr, "D3D12 simulated device removal shutdown failed\n");
            result = 91;
        }
    }
    if (result == 0 && std::strcmp(backend, "vulkan") == 0) {
        if (inject_vk_idle >= 0 &&
            (mare::engine::rhi::vulkan_resource_idle_failure_probe(inject_vk_idle) != 1 ||
             rhi_check_errors("injected Vulkan resource idle failure") != 4 ||
             rhi_check_errors("injected Vulkan resource idle failure cleared") != 0)) {
            std::fprintf(stderr, "Vulkan resource idle failure reporting or retention failed\n");
            result = 90;
        }
        if (inject_vk_viewport &&
            (mare::engine::rhi::vulkan_viewport_failure_probe() != 1 ||
             rhi_check_errors("injected Vulkan viewport present failure") != 1 ||
             rhi_check_errors("injected Vulkan viewport present failure cleared") != 0)) {
            std::fprintf(stderr, "Vulkan failed viewport probe did not retain resources\n");
            result = 90;
        }
        if ((inject_vk_acquire || inject_vk_present) &&
            (mare::engine::rhi::vulkan_frame_failure_probe(inject_vk_present ? 1 : 0) != 1 ||
             rhi_check_errors("injected Vulkan frame failure") != 1 ||
             rhi_check_errors("injected Vulkan frame failure cleared") != 0)) {
            std::fprintf(stderr, "Vulkan acquire/present failure reporting failed\n");
            result = 90;
        }
        if (inject_vk_lost_frame &&
            (mare::engine::rhi::vulkan_frame_device_lost_probe() != 1 ||
             rhi_check_errors("simulated Vulkan frame device loss") != 3 ||
             rhi_check_errors("simulated Vulkan frame device loss cleared") != 0)) {
            std::fprintf(stderr, "Vulkan simulated frame device loss was not contained\n");
            result = 92;
        }
        if (inject_vk_sky &&
            (mare::engine::rhi::vulkan_sky_wait_failure_probe() != 1 ||
             rhi_check_errors("injected Vulkan sky wait failure") != 1 ||
             rhi_check_errors("injected Vulkan sky wait failure cleared") != 0)) {
            std::fprintf(stderr, "Vulkan failed sky probe did not retain resources\n");
            result = 89;
        }
        if ((inject_vk_render1 || inject_vk_render2) &&
            (mare::engine::rhi::vulkan_render_wait_failure_probe(inject_vk_render1 ? 1 : 2) != 1 ||
             rhi_check_errors("injected Vulkan render wait failure") != 1 ||
             rhi_check_errors("injected Vulkan render wait failure cleared") != 0)) {
            std::fprintf(stderr, "Vulkan failed render self-test did not retain resources\n");
            result = 88;
        }
        if (inject_vk_selftest &&
            (mare::engine::rhi::vulkan_selftest_wait_failure_probe() != 1 ||
             rhi_check_errors("injected Vulkan self-test wait failure") != 1 ||
             rhi_check_errors("injected Vulkan self-test wait failure cleared") != 0)) {
            std::fprintf(stderr, "Vulkan failed transfer self-test did not retain resources\n");
            result = 87;
        }
        if (inject_vk_shadow &&
            (mare::engine::rhi::vulkan_shadow_wait_failure_probe() != 1 ||
             rhi_check_errors("injected Vulkan shadow wait failure") != 1 ||
             rhi_check_errors("injected Vulkan shadow wait failure cleared") != 0)) {
            std::fprintf(stderr, "Vulkan failed shadow probe did not retain resources\n");
            result = 86;
        }
        if ((inject_vk_transfer || inject_vk_initial || inject_vk_update || inject_vk_lost_shutdown) &&
            (mare::engine::rhi::vulkan_transfer_wait_failure_probe((inject_vk_initial || inject_vk_lost_shutdown) ? 1 : inject_vk_update ? 2 : 0) != 1 ||
             rhi_check_errors("injected Vulkan transfer wait failure") != ((inject_vk_initial || inject_vk_lost_shutdown) ? 1 : 2) ||
             rhi_check_errors("injected Vulkan transfer wait failure cleared") != 0)) {
            std::fprintf(stderr, "Vulkan failed transfer did not retain resources\n");
            result = 85;
        }
        const rhi_mem_t before = rhi_memory();
        if ((!inject_vk_acquire && !inject_vk_present && !inject_vk_lost_frame &&
             (before.targets == 0 || before.ntextures == 0)) ||
            mare::engine::rhi::vulkan_shutdown_wait_failure_probe() != 1 ||
            rhi_memory().targets != before.targets ||
            rhi_memory().ntextures != before.ntextures ||
            rhi_check_errors("injected Vulkan shutdown wait failure") != 1 ||
            rhi_check_errors("injected Vulkan shutdown wait failure cleared") != 0) {
            std::fprintf(stderr, "Vulkan failed shutdown did not retain resources\n");
            result = 84;
        }
        if (result == 0) {
            rhi_init();
            if (rhi_check_errors("rejected Vulkan restart") != 1 ||
                rhi_memory().targets != before.targets ||
                rhi_memory().ntextures != before.ntextures) {
                std::fprintf(stderr, "Vulkan restart was not rejected after failed shutdown\n");
                result = 84;
            }
        }
        if (result == 0 && inject_vk_lost_shutdown &&
            (mare::engine::rhi::vulkan_shutdown_device_lost_probe() != 1 ||
             rhi_check_errors("simulated Vulkan device-loss shutdown") != 1 ||
             rhi_check_errors("simulated Vulkan device-loss shutdown cleared") != 0)) {
            std::fprintf(stderr, "Vulkan simulated device-loss shutdown failed\n");
            result = 91;
        }
    }
    if (!rhi_shutdown_checked()) {
        std::fprintf(stderr, "%s shutdown did not complete before restart\n", backend);
        result = 96;
    }
    if (result == 0) {
        rhi_init();
        info = rhi_info();
        if (!info || std::strstr(info, "unavailable") ||
            (std::strcmp(backend, "vulkan") == 0 &&
             !mare::engine::rhi::vulkan_render_selftest_passed())) {
            std::fprintf(stderr, "%s reinitialization failed: %s\n", backend, info ? info : "(null)");
            result = 13;
        } else {
            const rhi_mem_t memory = rhi_memory();
            const rhi_attr_t attrs[] = {{"position", 0, 2, 0, 0}};
            const rhi_layout_t layout = {attrs, 1, {2 * sizeof(float), 0}};
            const float vertices[] = {0, 0, 1, 0, 0, 1};
            rhi_geometry_t geometry = rhi_geometry_make(&layout, vertices, 3, nullptr, 0);
            if (memory.nbuffers != 0 || memory.buffers != 0 || memory.targets != 0 ||
                memory.ntextures != 0 || memory.textures != 0 || !geometry.vao ||
                geometry.vao == previous_geometry.vao) {
                std::fprintf(stderr, "%s geometry lifecycle after reinitialization failed\n", backend);
                result = 16;
            }
            const unsigned char pixels[4] = {89, 123, 177, 255};
            unsigned char readback[4] = {};
            rhi_texture_t texture = rhi_texture_make(1, 1, RHI_FMT_RGBA8, RHI_FILTER_NEAREST,
                                                    RHI_WRAP_CLAMP, pixels);
            rhi_target_t target = rhi_target_make(2, 2, RHI_FMT_RGBA8, 1);
            if (!texture.id || !target.fbo || texture.id == previous_texture.id ||
                target.fbo == previous_target.fbo) {
                std::fprintf(stderr, "%s reused a resource handle across restart\n", backend);
                result = 94;
            } else {
                const rhi_mem_t before_stale = rhi_memory();
                rhi_geometry_free(&previous_geometry);
                rhi_texture_destroy(&previous_texture);
                rhi_target_free(&previous_target);
                const rhi_mem_t after_stale = rhi_memory();
                if (rhi_check_errors("stale handles after restart") != 3 ||
                    rhi_check_errors("stale handle errors cleared") != 0 ||
                    before_stale.buffers != after_stale.buffers ||
                    before_stale.nbuffers != after_stale.nbuffers ||
                    before_stale.textures != after_stale.textures ||
                    before_stale.ntextures != after_stale.ntextures ||
                    before_stale.targets != after_stale.targets ||
                    !texture_readback(backend, &texture, readback, sizeof readback) ||
                    std::memcmp(readback, pixels, sizeof pixels)) {
                    std::fprintf(stderr, "%s stale handle damaged resources after restart\n", backend);
                    result = 95;
                }
            }
            if (std::strcmp(backend, "dx12") == 0) {
                unsigned char pixels[4 * 4 * 4], mip[4];
                std::memset(pixels, 127, sizeof pixels);
                rhi_texture_t texture = rhi_texture_make(4, 4, RHI_FMT_RGBA8, RHI_FILTER_MIPMAP,
                                                         RHI_WRAP_CLAMP, pixels);
                if (!texture.id || mare::engine::rhi::dx12_mip_pipeline_count() != 1 ||
                    !texture_mip_readback(backend, &texture, 2, mip, sizeof mip) ||
                    std::memcmp(mip, pixels, sizeof mip)) {
                    std::fprintf(stderr, "D3D12 mip pipeline recreation after shutdown failed\n");
                    result = 44;
                }
                rhi_texture_destroy(&texture);
                if (std::getenv("MARE_DX12_DEBUG") && mare::engine::rhi::dx12_debug_errors() != 0)
                    result = 42;
            }
            int w = 0, h = 0;
            window->poll();
            window->framebuffer_size(&w, &h);
            const unsigned long long before_present = present_count(backend);
            rhi_frame_begin(w, h, 0.02f, 0.03f, 0.05f);
            if (target.fbo) {
                rhi_target_begin(&target, 0.25f, 0.5f, 0.75f);
                rhi_backbuffer(w, h);
            }
            rhi_frame_end();
            rhi_target_free(&target);
            rhi_texture_destroy(&texture);
            rhi_geometry_free(&geometry);
            info = rhi_info();
            if (!info || std::strstr(info, "unavailable") ||
                present_count(backend) != before_present + 1 ||
                rhi_check_errors("presentation after reinitialization") != 0 ||
                (std::strcmp(backend, "dx12") == 0 && std::getenv("MARE_DX12_DEBUG") &&
                 mare::engine::rhi::dx12_debug_errors() != 0)) {
                std::fprintf(stderr, "%s presentation failed after reinitialization\n", backend);
                result = 14;
            }
        }
        rhi_shutdown();
    }
    if (result == 0 && std::strcmp(backend, "vulkan") == 0) {
        int w = 0, h = 0;
        window->poll();
        window->framebuffer_size(&w, &h);
        if (mare::engine::rhi::vulkan_initial_zero_extent_probe(w, h) != 1 ||
            rhi_check_errors("initial zero extent recovery") != 0) {
            std::fprintf(stderr, "Vulkan initialization with zero extent failed\n");
            result = 93;
        }
        rhi_shutdown();
    }
    window.reset();
    return result;
}
