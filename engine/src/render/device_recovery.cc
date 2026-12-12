#include "device_recovery.hh"

#include "assets/asset.h"
#include "core/diag.h"
#include "core/jobs.h"
#include "core/worker_pool.hh"
#include "render/rhi.h"
#include "render/textures.h"
#include "render/debug_draw.hh"
#include "runtime/engine_context.hh"
#include "ui/ui.hh"
#include <cstring>

namespace mare::render {

namespace {
bool release_debug(void *) { return dd_release_for_recovery(); }
bool restore_debug(void *) { return true; }
bool release_ui(void *) { return ui::release_for_recovery(); }
bool restore_ui(void *) { return ui::restore_after_recovery(); }
}

DeviceRecovery::DeviceRecovery(const RecoveryConfig &config) : config_(config) {
    owners_.push_back({"debug draw", nullptr, release_debug, restore_debug});
    owners_.push_back({"UI", nullptr, release_ui, restore_ui});
}

bool DeviceRecovery::add_owner(const RecoveryOwner &owner) {
    if (phase_ != Phase::ready || running_ || !owner.name || !*owner.name ||
        !owner.release || !owner.restore) {
        LOG_ERROR("recovery", "invalid owner or registration during recovery");
        return false;
    }
    owners_.push_back(owner);
    return true;
}

bool DeviceRecovery::in_progress() const { return phase_ != Phase::ready || running_; }

rhi_frame_result_t DeviceRecovery::frame_begin(int w, int h, float r, float g, float b) {
    if (in_progress()) return recover() ? RHI_FRAME_SKIPPED : RHI_FRAME_ERROR;
    const rhi_frame_result_t result = rhi_frame_begin(w, h, r, g, b);
    if (result != RHI_FRAME_ERROR || !rhi_device_lost()) return result;
    return recover() ? RHI_FRAME_SKIPPED : RHI_FRAME_ERROR;
}

rhi_frame_result_t DeviceRecovery::frame_end() {
    if (in_progress()) {
        LOG_ERROR("recovery", "cannot end a frame while recovery is in progress");
        return RHI_FRAME_ERROR;
    }
    const rhi_frame_result_t result = rhi_frame_end();
    if (result != RHI_FRAME_ERROR || !rhi_device_lost()) return result;
    return recover() ? RHI_FRAME_SKIPPED : RHI_FRAME_ERROR;
}

bool DeviceRecovery::recover() {
    auto &pool = core::WorkerPool::instance();
    if (!pool.on_main_thread()) {
        LOG_ERROR("recovery", "recovery requires the initialized job pool's owner thread");
        return false;
    }
    if (phase_ != Phase::ready &&
        (pool_ != &pool || context_ != runtime::EngineContext::current())) {
        LOG_ERROR("recovery", "cannot change engine context or job pool during recovery");
        return false;
    }
    if (running_) {
        LOG_ERROR("recovery", "recursive recovery is not allowed");
        return false;
    }
    if (!config_.stop_producers || !config_.resume_producers || !config_.asset_upload) {
        LOG_ERROR("recovery", "producer callbacks and asset upload hook are required");
        return false;
    }
    if (phase_ == Phase::ready && !rhi_recovery_supported()) {
        LOG_ERROR("recovery", "selected backend does not support verified device recovery");
        return false;
    }
    if (phase_ == Phase::ready && !std::strcmp(rhi_backend(), "gl") && !config_.recreate_gl_context) {
        LOG_ERROR("recovery", "OpenGL recovery requires a context replacement callback");
        return false;
    }
    if (phase_ == Phase::ready) {
        pool_ = &pool;
        context_ = runtime::EngineContext::current();
    }
    running_ = true;
    if ((phase_ == Phase::resume_textures || phase_ == Phase::restore ||
         phase_ == Phase::resume_assets || phase_ == Phase::resume_producers) && rhi_device_lost()) {
        LOG_ERROR("recovery", "replacement device was lost; releasing rebuilt resources");
        asset_stop_streaming();
        texture_shutdown();
        jobs_wait_idle();
        next_ = owners_.size();
        phase_ = Phase::release;
    }
    if (phase_ == Phase::ready) phase_ = Phase::stop;
    bool success = false;
    for (;;) {
        switch (phase_) {
        case Phase::ready:
            success = true;
            pool_ = nullptr;
            context_ = nullptr;
            goto done;
        case Phase::stop:
            if (!config_.stop_producers(config_.user)) {
                LOG_ERROR("recovery", "could not stop producers");
                goto done;
            }
            asset_stop_streaming();
            texture_shutdown();
            jobs_wait_idle();
            next_ = owners_.size();
            phase_ = Phase::release;
            break;
        case Phase::release:
            if (next_ != 0) {
                const RecoveryOwner &owner = owners_[next_ - 1];
                if (!owner.release(owner.user)) {
                    LOG_ERROR("recovery", "GPU owner '%s' could not release its resources", owner.name);
                    goto done;
                }
                --next_;
                break;
            }
            phase_ = Phase::textures;
            break;
        case Phase::textures:
            if (!asset_can_resume_streaming()) {
                LOG_ERROR("recovery", "asset GPU resources or pending work block device shutdown");
                next_ = owners_.size();
                phase_ = Phase::release;
                goto done;
            }
            if (!texture_release_gpu_for_recovery()) {
                LOG_ERROR("recovery", "texture cache release failed");
                goto done;
            }
            phase_ = Phase::shutdown;
            break;
        case Phase::shutdown:
            if (!rhi_shutdown_checked()) goto done;
            phase_ = !std::strcmp(rhi_backend(), "gl") ? Phase::recreate_context : Phase::initialize;
            break;
        case Phase::recreate_context:
            if (!config_.recreate_gl_context(config_.user)) {
                LOG_ERROR("recovery", "OpenGL context replacement failed");
                goto done;
            }
            phase_ = Phase::initialize;
            break;
        case Phase::initialize:
            if (!rhi_init_checked()) {
                phase_ = Phase::cleanup_init;
                goto done;
            }
            phase_ = Phase::resume_textures;
            break;
        case Phase::cleanup_init:
            if (!rhi_shutdown_checked()) goto done;
            phase_ = !std::strcmp(rhi_backend(), "gl") ? Phase::recreate_context : Phase::initialize;
            break;
        case Phase::resume_textures:
            if (!texture_resume()) goto done;
            next_ = 0;
            phase_ = Phase::restore;
            if (rhi_device_lost()) goto done;
            break;
        case Phase::restore:
            if (next_ != owners_.size()) {
                const RecoveryOwner &owner = owners_[next_];
                if (!owner.restore(owner.user)) {
                    LOG_ERROR("recovery", "GPU owner '%s' could not restore its resources", owner.name);
                    goto done;
                }
                ++next_;
                if (rhi_device_lost()) {
                    LOG_ERROR("recovery", "replacement device was lost while restoring '%s'", owner.name);
                    goto done;
                }
                break;
            }
            phase_ = Phase::resume_assets;
            break;
        case Phase::resume_assets:
            if (!asset_resume_streaming(config_.asset_upload)) goto done;
            phase_ = Phase::resume_producers;
            if (rhi_device_lost()) goto done;
            break;
        case Phase::resume_producers:
            if (!config_.resume_producers(config_.user)) {
                LOG_ERROR("recovery", "could not resume producers");
                goto done;
            }
            if (rhi_device_lost()) {
                LOG_ERROR("recovery", "replacement device was lost while resuming producers");
                phase_ = Phase::stop;
                goto done;
            }
            phase_ = Phase::ready;
            break;
        }
    }
done:
    running_ = false;
    return success;
}

} // namespace mare::render
