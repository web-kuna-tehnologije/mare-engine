#ifndef MARE_STRATEGIC_RIVER_BANKS_HH
#define MARE_STRATEGIC_RIVER_BANKS_HH

#include <algorithm>

namespace mare::engine::render {
constexpr float strategic_river_bank_reach = 8.f;

inline float river_bank_blend(float a, float b, float x) {
    float t = std::clamp((x - a) / (b - a), 0.f, 1.f);
    return t * t * (3.f - 2.f * t);
}

// A navigable channel on the strategic map. The bed sits just under the sea (deep enough that the
// swell never shows ground through it, -0.34 was ~150 m and the 16x relief turned every reach into
// a canyon the sea then filled as a lake); the bank rises to a low levee by 1.25 half-widths and the
// valley side returns to the measured ground over a run bounded by its steepness (lowland valleys rejoin within a fraction of a unit).
inline float strategic_river_height(float ground, float distance, float width) {
    const float bed = -0.09f;
    const float bank = std::min(ground, 0.07f);
    const float shoulder = 1.25f * width;
    const float outer = std::min(strategic_river_bank_reach,
                                 std::max(2.2f * width, shoulder + std::max(ground - bank, 0.f) * 2.6f));
    if (distance <= shoulder)
        return std::min(ground, bed + (bank - bed) * river_bank_blend(width, shoulder, distance));
    if (distance >= outer || outer <= shoulder) return ground;
    return bank + (ground - bank) * river_bank_blend(shoulder, outer, distance);
}
}
#endif
