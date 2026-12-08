#ifndef MARE_NATIVE_GEOMETRY_FAILURE_PROBE_HH
#define MARE_NATIVE_GEOMETRY_FAILURE_PROBE_HH

#include "render/rhi_device.hh"

namespace mare::engine::rhi {
inline int geometry_allocation_failure_probe(Device &device, int &countdown) {
    const rhi_attr_t attrs[] = {{"position", 0, 2, 0, 0}, {"instance", 1, 2, 0, 1}};
    const rhi_layout_t layout = {attrs, 2, {2 * sizeof(float), 2 * sizeof(float)}};
    const float vertices[] = {0, 0, 1, 0, 0, 1};
    const unsigned indices[] = {0, 1, 2};
    const rhi_mem_t baseline = device.memory();
    if (device.check_errors("before geometry allocation failure probe")) return 0;
    for (int step = 1; step <= 3; ++step) {
        countdown = step;
        rhi_geometry_t geometry = device.geometry_make(&layout, vertices, 3, indices, 3);
        countdown = 0;
        const rhi_mem_t after = device.memory();
        const int errors = device.check_errors("expected geometry allocation failure");
        const bool invalid = geometry.vao || geometry.vbo || geometry.ebo || geometry.ibo;
        if (invalid) device.geometry_free(&geometry);
        if (invalid || after.buffers != baseline.buffers ||
            after.nbuffers != baseline.nbuffers || errors != 1) return 0;
    }
    rhi_geometry_t geometry = device.geometry_make(&layout, vertices, 3, indices, 3);
    const int retry_errors = device.check_errors("geometry allocation retry");
    if (!geometry.vao || retry_errors) {
        if (geometry.vao) device.geometry_free(&geometry);
        return 0;
    }
    device.geometry_free(&geometry);
    const rhi_mem_t after = device.memory();
    return !geometry.vao && after.buffers == baseline.buffers &&
           after.nbuffers == baseline.nbuffers && !device.check_errors("geometry allocation cleanup");
}
}
#endif
