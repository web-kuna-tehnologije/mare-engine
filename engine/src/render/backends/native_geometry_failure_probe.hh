#ifndef MARE_NATIVE_GEOMETRY_FAILURE_PROBE_HH
#define MARE_NATIVE_GEOMETRY_FAILURE_PROBE_HH

#include "render/rhi_device.hh"
#include <cstdio>
#include <cstring>

namespace mare::engine::rhi {
inline int geometry_allocation_failure_probe(Device &device, int &countdown, bool &retirement_failure,
                                             bool &registry_failure) {
    const rhi_attr_t attrs[] = {{"position", 0, 2, 0, 0}, {"instance", 1, 2, 0, 1}};
    const rhi_layout_t layout = {attrs, 2, {2 * sizeof(float), 2 * sizeof(float)}};
    const float vertices[] = {0, 0, 1, 0, 0, 1};
    const unsigned indices[] = {0, 1, 2};
    const rhi_mem_t baseline = device.memory();
    if (!baseline.geometry_breakdown_supported) return 0;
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
            after.nbuffers != baseline.nbuffers ||
            after.active_vertex_bytes != baseline.active_vertex_bytes ||
            after.active_index_bytes != baseline.active_index_bytes ||
            after.active_instance_bytes != baseline.active_instance_bytes || errors != 1) return 0;
    }
    rhi_geometry_t reference = device.geometry_make(&layout, vertices, 3, indices, 3);
    if (!reference.vao || device.check_errors("geometry registry reference")) return 0;
    unsigned next_id = reference.vao + 1;
    device.geometry_free(&reference);
    const int reference_free_errors = device.check_errors("geometry registry reference cleanup");
    if (reference.vao || reference_free_errors) return 0;
    for (int in_frame = 0; in_frame < 2; ++in_frame) {
        if (in_frame && device.frame_begin(640, 360, 0, 0, 0) != RHI_FRAME_READY) return 0;
        registry_failure = true;
        rhi_geometry_t failed = device.geometry_make(&layout, vertices, 3, indices, 3);
        const int errors = device.check_errors("expected geometry registry allocation failure");
        const rhi_mem_t after = device.memory();
        bool passed = !registry_failure && !failed.vao && errors == 1 &&
                      after.buffers == baseline.buffers && after.nbuffers == baseline.nbuffers &&
                      after.active_vertex_bytes == baseline.active_vertex_bytes &&
                      after.active_index_bytes == baseline.active_index_bytes &&
                      after.active_instance_bytes == baseline.active_instance_bytes;
        rhi_geometry_t retry = device.geometry_make(&layout, vertices, 3, indices, 3);
        const int retry_errors = device.check_errors("geometry registry retry");
        if (retry.vao != next_id++ || retry_errors) passed = false;
        if (retry.vao) device.geometry_free(&retry);
        const int free_errors = device.check_errors("geometry registry retry cleanup");
        if (retry.vao || free_errors) passed = false;
        if (in_frame && device.frame_end() != RHI_FRAME_READY) return 0;
        if (in_frame) for (int frame = 0; frame < 3; ++frame) {
            if (device.frame_begin(640, 360, 0, 0, 0) != RHI_FRAME_READY ||
                device.frame_end() != RHI_FRAME_READY) return 0;
        }
        if (!passed) { if (failed.vao) device.geometry_free(&failed); return 0; }
    }
    rhi_geometry_t geometry = device.geometry_make(&layout, vertices, 3, indices, 3);
    const int retry_errors = device.check_errors("geometry allocation retry");
    if (!geometry.vao || retry_errors) {
        if (geometry.vao) device.geometry_free(&geometry);
        return 0;
    }
    const rhi_mem_t created = device.memory();
    if (created.active_vertex_bytes != baseline.active_vertex_bytes + sizeof(vertices) ||
        created.active_index_bytes != baseline.active_index_bytes + sizeof(indices) ||
        created.active_instance_bytes != baseline.active_instance_bytes + 256 * layout.stride[1]) {
        device.geometry_free(&geometry);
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
               current.active_vertex_bytes == memory.active_vertex_bytes &&
               current.active_index_bytes == memory.active_index_bytes &&
               current.active_instance_bytes == memory.active_instance_bytes &&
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
            int accepted = 0;
            if (instance_update) accepted = device.geometry_instances_checked(&geometry, instances, 600);
            else device.geometry_update(&geometry, updated_vertices, 6);
            const bool injected = countdown == 0;
            countdown = 0;
            if (!injected || accepted || device.check_errors("expected geometry update allocation failure") != 1 ||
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
        const int instances_accepted = device.geometry_instances_checked(&geometry, instances, 600);
        const rhi_mem_t after_retry = device.memory();
        const size_t expected_growth = in_frame ? 0 :
            3 * layout.stride[0] + (size_t)(600 - 256) * layout.stride[1];
        passed = instances_accepted && geometry.nverts == 6 && geometry.inst_capacity == 600 &&
                 after_retry.active_vertex_bytes == baseline.active_vertex_bytes + sizeof(updated_vertices) &&
                 after_retry.active_index_bytes == baseline.active_index_bytes + sizeof(indices) &&
                 after_retry.active_instance_bytes == baseline.active_instance_bytes + sizeof(instances) &&
                 after_retry.buffers == before_retry.buffers + expected_growth &&
                 after_retry.nbuffers == before_retry.nbuffers &&
                 device.frame_stats().upload_bytes == uploaded +
                     sizeof(updated_vertices) + sizeof(instances) &&
                 !device.check_errors("geometry update allocation retry");
    }
    if (passed && device.frame_begin(640, 360, 0, 0, 0) == RHI_FRAME_READY) {
        for (int operation = 0; operation < 3; ++operation) {
            const rhi_geometry_t before = geometry;
            const rhi_mem_t memory = device.memory();
            const size_t uploaded = device.frame_stats().upload_bytes;
            retirement_failure = true;
            if (operation == 0) device.geometry_update(&geometry, updated_vertices, 6);
            else if (operation == 1) {
                if (device.geometry_instances_checked(&geometry, instances, 600)) passed = false;
            }
            else device.geometry_free(&geometry);
            const int errors = device.check_errors("expected geometry retirement allocation failure");
            if (retirement_failure || errors != 1 || !unchanged(before, memory, uploaded)) passed = false;
        }
        device.geometry_update(&geometry, updated_vertices, 6);
        device.geometry_instances(&geometry, instances, 600);
        if (device.check_errors("geometry retirement update retry")) passed = false;
        device.geometry_free(&geometry);
        const int free_errors = device.check_errors("geometry retirement free retry");
        if (geometry.vao || free_errors) passed = false;
        if (device.frame_end() != RHI_FRAME_READY) passed = false;
    } else passed = false;
    if (geometry.vao) device.geometry_free(&geometry);
    for (int frame = 0; frame < 3 && passed; ++frame) {
        if (device.frame_begin(640, 360, 0, 0, 0) != RHI_FRAME_READY ||
            device.frame_end() != RHI_FRAME_READY) passed = false;
    }
    const rhi_mem_t after = device.memory();
    return passed && !geometry.vao && after.buffers == baseline.buffers &&
           after.nbuffers == baseline.nbuffers &&
           after.active_vertex_bytes == baseline.active_vertex_bytes &&
           after.active_index_bytes == baseline.active_index_bytes &&
           after.active_instance_bytes == baseline.active_instance_bytes &&
           !device.check_errors("geometry allocation cleanup");
}

template<class Inspect>
int dynamic_geometry_reuse_probe(Device &device, const unsigned long long &allocations,
                                 int &countdown, bool &retirement_failure, bool free_in_frame, Inspect inspect) {
    const rhi_attr_t attrs[] = {{"position", 0, 2, 0, 0}, {"instance", 1, 2, 0, 1}};
    const rhi_layout_t layout = {attrs, 2, {2 * sizeof(float), 2 * sizeof(float)}};
    float vertices[6] = {}, instances[8] = {};
    const rhi_mem_t baseline = device.memory();
    rhi_geometry_t geometry = device.geometry_make(&layout, vertices, 3, nullptr, 0);
    if (!geometry.vao || device.check_errors("dynamic geometry reuse setup")) return 0;
    unsigned long long warmed_allocations = 0;
    rhi_mem_t warmed_memory = {};
    bool passed = true;
    for (int frame = 0; frame < 96 && passed; ++frame) {
        if (device.frame_begin(640, 360, 0, 0, 0) != RHI_FRAME_READY) { passed = false; break; }
        device.frame_stats_reset();
        if (frame == 16) {
            const auto mapped = inspect(geometry);
            const rhi_mem_t before = device.memory();
            const auto before_allocations = allocations;
            for (int instances_update = 0; instances_update < 2; ++instances_update) {
                countdown = 1;
                if (instances_update) device.geometry_instances(&geometry, instances, 4);
                else device.geometry_update(&geometry, vertices, 3);
                const bool injected = countdown == 0;
                countdown = 0;
                const auto after_mapped = inspect(geometry);
                const rhi_mem_t after = device.memory();
                if (!injected || device.check_errors("expected warm-cache update allocation failure") != 1 ||
                    allocations != before_allocations || after.buffers != before.buffers ||
                    after.nbuffers != before.nbuffers || device.frame_stats().upload_bytes ||
                    mapped != after_mapped || std::memcmp(mapped.first, vertices, sizeof vertices) ||
                    std::memcmp(mapped.second, instances, sizeof instances)) passed = false;
            }
            for (int operation = 0; operation < 3; ++operation) {
                retirement_failure = true;
                if (operation == 0) device.geometry_update(&geometry, vertices, 3);
                else if (operation == 1) device.geometry_instances(&geometry, instances, 4);
                else device.geometry_free(&geometry);
                const int errors = device.check_errors("expected warm-cache retirement failure");
                const auto after_mapped = inspect(geometry);
                const rhi_mem_t after = device.memory();
                if (retirement_failure || errors != 1 || allocations != before_allocations ||
                    after.buffers != before.buffers || after.nbuffers != before.nbuffers ||
                    after.cached_geometry_bytes != before.cached_geometry_bytes ||
                    after.pending_dynamic_bytes != before.pending_dynamic_bytes ||
                    device.frame_stats().upload_bytes || mapped != after_mapped ||
                    !mapped.first || !mapped.second ||
                    std::memcmp(mapped.first, vertices, sizeof vertices) ||
                    std::memcmp(mapped.second, instances, sizeof instances)) passed = false;
            }
        }
        const void *previous_vertices = nullptr, *previous_instances = nullptr;
        float saved_vertices[6] = {}, saved_instances[8] = {};
        for (int update = 0; update < 2; ++update) {
            for (int i = 0; i < 6; ++i) vertices[i] = float(frame * 100 + update * 10 + i);
            for (int i = 0; i < 8; ++i) instances[i] = -float(frame * 100 + update * 10 + i);
            device.geometry_update(&geometry, vertices, 3);
            device.geometry_instances(&geometry, instances, 4);
            const auto mapped = inspect(geometry);
            if (!mapped.first || !mapped.second ||
                std::memcmp(mapped.first, vertices, sizeof vertices) ||
                std::memcmp(mapped.second, instances, sizeof instances) ||
                (previous_vertices &&
                 (mapped.first == previous_vertices || mapped.second == previous_instances ||
                  std::memcmp(previous_vertices, saved_vertices, sizeof saved_vertices) ||
                  std::memcmp(previous_instances, saved_instances, sizeof saved_instances)))) {
                passed = false;
                break;
            }
            previous_vertices = mapped.first;
            previous_instances = mapped.second;
            std::memcpy(saved_vertices, vertices, sizeof vertices);
            std::memcpy(saved_instances, instances, sizeof instances);
        }
        if (device.frame_stats().upload_bytes != 2 * (sizeof vertices + sizeof instances) ||
            device.check_errors("dynamic geometry reuse uploads")) passed = false;
        const rhi_mem_t moving_memory = device.memory();
        if (!moving_memory.geometry_breakdown_supported ||
            moving_memory.active_vertex_bytes != baseline.active_vertex_bytes + sizeof vertices ||
            moving_memory.active_index_bytes != baseline.active_index_bytes ||
            moving_memory.active_instance_bytes != baseline.active_instance_bytes + 256 * layout.stride[1] ||
            moving_memory.pending_dynamic_count < 4 ||
            moving_memory.pending_dynamic_bytes < 2 * (sizeof vertices + sizeof instances) ||
            moving_memory.cached_geometry_bytes + moving_memory.cached_draw_bytes +
                moving_memory.pending_dynamic_bytes > moving_memory.buffers ||
            moving_memory.cached_geometry_count + moving_memory.cached_draw_count +
                moving_memory.pending_dynamic_count > moving_memory.nbuffers) passed = false;
        if (passed && frame == 95 && free_in_frame) {
            device.geometry_free(&geometry);
            const rhi_mem_t freed = device.memory();
            if (geometry.vao || freed.active_vertex_bytes != baseline.active_vertex_bytes ||
                freed.active_index_bytes != baseline.active_index_bytes ||
                freed.active_instance_bytes != baseline.active_instance_bytes ||
                freed.pending_dynamic_bytes < moving_memory.pending_dynamic_bytes + sizeof vertices +
                                              256 * layout.stride[1]) passed = false;
        }
        if (device.frame_end() != RHI_FRAME_READY) passed = false;
        if (frame == 15) {
            warmed_allocations = allocations;
            warmed_memory = device.memory();
        } else if (frame > 15 && !(frame == 95 && free_in_frame)) {
            const rhi_mem_t memory = device.memory();
            if (allocations != warmed_allocations || memory.buffers != warmed_memory.buffers ||
                memory.nbuffers != warmed_memory.nbuffers) passed = false;
        }
    }
    device.geometry_free(&geometry);
    for (int frame = 0; frame < 3 && passed; ++frame) {
        if (device.frame_begin(640, 360, 0, 0, 0) != RHI_FRAME_READY) { passed = false; break; }
        if (device.frame_end() != RHI_FRAME_READY) passed = false;
    }
    const rhi_mem_t after = device.memory();
    passed = passed && !geometry.vao && after.buffers == baseline.buffers &&
             after.nbuffers == baseline.nbuffers && !after.cached_geometry_count &&
             after.active_vertex_bytes == baseline.active_vertex_bytes &&
             after.active_index_bytes == baseline.active_index_bytes &&
             after.active_instance_bytes == baseline.active_instance_bytes &&
             !after.cached_geometry_bytes && !after.pending_dynamic_count &&
             !after.pending_dynamic_bytes && !device.check_errors("dynamic geometry reuse cleanup");
    if (passed)
        std::printf("dynamic geometry reuse: 96 frames, 384 updates, no allocations after frame 16, "
                    "warm-cache failure retention, in-frame payload isolation and %s cleanup passed\n",
                    free_in_frame ? "in-frame free" : "idle free");
    return passed ? 1 : 0;
}
}
#endif
