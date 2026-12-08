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
    const float updated_vertices[12] = {};
    const float instances[1200] = {};
    const auto unchanged = [&](const rhi_geometry_t &before, const rhi_mem_t &memory,
                               size_t uploaded) {
        const rhi_mem_t current = device.memory();
        return geometry.vao == before.vao && geometry.vbo == before.vbo &&
               geometry.ebo == before.ebo && geometry.ibo == before.ibo &&
               geometry.nverts == before.nverts && geometry.inst_capacity == before.inst_capacity &&
               current.buffers == memory.buffers && current.nbuffers == memory.nbuffers &&
               device.frame_stats().upload_bytes == uploaded;
    };
    bool passed = true;
    for (int in_frame = 0; in_frame < 2 && passed; ++in_frame) {
        if (in_frame && device.frame_begin(640, 360, 0, 0, 0) != RHI_FRAME_READY) {
            passed = false;
            break;
        }
        for (int instance_update = 0; instance_update < 2; ++instance_update) {
            const rhi_geometry_t before = geometry;
            const rhi_mem_t memory = device.memory();
            const size_t uploaded = device.frame_stats().upload_bytes;
            countdown = 1;
            if (instance_update) device.geometry_instances(&geometry, instances, 600);
            else device.geometry_update(&geometry, updated_vertices, 6);
            const bool injected = countdown == 0;
            countdown = 0;
            if (!injected || device.check_errors("expected geometry update allocation failure") != 1 ||
                !unchanged(before, memory, uploaded)) {
                passed = false;
                break;
            }
        }
        if (in_frame && device.frame_end() != RHI_FRAME_READY) passed = false;
        if (!passed) break;
        const rhi_mem_t before_retry = device.memory();
        const size_t uploaded = device.frame_stats().upload_bytes;
        device.geometry_update(&geometry, updated_vertices, 6);
        device.geometry_instances(&geometry, instances, 600);
        const rhi_mem_t after_retry = device.memory();
        const size_t expected_growth = in_frame ? 0 :
            3 * layout.stride[0] + (size_t)(600 - 256) * layout.stride[1];
        passed = geometry.nverts == 6 && geometry.inst_capacity == 600 &&
                 after_retry.buffers == before_retry.buffers + expected_growth &&
                 after_retry.nbuffers == before_retry.nbuffers &&
                 device.frame_stats().upload_bytes == uploaded +
                     sizeof(updated_vertices) + sizeof(instances) &&
                 !device.check_errors("geometry update allocation retry");
    }
    device.geometry_free(&geometry);
    const rhi_mem_t after = device.memory();
    return passed && !geometry.vao && after.buffers == baseline.buffers &&
           after.nbuffers == baseline.nbuffers && !device.check_errors("geometry allocation cleanup");
}
}
#endif
