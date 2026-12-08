#ifndef MARE_RENDER_TARGET_RESIZE_HH
#define MARE_RENDER_TARGET_RESIZE_HH

#include "rhi.h"
#include "core/diag.h"
#include <array>

namespace mare::engine::render {

// Allocate the entire group before retiring any live target. Call inside a frame,
// where the backend can defer destruction until recorded users have completed.
template<size_t N>
bool resize_render_targets(const std::array<rhi_target_t *, N> &targets,
                           int w, int h, rhi_format_t format, int depth) {
    bool matches = true;
    for (const auto *target : targets)
        matches = matches && target->fbo && target->w == w && target->h == h &&
            target->color.id && target->color.fmt == format && (!!target->depth.id == !!depth);
    if (matches) return true;
    std::array<rhi_target_t, N> replacements = {};
    for (auto &replacement : replacements) {
        replacement = rhi_target_make(w, h, format, depth);
        if (!replacement.fbo) {
            for (auto &allocated : replacements)
                if (allocated.fbo) rhi_target_free(&allocated);
            LOG_ERROR("gpu", "render target group resize to %dx%d failed; retaining previous targets", w, h);
            return false;
        }
    }
    for (size_t i = 0; i < N; ++i) {
        rhi_target_t old = *targets[i];
        *targets[i] = replacements[i];
        if (old.fbo) rhi_target_free(&old);
    }
    return true;
}
}
#endif
