#ifndef MARE_NATIVE_ANISOTROPY_HH
#define MARE_NATIVE_ANISOTROPY_HH

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace mare::engine::rhi {

inline bool parse_anisotropy(const char *text, float maximum, float &level) {
    if (!text) {
        level = maximum;
        return true;
    }
    char *end = nullptr;
    const float value = std::strtof(text, &end);
    if (end == text || *end != '\0' || !std::isfinite(value)) return false;
    level = std::max(1.f, std::min(maximum, value));
    return true;
}

}

#endif
