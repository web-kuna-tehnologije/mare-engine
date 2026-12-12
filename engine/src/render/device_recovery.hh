// Render-thread coordination for a checked device restart.
#ifndef MARE_RENDER_DEVICE_RECOVERY_HH
#define MARE_RENDER_DEVICE_RECOVERY_HH

#include <cstddef>
#include <vector>
#include "rhi.h"

struct asset_t;
namespace mare::core { class WorkerPool; }
namespace mare::runtime { class EngineContext; }

namespace mare::render {

// Owners are registered in dependency order: release is in reverse order,
// restoration in forward order. Both operations must be retryable after a
// partial failure, including release when already released, and retain any
// handles whose destruction failed.
struct RecoveryOwner {
    const char *name;
    void *user;
    bool (*release)(void *);
    bool (*restore)(void *);
};

struct RecoveryConfig {
    void *user;
    // Must stop/join every producer outside the job pool before returning true.
    bool (*stop_producers)(void *);
    // On failure producers must remain stopped. Called only after all owners
    // and both streaming systems have resumed.
    bool (*resume_producers)(void *);
    void (*asset_upload)(asset_t *, int);
    // OpenGL only: replace the old window/context, make the new context current
    // and reload GL entry points. Must be retryable after failure.
    bool (*recreate_gl_context)(void *) = nullptr;
};

class DeviceRecovery {
public:
    explicit DeviceRecovery(const RecoveryConfig &config);
    DeviceRecovery(const DeviceRecovery &) = delete;
    DeviceRecovery &operator=(const DeviceRecovery &) = delete;

    // UI and debug draw are included. Register every other GPU owner,
    // including client-owned owners, before recovery.
    // Owner names, callbacks and user data must outlive this object.
    bool add_owner(const RecoveryOwner &owner);
    // Call between frames on the initialized job pool's owner thread, with
    // the same engine context throughout. On false, do not render or submit
    // external work; call again to retry the failed phase. A failed restore
    // callback must not leave jobs in flight or restart a producer.
    bool recover();
    bool in_progress() const;
    // Drop the failed frame and retry recovery on subsequent calls. Unrelated
    // frame errors are returned unchanged; SKIPPED means no frame is open.
    rhi_frame_result_t frame_begin(int w, int h, float r, float g, float b);
    rhi_frame_result_t frame_end();

private:
    enum class Phase {
        ready, stop, release, textures, shutdown, recreate_context, initialize,
        cleanup_init, resume_textures, restore, resume_assets, resume_producers
    };
    RecoveryConfig config_;
    std::vector<RecoveryOwner> owners_;
    Phase phase_ = Phase::ready;
    std::size_t next_ = 0;
    bool running_ = false;
    core::WorkerPool *pool_ = nullptr;
    runtime::EngineContext *context_ = nullptr;
};

} // namespace mare::render
#endif
