#ifndef MARE_RENDER_RESOLUTION_HH
#define MARE_RENDER_RESOLUTION_HH

#include <cerrno>
#include <cmath>
#include <cstdlib>

namespace mare::engine::render {

struct RenderResolution {
    int width;
    int height;
};

inline bool parse_render_scale(const char *text, double &scale) {
    if (!text || !*text) return false;
    char *end = nullptr;
    errno = 0;
    const double value = std::strtod(text, &end);
    if (end == text || *end != '\0' || errno == ERANGE ||
        !std::isfinite(value) || value < 0.5 || value > 1.0) return false;
    scale = value;
    return true;
}

inline RenderResolution render_resolution(int width, int height, double scale) {
    width = width > 0 ? width : 1;
    height = height > 0 ? height : 1;
    const int w = static_cast<int>(width * scale);
    const int h = static_cast<int>(height * scale);
    return {w > 0 ? w : 1, h > 0 ? h : 1};
}

} // namespace mare::engine::render

#endif
