#include "platform/platform.hh"
#include "render/backends/rhi_backends.h"
#include "render/debug_draw.hh"
#include "render/rhi.h"
#include "ui/ui.hh"
#include "native_ui_shaders.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h> // portability-ok: guarded Win32 GPU probe window controls
#endif

namespace {

bool check(bool condition, const char *message) {
    if (!condition) std::fprintf(stderr, "%s\n", message);
    return condition;
}

void quad(float *vertices, float x0, float y0, float x1, float y1, float r, float g, float b) {
    const float points[][2] = {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y0}, {x1, y1}, {x0, y1}};
    for (int i = 0; i < 6; ++i) {
        float *v = vertices + i * 8;
        v[0] = points[i][0]; v[1] = points[i][1]; v[2] = v[3] = 0.5f;
        v[4] = r; v[5] = g; v[6] = b; v[7] = 1.f;
    }
}

bool pixel(const std::vector<unsigned char> &image, int width, int x, int y,
           int r, int g, int b, int a) {
    const unsigned char *p = image.data() + ((size_t)y * width + x) * 4;
    const int expected[] = {r, g, b, a};
    for (int i = 0; i < 4; ++i) {
        if (std::abs((int)p[i] - expected[i]) > 2) {
            std::fprintf(stderr, "pixel (%d,%d) = %u,%u,%u,%u; expected %d,%d,%d,%d\n",
                         x, y, p[0], p[1], p[2], p[3], r, g, b, a);
            return false;
        }
    }
    return true;
}

void read_gl_target(std::vector<unsigned char> &output, int width, int height) {
    rhi_read_pixels(0, 0, width, height, output.data());
    const size_t row_bytes = (size_t)width * 4;
    for (int y = 0; y < height / 2; ++y) {
        unsigned char *a = output.data() + (size_t)y * row_bytes;
        unsigned char *b = output.data() + (size_t)(height - 1 - y) * row_bytes;
        for (size_t i = 0; i < row_bytes; ++i) std::swap(a[i], b[i]);
    }
}

bool read_native_target(const char *backend, const rhi_target_t &target,
                        std::vector<unsigned char> &output) {
    if (!std::strcmp(backend, "vulkan"))
        return mare::engine::rhi::vulkan_texture_readback(&target.color, output.data(), output.size()) == 1;
    if (!std::strcmp(backend, "dx12"))
        return mare::engine::rhi::dx12_texture_readback(&target.color, output.data(), output.size()) == 1;
    return false;
}

bool save_capture(const char *capture, const std::vector<unsigned char> &output) {
    if (!capture) return true;
    FILE *file = std::fopen(capture, "wb");
    if (!file) {
        std::fprintf(stderr, "cannot create UI pixel capture: %s\n", capture);
        return false;
    }
    const size_t written = std::fwrite(output.data(), 1, output.size(), file);
    const int closed = std::fclose(file);
    return check(written == output.size() && closed == 0, "UI pixel capture write failed");
}

bool collect_ui_frames(int width, int height) {
    for (int i = 0; i < 2; ++i) {
        if (rhi_frame_begin(width, height, 0, 0, 0) != RHI_FRAME_READY ||
            rhi_frame_end() != RHI_FRAME_READY)
            return false;
    }
    return true;
}

bool ui_lifecycle(const char *backend, int width, int height, const char *capture) {
    constexpr int target_w = 320, target_h = 240;
    if (!check(mare::ui::init(), "actual UI initialization failed")) return false;
    const unsigned char image_pixels[] = {20, 200, 40, 255};
    const int image = mare::ui::image_make(1, 1, image_pixels);
    rhi_target_t target = rhi_target_make(target_w, target_h, RHI_FMT_RGBA8, 1);
    bool ok = check(image != 0 && target.fbo, "actual UI image or target creation failed");
    std::vector<unsigned char> output((size_t)target_w * target_h * 4);
    bool read = false;
    for (int frame = 0; frame < 2 && ok; ++frame) {
        if (rhi_frame_begin(width, height, 0, 0, 0) != RHI_FRAME_READY) {
            std::fprintf(stderr, "actual UI frame did not begin\n");
            ok = false;
            break;
        }
        if (frame == 0) rhi_target_begin(&target, 0, 0, 0);
        mare::ui::begin();
        mu_Context *ctx = mare::ui::context();
        if (mu_begin_window(ctx, "Native UI", mu_rect(8, 8, 200, 150))) {
            mu_draw_rect(ctx, mu_rect(20, 40, 60, 20), mu_color(255, 0, 0, 128));
            mu_draw_text(ctx, nullptr, "Mare", -1, mu_vec2(20, 65), mu_color(255, 255, 255, 255));
            mare::ui::draw_image(ctx, image, mu_rect(20, 90, 20, 20));
            mu_end_window(ctx);
        } else {
            std::fprintf(stderr, "actual UI window did not begin\n");
            ok = false;
        }
        if (frame == 0) {
            mare::ui::end_and_draw_to_target(&target);
            if (!std::strcmp(backend, "gl")) {
                read_gl_target(output, target_w, target_h);
                read = true;
            }
            rhi_backbuffer(width, height);
        } else {
            mare::ui::end_and_draw(width, height);
        }
        ok = check(mare::ui::quads_last_frame() > 0, "actual UI produced no quads") && ok;
        ok = check(rhi_frame_end() == RHI_FRAME_READY, "actual UI frame did not present") && ok;
        if (frame == 0 && std::strcmp(backend, "gl"))
            read = read_native_target(backend, target, output);
    }
    ok = check(read, "actual UI target readback failed") && ok;
    if (read) ok = save_capture(capture, output) && ok;
    rhi_target_free(&target);
    mare::ui::image_free(image);
    mare::ui::shutdown();
    return check(rhi_check_errors("actual native UI lifecycle") == 0,
                 "actual UI emitted RHI errors") && ok;
}

bool debug_lines(const char *backend, int window_w, int window_h, const char *capture) {
    using namespace mare::engine::rhi;
    constexpr int width = 128, height = 96;
    if (!check(collect_ui_frames(window_w, window_h), "debug line baseline collection failed")) return false;
    const rhi_mem_t baseline = rhi_memory();
    const rhi_attr_t debug_attrs[] = {{"a_pos", 0, 3, 0, 0}, {"a_col", 0, 4, 12, 0}};
    const rhi_layout_t debug_layout = {debug_attrs, 2, {7 * (int)sizeof(float), 0}};
    const char *debug_uniforms[] = {"u_vp", nullptr};
    rhi_pipeline_desc_t debug_desc = {};
    debug_desc.vs = native_ui_packages[2].vertex_source;
    debug_desc.fs = native_ui_packages[2].fragment_source;
    debug_desc.layout = &debug_layout; debug_desc.uniforms = debug_uniforms; debug_desc.blend = RHI_BLEND_ALPHA;
    if (std::strcmp(backend, "gl")) {
        rhi_pipeline_t wrong = rhi_pipeline_make(&debug_desc);
        if (!check(!wrong.id && rhi_check_errors("debug topology mismatch") == 1,
                   "debug shader accepted triangle topology")) return false;
        debug_desc.lines = 1;
        rhi_pipeline_t line = rhi_pipeline_make(&debug_desc);
        if (!check(line.id != 0, "debug line pipeline creation failed")) return false;
        rhi_pipeline_t wrong_handle = line;
        wrong_handle.lines = 0;
        rhi_pipeline_bind(&wrong_handle);
        const bool rejected = check(rhi_check_errors("debug topology mutation") == 1,
                                    "debug pipeline accepted a topology mutation");
        rhi_pipeline_destroy(&line);
        if (!rejected) return false;
    }

    const rhi_attr_t attrs[] = {{"a_pos", 0, 2, 0, 0}, {"a_uv", 0, 2, 8, 0},
                                {"a_col", 0, 4, 16, 0}};
    const rhi_layout_t layout = {attrs, 3, {8 * (int)sizeof(float), 0}};
    const char *uniforms[] = {"u_screen", "u_atlas", nullptr};
    rhi_pipeline_desc_t desc = {};
    desc.vs = native_ui_packages[1].vertex_source;
    desc.fs = native_ui_packages[1].fragment_source;
    desc.layout = &layout; desc.uniforms = uniforms; desc.blend = RHI_BLEND_ALPHA;
    desc.depth_test = desc.depth_write = 1;
    rhi_pipeline_t occluder = rhi_pipeline_make(&desc);
    const unsigned char gray[] = {50, 50, 50, 255};
    rhi_texture_t texture = rhi_texture_make(1, 1, RHI_FMT_RGBA8, RHI_FILTER_NEAREST, RHI_WRAP_CLAMP, gray);
    rhi_target_t target = rhi_target_make(width, height, RHI_FMT_RGBA8, 1);
    float vertices[6 * 8] = {};
    quad(vertices, 42, 20, 86, 76, 1, 1, 1);
    rhi_geometry_t geometry = rhi_geometry_make(&layout, vertices, 6, nullptr, 0);
    bool ok = check(occluder.id && texture.id && target.fbo && geometry.vao,
                    "debug line test resources were not created");
    std::vector<unsigned char> output((size_t)width * height * 4);
    if (ok) ok = check(rhi_frame_begin(window_w, window_h, 0, 0, 0) == RHI_FRAME_READY,
                       "debug line frame did not begin");
    if (ok) {
        rhi_target_begin(&target, 0, 0, 0);
        rhi_pipeline_bind(&occluder);
        rhi_set_f2(rhi_uniform(&occluder, "u_screen"), (float)width, (float)height);
        rhi_set_i1(rhi_uniform(&occluder, "u_atlas"), 0);
        rhi_texture_bind(0, &texture);
        rhi_draw(&geometry, 0);
        mare::render::dd_line({-0.8f, 0.25f, 0.5f}, {0.8f, 0.25f, 0.5f},
                              mare::render::dd_opts().with_color(0xFF0000FFu));
        mare::render::dd_line({-0.8f, -0.25f, 0.5f}, {0.8f, -0.25f, 0.5f},
                              mare::render::dd_opts().with_color(0xFF00FF00u).with_top(1));
        mare::render::dd_flush(mat44_identity());
        ok = check(mare::render::dd_lines_queued() == 0, "debug line batches were not consumed") && ok;
        mare::render::dd_shutdown();
        if (!std::strcmp(backend, "gl")) read_gl_target(output, width, height);
        rhi_backbuffer(window_w, window_h);
        ok = check(rhi_frame_end() == RHI_FRAME_READY, "debug line frame did not present") && ok;
        if (ok && std::strcmp(backend, "gl"))
            ok = check(read_native_target(backend, target, output), "debug line readback failed") && ok;
        if (ok) ok = save_capture(capture, output);
    }
    rhi_geometry_free(&geometry);
    rhi_target_free(&target);
    rhi_texture_destroy(&texture);
    rhi_pipeline_destroy(&occluder);
    ok = check(collect_ui_frames(window_w, window_h), "debug line resource collection failed") && ok;
    const rhi_mem_t remaining = rhi_memory();
    ok = check(remaining.buffers == baseline.buffers && remaining.nbuffers == baseline.nbuffers &&
               remaining.textures == baseline.textures && remaining.ntextures == baseline.ntextures &&
               remaining.targets == baseline.targets, "debug line resources were not fully collected") && ok;
    return check(rhi_check_errors("debug lines") == 0, "debug lines emitted RHI errors") && ok;
}

bool rhi_pixels(const char *backend, int window_w, int window_h, const char *capture) {
    using namespace mare::engine::rhi;
    constexpr int width = 96, height = 64;
    if (!check(collect_ui_frames(window_w, window_h), "UI baseline collection frames failed"))
        return false;
    const rhi_mem_t baseline = rhi_memory();
    const rhi_attr_t attrs[] = {{"a_pos", 0, 2, 0, 0}, {"a_uv", 0, 2, 8, 0},
                                {"a_col", 0, 4, 16, 0}};
    const rhi_layout_t layout = {attrs, 3, {8 * (int)sizeof(float), 0}};
    const char *uniforms[] = {"u_screen", "u_atlas", nullptr};
    rhi_pipeline_desc_t desc = {};
    desc.vs = native_ui_packages[0].vertex_source;
    desc.fs = native_ui_packages[0].fragment_source;
    desc.layout = &layout; desc.uniforms = uniforms; desc.blend = RHI_BLEND_ALPHA;
    rhi_pipeline_t atlas = rhi_pipeline_make(&desc);
    desc.fs = native_ui_packages[1].fragment_source;
    rhi_pipeline_t images = rhi_pipeline_make(&desc);
    if (!check(atlas.id && images.id, "real UI shader pipelines were not created")) return false;

    if (std::strcmp(backend, "gl")) {
        std::string stale_source = desc.vs;
        stale_source += "\n// changed";
        desc.vs = stale_source.c_str();
        const rhi_pipeline_t stale = rhi_pipeline_make(&desc);
        if (!check(!stale.id && rhi_check_errors("stale UI shader") == 1,
                   "stale UI shader was not rejected")) return false;
        desc.vs = native_ui_packages[0].vertex_source;
        rhi_attr_t changed_attrs[] = {attrs[0], attrs[1], attrs[2]};
        changed_attrs[1].components = 3;
        const rhi_layout_t changed_layout = {changed_attrs, 3, {8 * (int)sizeof(float), 0}};
        desc.layout = &changed_layout;
        const rhi_pipeline_t changed = rhi_pipeline_make(&desc);
        if (!check(!changed.id && rhi_check_errors("changed UI layout") == 1,
                   "changed shader input layout was not rejected")) return false;
        desc.layout = &layout;
    }

    const unsigned char half_alpha[] = {255, 255, 255, 128};
    const unsigned char opaque[] = {255, 255, 255, 255};
    const unsigned char image_pixel[] = {40, 200, 80, 128};
    const unsigned char pattern[] = {255, 0, 0, 255, 0, 255, 0, 255,
                                     0, 0, 255, 255, 255, 255, 255, 255};
    const unsigned char mip_red[] = {255, 0, 0, 255, 255, 0, 0, 255,
                                     255, 0, 0, 255, 255, 0, 0, 255};
    const unsigned char mip_blue[] = {0, 0, 255, 255, 0, 0, 255, 255,
                                      0, 0, 255, 255, 0, 0, 255, 255};
    rhi_texture_t half = rhi_texture_make(1, 1, RHI_FMT_RGBA8, RHI_FILTER_NEAREST, RHI_WRAP_CLAMP, half_alpha);
    rhi_texture_t image = rhi_texture_make(1, 1, RHI_FMT_RGBA8, RHI_FILTER_NEAREST, RHI_WRAP_CLAMP, image_pixel);
    rhi_texture_t repeat = rhi_texture_make(2, 2, RHI_FMT_RGBA8, RHI_FILTER_NEAREST, RHI_WRAP_REPEAT, pattern);
    rhi_texture_t clamp = rhi_texture_make(2, 2, RHI_FMT_RGBA8, RHI_FILTER_NEAREST, RHI_WRAP_CLAMP, pattern);
    rhi_texture_t linear = rhi_texture_make(2, 2, RHI_FMT_RGBA8, RHI_FILTER_LINEAR, RHI_WRAP_CLAMP, pattern);
    rhi_texture_t mip = rhi_texture_make(2, 2, RHI_FMT_RGBA8, RHI_FILTER_MIPMAP, RHI_WRAP_CLAMP, mip_red);
    rhi_target_t target = rhi_target_make(width, height, RHI_FMT_RGBA8, 0);
    float vertices[6 * 8] = {};
    quad(vertices, 8, 4, 40, 24, 1, 0, 0);
    rhi_geometry_t geometry = rhi_geometry_make(&layout, vertices, 6, nullptr, 0);
    float indexed_vertices[4 * 8] = {};
    const float corners[][2] = {{48, 4}, {88, 4}, {88, 24}, {48, 24}};
    for (int i = 0; i < 4; ++i) {
        float *v = indexed_vertices + i * 8;
        v[0] = corners[i][0]; v[1] = corners[i][1]; v[2] = v[3] = 0.5f;
        v[4] = v[5] = v[6] = v[7] = 1.f;
    }
    const unsigned indices[] = {0, 1, 2, 0, 2, 3};
    rhi_geometry_t indexed = rhi_geometry_make(&layout, indexed_vertices, 4, indices, 6);
    rhi_attr_t mismatched_attrs[] = {attrs[0], attrs[1], attrs[2]};
    mismatched_attrs[1].offset = 0;
    const rhi_layout_t mismatched_layout = {mismatched_attrs, 3, {8 * (int)sizeof(float), 0}};
    rhi_geometry_t mismatched = rhi_geometry_make(&mismatched_layout, vertices, 6, nullptr, 0);
    if (!check(half.id && image.id && repeat.id && clamp.id && linear.id && mip.id &&
               target.fbo && geometry.vao && indexed.vao && mismatched.vao,
               "UI pixel-test resources were not created")) return false;
    if (!check(rhi_frame_begin(window_w, window_h, 0, 0, 0) == RHI_FRAME_READY,
               "UI pixel-test frame did not begin")) return false;
    rhi_target_begin(&target, 0, 0, 0);
    rhi_scissor(10, height - 18, 20, 10);
    rhi_pipeline_bind(&atlas);
    rhi_set_f2(rhi_uniform(&atlas, "u_screen"), (float)width, (float)height);
    rhi_set_i1(rhi_uniform(&atlas, "u_atlas"), 0);
    rhi_texture_bind(0, &half);
    if (std::strcmp(backend, "gl")) {
        rhi_draw(&mismatched, 0);
        if (!check(rhi_check_errors("mismatched UI geometry") == 1, "mismatched UI layout was not rejected"))
            return false;
        rhi_set_f2(rhi_uniform(&atlas, "u_screen"), std::numeric_limits<float>::quiet_NaN(), (float)height);
        rhi_draw(&geometry, 0);
        if (!check(rhi_check_errors("nonfinite UI dimensions") == 1, "nonfinite UI dimensions were not rejected"))
            return false;
        rhi_set_f2(rhi_uniform(&atlas, "u_screen"), (float)width, (float)height);
        rhi_texture_bind(0, &target.color);
        rhi_draw(&geometry, 0);
        if (!check(rhi_check_errors("active UI attachment") == 1, "active UI attachment was sampled"))
            return false;
        rhi_texture_bind(0, &half);
    }
    rhi_draw(&geometry, 0);
    rhi_texture_update(&half, opaque);

    rhi_scissor_off();
    rhi_pipeline_bind(&images);
    rhi_set_f2(rhi_uniform(&images, "u_screen"), (float)width, (float)height);
    rhi_set_i1(rhi_uniform(&images, "u_atlas"), 0);
    rhi_texture_bind(0, &image);
    rhi_draw(&indexed, 1);

    quad(vertices, 16, 64, 80, 104, 0, 0, 1);
    rhi_geometry_update(&geometry, vertices, 6);
    rhi_pipeline_bind(&atlas);
    rhi_set_f2(rhi_uniform(&atlas, "u_screen"), 2.f * width, 2.f * height);
    rhi_set_i1(rhi_uniform(&atlas, "u_atlas"), 1);
    rhi_texture_bind(1, &half);
    rhi_draw(&geometry, 0);

    rhi_pipeline_bind(&images);
    rhi_set_f2(rhi_uniform(&images, "u_screen"), (float)width, (float)height);
    rhi_set_i1(rhi_uniform(&images, "u_atlas"), 0);
    auto sample_quad = [&](float x, float y, const rhi_texture_t *texture, float u, float v) {
        quad(vertices, x, y, x + 8, y + 8, 1, 1, 1);
        for (int i = 0; i < 6; ++i) {
            vertices[i * 8 + 2] = u;
            vertices[i * 8 + 3] = v;
        }
        rhi_geometry_update(&geometry, vertices, 6);
        rhi_texture_bind(0, texture);
        rhi_draw(&geometry, 0);
    };
    sample_quad(48, 32, &repeat, 1.25f, 1.25f);
    sample_quad(58, 32, &clamp, 1.25f, 1.25f);
    sample_quad(68, 32, &linear, 0.5f, 0.5f);
    sample_quad(48, 44, &mip, 0.5f, 0.5f);
    rhi_texture_update(&mip, mip_blue);
    sample_quad(58, 44, &mip, 0.5f, 0.5f);

    rhi_geometry_free(&geometry);
    rhi_geometry_free(&indexed);
    rhi_geometry_free(&mismatched);
    rhi_pipeline_destroy(&atlas);
    rhi_pipeline_destroy(&images);
    rhi_texture_destroy(&half);
    rhi_texture_destroy(&image);
    rhi_texture_destroy(&repeat);
    rhi_texture_destroy(&clamp);
    rhi_texture_destroy(&linear);
    rhi_texture_destroy(&mip);
    std::vector<unsigned char> output((size_t)width * height * 4);
    int read = 0;
    if (!std::strcmp(backend, "gl")) {
        read_gl_target(output, width, height);
        read = 1;
    }
    rhi_backbuffer(window_w, window_h);
    bool ok = check(rhi_frame_end() == RHI_FRAME_READY, "UI pixel-test frame did not present");
    if (std::strcmp(backend, "gl")) read = read_native_target(backend, target, output);
    ok = check(read == 1, "UI target readback failed") && ok;
    if (read) {
        ok = pixel(output, width, 15, 10, 128, 0, 0, 191) && ok;
        ok = pixel(output, width, 9, 10, 0, 0, 0, 255) && ok;
        ok = pixel(output, width, 15, 20, 0, 0, 0, 255) && ok;
        ok = pixel(output, width, 15, 55, 0, 0, 0, 255) && ok;
        ok = pixel(output, width, 60, 10, 20, 100, 40, 191) && ok;
        ok = pixel(output, width, 20, 40, 0, 0, 255, 255) && ok;
        ok = pixel(output, width, 52, 36, 255, 0, 0, 255) && ok;
        ok = pixel(output, width, 62, 36, 255, 255, 255, 255) && ok;
        ok = pixel(output, width, 72, 36, 128, 128, 128, 255) && ok;
        ok = pixel(output, width, 52, 48, 255, 0, 0, 255) && ok;
        ok = pixel(output, width, 62, 48, 0, 0, 255, 255) && ok;
    }
    if (read) ok = save_capture(capture, output) && ok;
    rhi_target_free(&target);
    ok = check(collect_ui_frames(window_w, window_h), "UI resource collection frames failed") && ok;
    const rhi_mem_t remaining = rhi_memory();
    if (remaining.buffers != baseline.buffers || remaining.nbuffers != baseline.nbuffers ||
        remaining.textures != baseline.textures || remaining.ntextures != baseline.ntextures ||
        remaining.targets != baseline.targets)
        std::fprintf(stderr, "UI memory baseline %zu/%d %zu/%d %zu, remaining %zu/%d %zu/%d %zu\n",
                     baseline.buffers, baseline.nbuffers, baseline.textures, baseline.ntextures, baseline.targets,
                     remaining.buffers, remaining.nbuffers, remaining.textures, remaining.ntextures, remaining.targets);
    ok = check(remaining.buffers == baseline.buffers && remaining.nbuffers == baseline.nbuffers &&
               remaining.textures == baseline.textures && remaining.ntextures == baseline.ntextures &&
               remaining.targets == baseline.targets, "UI resources were not fully collected") && ok;
    return check(rhi_check_errors("native UI pixel test") == 0,
                 "UI pixel test emitted RHI errors") && ok;
}

bool target_origin(const char *backend, int window_w, int window_h, const char *capture) {
    using namespace mare::engine::rhi;
    constexpr int width = 240, height = 80, panel = 40, outside_width = 80;
    const rhi_attr_t attrs[] = {{"a_pos", 0, 2, 0, 0}, {"a_uv", 0, 2, 8, 0},
                                {"a_col", 0, 4, 16, 0}};
    const rhi_layout_t layout = {attrs, 3, {8 * (int)sizeof(float), 0}};
    const char *uniforms[] = {"u_screen", "u_atlas", nullptr};
    rhi_pipeline_desc_t desc = {};
    desc.vs = native_ui_packages[1].vertex_source;
    desc.fs = native_ui_packages[1].fragment_source;
    desc.layout = &layout; desc.uniforms = uniforms; desc.blend = RHI_BLEND_ALPHA;
    rhi_pipeline_t pipeline = rhi_pipeline_make(&desc);
    const unsigned char red[] = {255, 0, 0, 255}, blue[] = {0, 0, 255, 255};
    const unsigned char pattern[] = {255, 0, 0, 255, 255, 0, 0, 255,
                                     0, 0, 255, 255, 0, 0, 255, 255};
    rhi_texture_t red_texture = rhi_texture_make(1, 1, RHI_FMT_RGBA8, RHI_FILTER_NEAREST, RHI_WRAP_CLAMP, red);
    rhi_texture_t blue_texture = rhi_texture_make(1, 1, RHI_FMT_RGBA8, RHI_FILTER_NEAREST, RHI_WRAP_CLAMP, blue);
    rhi_texture_t uploaded = rhi_texture_make(2, 2, RHI_FMT_RGBA8, RHI_FILTER_NEAREST, RHI_WRAP_CLAMP, pattern);
    rhi_texture_t snapshot = {};
    rhi_target_t source = rhi_target_make(panel, height, RHI_FMT_RGBA8, 0);
    rhi_target_t destination = rhi_target_make(width, height, RHI_FMT_RGBA8, 0);
    rhi_target_t outside = rhi_target_make(outside_width, height, RHI_FMT_RGBA8, 0);
    float vertices[6 * 8] = {};
    quad(vertices, 0, 0, (float)panel, (float)height, 1, 1, 1);
    rhi_geometry_t geometry = rhi_geometry_make(&layout, vertices, 6, nullptr, 0);
    bool ok = check(pipeline.id && red_texture.id && blue_texture.id && uploaded.id &&
                    source.fbo && destination.fbo && outside.fbo && geometry.vao,
                    "target-origin resources were not created");
    if (ok) ok = check(rhi_frame_begin(window_w, window_h, 0, 0, 0) == RHI_FRAME_READY,
                       "target-origin frame did not begin");
    std::vector<unsigned char> output((size_t)width * height * 4);
    auto draw_rect = [&](float x0, float y0, float x1, float y1, const rhi_texture_t &texture, bool map) {
        quad(vertices, x0, y0, x1, y1, 1, 1, 1);
        if (map) {
            const float uv[][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 0}, {1, 1}, {0, 1}};
            for (int i = 0; i < 6; ++i) {
                vertices[i * 8 + 2] = uv[i][0];
                vertices[i * 8 + 3] = uv[i][1];
            }
        }
        rhi_geometry_update(&geometry, vertices, 6);
        rhi_texture_bind(0, &texture);
        rhi_draw(&geometry, 0);
    };
    std::vector<unsigned char> patch((size_t)panel * 20 * 4);
    for (int y = 0; y < 20; ++y) {
        for (int x = 0; x < panel; ++x) {
            unsigned char *p = patch.data() + ((size_t)y * panel + x) * 4;
            p[0] = y < 10 ? 0 : 255; p[1] = 255; p[2] = 0; p[3] = 255;
        }
    }
    if (ok) {
        rhi_target_begin(&source, 0, 0, 0);
        rhi_pipeline_bind(&pipeline);
        rhi_set_f2(rhi_uniform(&pipeline, "u_screen"), (float)panel, (float)height);
        rhi_set_i1(rhi_uniform(&pipeline, "u_atlas"), 0);
        draw_rect(0, 0, (float)panel, height / 2.f, red_texture, false);
        draw_rect(0, height / 2.f, (float)panel, (float)height, blue_texture, false);
        rhi_target_snapshot(&source, &snapshot);
        ok = check(snapshot.id != 0, "target-origin snapshot failed") && ok;
        rhi_target_begin(&destination, 0, 0, 0);
        rhi_pipeline_bind(&pipeline);
        rhi_set_f2(rhi_uniform(&pipeline, "u_screen"), (float)width, (float)height);
        draw_rect(0, 0, (float)panel, (float)height, source.color, true);
        draw_rect((float)panel, 0, (float)(panel * 2), (float)height, snapshot, true);
        draw_rect((float)(panel * 2), 0, (float)(panel * 3), (float)height, uploaded, true);
        rhi_texture_update_rect(&snapshot, 0, 0, panel, 20, patch.data());
        draw_rect((float)(panel * 3), 0, (float)(panel * 4), (float)height, snapshot, true);
        std::vector<unsigned char> full((size_t)panel * height * 4);
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < panel; ++x) {
                unsigned char *p = full.data() + ((size_t)y * panel + x) * 4;
                p[0] = y < height / 2 ? 0 : 255; p[1] = y < height / 2 ? 255 : 0;
                p[2] = p[3] = 255;
            }
        }
        rhi_texture_update(&snapshot, full.data());
        draw_rect((float)(panel * 4), 0, (float)(panel * 5), (float)height, snapshot, true);
        rhi_target_resume(&source);
        rhi_target_snapshot(&source, &snapshot);
        rhi_target_resume(&destination);
        rhi_pipeline_bind(&pipeline);
        rhi_set_f2(rhi_uniform(&pipeline, "u_screen"), (float)width, (float)height);
        draw_rect((float)(panel * 5), 0, (float)width, (float)height, snapshot, true);
        if (!std::strcmp(backend, "gl")) read_gl_target(output, width, height);
        rhi_backbuffer(window_w, window_h);
        ok = check(rhi_frame_end() == RHI_FRAME_READY, "target-origin frame did not present") && ok;
        if (ok && std::strcmp(backend, "gl"))
            ok = check(read_native_target(backend, destination, output), "target-origin readback failed") && ok;
    }
    if (ok) ok = save_capture(capture, output);
    if (ok) {
        rhi_texture_update_rect(&source.color, 0, 0, panel, 20, patch.data());
        rhi_texture_update_rect(&snapshot, 0, 0, panel, 20, patch.data());
        ok = check(rhi_frame_begin(window_w, window_h, 0, 0, 0) == RHI_FRAME_READY,
                   "outside-update frame did not begin");
        if (ok) {
            rhi_target_begin(&outside, 0, 0, 0);
            rhi_pipeline_bind(&pipeline);
            rhi_set_f2(rhi_uniform(&pipeline, "u_screen"), (float)outside_width, (float)height);
            draw_rect(0, 0, (float)panel, (float)height, source.color, true);
            draw_rect((float)panel, 0, (float)outside_width, (float)height, snapshot, true);
            std::vector<unsigned char> outside_output((size_t)outside_width * height * 4);
            if (!std::strcmp(backend, "gl")) read_gl_target(outside_output, outside_width, height);
            rhi_backbuffer(window_w, window_h);
            ok = check(rhi_frame_end() == RHI_FRAME_READY, "outside-update frame did not present") && ok;
            if (ok && std::strcmp(backend, "gl"))
                ok = check(read_native_target(backend, outside, outside_output),
                           "outside-update readback failed") && ok;
            if (ok) ok = save_capture((std::string(capture) + "-outside").c_str(), outside_output);
        }
    }
    rhi_geometry_free(&geometry);
    rhi_target_free(&source);
    rhi_target_free(&destination);
    rhi_target_free(&outside);
    rhi_texture_destroy(&snapshot);
    rhi_texture_destroy(&red_texture);
    rhi_texture_destroy(&blue_texture);
    rhi_texture_destroy(&uploaded);
    rhi_pipeline_destroy(&pipeline);
    return check(rhi_check_errors("target-origin probe") == 0, "target-origin RHI errors") && ok;
}

bool depth_origin(int window_w, int window_h) {
    constexpr int width = 4, height = 4;
    rhi_target_t target = rhi_target_depth_make(width, height);
    if (!check(target.fbo != 0, "depth-origin target creation failed")) return false;
    uint32_t initial[width * height];
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            initial[y * width + x] = (uint32_t)(UINT64_C(0xffffffff) * (y + 1) / 5);
    rhi_texture_update(&target.depth, initial);
    bool ok = check(rhi_frame_begin(window_w, window_h, 0, 0, 0) == RHI_FRAME_READY,
                    "depth-origin frame did not begin");
    if (ok) {
        rhi_scissor(1, 0, 2, 1);
        rhi_target_clear_depth(&target);
        rhi_scissor_off();
        rhi_backbuffer(window_w, window_h);
        ok = check(rhi_frame_end() == RHI_FRAME_READY, "depth-origin frame did not present") && ok;
    }
    float values[width * height] = {};
    if (ok) {
        rhi_read_depth(&target, values);
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                const float expected = y == 0 && x >= 1 && x < 3 ? 1.f : (y + 1) / 5.f;
                if (std::fabs(values[y * width + x] - expected) > 0.001f) {
                    std::fprintf(stderr, "depth-origin (%d,%d) = %.4f, expected %.4f\n",
                                 x, y, values[y * width + x], expected);
                    ok = false;
                }
            }
        }
    }
    rhi_target_free(&target);
    return check(rhi_check_errors("depth-origin probe") == 0, "depth-origin RHI errors") && ok;
}

bool ui_frame_failure(const char *backend, int width, int height) {
    using namespace mare::engine::rhi;
    if (!check(mare::ui::init(), "UI failure test initialization failed") ||
        !check(rhi_frame_begin(width, height, 0, 0, 0) == RHI_FRAME_READY,
               "UI failure test frame did not begin"))
        return false;
    mare::ui::begin();
    mu_Context *ctx = mare::ui::context();
    if (!check(mu_begin_window(ctx, "Failure", mu_rect(8, 8, 100, 100)) != 0,
               "UI failure test window did not begin"))
        return false;
    mu_draw_rect(ctx, mu_rect(20, 40, 30, 20), mu_color(255, 0, 0, 255));
    mu_end_window(ctx);
    mare::ui::end_and_draw(width, height);
    if (!check(mare::ui::quads_last_frame() > 0 && rhi_check_errors("UI before injected failure") == 0,
               "UI failure test did not record valid draws"))
        return false;
    mare::ui::shutdown();
    const rhi_mem_t before = rhi_memory();
    if (!check(before.buffers > 0 && before.textures > 0,
               "recorded UI resources were released before submission"))
        return false;
    const int probe = !std::strcmp(backend, "vulkan") ?
        vulkan_ui_present_failure_probe() : dx12_signal_failure_probe();
    const rhi_mem_t after = rhi_memory();
    return check(probe == 1 && rhi_check_errors("injected UI frame failure") == 1 &&
                 rhi_check_errors("injected UI frame failure cleared") == 0 &&
                 after.buffers == before.buffers && after.nbuffers == before.nbuffers &&
                 after.textures == before.textures && after.ntextures == before.ntextures &&
                 after.targets == before.targets,
                 "UI resources or error state were not retained after the injected frame failure");
}

} // namespace

int main(int argc, char **argv) {
    const char *backend = argc > 1 ? argv[1] : "vulkan";
    const bool failure_mode = argc > 2 && !std::strcmp(argv[2], "--frame-failure");
    const bool origin_mode = argc > 2 && !std::strcmp(argv[2], "--target-origin");
    const char *capture = argc > 2 && !failure_mode && !origin_mode ? argv[2] : nullptr;
    const char *ui_capture = argc > 3 ? argv[3] : nullptr;
    const char *debug_capture = argc > 4 ? argv[4] : nullptr;
    if (std::strcmp(backend, "gl") && std::strcmp(backend, "vulkan") && std::strcmp(backend, "dx12")) {
        std::fprintf(stderr, "expected gl, vulkan or dx12\n");
        return 2;
    }
    mare::platform::WindowDesc desc;
    desc.title = "Mare experimental native UI smoke";
    desc.width = 320; desc.height = 240; desc.no_client_api = std::strcmp(backend, "gl") != 0;
    std::unique_ptr<mare::platform::Window> window = mare::platform::create_window(desc);
    if (!check((bool)window, "native UI test window creation failed")) return 2;
    rhi_register_backends();
    rhi_select(backend);
    if (!std::strcmp(backend, "gl")) {
        window->make_current();
        if (!check(rhi_gl_load() != 0, "OpenGL entry-point loading failed")) return 2;
    }
    rhi_set_native_window(window->native_window_handle(), window->native_instance_handle());
    rhi_init();
#ifdef MARE_EXPERIMENTAL_NATIVE_GAME_PASSES
    const int expected_gameplay = 1;  // native game passes built in: Vulkan and DX12 are full renderers
#else
    const int expected_gameplay = std::strcmp(backend, "gl") == 0 ? 1 : 0;
#endif
    if (!check(rhi_gameplay_supported() == expected_gameplay, "incorrect gameplay capability")) {
        rhi_shutdown();
        return 1;
    }
    int width = 0, height = 0;
    window->framebuffer_size(&width, &height);
    bool ok = check(width > 0 && height > 0, "invalid native UI window dimensions");
    if (origin_mode) {
        ok = check(argc == 4, "target-origin probe requires a capture path") && ok;
        if (ok) ok = target_origin(backend, width, height, argv[3]);
        if (ok) ok = depth_origin(width, height);
        if (!std::strcmp(backend, "dx12") && std::getenv("MARE_DX12_DEBUG"))
            ok = check(mare::engine::rhi::dx12_debug_errors() == 0, "DX12 origin validation reported errors") && ok;
        rhi_shutdown();
        return ok ? 0 : 1;
    }
    if (failure_mode) {
        ok = check(std::strcmp(backend, "gl") != 0, "UI failure probe requires a native backend") && ok;
        if (ok) ok = ui_frame_failure(backend, width, height);
        if (!std::strcmp(backend, "dx12") && std::getenv("MARE_DX12_DEBUG"))
            ok = check(mare::engine::rhi::dx12_debug_errors() == 0, "DX12 failure validation reported errors") && ok;
        rhi_shutdown();
        const rhi_mem_t released = rhi_memory();
        ok = check(released.buffers == 0 && released.nbuffers == 0 && released.textures == 0 &&
                   released.ntextures == 0 && released.targets == 0,
                   "UI resources were not released after safe shutdown") && ok;
        if (ok) std::printf("%s injected UI frame failure and safe shutdown passed\n", backend);
        return ok ? 0 : 1;
    }
    if (ok) ok = ui_lifecycle(backend, width, height, ui_capture);
    if (ok) ok = rhi_pixels(backend, width, height, capture);
    if (ok) ok = debug_lines(backend, width, height, debug_capture);
#ifdef _WIN32
    if (ok && std::strcmp(backend, "gl")) {
        HWND hwnd = (HWND)window->native_window_handle();
        RECT bounds = {};
        ok = check(GetWindowRect(hwnd, &bounds) &&
                   SetWindowPos(hwnd, nullptr, 0, 0, bounds.right - bounds.left + 64,
                                bounds.bottom - bounds.top + 40, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE),
                   "native UI window resize failed");
        window->poll();
        const int old_width = width, old_height = height;
        window->framebuffer_size(&width, &height);
        ok = check(width > 0 && height > 0 && (width != old_width || height != old_height),
                   "native UI window dimensions did not change") && ok;
        if (ok) ok = ui_lifecycle(backend, width, height, nullptr);
    }
#endif
    if (!std::strcmp(backend, "dx12") && std::getenv("MARE_DX12_DEBUG"))
        ok = check(mare::engine::rhi::dx12_debug_errors() == 0, "DX12 validation reported errors") && ok;
    rhi_shutdown();
    if (ok && std::strcmp(backend, "gl")) {
        rhi_init();
        ok = ui_lifecycle(backend, width, height, nullptr);
        if (!std::strcmp(backend, "dx12") && std::getenv("MARE_DX12_DEBUG"))
            ok = check(mare::engine::rhi::dx12_debug_errors() == 0, "DX12 validation after reinit failed") && ok;
        rhi_shutdown();
    }
    if (ok) std::printf("%s actual UI lifecycle and RHI GPU pixel test passed\n", backend);
    return ok ? 0 : 1;
}
