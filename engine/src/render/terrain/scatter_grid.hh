#ifndef MARE_SCATTER_GRID_HH
#define MARE_SCATTER_GRID_HH

#include <algorithm>
#include <cmath>

namespace mare::engine::render {

struct scatter_grid_t {
    int stride;
    int samples;
    float step;
};

inline scatter_grid_t scatter_grid(int terrain_samples, float terrain_step) {
    constexpr float reference_step = 80.f / 511.f;
    const int stride = std::max(1, static_cast<int>(std::round(reference_step / terrain_step)));
    return {stride, (terrain_samples - 1) / stride + 1, terrain_step * stride};
}

inline bool scatter_in_near_ring(float x, float z, float x0, float z0, float extent) {
    return x >= x0 && x <= x0 + extent && z >= z0 && z <= z0 + extent;
}

}

#endif
