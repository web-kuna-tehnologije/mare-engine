#ifndef MARE_NATIVE_GPU_TIMING_HH
#define MARE_NATIVE_GPU_TIMING_HH

#include "../rhi.h"
#include <array>
#include <cmath>
#include <cstdint>
#include <string>

namespace mare::engine::rhi {

class NativeGpuTiming {
public:
    static constexpr unsigned queries_per_frame = RHI_GPU_SCOPES * 2;
    static constexpr unsigned frame_slots = 2;

    int scope(const char *name) {
        if (!name || !*name) return -1;
        for (int i = 0; i < count_; ++i)
            if (names_[i] == name) return i;
        if (count_ == RHI_GPU_SCOPES) return -1;
        names_[count_] = name;
        return count_++;
    }
    int count() const { return count_; }
    const char *name(int scope) const { return valid(scope) ? names_[scope].c_str() : ""; }
    float ms(int scope) const { return valid(scope) ? milliseconds_[scope] : 0.f; }
    bool valid(int scope) const { return scope >= 0 && scope < count_; }
    bool open() const { return open_ >= 0; }
    void prepare(unsigned slot) {
        slot_ = slot;
        issued_[slot].fill(false);
        open_ = -1;
    }
    int begin(int scope) {
        if (!valid(scope) || open() || issued_[slot_][scope]) return -1;
        open_ = scope;
        return static_cast<int>(slot_ * queries_per_frame + scope * 2);
    }
    int end() {
        if (!open()) return -1;
        int query = static_cast<int>(slot_ * queries_per_frame + open_ * 2 + 1);
        issued_[slot_][open_] = true;
        open_ = -1;
        return query;
    }
    bool issued(unsigned slot, int scope) const { return issued_[slot][scope]; }
    bool complete(int scope, uint64_t start, uint64_t end, unsigned bits, double tick_ms) {
        if (!valid(scope) || !bits || bits > 64 || !std::isfinite(tick_ms) || tick_ms <= 0)
            return false;
        const uint64_t mask = bits == 64 ? UINT64_MAX : (uint64_t{1} << bits) - 1;
        const double elapsed = static_cast<double>((end - start) & mask) * tick_ms;
        if (!std::isfinite(elapsed) || elapsed > 3.402823466e38) return false;
        milliseconds_[scope] = static_cast<float>(elapsed);
        return true;
    }

private:
    std::array<std::string, RHI_GPU_SCOPES> names_;
    std::array<float, RHI_GPU_SCOPES> milliseconds_ = {};
    std::array<std::array<bool, RHI_GPU_SCOPES>, frame_slots> issued_ = {};
    int count_ = 0, open_ = -1;
    unsigned slot_ = 0;
};

}
#endif
