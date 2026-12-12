#include "platform/platform.hh"
#include "render/backends/rhi_backends.h"
#include "render/rhi.h"
#include "runtime/shaders.h"
#include "game/src/gfx/optional_sampler_bindings.hh"
#include "game/src/gfx/terrain_material_hash.hh"
#include "game/src/ui/research_rml_shader.hh"
#include "ext/ext-3rd/ext-0/ext-3rd/ext-glad/3rd/glad.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h> // portability-ok: guarded Win32 GPU probe window controls
#endif

namespace {

const rhi_attr_t game_mesh_attrs[] = {
    {"a_pos", 0, 3, 0, 0}, {"a_nrm", 0, 3, 12, 0}, {"a_col", 0, 3, 24, 0},
    {"a_mat", 0, 1, 36, 0}, {"a_rm", 0, 2, 40, 0},
    {"i_pos", 1, 4, 0, 1}, {"i_scol", 1, 4, 16, 1}, {"i_misc", 1, 4, 32, 1},
    {"i_fx", 1, 4, 48, 1}, {"i_anchor", 1, 4, 64, 1},
    {"i_rig", 1, 4, 80, 1}, {"i_detail", 1, 4, 96, 1},
};
const rhi_layout_t game_mesh_layout = {game_mesh_attrs, 12, {12 * (int)sizeof(float), 28 * (int)sizeof(float)}};

struct ShadowDepthFixture {
    rhi_pipeline_t pipeline = {};
    rhi_geometry_t geometry = {};

    void make() {
        static const rhi_attr_t attrs[] = {{"a_pos", 0, 3, 0, 0}};
        static const rhi_layout_t layout = {attrs, 1, {3 * (int)sizeof(float), 0}};
        static const char *uniforms[] = {"u_vp", "u_pos", "u_bmin", "u_bmax", nullptr};
        rhi_pipeline_desc_t desc = {};
        desc.vs = shader_source("occquery/proxy.vert");
        desc.fs = shader_source("occquery/proxy.frag");
        desc.layout = &layout; desc.uniforms = uniforms; desc.depth_test = 1; desc.depth_write = 1;
        pipeline = rhi_pipeline_make(&desc);
        const float vertices[] = {0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 0, 0, 1, 1, 0, 0, 1, 0};
        geometry = rhi_geometry_make(&layout, vertices, 6, nullptr, 0);
    }

    void draw(float z = -0.5f) {
        const float identity[] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        rhi_pipeline_bind(&pipeline);
        rhi_set_mat4(rhi_uniform(&pipeline, "u_vp"), identity);
        rhi_set_f4(rhi_uniform(&pipeline, "u_pos"), 0, 0, 0, 0);
        rhi_set_f4(rhi_uniform(&pipeline, "u_bmin"), -1, -1, z, 1);
        rhi_set_f4(rhi_uniform(&pipeline, "u_bmax"), 1, 1, z, 0);
        rhi_draw(&geometry, 0);
    }

    void free() {
        if (geometry.vao) rhi_geometry_free(&geometry);
        if (pipeline.id) rhi_pipeline_destroy(&pipeline);
    }
};

bool check(bool condition, const char *message) {
    if (!condition) std::fprintf(stderr, "%s\n", message);
    return condition;
}

#ifdef _WIN32
bool test_dx12_backbuffer_resize(mare::platform::Window &window, int width, int height) {
    HWND handle = static_cast<HWND>(window.native_window_handle());
    RECT rect = {};
    if (!check(handle && GetWindowRect(handle, &rect), "DX12 resize probe could not inspect its window"))
        return false;
    rhi_scissor_off();
    if (!check(rhi_frame_begin(width, height, 0, 0, 0) == RHI_FRAME_READY &&
               mare::engine::rhi::dx12_backbuffer_capture_record() == 1 &&
               rhi_frame_end() == RHI_FRAME_READY, "DX12 resize probe could not capture initial frame"))
        return false;
    if (!check(SetWindowPos(handle, nullptr, 0, 0, rect.right - rect.left + 47,
                            rect.bottom - rect.top + 31, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE),
               "DX12 resize probe could not resize its window"))
        return false;
    window.poll();
    int resized_width = 0, resized_height = 0;
    window.framebuffer_size(&resized_width, &resized_height);
    if (!check(resized_width > 0 && resized_height > 0 &&
               (resized_width != width || resized_height != height), "DX12 resize probe window did not change size"))
        return false;
    std::vector<unsigned char> original((size_t)width * height * 4);
    if (!check(rhi_frame_begin(resized_width, resized_height, 0, 0, 0) == RHI_FRAME_ERROR &&
               rhi_check_errors("expected resize with pending probe") == 1 &&
               mare::engine::rhi::dx12_backbuffer_capture_read(original.data(), original.size()) == 1,
               "DX12 resize bypassed the pending capture"))
        return false;
    if (!check(rhi_frame_begin(resized_width, resized_height, 0, 0, 0) == RHI_FRAME_READY &&
               mare::engine::rhi::dx12_backbuffer_capture_record() == 1 &&
               rhi_frame_end() == RHI_FRAME_READY, "DX12 resize probe could not capture resized frame"))
        return false;
    std::vector<unsigned char> resized((size_t)resized_width * resized_height * 4, 17);
    if (!check(!mare::engine::rhi::dx12_backbuffer_capture_read(resized.data(), resized.size() - 1) &&
               std::all_of(resized.begin(), resized.end(), [](unsigned char p) { return p == 17; }) &&
               rhi_check_errors("expected short resized probe") == 1 &&
               mare::engine::rhi::dx12_backbuffer_capture_read(resized.data(), resized.size()) == 1 &&
               rhi_check_errors("after resized probe") == 0,
               "DX12 resized capture dimensions or output were incorrect"))
        return false;
    for (size_t i = 3; i < resized.size(); i += 4)
        if (!check(resized[i] == 255, "DX12 resized capture contains an incomplete row")) return false;
    POINT point = {resized_width / 2, resized_height / 2};
    if (!check(ClientToScreen(handle, &point), "DX12 occlusion probe could not locate its window")) return false;
    HWND cover = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE, L"STATIC", L"DX12 probe cover",
                                 WS_POPUP | WS_VISIBLE, point.x - 8, point.y - 8, 16, 16,
                                 nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!check(cover != nullptr, "DX12 occlusion probe could not create its own cover")) return false;
    const bool shown = SetWindowPos(cover, HWND_TOPMOST, 0, 0, 0, 0,
                                    SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE) != 0 &&
                       UpdateWindow(cover) != 0;
    RECT cover_rect = {};
    const bool overlaps = IsWindowVisible(cover) && GetWindowRect(cover, &cover_rect) &&
                          point.x >= cover_rect.left && point.x < cover_rect.right &&
                          point.y >= cover_rect.top && point.y < cover_rect.bottom;
    window.poll();
    std::vector<unsigned char> occluded(resized.size());
    const bool captured = shown && overlaps &&
                          rhi_frame_begin(resized_width, resized_height, 0, 0, 0) == RHI_FRAME_READY &&
                          mare::engine::rhi::dx12_backbuffer_capture_record() == 1 &&
                          rhi_frame_end() == RHI_FRAME_READY &&
                          mare::engine::rhi::dx12_backbuffer_capture_read(occluded.data(), occluded.size()) == 1;
    const bool destroyed = DestroyWindow(cover) != 0;
    return check(captured && destroyed && occluded == resized && rhi_check_errors("after occluded probe") == 0 &&
                 (!std::getenv("MARE_DX12_DEBUG") || mare::engine::rhi::dx12_debug_errors() == 0),
                 "DX12 resized or occluded capture differed or reported errors");
}
#endif

bool save(const std::string &path, const std::vector<unsigned char> &pixels) {
    FILE *file = std::fopen(path.c_str(), "wb");
    if (!file) {
        std::fprintf(stderr, "cannot create capture: %s\n", path.c_str());
        return false;
    }
    const size_t written = std::fwrite(pixels.data(), 1, pixels.size(), file);
    return check(std::fclose(file) == 0 && written == pixels.size(), "capture write failed");
}

bool read_target(const char *backend, const rhi_target_t &target, rhi_format_t format,
                 std::vector<unsigned char> &output) {
    if (format == RHI_FMT_RGBA8)
        return check(rhi_target_read_rgba8(&target, output.data(), output.size()) == 1,
                     "RGBA8 target readback failed");
    if (!std::strcmp(backend, "gl")) {
        glBindFramebuffer(GL_FRAMEBUFFER, target.fbo);
        glReadPixels(0, 0, target.w, target.h, GL_RGBA,
                     format == RHI_FMT_RGBA16F ? GL_HALF_FLOAT : GL_UNSIGNED_BYTE, output.data());
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        const size_t row = output.size() / (size_t)target.h;
        for (int y = 0; y < target.h / 2; ++y)
            for (size_t x = 0; x < row; ++x)
                std::swap(output[(size_t)y * row + x], output[(size_t)(target.h - 1 - y) * row + x]);
        return true;
    }
    const int read = !std::strcmp(backend, "vulkan") ?
        mare::engine::rhi::vulkan_texture_readback(&target.color, output.data(), output.size()) :
        mare::engine::rhi::dx12_texture_readback(&target.color, output.data(), output.size());
    return check(read == 1, "wake target readback failed");
}

bool read_float_target(const char *backend, const rhi_target_t &target, std::vector<float> &output) {
    if (!std::strcmp(backend, "gl")) {
        glBindFramebuffer(GL_FRAMEBUFFER, target.fbo);
        glReadPixels(0, 0, target.w, target.h, GL_RED, GL_FLOAT, output.data());
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        for (int y = 0; y < target.h / 2; ++y)
            for (int x = 0; x < target.w; ++x)
                std::swap(output[(size_t)y * target.w + x],
                          output[(size_t)(target.h - 1 - y) * target.w + x]);
        return true;
    }
    const int read = !std::strcmp(backend, "vulkan") ?
        mare::engine::rhi::vulkan_texture_readback(&target.color,
            reinterpret_cast<unsigned char *>(output.data()), output.size() * sizeof(float)) :
        mare::engine::rhi::dx12_texture_readback(&target.color,
            reinterpret_cast<unsigned char *>(output.data()), output.size() * sizeof(float));
    return check(read == 1, "float target readback failed");
}

void copy_wake_identity(rhi_target_t &target, const rhi_texture_t &source,
                        rhi_pipeline_t &pipeline, rhi_geometry_t &triangle) {
    rhi_target_begin(&target, 0, 0, 0);
    rhi_pipeline_bind(&pipeline);
    rhi_set_i1(rhi_uniform(&pipeline, "u_src"), 0);
    rhi_set_f1(rhi_uniform(&pipeline, "u_fade"), 1.f);
    rhi_set_f2(rhi_uniform(&pipeline, "u_texel"), 0, 0);
    rhi_set_f2(rhi_uniform(&pipeline, "u_offset"), 0, 0);
    rhi_texture_bind(0, &source);
    rhi_draw(&triangle, 0);
}

bool render(const char *backend, const std::string &path, rhi_pipeline_t &pipeline,
            rhi_geometry_t &geometry, rhi_format_t format, int mode, int window_w, int window_h) {
    constexpr int width = 128, height = 128;
    const size_t pixel_bytes = format == RHI_FMT_RGBA16F ? 8 : 4;
    rhi_target_t target = rhi_target_make(width, height, format, 0);
    if (!check(target.fbo != 0, "wake target creation failed")) return false;
    std::vector<unsigned char> pixels((size_t)width * height * pixel_bytes);
    bool ok = rhi_frame_begin(window_w, window_h, 0, 0, 0) == RHI_FRAME_READY;
    if (ok) {
        rhi_target_begin(&target, 0.015f, 0.025f, 0.035f);
        rhi_pipeline_bind(&pipeline);
        const int rect = rhi_uniform(&pipeline, "u_rect");
        const int quad = rhi_uniform(&pipeline, "u_quad");
        const int ship = rhi_uniform(&pipeline, "u_ship");
        const int scale = rhi_uniform(&pipeline, "u_wave_scale");
        ok = check(rect >= 0 && quad >= 0 && ship >= 0 && scale >= 0,
                   "wake shader uniforms are missing") && ok;
        rhi_set_f4(rect, -80.f, -80.f, 1.f / 160.f, 1.f / 160.f);
        rhi_set_f1(scale, 1.f);
        if (mode == 1 || mode == 3 || mode == 4) {
            rhi_set_f4(quad, -4.f, -8.f, 0.12f, 20.f);
            rhi_set_f4(ship, 0.11f, mode == 4 ? 0.f : 0.85f, 0.6f, 2.f);
            rhi_draw(&geometry, 0);
        }
        if (mode == 2 || mode == 3) {
            rhi_set_f4(quad, 24.f, 18.f, 0.65f, 15.f);
            rhi_set_f4(ship, 0.15f, 0.65f, 0.45f, 3.f);
            rhi_draw(&geometry, 0);
        }
        if (!std::strcmp(backend, "gl")) {
            glReadPixels(0, 0, width, height, GL_RGBA,
                         format == RHI_FMT_RGBA16F ? GL_HALF_FLOAT : GL_UNSIGNED_BYTE, pixels.data());
            const size_t row_bytes = (size_t)width * pixel_bytes;
            for (int y = 0; y < height / 2; ++y) {
                unsigned char *a = pixels.data() + (size_t)y * row_bytes;
                unsigned char *b = pixels.data() + (size_t)(height - 1 - y) * row_bytes;
                for (size_t i = 0; i < row_bytes; ++i) std::swap(a[i], b[i]);
            }
        }
        rhi_backbuffer(window_w, window_h);
        ok = check(rhi_frame_end() == RHI_FRAME_READY, "wake frame did not present") && ok;
        if (ok && std::strcmp(backend, "gl")) {
            const int read = !std::strcmp(backend, "vulkan") ?
                mare::engine::rhi::vulkan_texture_readback(&target.color, pixels.data(), pixels.size()) :
                mare::engine::rhi::dx12_texture_readback(&target.color, pixels.data(), pixels.size());
            ok = check(read == 1, "wake target readback failed") && ok;
        }
    } else {
        std::fprintf(stderr, "wake frame did not begin\n");
    }
    if (ok) ok = save(path, pixels);
    rhi_target_free(&target);
    return check(rhi_check_errors("experimental wake stamp") == 0, "wake draw reported RHI errors") && ok;
}

bool render_decay(const char *backend, const std::string &prefix, rhi_pipeline_t &pipeline,
                  rhi_geometry_t &triangle, rhi_format_t format, int window_w, int window_h) {
    constexpr int width = 128, height = 128, history_steps = 8;
    const size_t pixel_bytes = format == RHI_FMT_RGBA16F ? 8 : 4;
    std::vector<unsigned char> input((size_t)width * height * pixel_bytes);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const int colors[] = {x < width / 2 ? 2 : 0, y < height / 2 ? 1 : 3,
                                  (x < width / 2) == (y < height / 2) ? 0 : 2, 3};
            const size_t pixel = ((size_t)y * width + x) * pixel_bytes;
            for (int channel = 0; channel < 4; ++channel) {
                if (format == RHI_FMT_RGBA16F) {
                    constexpr uint16_t values[] = {0x3400, 0x3800, 0x3a00, 0x3c00};
                    const uint16_t value = values[colors[channel]];
                    std::memcpy(input.data() + pixel + channel * sizeof value, &value, sizeof value);
                } else {
                    constexpr unsigned char values[] = {64, 128, 191, 255};
                    input[pixel + channel] = values[colors[channel]];
                }
            }
        }
    }
    rhi_target_t source = rhi_target_make(width, height, format, 0);
    rhi_texture_t uploaded = rhi_texture_make(width, height, format, RHI_FILTER_LINEAR,
                                               RHI_WRAP_CLAMP, input.data());
    std::array<rhi_target_t, 6> targets = {};
    for (auto &target : targets) target = rhi_target_make(width, height, format, 0);
    bool ok = check(source.fbo && uploaded.id &&
                    std::all_of(targets.begin(), targets.end(), [](const rhi_target_t &t) { return t.fbo != 0; }),
                    "wake decay resources were not created");
    if (ok) {
        rhi_texture_update(&source.color, input.data());
        ok = check(rhi_frame_begin(window_w, window_h, 0, 0, 0) == RHI_FRAME_READY,
                   "wake decay frame did not begin");
    }
    if (ok) {
        const int fade = rhi_uniform(&pipeline, "u_fade"), sampler = rhi_uniform(&pipeline, "u_src");
        const int texel = rhi_uniform(&pipeline, "u_texel"), offset = rhi_uniform(&pipeline, "u_offset");
        ok = check(fade >= 0 && sampler >= 0 && texel >= 0 && offset >= 0,
                   "wake decay shader uniforms are missing") && ok;
        auto draw = [&](rhi_target_t &destination, const rhi_texture_t &texture,
                        float attenuation, float dx, float dy, float tx, float ty) {
            rhi_target_resume(&destination);
            rhi_pipeline_bind(&pipeline);
            rhi_set_f1(fade, attenuation);
            rhi_set_i1(sampler, 0);
            rhi_set_f2(offset, dx, dy);
            rhi_set_f2(texel, tx, ty);
            rhi_texture_bind(0, &texture);
            rhi_draw(&triangle, 0);
        };
        draw(targets[0], source.color, 1.f, 0.f, 0.f, 0.f, 0.f);
        draw(targets[1], uploaded, 1.f, 0.f, 0.f, 0.f, 0.f);
        draw(targets[2], source.color, 1.f, 16.f / width, -8.f / height, 0.f, 0.f);
        draw(targets[3], source.color, 0.9f, 0.f, 0.f, 0.75f / width, 0.5f / height);
        for (int step = 0; step < history_steps; ++step) {
            const rhi_texture_t &previous = step ? targets[4 + (step - 1) % 2].color : source.color;
            draw(targets[4 + step % 2], previous, 0.93f, 0.f, 0.f, 0.f, 0.f);
        }
        rhi_backbuffer(window_w, window_h);
        ok = check(rhi_frame_end() == RHI_FRAME_READY, "wake decay frame did not present") && ok;
    }
    const char *names[] = {"identity", "uploaded", "shifted", "blurred", "history"};
    for (int i = 0; i < 5 && ok; ++i) {
        rhi_target_t &target = targets[i < 4 ? i : 4 + (history_steps - 1) % 2];
        std::vector<unsigned char> output((size_t)width * height * pixel_bytes);
        ok = read_target(backend, target, format, output) && ok;
        if (ok) ok = save(prefix + "-decay-" + names[i] + ".bin", output);
    }
    for (auto &target : targets) if (target.fbo) rhi_target_free(&target);
    if (uploaded.id) rhi_texture_destroy(&uploaded);
    if (source.fbo) rhi_target_free(&source);
    return check(rhi_check_errors("experimental wake decay") == 0, "wake decay reported RHI errors") && ok;
}

bool render_history(const char *backend, const std::string &prefix, rhi_pipeline_t &stamp,
                    rhi_pipeline_t &decay, rhi_geometry_t &quad, rhi_geometry_t &triangle,
                    rhi_format_t format, int window_w, int window_h) {
    constexpr int width = 128, height = 128;
    const size_t pixel_bytes = format == RHI_FMT_RGBA16F ? 8 : 4;
    std::array<rhi_target_t, 3> targets = {};
    for (auto &target : targets) target = rhi_target_make(width, height, format, 0);
    bool ok = check(std::all_of(targets.begin(), targets.end(), [](const rhi_target_t &t) { return t.fbo != 0; }),
                    "wake history targets were not created");
    if (ok) ok = check(rhi_frame_begin(window_w, window_h, 0, 0, 0) == RHI_FRAME_READY,
                       "wake history frame did not begin");
    if (ok) {
        auto paint = [&](float rect_x, float rect_y, float heading) {
            rhi_pipeline_bind(&stamp);
            rhi_set_f4(rhi_uniform(&stamp, "u_rect"), rect_x, rect_y, 1.f / 160.f, 1.f / 160.f);
            rhi_set_f4(rhi_uniform(&stamp, "u_quad"), -4.f, -8.f, heading, 20.f);
            rhi_set_f4(rhi_uniform(&stamp, "u_ship"), 0.11f, 0.85f, 0.6f, 2.f);
            rhi_set_f1(rhi_uniform(&stamp, "u_wave_scale"), 1.f);
            rhi_draw(&quad, 0);
        };
        auto copy = [&](rhi_target_t &destination, const rhi_texture_t &texture, float dx, float dy) {
            rhi_target_resume(&destination);
            rhi_pipeline_bind(&decay);
            rhi_set_f1(rhi_uniform(&decay, "u_fade"), 1.f);
            rhi_set_f2(rhi_uniform(&decay, "u_texel"), 0.f, 0.f);
            rhi_set_f2(rhi_uniform(&decay, "u_offset"), dx, dy);
            rhi_set_i1(rhi_uniform(&decay, "u_src"), 0);
            rhi_texture_bind(0, &texture);
            rhi_draw(&triangle, 0);
        };
        rhi_target_begin(&targets[0], 0.f, 0.f, 0.f);
        paint(-80.f, -80.f, 0.f);
        copy(targets[1], targets[0].color, 16.f / width, -8.f / height);
        copy(targets[2], targets[1].color, 0.f, 0.f);
        paint(-60.f, -90.f, 1.570796327f);
        rhi_backbuffer(window_w, window_h);
        ok = check(rhi_frame_end() == RHI_FRAME_READY, "wake history frame did not present") && ok;
    }
    const char *names[] = {"first", "shifted", "turned"};
    for (size_t i = 0; i < targets.size() && ok; ++i) {
        std::vector<unsigned char> output((size_t)width * height * pixel_bytes);
        ok = read_target(backend, targets[i], format, output) &&
             save(prefix + "-wake-history-" + names[i] + ".bin", output);
    }
    for (auto &target : targets) if (target.fbo) rhi_target_free(&target);
    return check(rhi_check_errors("experimental wake history") == 0, "wake history reported RHI errors") && ok;
}

bool render_icons(const char *backend, const std::string &prefix, int window_w, int window_h) {
    constexpr int width = 128, height = 128;
    struct IconInstance { float position[4], misc[4], color[4]; };
    const rhi_attr_t attrs[] = {{"a_corner", 0, 2, 0, 0}, {"i_pos", 1, 4, 0, 1},
                                {"i_misc", 1, 4, 16, 1}, {"i_col", 1, 4, 32, 1}};
    const rhi_layout_t layout = {attrs, 4, {2 * (int)sizeof(float), (int)sizeof(IconInstance)}};
    const char *uniforms[] = {"u_vp", "u_viewport", nullptr};
    rhi_pipeline_desc_t desc = {};
    desc.vs = shader_source("icons/icons.vert");
    desc.fs = shader_source("icons/icons.frag");
    desc.layout = &layout; desc.uniforms = uniforms; desc.blend = RHI_BLEND_ALPHA;
    rhi_pipeline_t pipeline = rhi_pipeline_make(&desc);
    const float vertices[] = {-1, -1, 1, -1, 1, 1, -1, -1, 1, 1, -1, 1};
    const float indexed_vertices[] = {-1, -1, 1, -1, 1, 1, -1, 1};
    const unsigned indices[] = {0, 1, 2, 0, 2, 3};
    rhi_geometry_t geometry = rhi_geometry_make(&layout, vertices, 6, nullptr, 0);
    rhi_geometry_t indexed = rhi_geometry_make(&layout, indexed_vertices, 4, indices, 6);
    std::array<rhi_target_t, 7> targets = {};
    for (auto &target : targets) target = rhi_target_make(width, height, RHI_FMT_RGBA8, 0);
    bool ok = check(pipeline.id && geometry.vao && indexed.vao &&
                    std::all_of(targets.begin(), targets.end(), [](const rhi_target_t &t) { return t.fbo != 0; }),
                    "instanced icon resources were not created");
    const float xs[] = {-0.75f, 0.f, 0.75f}, zs[] = {-0.75f, -0.001f, 0.75f, -1.01f, 1.01f, -1.f};
    const float colors[6][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1},
                                {1, 0, 0}, {0, 1, 0}, {1, 1, 0}};
    IconInstance first[6] = {}, second[6] = {};
    for (int i = 0; i < 6; ++i) {
        first[i].position[0] = 2.f * xs[i % 3];
        first[i].position[1] = i < 3 ? 1.f : -1.f;
        first[i].position[2] = 2.f * zs[i];
        first[i].misc[0] = 12.f; first[i].misc[2] = 1.f;
        for (int channel = 0; channel < 3; ++channel) first[i].color[channel] = colors[i][channel];
        second[i] = first[i];
    }
    const float changed_colors[4][3] = {{0, 0, 1}, {1, 0, 0}, {0, 1, 0}, {0, 1, 1}};
    for (int i : {0, 1, 2, 5})
        for (int channel = 0; channel < 3; ++channel)
            second[i].color[channel] = changed_colors[i == 5 ? 3 : i][channel];
    if (ok) ok = check(rhi_frame_begin(window_w, window_h, 0, 0, 0) == RHI_FRAME_READY,
                       "instanced icon frame did not begin");
    if (ok) {
        rhi_target_begin(&targets[0], 0, 0, 0);
        rhi_pipeline_bind(&pipeline);
        const float matrix[] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 2};
        const int vp = rhi_uniform(&pipeline, "u_vp"), viewport = rhi_uniform(&pipeline, "u_viewport");
        ok = check(vp >= 0 && viewport >= 0, "icon shader uniforms are missing") && ok;
        rhi_set_mat4(vp, matrix);
        rhi_set_f2(viewport, (float)width, (float)height);
        if (std::strcmp(backend, "gl")) {
            rhi_draw(&geometry, 1);
            ok = check(rhi_check_errors("missing icon instances") == 1,
                       "uninitialized icon instances were not rejected") && ok;
        }
        rhi_geometry_instances(&geometry, first, 6);
        if (std::strcmp(backend, "gl")) {
            rhi_draw(&geometry, 7);
            ok = check(rhi_check_errors("excess icon instances") == 1,
                       "draw beyond the uploaded instance count was not rejected") && ok;
        }
        rhi_draw(&geometry, 6);
        rhi_geometry_instances(&geometry, second, 6);
        rhi_target_begin(&targets[1], 0, 0, 0);
        rhi_draw(&geometry, 6);
        rhi_geometry_instances(&indexed, first, 6);
        rhi_target_begin(&targets[2], 0, 0, 0);
        rhi_draw(&indexed, 6);
        rhi_geometry_instances(&indexed, second, 6);
        rhi_target_begin(&targets[3], 0, 0, 0);
        rhi_draw(&indexed, 6);
        rhi_target_begin(&targets[4], 0, 0, 0);
        rhi_draw(&indexed, 0);
        IconInstance translucent = first[0];
        translucent.misc[2] = 0.5f;
        rhi_geometry_instances(&geometry, &translucent, 1);
        rhi_pipeline_t opaque = pipeline;
        opaque.blend = RHI_BLEND_NONE;
        rhi_target_begin(&targets[5], 0, 0, 0);
        rhi_pipeline_bind(&opaque);
        rhi_draw(&geometry, 1);
        rhi_target_begin(&targets[6], 0, 0, 0);
        rhi_pipeline_bind(&pipeline);
        rhi_draw(&geometry, 1);
        rhi_geometry_free(&geometry);
        rhi_geometry_free(&indexed);
        rhi_backbuffer(window_w, window_h);
        ok = check(rhi_frame_end() == RHI_FRAME_READY, "instanced icon frame did not present") && ok;
    }
    const char *names[] = {"first", "second", "indexed-first", "indexed-second", "single",
                           "blend-none", "blend-alpha"};
    for (size_t i = 0; i < targets.size() && ok; ++i) {
        std::vector<unsigned char> output((size_t)width * height * 4);
        ok = read_target(backend, targets[i], RHI_FMT_RGBA8, output) &&
             save(prefix + "-icons-" + names[i] + ".bin", output);
    }
    if (geometry.vao) rhi_geometry_free(&geometry);
    if (indexed.vao) rhi_geometry_free(&indexed);
    for (auto &target : targets) if (target.fbo) rhi_target_free(&target);
    if (pipeline.id) rhi_pipeline_destroy(&pipeline);
    return check(rhi_check_errors("experimental instanced icons") == 0,
                 "instanced icons reported RHI errors") && ok;
}

bool render_depth_state(const char *backend, const std::string &prefix, rhi_pipeline_t &wake,
                        rhi_geometry_t &wake_geometry, int window_w, int window_h) {
    constexpr int width = 128, height = 128;
    struct DepthCase { const char *name; float z; uint32_t initial; int pipeline; };
    const DepthCase cases[] = {
        {"nearer", -0.75f, UINT32_MAX / 4, 0}, {"farther", 0.f, UINT32_MAX / 4, 0},
        {"equal", -0.5f, UINT32_MAX / 4, 0}, {"read-only", -0.75f, UINT32_MAX / 4, 1},
        {"disabled", 0.f, UINT32_MAX / 4, 2}, {"near-outside", -1.01f, UINT32_MAX / 4, 0},
        {"far-outside", 1.01f, UINT32_MAX / 4, 0}, {"near-plane", -1.f, 0, 0},
        {"far-plane", 1.f, UINT32_MAX, 0}, {"dynamic-disabled", 0.f, UINT32_MAX / 4, 0},
        {"dynamic-read-only", -0.75f, UINT32_MAX / 4, 0}, {"dynamic-mixed", 0.f, UINT32_MAX / 4, 0},
    };
    const rhi_attr_t attrs[] = {{"a_pos", 0, 3, 0, 0}};
    const rhi_layout_t layout = {attrs, 1, {3 * (int)sizeof(float), 0}};
    const char *uniforms[] = {"u_vp", "u_pos", "u_bmin", "u_bmax", nullptr};
    rhi_pipeline_desc_t desc = {};
    desc.vs = shader_source("occquery/proxy.vert");
    desc.fs = shader_source("occquery/proxy.frag");
    desc.layout = &layout; desc.uniforms = uniforms; desc.blend = RHI_BLEND_NONE;
    std::array<rhi_pipeline_t, 3> pipelines = {};
    desc.depth_test = 1; desc.depth_write = 1; pipelines[0] = rhi_pipeline_make(&desc);
    desc.depth_write = 0; pipelines[1] = rhi_pipeline_make(&desc);
    desc.depth_test = 0; desc.depth_write = 1; pipelines[2] = rhi_pipeline_make(&desc);
    const float vertices[] = {0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 0, 0, 1, 1, 0, 0, 1, 0};
    rhi_geometry_t geometry = rhi_geometry_make(&layout, vertices, 6, nullptr, 0);
    std::array<rhi_target_t, sizeof cases / sizeof cases[0]> targets = {};
    for (auto &target : targets) target = rhi_target_make(width, height, RHI_FMT_RGBA8, 1);
    rhi_target_t no_depth = rhi_target_make(width, height, RHI_FMT_RGBA8, 0);
    rhi_target_t depth_only = rhi_target_depth_make(width, height);
    std::array<rhi_target_t, 2> discard_targets = {};
    for (auto &target : discard_targets) target = rhi_target_depth_make(width, height);
    bool ok = check(geometry.vao && no_depth.fbo && depth_only.fbo &&
                    std::all_of(discard_targets.begin(), discard_targets.end(), [](const rhi_target_t &t) { return t.fbo != 0; }) &&
                    std::all_of(pipelines.begin(), pipelines.end(), [](const rhi_pipeline_t &p) { return p.id != 0; }) &&
                    std::all_of(targets.begin(), targets.end(), [](const rhi_target_t &t) { return t.fbo != 0; }),
                    "depth-state resources were not created");
    if (ok) ok = check(rhi_frame_begin(window_w, window_h, 0, 0, 0) == RHI_FRAME_READY,
                       "depth-state initialization frame did not begin");
    if (ok) {
        for (auto &target : targets) rhi_target_begin(&target, 0, 0, 0);
        rhi_backbuffer(window_w, window_h);
        ok = check(rhi_frame_end() == RHI_FRAME_READY, "depth-state initialization did not present") && ok;
    }
    if (ok) {
        std::vector<uint32_t> input((size_t)width * height);
        for (size_t i = 0; i < targets.size(); ++i) {
            std::fill(input.begin(), input.end(), cases[i].initial);
            rhi_texture_update(&targets[i].depth, input.data());
        }
        ok = check(rhi_frame_begin(window_w, window_h, 0, 0, 0) == RHI_FRAME_READY,
                   "depth-state draw frame did not begin") && ok;
    }
    if (ok) {
        const float matrix[] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 2};
        auto draw_depth = [&](const rhi_pipeline_t &pipeline, float z) {
            rhi_pipeline_bind(&pipeline);
            rhi_set_mat4(rhi_uniform(&pipeline, "u_vp"), matrix);
            rhi_set_f4(rhi_uniform(&pipeline, "u_pos"), 0, 0, 0, 0);
            rhi_set_f4(rhi_uniform(&pipeline, "u_bmin"), -2, -2, 2.f * z, 1);
            rhi_set_f4(rhi_uniform(&pipeline, "u_bmax"), 2, 2, 2.f * z, 0);
            rhi_draw(&geometry, 0);
        };
        rhi_pipeline_t disabled = pipelines[0];
        rhi_pipeline_t readonly = pipelines[0];
        disabled.depth_test = 0;
        readonly.depth_write = 0;
        if (std::strcmp(backend, "gl")) {
            rhi_pipeline_t unsupported = pipelines[0];
            unsupported.lines = 1;
            rhi_pipeline_bind(&unsupported);
            ok = check(rhi_check_errors("unsupported pipeline topology") == 1,
                       "unsupported pipeline topology was not rejected") && ok;
            unsupported.lines = 0;
            unsupported.blend = static_cast<rhi_blend_t>(99);
            rhi_pipeline_bind(&unsupported);
            ok = check(rhi_check_errors("unsupported pipeline blend") == 1,
                       "unsupported pipeline blend was not rejected") && ok;
        }
        for (size_t i = 0; i < targets.size(); ++i) {
            rhi_target_resume(&targets[i]);
            if (!std::strcmp(cases[i].name, "dynamic-disabled")) draw_depth(disabled, cases[i].z);
            else if (!std::strcmp(cases[i].name, "dynamic-read-only")) draw_depth(readonly, cases[i].z);
            else if (!std::strcmp(cases[i].name, "dynamic-mixed")) {
                draw_depth(disabled, 0.f);
                draw_depth(pipelines[0], -0.75f);
                draw_depth(readonly, -0.875f);
                draw_depth(pipelines[0], -0.8f);
                draw_depth(pipelines[0], 0.f);
            } else draw_depth(pipelines[cases[i].pipeline], cases[i].z);
        }
        rhi_target_clear_depth(&depth_only);
        rhi_scissor(32, 40, 64, 48);
        draw_depth(pipelines[0], -0.5f);
        draw_depth(pipelines[0], 0.5f);
        draw_depth(readonly, -0.75f);
        rhi_scissor_off();
        rhi_pipeline_t wake_depth = wake;
        wake_depth.depth_test = 1;
        wake_depth.depth_write = 1;
        for (size_t i = 0; i < discard_targets.size(); ++i) {
            rhi_target_clear_depth(&discard_targets[i]);
            rhi_pipeline_bind(&wake_depth);
            rhi_set_f4(rhi_uniform(&wake_depth, "u_rect"), -80.f, -80.f, 1.f / 160.f, 1.f / 160.f);
            rhi_set_f4(rhi_uniform(&wake_depth, "u_quad"), -4.f, -8.f, 0.12f, 20.f);
            rhi_set_f4(rhi_uniform(&wake_depth, "u_ship"), 0.11f, i == 0 ? 0.f : 0.85f, 0.6f, 2.f);
            rhi_set_f1(rhi_uniform(&wake_depth, "u_wave_scale"), 1.f);
            rhi_draw(&wake_geometry, 0);
        }
        rhi_target_begin(&no_depth, 0.25f, 0, 0);
        if (std::strcmp(backend, "gl")) {
            rhi_pipeline_bind(&pipelines[0]);
            rhi_draw(&geometry, 0);
            ok = check(rhi_check_errors("missing draw depth attachment") == 1,
                       "depth-tested draw without an attachment was not rejected") && ok;
        }
        rhi_backbuffer(window_w, window_h);
        ok = check(rhi_frame_end() == RHI_FRAME_READY, "depth-state draw frame did not present") && ok;
    }
    for (size_t i = 0; i < targets.size() && ok; ++i) {
        std::vector<unsigned char> color((size_t)width * height * 4);
        std::vector<float> depth((size_t)width * height);
        std::vector<unsigned char> depth_bytes(depth.size() * sizeof(float));
        ok = read_target(backend, targets[i], RHI_FMT_RGBA8, color);
        rhi_read_depth(&targets[i], depth.data());
        std::memcpy(depth_bytes.data(), depth.data(), depth_bytes.size());
        if (ok) ok = save(prefix + "-depth-" + cases[i].name + ".rgba", color) &&
                     save(prefix + "-depth-" + cases[i].name + ".f32", depth_bytes);
    }
    if (ok) {
        std::vector<unsigned char> color((size_t)width * height * 4);
        ok = read_target(backend, no_depth, RHI_FMT_RGBA8, color) &&
             save(prefix + "-depth-no-attachment.rgba", color);
    }
    if (ok) {
        std::vector<float> depth((size_t)width * height);
        std::vector<unsigned char> bytes(depth.size() * sizeof(float));
        rhi_read_depth(&depth_only, depth.data());
        std::memcpy(bytes.data(), depth.data(), bytes.size());
        ok = save(prefix + "-depth-only.f32", bytes);
    }
    const char *discard_names[] = {"discard-all", "discard-partial"};
    for (size_t i = 0; i < discard_targets.size() && ok; ++i) {
        std::vector<float> depth((size_t)width * height);
        std::vector<unsigned char> bytes(depth.size() * sizeof(float));
        rhi_read_depth(&discard_targets[i], depth.data());
        std::memcpy(bytes.data(), depth.data(), bytes.size());
        ok = save(prefix + "-depth-" + discard_names[i] + ".f32", bytes);
    }
    for (auto &target : targets) if (target.fbo) rhi_target_free(&target);
    if (no_depth.fbo) rhi_target_free(&no_depth);
    if (depth_only.fbo) rhi_target_free(&depth_only);
    for (auto &target : discard_targets) if (target.fbo) rhi_target_free(&target);
    if (geometry.vao) rhi_geometry_free(&geometry);
    for (auto &pipeline : pipelines) if (pipeline.id) rhi_pipeline_destroy(&pipeline);
    return check(rhi_check_errors("experimental depth state") == 0,
                 "depth-state draw reported RHI errors") && ok;
}

bool render_tonemap(const char *backend, const std::string &prefix, rhi_pipeline_t &decay,
                    rhi_geometry_t &triangle, int window_w, int window_h) {
    constexpr int width = 128, height = 128;
    constexpr size_t input_count = 5, mode_count = 8;
    const rhi_attr_t attrs[] = {{"a_pos", 0, 2, 0, 0}};
    const rhi_layout_t layout = {attrs, 1, {2 * (int)sizeof(float), 0}};
    const char *uniforms[] = {
        "u_scene", "u_exposure", "u_ao", "u_ao_mix", "u_ao_texel", "u_bloom", "u_bloom_mix",
        "u_depth", "u_inv_vp", "u_campos", "u_sun", "u_suncol", "u_vfog", "u_vfogcol",
        "u_shock", "u_nshock", "u_screen", "u_blurred", "u_blur", "u_under", nullptr,
    };
    const char *samplers[] = {"u_scene", "u_ao", "u_bloom", "u_depth", "u_blurred"};
    const char *names[] = {"cpu", "targets", "mixed-a", "mixed-b", "reslot", "no-shock", "changed-bloom",
                           "depth-snapshot"};
    const unsigned masks[] = {0, 31, 21, 10, 21, 0, 0, 31};
    const int standard_slots[] = {0, 1, 2, 3, 4};
    const int changed_slots[] = {12, 9, 15, 2, 4};
    rhi_pipeline_desc_t desc = {};
    desc.vs = shader_source("common/fullscreen.vert");
    desc.fs = shader_source("hdr/tonemap.frag");
    desc.layout = &layout; desc.uniforms = uniforms; desc.blend = RHI_BLEND_NONE;
    rhi_pipeline_t pipeline = rhi_pipeline_make(&desc);
    ShadowDepthFixture depth;
    depth.make();
    std::array<rhi_texture_t, input_count> uploads = {};
    std::array<rhi_target_t, input_count> copies = {};
    std::array<rhi_target_t, mode_count> outputs = {};
    rhi_texture_t depth_snapshot = {};
    rhi_target_t shadow = {};
    for (size_t i = 0; i < input_count; ++i) {
        std::vector<unsigned char> data((size_t)width * height * 4);
        std::vector<uint32_t> depth_data((size_t)width * height);
        std::vector<uint32_t> initial_depth((size_t)width * height);
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x) {
                const size_t offset = ((size_t)y * width + x) * 4;
                data[offset] = (unsigned char)(25 * (i + 1) + y * 90 / (height - 1));
                data[offset + 1] = (unsigned char)(15 + 30 * i + x * 80 / (width - 1));
                data[offset + 2] = (unsigned char)(20 + 20 * i + ((x + 2 * y) % width) * 100 / (width - 1));
                data[offset + 3] = 255;
                initial_depth[offset / 4] = (uint32_t)((uint64_t)data[offset] * UINT32_MAX / 255);
                depth_data[offset / 4] = i == 3 && x >= 32 && x < 96 && y >= 40 && y < 88 ?
                    UINT32_MAX / 4 : initial_depth[offset / 4];
            }
        if (i == 3) {
            uploads[i] = rhi_texture_make(width, height, RHI_FMT_DEPTH24, RHI_FILTER_NEAREST,
                                          RHI_WRAP_CLAMP, depth_data.data());
            copies[i] = rhi_target_make(width, height, RHI_FMT_RGBA8, 1);
            if (copies[i].depth.id) rhi_texture_update(&copies[i].depth, initial_depth.data());
        } else {
            uploads[i] = rhi_texture_make(width, height, RHI_FMT_RGBA8, RHI_FILTER_LINEAR,
                                          RHI_WRAP_CLAMP, data.data());
            copies[i] = rhi_target_make(width, height, RHI_FMT_RGBA8, 0);
        }
    }
    for (auto &target : outputs) target = rhi_target_make(width, height, RHI_FMT_RGBA8, 0);
    bool ok = check(pipeline.id && depth.pipeline.id && depth.geometry.vao &&
                    std::all_of(uploads.begin(), uploads.end(), [](const rhi_texture_t &t) { return t.id != 0; }) &&
                    std::all_of(copies.begin(), copies.end(), [](const rhi_target_t &t) { return t.fbo != 0; }) &&
                    std::all_of(outputs.begin(), outputs.end(), [](const rhi_target_t &t) { return t.fbo != 0; }),
                    "tonemap resources were not created");
    if (ok && std::strcmp(backend, "gl")) {
        shadow = rhi_target_depth_make(4, 4);
        ok = check(shadow.fbo != 0, "tonemap comparison-sampler fixture creation failed") && ok;
        const unsigned char pixel[] = {1, 2, 3, 4};
        rhi_texture_t removed = rhi_texture_make(1, 1, RHI_FMT_RGBA8, RHI_FILTER_NEAREST, RHI_WRAP_CLAMP, pixel);
        ok = check(removed.id != 0, "tonemap invalid-binding fixture creation failed") && ok;
        if (removed.id) {
            rhi_texture_bind(31, &removed);
            rhi_texture_destroy(&removed);
        }
    }
    if (ok) ok = check(rhi_frame_begin(window_w, window_h, 0, 0, 0) == RHI_FRAME_READY,
                       "tonemap frame did not begin");
    if (ok) {
        for (size_t i = 0; i < input_count; ++i) {
            if (i == 3) continue;
            rhi_target_begin(&copies[i], 0, 0, 0);
            rhi_pipeline_bind(&decay);
            rhi_set_i1(rhi_uniform(&decay, "u_src"), 0);
            rhi_texture_bind(0, &uploads[i]);
            rhi_set_f1(rhi_uniform(&decay, "u_fade"), 1.f);
            rhi_set_f2(rhi_uniform(&decay, "u_texel"), 0.f, 0.f);
            rhi_set_f2(rhi_uniform(&decay, "u_offset"), 0.f, 0.f);
            rhi_draw(&triangle, 0);
        }
        const float identity[] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        rhi_target_resume(&copies[3]);
        rhi_scissor(32, 40, 64, 48);
        depth.draw();
        rhi_scissor_off();
        ok = check(rhi_target_snapshot_depth(&copies[3], &depth_snapshot) && depth_snapshot.id,
                   "tonemap depth snapshot failed") && ok;
        const float shocks[] = {0.32f, 0.68f, 25.f, 0.8f, 0.74f, 0.25f, 17.f, 0.6f};
        for (size_t mode = 0; mode < mode_count; ++mode) {
            rhi_target_begin(&outputs[mode], 0, 0, 0);
            rhi_pipeline_bind(&pipeline);
            const int *slots = mode == 4 ? changed_slots : standard_slots;
            for (size_t i = 0; i < input_count; ++i) {
                const size_t source = mode == 6 && i == 2 ? 0 : i;
                const rhi_texture_t *texture = &uploads[source];
                if (masks[mode] & (1u << i)) {
                    if (source == 3) texture = mode == 7 ? &depth_snapshot : &copies[source].depth;
                    else texture = &copies[source].color;
                }
                rhi_set_i1(rhi_uniform(&pipeline, samplers[i]), slots[i]);
                rhi_texture_bind(slots[i], texture);
            }
            rhi_set_f1(rhi_uniform(&pipeline, "u_exposure"), 1.1f);
            rhi_set_f1(rhi_uniform(&pipeline, "u_ao_mix"), 0.65f);
            rhi_set_f2(rhi_uniform(&pipeline, "u_ao_texel"), 1.3f / width, 1.7f / height);
            rhi_set_f1(rhi_uniform(&pipeline, "u_bloom_mix"), 0.35f);
            rhi_set_mat4(rhi_uniform(&pipeline, "u_inv_vp"), identity);
            rhi_set_f3(rhi_uniform(&pipeline, "u_campos"), 0.f, 1.f, -1.5f);
            rhi_set_f3(rhi_uniform(&pipeline, "u_sun"), 0.3f, 0.8f, 0.5f);
            rhi_set_f3(rhi_uniform(&pipeline, "u_suncol"), 1.f, 0.9f, 0.7f);
            rhi_set_f4(rhi_uniform(&pipeline, "u_vfog"), 0.2f, 1.f, 0.25f, 20.f);
            rhi_set_f3(rhi_uniform(&pipeline, "u_vfogcol"), 0.1f, 0.2f, 0.3f);
            rhi_set_f4(rhi_uniform(&pipeline, "u_under"), 0.f, 0.f, 0.f, 0.f);
            rhi_set_f4v(rhi_uniform(&pipeline, "u_shock"), shocks, 2);
            rhi_set_i1(rhi_uniform(&pipeline, "u_nshock"), mode == 5 ? 0 : 2);
            rhi_set_f2(rhi_uniform(&pipeline, "u_screen"), (float)width, (float)height);
            rhi_set_f1(rhi_uniform(&pipeline, "u_blur"), 0.4f);
            if (mode == 0 && std::strcmp(backend, "gl")) {
                const int depth_location = rhi_uniform(&pipeline, "u_depth");
                rhi_set_i1(depth_location, 31);
                rhi_draw(&triangle, 0);
                ok = check(rhi_check_errors("missing tonemap sampler") == 1,
                           "missing secondary sampler was not rejected") && ok;
                rhi_set_i1(depth_location, slots[3]);
                rhi_texture_bind(slots[3], &outputs[mode].color);
                rhi_draw(&triangle, 0);
                ok = check(rhi_check_errors("tonemap attachment feedback") == 1,
                           "secondary sampler feedback was not rejected") && ok;
                rhi_texture_bind(slots[3], &shadow.depth);
                rhi_draw(&triangle, 0);
                ok = check(rhi_check_errors("tonemap comparison sampler") == 1,
                           "comparison texture was not rejected by sampler2D") && ok;
                rhi_texture_bind(slots[3], &uploads[3]);
            }
            rhi_draw(&triangle, 0);
        }
        rhi_backbuffer(window_w, window_h);
        ok = check(rhi_frame_end() == RHI_FRAME_READY, "tonemap frame did not present") && ok;
    }
    for (size_t i = 0; i < outputs.size() && ok; ++i) {
        std::vector<unsigned char> pixels((size_t)width * height * 4);
        ok = read_target(backend, outputs[i], RHI_FMT_RGBA8, pixels) &&
             save(prefix + "-tonemap-" + names[i] + ".rgba", pixels);
    }
    for (auto &target : outputs) if (target.fbo) rhi_target_free(&target);
    for (auto &target : copies) if (target.fbo) rhi_target_free(&target);
    if (shadow.fbo) rhi_target_free(&shadow);
    if (depth_snapshot.id) rhi_texture_destroy(&depth_snapshot);
    for (auto &texture : uploads) if (texture.id) rhi_texture_destroy(&texture);
    depth.free();
    if (pipeline.id) rhi_pipeline_destroy(&pipeline);
    return check(rhi_check_errors("experimental tonemap") == 0, "tonemap draw reported RHI errors") && ok;
}

bool render_puff(const char *backend, const std::string &prefix, int window_w, int window_h) {
    using mare::engine::render::bind_optional_sampler;
    constexpr int width = 128, height = 128;
    const char *uniforms[] = {
        "u_vp", "u_cam_right", "u_cam_up", "u_campos", "u_sky", "u_mapness", "u_time",
        "u_scene_depth", "u_zrange", "u_scene_size", "u_soft_on", "u_fx_smoke", "u_fx_fire",
        "u_fx_foam", "u_has_fx", "u_sun", "u_suncol", "u_ambsky", "u_ambgnd",
        "u_shadowmap", "u_shadowvp0", "u_shadowvp1", "u_shadowvp2", "u_shadowsplit",
        "u_shadow_viewdepth", "u_shadow_on", "u_shadow_texel", "u_shadow_wtexel", "u_shadow_debug",
        "u_fog", nullptr,
    };
    rhi_pipeline_desc_t desc = {};
    desc.vs = shader_source("fx/puff.vert");
    desc.fs = shader_source("fx/puff.frag");
    desc.layout = &game_mesh_layout; desc.uniforms = uniforms;
    desc.depth_test = 1; desc.blend = RHI_BLEND_ALPHA;
    rhi_pipeline_t pipeline = rhi_pipeline_make(&desc);
    float vertices[6][12] = {};
    const float corners[6][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, -1}, {1, 1}, {-1, 1}};
    for (size_t i = 0; i < 6; ++i) {
        vertices[i][0] = corners[i][0];
        vertices[i][1] = corners[i][1];
    }
    float instance[28] = {};
    instance[4] = 0.65f;
    instance[5] = 0.85f; instance[6] = 0.8f; instance[7] = 0.75f;
    instance[8] = 0.9f; instance[9] = 0.27f; instance[10] = 3.f; instance[11] = 0.15f;
    instance[12] = 0.4f;
    rhi_geometry_t geometry = rhi_geometry_make(&game_mesh_layout, vertices, 6, nullptr, 0);
    if (geometry.vao) rhi_geometry_instances(&geometry, instance, 1);

    ShadowDepthFixture depth;
    depth.make();
    rhi_target_t shadow = rhi_target_depth_make(3 * width, height);
    rhi_target_t inactive_shadow = rhi_target_depth_make(1, 1);
    const uint32_t far_depth = UINT32_MAX;
    if (inactive_shadow.fbo) rhi_texture_update(&inactive_shadow.depth, &far_depth);
    rhi_target_t scene = rhi_target_make(width, height, RHI_FMT_RGBA8, 1);
    std::array<rhi_target_t, 8> outputs = {};
    for (size_t i = 0; i < outputs.size(); ++i)
        outputs[i] = rhi_target_make(width, i == 7 ? 96 : height, RHI_FMT_RGBA8, 1);
    const unsigned char white[] = {255, 255, 255, 255};
    rhi_texture_t sprite = rhi_texture_make(1, 1, RHI_FMT_RGBA8, RHI_FILTER_LINEAR, RHI_WRAP_CLAMP, white);
    std::vector<uint32_t> scene_values((size_t)width * height);
    for (int y = 0; y < height; ++y)
        std::fill(scene_values.begin() + (size_t)y * width, scene_values.begin() + (size_t)(y + 1) * width,
                  y < height / 2 ? UINT32_MAX / 4 : UINT32_MAX);
    rhi_texture_t uploaded_depth = rhi_texture_make(width, height, RHI_FMT_DEPTH24, RHI_FILTER_NEAREST,
                                                    RHI_WRAP_CLAMP, scene_values.data());
    rhi_texture_t snapshot = {};
    bool ok = check(pipeline.id && geometry.vao && depth.pipeline.id && depth.geometry.vao &&
                    shadow.fbo && inactive_shadow.fbo && scene.fbo && sprite.id && uploaded_depth.id &&
                    std::all_of(outputs.begin(), outputs.end(), [](const rhi_target_t &t) { return t.fbo != 0; }),
                    "puff shader resources were not created");
    if (ok) ok = check(rhi_frame_begin(window_w, window_h, 0, 0, 0) == RHI_FRAME_READY,
                       "puff frame did not begin");
    if (ok) {
        const float identity[] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        rhi_target_clear_depth(&shadow);
        rhi_scissor(0, 0, 3 * width, height / 2);
        depth.draw();
        rhi_scissor_off();
        rhi_target_begin(&scene, 0, 0, 0);
        rhi_scissor(0, 0, width, height / 2);
        depth.draw();
        rhi_scissor_off();
        ok = check(rhi_target_snapshot_depth(&scene, &snapshot) != 0, "particle depth snapshot failed") && ok;
        ok = check(snapshot.id != 0, "puff depth snapshot failed") && ok;

        const char *samplers[] = {"u_fx_smoke", "u_fx_fire", "u_fx_foam", "u_scene_depth", "u_shadowmap"};
        const int standard_slots[] = {8, 9, 10, 7, 3};
        const int changed_slots[] = {20, 21, 22, 12, 15};
        const char *names[] = {"unshadowed", "shadow", "reslot", "soft-target", "soft-upload",
                               "soft-snapshot", "shadow-soft", "soft-resized"};
        for (size_t mode = 0; mode < outputs.size(); ++mode) {
            rhi_target_begin(&outputs[mode], 0, 0, 0);
            rhi_pipeline_bind(&pipeline);
            const int *slots = mode == 2 ? changed_slots : standard_slots;
            const rhi_texture_t *depth_texture = mode == 4 ? &uploaded_depth :
                                                 mode == 5 ? &snapshot : &scene.depth;
            const rhi_texture_t *textures[] = {&sprite, &sprite, &sprite, depth_texture, &shadow.depth};
            const bool shadow_on = mode == 1 || mode == 2 || mode == 6;
            if (mode == 2) {
                for (size_t i = 0; i < 5; ++i) {
                    rhi_set_i1(rhi_uniform(&pipeline, samplers[i]), slots[i]);
                    rhi_texture_bind(slots[i], textures[i]);
                }
            } else {
                for (size_t i = 0; i < 3; ++i)
                    bind_optional_sampler(&pipeline, samplers[i], slots[i], false, nullptr, &sprite);
                bind_optional_sampler(&pipeline, "u_scene_depth", 7, mode >= 3, depth_texture, &sprite);
                bind_optional_sampler(&pipeline, "u_shadowmap", 3, shadow_on, &shadow.depth,
                                      &inactive_shadow.depth);
            }
            rhi_set_mat4(rhi_uniform(&pipeline, "u_vp"), identity);
            rhi_set_f3(rhi_uniform(&pipeline, "u_cam_right"), 1, 0, 0);
            rhi_set_f3(rhi_uniform(&pipeline, "u_cam_up"), 0, 1, 0);
            rhi_set_f3(rhi_uniform(&pipeline, "u_campos"), 0, 0, 2);
            rhi_set_f3(rhi_uniform(&pipeline, "u_sky"), 0, 0, 0);
            rhi_set_f1(rhi_uniform(&pipeline, "u_mapness"), 1);
            rhi_set_f1(rhi_uniform(&pipeline, "u_time"), 0);
            rhi_set_f2(rhi_uniform(&pipeline, "u_zrange"), 0.1f, 10.f);
            rhi_set_f2(rhi_uniform(&pipeline, "u_scene_size"), (float)outputs[mode].w, (float)outputs[mode].h);
            rhi_set_f1(rhi_uniform(&pipeline, "u_soft_on"), mode >= 3 ? 1.f : 0.f);
            rhi_set_f3(rhi_uniform(&pipeline, "u_has_fx"), 0, 0, 0);
            rhi_set_f3(rhi_uniform(&pipeline, "u_sun"), 0, 0, 1);
            rhi_set_f3(rhi_uniform(&pipeline, "u_suncol"), 1, 1, 1);
            rhi_set_f3(rhi_uniform(&pipeline, "u_ambsky"), 0.12f, 0.12f, 0.12f);
            rhi_set_f3(rhi_uniform(&pipeline, "u_ambgnd"), 0.05f, 0.05f, 0.05f);
            rhi_set_mat4(rhi_uniform(&pipeline, "u_shadowvp0"), identity);
            rhi_set_mat4(rhi_uniform(&pipeline, "u_shadowvp1"), identity);
            rhi_set_mat4(rhi_uniform(&pipeline, "u_shadowvp2"), identity);
            rhi_set_f3(rhi_uniform(&pipeline, "u_shadowsplit"), 10, 20, 0);
            rhi_set_f4(rhi_uniform(&pipeline, "u_shadow_viewdepth"), 0, 0, 0, 0);
            rhi_set_f1(rhi_uniform(&pipeline, "u_shadow_on"), shadow_on ? 1.f : 0.f);
            rhi_set_f2(rhi_uniform(&pipeline, "u_shadow_texel"), 1.f / (3 * width), 1.f / height);
            rhi_set_f3(rhi_uniform(&pipeline, "u_shadow_wtexel"), 0, 0, 0);
            rhi_set_f1(rhi_uniform(&pipeline, "u_shadow_debug"), 0);
            rhi_set_f2(rhi_uniform(&pipeline, "u_fog"), 0, 0);
            if (mode == 1 && std::strcmp(backend, "gl")) {
                rhi_texture_bind(slots[4], &sprite);
                rhi_draw(&geometry, 1);
                ok = check(rhi_check_errors("shadow sampler type mismatch") == 1,
                           "ordinary texture was not rejected by shadow sampler") && ok;
                rhi_texture_bind(slots[4], &shadow.depth);
                rhi_texture_bind(slots[3], &shadow.depth);
                rhi_draw(&geometry, 1);
                ok = check(rhi_check_errors("ordinary sampler type mismatch") == 1,
                           "comparison texture was not rejected by ordinary sampler") && ok;
                rhi_texture_bind(slots[3], depth_texture);
            }
            rhi_draw(&geometry, 1);
        }
        if (std::strcmp(backend, "gl")) {
            rhi_texture_bind(3, &shadow.depth);
            rhi_target_resume(&shadow);
            rhi_draw(&geometry, 1);
            ok = check(rhi_check_errors("shadow attachment feedback") == 1,
                       "active shadow attachment sampling was not rejected") && ok;
        }
        rhi_target_free(&shadow);
        rhi_target_free(&inactive_shadow);
        if (std::strcmp(backend, "gl")) {
            rhi_target_resume(&outputs[1]);
            rhi_draw(&geometry, 1);
            ok = check(rhi_check_errors("retired shadow binding") == 1,
                       "retired shadow texture binding was not rejected") && ok;
        }
        rhi_target_free(&scene);
        rhi_texture_destroy(&sprite);
        rhi_texture_destroy(&uploaded_depth);
        rhi_texture_destroy(&snapshot);
        rhi_geometry_free(&geometry);
        rhi_pipeline_destroy(&pipeline);
        depth.free();
        rhi_backbuffer(window_w, window_h);
        ok = check(rhi_frame_end() == RHI_FRAME_READY, "puff frame did not present") && ok;
        for (size_t i = 0; i < outputs.size() && ok; ++i) {
            std::vector<unsigned char> pixels((size_t)outputs[i].w * outputs[i].h * 4);
            ok = read_target(backend, outputs[i], RHI_FMT_RGBA8, pixels) &&
                 save(prefix + "-puff-" + names[i] + ".rgba", pixels);
        }
    }
    if (shadow.fbo) rhi_target_free(&shadow);
    if (inactive_shadow.fbo) rhi_target_free(&inactive_shadow);
    if (scene.fbo) rhi_target_free(&scene);
    if (sprite.id) rhi_texture_destroy(&sprite);
    if (uploaded_depth.id) rhi_texture_destroy(&uploaded_depth);
    if (snapshot.id) rhi_texture_destroy(&snapshot);
    if (geometry.vao) rhi_geometry_free(&geometry);
    if (pipeline.id) rhi_pipeline_destroy(&pipeline);
    depth.free();
    for (auto &target : outputs) if (target.fbo) rhi_target_free(&target);
    return check(rhi_check_errors("experimental puff") == 0, "puff draw reported RHI errors") && ok;
}

bool render_mesh_smoke(const char *backend, const std::string &prefix, int window_w, int window_h) {
    constexpr int width = 128, height = 128;
    const char *uniforms[] = {
        "u_vp", "u_time", "u_wave_amp", "u_wave_scale", "u_local_depth", "u_hm", "u_geo", "u_wk",
        "u_wave", "u_wave_phase", "u_wave_blend", "u_campos", "u_campos_v", "u_nearfade",
        "u_sky", "u_mapness", "u_sun", "u_suncol", "u_ambsky", "u_ambgnd",
        "u_shadowmap", "u_shadowvp0", "u_shadowvp1", "u_shadowvp2", "u_shadowsplit",
        "u_shadow_viewdepth", "u_shadow_on", "u_shadow_texel", "u_shadow_wtexel", "u_shadow_debug",
        "u_fog", nullptr,
    };
    rhi_pipeline_desc_t desc = {};
    desc.vs = shader_source("meshes/meshes.vert");
    desc.fs = shader_source("meshes/smoke.frag");
    desc.layout = &game_mesh_layout; desc.uniforms = uniforms;
    desc.depth_test = 1; desc.depth_write = 0; desc.blend = RHI_BLEND_ALPHA;
    rhi_pipeline_t pipeline = rhi_pipeline_make(&desc);
    float vertices[6][12] = {};
    const float corners[6][2] = {{-0.75f, -0.75f}, {0.75f, -0.75f}, {0.75f, 0.75f},
                                  {-0.75f, -0.75f}, {0.75f, 0.75f}, {-0.75f, 0.75f}};
    for (size_t i = 0; i < 6; ++i) {
        vertices[i][0] = corners[i][0]; vertices[i][1] = corners[i][1]; vertices[i][2] = 0.2f;
        vertices[i][5] = 1.f; vertices[i][9] = 1.f;
        vertices[i][10] = 0.9f;
    }
    rhi_geometry_t geometry = rhi_geometry_make(&game_mesh_layout, vertices, 6, nullptr, 0);
    ShadowDepthFixture depth;
    depth.make();
    rhi_target_t shadow = rhi_target_depth_make(3 * width, height);
    std::array<rhi_target_t, 6> outputs = {};
    for (auto &target : outputs) target = rhi_target_make(width, height, RHI_FMT_RGBA8, 1);
    const float deep = -2.f;
    rhi_texture_t heightmap = rhi_texture_make(1, 1, RHI_FMT_R32F, RHI_FILTER_NEAREST, RHI_WRAP_CLAMP, &deep);
    bool ok = check(pipeline.id && geometry.vao && depth.pipeline.id && depth.geometry.vao &&
                    shadow.fbo && heightmap.id &&
                    std::all_of(outputs.begin(), outputs.end(), [](const rhi_target_t &t) { return t.fbo != 0; }),
                    "mesh-smoke resources were not created");
    if (ok) ok = check(rhi_frame_begin(window_w, window_h, 0, 0, 0) == RHI_FRAME_READY,
                       "mesh-smoke initialization frame did not begin");
    if (ok) {
        for (auto &target : outputs) rhi_target_begin(&target, 0.08f, 0.12f, 0.16f);
        rhi_backbuffer(window_w, window_h);
        ok = check(rhi_frame_end() == RHI_FRAME_READY, "mesh-smoke initialization did not present") && ok;
    }
    if (ok) {
        std::vector<uint32_t> occlusion((size_t)width * height);
        for (int y = 0; y < height; ++y)
            std::fill(occlusion.begin() + (size_t)y * width, occlusion.begin() + (size_t)(y + 1) * width,
                      y < height / 2 ? UINT32_MAX / 4 : UINT32_MAX);
        rhi_texture_update(&outputs[3].depth, occlusion.data());
        ok = check(rhi_frame_begin(window_w, window_h, 0, 0, 0) == RHI_FRAME_READY,
                   "mesh-smoke draw frame did not begin") && ok;
    }
    const char *names[] = {"unshadowed", "shadow", "reslot", "occluded", "tinted", "wave"};
    if (ok) {
        const float identity[] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        float waves[40] = {}, phases[10] = {};
        waves[0] = 1.f; waves[2] = 8.f; waves[3] = 1.f;
        phases[0] = -1.5707963f;
        rhi_target_clear_depth(&shadow);
        rhi_scissor(0, 0, 3 * width, height / 2);
        depth.draw();
        rhi_scissor_off();
        for (size_t mode = 0; mode < outputs.size(); ++mode) {
            float instance[28] = {};
            instance[4] = 1.f;
            instance[5] = mode == 4 ? 0.35f : 0.85f;
            instance[6] = mode == 4 ? 0.8f : 0.7f;
            instance[7] = mode == 4 ? 0.45f : 0.55f;
            instance[10] = mode == 5 ? 1.f : 0.f;
            rhi_geometry_instances(&geometry, instance, 1);
            rhi_target_resume(&outputs[mode]);
            rhi_pipeline_bind(&pipeline);
            rhi_set_mat4(rhi_uniform(&pipeline, "u_vp"), identity);
            rhi_set_f1(rhi_uniform(&pipeline, "u_time"), 0.f);
            rhi_set_f1(rhi_uniform(&pipeline, "u_wave_amp"), mode == 5 ? 1.f : 0.f);
            rhi_set_f1(rhi_uniform(&pipeline, "u_wave_scale"), 1.f);
            rhi_set_f1(rhi_uniform(&pipeline, "u_local_depth"), 0.f);
            rhi_set_f4(rhi_uniform(&pipeline, "u_geo"), -1, 1, -1, 1);
            rhi_set_f1(rhi_uniform(&pipeline, "u_wk"), 1.f);
            rhi_set_f4v(rhi_uniform(&pipeline, "u_wave"), waves, 10);
            rhi_set_f1v(rhi_uniform(&pipeline, "u_wave_phase"), phases, 10);
            rhi_set_f1(rhi_uniform(&pipeline, "u_wave_blend"), 0.f);
            rhi_set_f3(rhi_uniform(&pipeline, "u_campos"), 0, 0, 3);
            rhi_set_f3(rhi_uniform(&pipeline, "u_campos_v"), 0, 0, 3);
            rhi_set_f2(rhi_uniform(&pipeline, "u_nearfade"), 0, 0);
            rhi_set_f3(rhi_uniform(&pipeline, "u_sky"), 0, 0, 0);
            rhi_set_f1(rhi_uniform(&pipeline, "u_mapness"), 1);
            rhi_set_f3(rhi_uniform(&pipeline, "u_sun"), 0, 0, 1);
            rhi_set_f3(rhi_uniform(&pipeline, "u_suncol"), 1, 1, 1);
            rhi_set_f3(rhi_uniform(&pipeline, "u_ambsky"), 0.2f, 0.25f, 0.3f);
            rhi_set_f3(rhi_uniform(&pipeline, "u_ambgnd"), 0.1f, 0.1f, 0.1f);
            rhi_set_mat4(rhi_uniform(&pipeline, "u_shadowvp0"), identity);
            rhi_set_mat4(rhi_uniform(&pipeline, "u_shadowvp1"), identity);
            rhi_set_mat4(rhi_uniform(&pipeline, "u_shadowvp2"), identity);
            rhi_set_f3(rhi_uniform(&pipeline, "u_shadowsplit"), 10, 20, 0);
            rhi_set_f4(rhi_uniform(&pipeline, "u_shadow_viewdepth"), 0, 0, 0, 0);
            rhi_set_f1(rhi_uniform(&pipeline, "u_shadow_on"), mode == 1 || mode == 2 ? 1.f : 0.f);
            rhi_set_f2(rhi_uniform(&pipeline, "u_shadow_texel"), 1.f / (3 * width), 1.f / height);
            rhi_set_f3(rhi_uniform(&pipeline, "u_shadow_wtexel"), 0, 0, 0);
            rhi_set_f1(rhi_uniform(&pipeline, "u_shadow_debug"), 0);
            rhi_set_f2(rhi_uniform(&pipeline, "u_fog"), 0, 0);
            const int hm_slot = mode == 2 ? 12 : 4, shadow_slot = mode == 2 ? 15 : 3;
            rhi_set_i1(rhi_uniform(&pipeline, "u_hm"), hm_slot);
            rhi_set_i1(rhi_uniform(&pipeline, "u_shadowmap"), shadow_slot);
            rhi_texture_bind(hm_slot, &heightmap);
            rhi_texture_bind(shadow_slot, &shadow.depth);
            rhi_draw(&geometry, 1);
        }
        rhi_target_free(&shadow);
        rhi_texture_destroy(&heightmap);
        rhi_geometry_free(&geometry);
        rhi_pipeline_destroy(&pipeline);
        depth.free();
        rhi_backbuffer(window_w, window_h);
        ok = check(rhi_frame_end() == RHI_FRAME_READY, "mesh-smoke frame did not present") && ok;
        for (size_t i = 0; i < outputs.size() && ok; ++i) {
            std::vector<unsigned char> pixels((size_t)width * height * 4);
            ok = read_target(backend, outputs[i], RHI_FMT_RGBA8, pixels) &&
                 save(prefix + "-mesh-smoke-" + names[i] + ".rgba", pixels);
        }
        for (size_t i : {size_t(0), size_t(3)}) {
            std::vector<float> depth_values((size_t)width * height);
            std::vector<unsigned char> bytes(depth_values.size() * sizeof(float));
            rhi_read_depth(&outputs[i], depth_values.data());
            std::memcpy(bytes.data(), depth_values.data(), bytes.size());
            ok = save(prefix + "-mesh-smoke-" + names[i] + ".f32", bytes) && ok;
        }
    }
    if (shadow.fbo) rhi_target_free(&shadow);
    if (heightmap.id) rhi_texture_destroy(&heightmap);
    if (geometry.vao) rhi_geometry_free(&geometry);
    if (pipeline.id) rhi_pipeline_destroy(&pipeline);
    depth.free();
    for (auto &target : outputs) if (target.fbo) rhi_target_free(&target);
    return check(rhi_check_errors("experimental mesh smoke") == 0, "mesh-smoke draw reported RHI errors") && ok;
}

bool render_rope(const char *backend, const std::string &prefix, int window_w, int window_h) {
    constexpr int width = 128, height = 128, texsize = 8;
    const char *names[] = {"indexed", "unindexed", "target-texture", "instances",
                           "dynamic", "perspective", "clipped", "untextured", "depth-only"};
    const char *samplers[] = {
        "u_gatlas", "u_gaux", "u_gmat", "u_gover", "u_grain", "u_hm", "u_holetab",
        "u_hull_a", "u_hull_n", "u_hull_surface", "u_rip_a", "u_rip_n", "u_rope_a", "u_rope_a2",
        "u_sail_a", "u_sail_a2", "u_sail_n", "u_sail_n2",
    };
    const char *uniforms[] = {
        "u_vp", "u_time", "u_wave_amp", "u_wave_scale", "u_local_depth", "u_geo", "u_wk",
        "u_campos", "u_campos_v", "u_nearfade", "u_viewport", "u_rope", "u_has_sail", nullptr,
    };
    rhi_pipeline_desc_t desc = {};
    desc.vs = shader_source("meshes/rope.vert");
    desc.gs = shader_source("meshes/rope.geom");
    desc.fs = shader_source("meshes/meshes.frag");
    desc.layout = &game_mesh_layout; desc.uniforms = uniforms;
    desc.depth_test = 1; desc.depth_write = 1; desc.lines = 1;
    rhi_pipeline_t pipeline = rhi_pipeline_make(&desc);
    float vertices[4][12] = {};
    for (int i = 0; i < 4; ++i) {
        const float t = (float)i / 3.f;
        vertices[i][0] = -0.75f + t * 1.15f;
        vertices[i][1] = -0.55f + t * 0.85f;
        vertices[i][2] = 0.2f;
        vertices[i][3] = t;
        vertices[i][4] = 0.25f;
        vertices[i][6] = 0.65f; vertices[i][7] = 0.42f; vertices[i][8] = 0.24f;
        vertices[i][10] = 0.02f;
    }
    const unsigned indices[] = {0, 1, 1, 2, 2, 3};
    rhi_geometry_t indexed = rhi_geometry_make(&game_mesh_layout, vertices, 4, indices, 6);
    float expanded[6][12] = {};
    for (int i = 0; i < 6; ++i) std::copy(std::begin(vertices[indices[i]]), std::end(vertices[indices[i]]), expanded[i]);
    rhi_geometry_t unindexed = rhi_geometry_make(&game_mesh_layout, expanded, 6, nullptr, 0);
    for (auto &vertex : vertices) vertex[5] = 2.f;
    rhi_geometry_t dynamic = rhi_geometry_make(&game_mesh_layout, vertices, 4, indices, 6);
    for (auto &vertex : vertices) { vertex[2] = -1.3f; vertex[5] = 0.f; }
    rhi_geometry_t clipped = rhi_geometry_make(&game_mesh_layout, vertices, 4, indices, 6);

    std::vector<unsigned char> texture((size_t)texsize * texsize * 4);
    for (int y = 0; y < texsize; ++y)
        for (int x = 0; x < texsize; ++x) {
            const size_t p = ((size_t)y * texsize + x) * 4;
            texture[p] = (unsigned char)(60 + x * 18);
            texture[p + 1] = (unsigned char)(40 + y * 20);
            texture[p + 2] = (unsigned char)(25 + (x + y) * 10);
            texture[p + 3] = 255;
        }
    rhi_texture_t rope_texture = rhi_texture_make(texsize, texsize, RHI_FMT_RGBA8, RHI_FILTER_LINEAR,
                                                   RHI_WRAP_CLAMP, texture.data());
    rhi_target_t rope_target = rhi_target_make(texsize, texsize, RHI_FMT_RGBA8, 0);
    if (rope_target.fbo) rhi_texture_update(&rope_target.color, texture.data());
    const unsigned char white[] = {255, 255, 255, 255};
    rhi_texture_t fallback = rhi_texture_make(1, 1, RHI_FMT_RGBA8, RHI_FILTER_LINEAR, RHI_WRAP_CLAMP, white);
    rhi_target_t shadow = rhi_target_depth_make(1, 1);
    const uint32_t far_depth = UINT32_MAX;
    if (shadow.fbo) rhi_texture_update(&shadow.depth, &far_depth);
    std::array<rhi_target_t, sizeof names / sizeof names[0]> outputs = {};
    for (size_t mode = 0; mode < outputs.size(); ++mode)
        outputs[mode] = mode == 8 ? rhi_target_depth_make(width, height) :
                                    rhi_target_make(width, height, RHI_FMT_RGBA8, 1);

    bool ok = check(rhi_geometry_shader_supported() && pipeline.id && indexed.vao && unindexed.vao &&
                    dynamic.vao && clipped.vao && rope_texture.id && rope_target.fbo && fallback.id && shadow.fbo &&
                    std::all_of(outputs.begin(), outputs.end(), [](const rhi_target_t &t) { return t.fbo != 0; }),
                    "rope geometry-stage resources were not created");
    if (ok) ok = check(rhi_frame_begin(window_w, window_h, 0, 0, 0) == RHI_FRAME_READY,
                       "rope frame did not begin");
    if (ok) {
        std::vector<unsigned char> rejected((size_t)width * height * 4, 17);
        ok = check(rhi_frame_begin(window_w, window_h, 0, 0, 0) == RHI_FRAME_ERROR,
                   "nested frame begin was not rejected") && ok;
        if (std::strcmp(backend, "gl"))
            ok = check(rhi_check_errors("nested frame begin rejected") == 1,
                       "nested frame begin did not report an error") && ok;
        ok = check(!rhi_target_read_rgba8(&outputs[0], rejected.data(), rejected.size()) &&
                   std::all_of(rejected.begin(), rejected.end(), [](unsigned char value) { return value == 17; }),
                   "in-frame color readback was not safely rejected") && ok;
        if (std::strcmp(backend, "gl"))
            ok = check(rhi_check_errors("in-frame color readback rejected") == 1,
                       "in-frame color readback did not report an error") && ok;
        rhi_frame_stats_reset();
        for (size_t mode = 0; mode < outputs.size(); ++mode) {
            rhi_geometry_t *geometry = mode == 1 ? &unindexed : mode == 4 ? &dynamic : mode == 6 ? &clipped : &indexed;
            float instance[2][28] = {};
            for (auto &item : instance) {
                item[4] = 1.f;
                item[13] = 1.f;
            }
            if (mode == 3) {
                instance[0][0] = -0.12f;
                instance[1][0] = 0.24f;
                instance[1][1] = 0.18f;
                instance[1][13] = 2.f;
            }
            if (mode == 4) {
                instance[0][14] = 0.45f;
                instance[0][18] = 0.06f;
                instance[0][19] = -0.04f;
                instance[0][20] = 0.6f;
                instance[0][21] = 0.25f;
            }
            rhi_geometry_instances(geometry, instance, mode == 3 ? 2 : 1);
            rhi_target_begin(&outputs[mode], 0.03f, 0.05f, 0.07f);
            rhi_pipeline_bind(&pipeline);
            float vp[] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
            if (mode == 5) vp[3] = 0.35f;
            rhi_set_mat4(rhi_uniform(&pipeline, "u_vp"), vp);
            rhi_set_f1(rhi_uniform(&pipeline, "u_time"), 0.7f);
            rhi_set_f1(rhi_uniform(&pipeline, "u_wave_amp"), 0.f);
            rhi_set_f1(rhi_uniform(&pipeline, "u_wave_scale"), 1.f);
            rhi_set_f1(rhi_uniform(&pipeline, "u_local_depth"), 0.f);
            rhi_set_f4(rhi_uniform(&pipeline, "u_geo"), -1, 1, -1, 1);
            rhi_set_f1(rhi_uniform(&pipeline, "u_wk"), 1.f);
            rhi_set_f3(rhi_uniform(&pipeline, "u_campos"), 0, 0, 4);
            rhi_set_f3(rhi_uniform(&pipeline, "u_campos_v"), 0, 0, 4);
            rhi_set_f2(rhi_uniform(&pipeline, "u_nearfade"), 0, 0);
            rhi_set_f2(rhi_uniform(&pipeline, "u_viewport"), (float)width, (float)height);
            rhi_set_f2(rhi_uniform(&pipeline, "u_rope"), (float)width, 0.6f);
            rhi_set_f3(rhi_uniform(&pipeline, "u_sun"), 0, 0, 1);
            rhi_set_f3(rhi_uniform(&pipeline, "u_suncol"), 0.8f, 0.8f, 0.8f);
            rhi_set_f3(rhi_uniform(&pipeline, "u_ambsky"), 0.4f, 0.4f, 0.4f);
            rhi_set_f3(rhi_uniform(&pipeline, "u_ambgnd"), 0.2f, 0.2f, 0.2f);
            rhi_set_f1(rhi_uniform(&pipeline, "u_mapness"), 1.f);
            rhi_set_f1(rhi_uniform(&pipeline, "u_has_sail"), mode == 7 ? 0.f : 1.f);
            for (const char *sampler : samplers) rhi_set_i1(rhi_uniform(&pipeline, sampler), 0);
            rhi_texture_bind(0, &fallback);
            rhi_set_i1(rhi_uniform(&pipeline, "u_rope_a"), 1);
            rhi_set_i1(rhi_uniform(&pipeline, "u_rope_a2"), 1);
            rhi_texture_bind(1, mode == 2 ? &rope_target.color : &rope_texture);
            rhi_set_i1(rhi_uniform(&pipeline, "u_shadowmap"), 2);
            rhi_texture_bind(2, &shadow.depth);
            rhi_draw(geometry, mode == 3 ? 2 : 1);
        }
        const rhi_stats_t stats = rhi_frame_stats();
        ok = check(stats.draws == 9 && stats.instances == 10 && stats.tris == 60,
                   "rope draw statistics do not match line primitives") && ok;
        rhi_backbuffer(window_w, window_h);
        rhi_pipeline_destroy(&pipeline);
        for (rhi_geometry_t *geometry : {&indexed, &unindexed, &dynamic, &clipped})
            rhi_geometry_free(geometry);
        rhi_texture_destroy(&fallback);
        rhi_texture_destroy(&rope_texture);
        rhi_target_free(&rope_target);
        rhi_target_free(&shadow);
        ok = check(rhi_frame_end() == RHI_FRAME_READY && rhi_check_errors("rope game shaders") == 0,
                   "rope geometry-stage frame failed") && ok;
    }
    if (ok) {
        std::array<unsigned char, 4> rejected = {17, 18, 19, 20};
        const auto unchanged = rejected;
        ok = check(!rhi_target_read_rgba8(&outputs[0], rejected.data(), rejected.size()) &&
                   rejected == unchanged, "short color readback buffer was not rejected") && ok;
        if (std::strcmp(backend, "gl"))
            ok = check(rhi_check_errors("short color readback rejected") == 1,
                       "short color readback did not report an error") && ok;
        ok = check(!rhi_target_read_rgba8(&outputs[8], rejected.data(), rejected.size()) &&
                   rejected == unchanged, "depth-only color readback was not rejected") && ok;
        if (std::strcmp(backend, "gl"))
            ok = check(rhi_check_errors("depth-only color readback rejected") == 1,
                       "depth-only color readback did not report an error") && ok;
        ok = check(!rhi_target_read_rgba8(nullptr, rejected.data(), rejected.size()) &&
                   rejected == unchanged, "null target color readback was not rejected") && ok;
        if (std::strcmp(backend, "gl"))
            ok = check(rhi_check_errors("null target color readback rejected") == 1,
                       "null target color readback did not report an error") && ok;
        if (!std::strcmp(backend, "gl")) {
            GLint old_read = 0, old_pack = 0, old_alignment = 0, old_length = 0, old_rows = 0, old_pixels = 0;
            glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &old_read);
            glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &old_pack);
            glGetIntegerv(GL_PACK_ALIGNMENT, &old_alignment);
            glGetIntegerv(GL_PACK_ROW_LENGTH, &old_length);
            glGetIntegerv(GL_PACK_SKIP_ROWS, &old_rows);
            glGetIntegerv(GL_PACK_SKIP_PIXELS, &old_pixels);
            GLuint buffer = 0;
            glGenBuffers(1, &buffer);
            glBindBuffer(GL_PIXEL_PACK_BUFFER, buffer);
            glBufferData(GL_PIXEL_PACK_BUFFER, 16, nullptr, GL_STREAM_READ);
            glPixelStorei(GL_PACK_ALIGNMENT, 8);
            glPixelStorei(GL_PACK_ROW_LENGTH, 160);
            glPixelStorei(GL_PACK_SKIP_ROWS, 3);
            glPixelStorei(GL_PACK_SKIP_PIXELS, 4);
            std::vector<unsigned char> pixels((size_t)width * height * 4);
            const bool read = rhi_target_read_rgba8(&outputs[0], pixels.data(), pixels.size()) == 1;
            GLint bound = 0, pack = 0, alignment = 0, length = 0, rows = 0, skip = 0;
            glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &bound);
            glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pack);
            glGetIntegerv(GL_PACK_ALIGNMENT, &alignment);
            glGetIntegerv(GL_PACK_ROW_LENGTH, &length);
            glGetIntegerv(GL_PACK_SKIP_ROWS, &rows);
            glGetIntegerv(GL_PACK_SKIP_PIXELS, &skip);
            ok = check(read && bound == old_read && (GLuint)pack == buffer && alignment == 8 &&
                       length == 160 && rows == 3 && skip == 4,
                       "GL color readback failed to preserve framebuffer or pack state") && ok;
            glBindFramebuffer(GL_READ_FRAMEBUFFER, outputs[0].fbo);
            std::vector<unsigned char> backbuffer((size_t)window_w * window_h * 4, 17);
            const bool short_read = mare::engine::rhi::gl_backbuffer_capture_read(
                window_w, window_h, backbuffer.data(), backbuffer.size() - 1) != 0;
            ok = check(!short_read &&
                       std::all_of(backbuffer.begin(), backbuffer.end(), [](unsigned char p) { return p == 17; }),
                       "GL short backbuffer probe did not preserve output") && ok;
            const bool backbuffer_read = mare::engine::rhi::gl_backbuffer_capture_read(
                window_w, window_h, backbuffer.data(), backbuffer.size()) == 1;
            glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &bound);
            glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pack);
            glGetIntegerv(GL_PACK_ALIGNMENT, &alignment);
            glGetIntegerv(GL_PACK_ROW_LENGTH, &length);
            glGetIntegerv(GL_PACK_SKIP_ROWS, &rows);
            glGetIntegerv(GL_PACK_SKIP_PIXELS, &skip);
            ok = check(backbuffer_read && (GLuint)bound == outputs[0].fbo && (GLuint)pack == buffer &&
                       alignment == 8 && length == 160 && rows == 3 && skip == 4,
                       "GL backbuffer probe failed to preserve framebuffer or pack state") && ok;
            glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)old_read);
            glPixelStorei(GL_PACK_ALIGNMENT, old_alignment);
            glPixelStorei(GL_PACK_ROW_LENGTH, old_length);
            glPixelStorei(GL_PACK_SKIP_ROWS, old_rows);
            glPixelStorei(GL_PACK_SKIP_PIXELS, old_pixels);
            glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)old_pack);
            glDeleteBuffers(1, &buffer);
        }
    }
    if (ok) {
        rhi_target_t orientation = rhi_target_make(2, 2, RHI_FMT_RGBA8, 0);
        rhi_target_t copied = rhi_target_make(2, 2, RHI_FMT_RGBA8, 0);
        const bool dx12 = !std::strcmp(backend, "dx12");
        const bool vulkan_probe = !std::strcmp(backend, "vulkan") &&
            std::getenv("MARE_TEST_NATIVE_COMPARE_VULKAN_BACKBUFFER");
        const bool capture_backbuffer = dx12 || vulkan_probe;
        rhi_target_t presented_reference = capture_backbuffer ? rhi_target_make(window_w, window_h, RHI_FMT_RGBA8, 0) : rhi_target_t{};
        const rhi_attr_t attrs[] = {{"a_pos", 0, 2, 0, 0}};
        const rhi_layout_t layout = {attrs, 1, {2 * (int)sizeof(float), 0}};
        const char *uniforms[] = {"u_src", nullptr};
        rhi_pipeline_desc_t desc = {};
        desc.vs = shader_source("common/fullscreen.vert");
        desc.fs = shader_source("terrain/rgba_copy_probe.frag");
        desc.layout = &layout; desc.uniforms = uniforms;
        rhi_pipeline_t copy = rhi_pipeline_make(&desc);
        const float vertices[] = {-1, -1, 3, -1, -1, 3};
        rhi_geometry_t triangle = rhi_geometry_make(&layout, vertices, 3, nullptr, 0);
        ok = check(orientation.fbo && copied.fbo && copy.id && triangle.vao && (!capture_backbuffer || presented_reference.fbo),
                   "orientation copy resources could not be created") && ok;
        if (ok) {
            const bool begun = rhi_frame_begin(window_w, window_h, 0, 0, 0) == RHI_FRAME_READY;
            ok = check(begun, "orientation frame did not begin") && ok;
            if (begun) {
                if (!std::strcmp(backend, "gl")) {
                    std::array<unsigned char, 4> rejected = {17, 18, 19, 20};
                    ok = check(!mare::engine::rhi::gl_backbuffer_capture_read(1, 1, rejected.data(), rejected.size()) &&
                               rejected == std::array<unsigned char, 4>{17, 18, 19, 20},
                               "GL in-frame backbuffer probe did not preserve output") && ok;
                }
                rhi_scissor_off();
                rhi_target_begin(&orientation, 1, 0, 0);
                rhi_scissor(0, 1, 2, 1);
                rhi_target_begin(&orientation, 0, 1, 0);
                rhi_scissor_off();
                rhi_target_begin(&copied, 0, 0, 0);
                rhi_pipeline_bind(&copy);
                rhi_set_i1(rhi_uniform(&copy, "u_src"), 0);
                rhi_texture_bind(0, &orientation.color);
                rhi_draw(&triangle, 0);
                if (capture_backbuffer) {
                    rhi_target_begin(&presented_reference, 0, 0, 0);
                    rhi_pipeline_bind(&copy);
                    rhi_set_i1(rhi_uniform(&copy, "u_src"), 0);
                    rhi_texture_bind(0, &orientation.color);
                    rhi_draw(&triangle, 0);
                }
                rhi_backbuffer(window_w, window_h);
                if (capture_backbuffer) {
                    rhi_pipeline_bind(&copy);
                    rhi_set_i1(rhi_uniform(&copy, "u_src"), 0);
                    rhi_texture_bind(0, &orientation.color);
                    rhi_draw(&triangle, 0);
                    const int recorded = dx12 ? mare::engine::rhi::dx12_backbuffer_capture_record() :
                                                mare::engine::rhi::vulkan_backbuffer_capture_record();
                    ok = check(recorded == 1, "pre-present backbuffer probe could not be recorded") && ok;
                    std::array<unsigned char, 4> rejected = {17, 17, 17, 17};
                    const int in_frame = dx12 ? mare::engine::rhi::dx12_backbuffer_capture_read(rejected.data(), rejected.size()) :
                                                mare::engine::rhi::vulkan_backbuffer_capture_read(rejected.data(), rejected.size());
                    ok = check(!in_frame &&
                               rejected == std::array<unsigned char, 4>{17, 17, 17, 17},
                               "in-frame probe read was not rejected safely") && ok;
                    ok = check(rhi_check_errors("expected in-frame probe rejection") == 1,
                               "probe read rejection did not report an error") && ok;
                    rhi_draw(&triangle, 0);
                    ok = check(rhi_check_errors("expected post-probe draw rejection") == 1,
                               "backend allowed a draw after recording the backbuffer probe") && ok;
                }
                ok = check(rhi_frame_end() == RHI_FRAME_READY &&
                           rhi_check_errors("orientation frame") == 0,
                           "orientation frame failed") && ok;
            }
        }
        if (ok) {
            std::array<unsigned char, 16> pixels = {};
            const std::array<unsigned char, 16> expected = {
                0, 255, 0, 255, 0, 255, 0, 255,
                255, 0, 0, 255, 255, 0, 0, 255
            };
            ok = check(rhi_target_read_rgba8(&orientation, pixels.data(), pixels.size()) &&
                       pixels == expected, "RGBA8 target rows are not top-to-bottom") && ok;
            ok = check(rhi_target_read_rgba8(&copied, pixels.data(), pixels.size()) &&
                       pixels == expected, "fullscreen target copy changed row orientation or color") && ok;
            if (capture_backbuffer) {
                std::vector<unsigned char> backbuffer((size_t)window_w * window_h * 4, 17);
                std::vector<unsigned char> reference(backbuffer.size());
                ok = check(rhi_frame_begin(window_w, window_h, 0, 0, 0) == RHI_FRAME_ERROR &&
                           rhi_check_errors("expected pending probe rejection") == 1,
                           "backend allowed a new frame before its pending backbuffer probe was read") && ok;
                const int short_read = dx12 ? mare::engine::rhi::dx12_backbuffer_capture_read(backbuffer.data(), backbuffer.size() - 1) :
                                             mare::engine::rhi::vulkan_backbuffer_capture_read(backbuffer.data(), backbuffer.size() - 1);
                ok = check(!short_read &&
                           std::all_of(backbuffer.begin(), backbuffer.end(), [](unsigned char p) { return p == 17; }),
                           "short backbuffer probe read was not rejected safely") && ok;
                ok = check(rhi_check_errors("expected short probe rejection") == 1,
                           "short probe rejection did not report an error") && ok;
                const int read = dx12 ? mare::engine::rhi::dx12_backbuffer_capture_read(backbuffer.data(), backbuffer.size()) :
                                       mare::engine::rhi::vulkan_backbuffer_capture_read(backbuffer.data(), backbuffer.size());
                ok = check(read == 1 &&
                           rhi_target_read_rgba8(&presented_reference, reference.data(), reference.size()) &&
                           backbuffer == reference,
                           "backbuffer differs from owned fullscreen-copy reference") && ok;
                ok = check(rhi_frame_begin(window_w, window_h, 0, 0, 0) == RHI_FRAME_READY,
                           "backend did not begin a frame after the probe was read") && ok;
                if (ok)
                    ok = check(rhi_frame_end() == RHI_FRAME_READY && rhi_check_errors("after backbuffer probe") == 0,
                               "backend did not present normally after the backbuffer probe") && ok;
            }
        }
        if (orientation.fbo) rhi_target_free(&orientation);
        if (copied.fbo) rhi_target_free(&copied);
        if (presented_reference.fbo) rhi_target_free(&presented_reference);
        if (triangle.vao) rhi_geometry_free(&triangle);
        if (copy.id) rhi_pipeline_destroy(&copy);
    }
    for (size_t mode = 0; mode < outputs.size() && ok; ++mode) {
        std::vector<unsigned char> color((size_t)width * height * 4);
        std::vector<float> depth((size_t)width * height);
        std::vector<unsigned char> bytes(depth.size() * sizeof(float));
        if (mode != 8) ok = read_target(backend, outputs[mode], RHI_FMT_RGBA8, color);
        rhi_read_depth(&outputs[mode], depth.data());
        for (int y = 0; y < height / 2; ++y)
            for (int x = 0; x < width; ++x)
                std::swap(depth[(size_t)y * width + x], depth[(size_t)(height - 1 - y) * width + x]);
        std::memcpy(bytes.data(), depth.data(), bytes.size());
        if (ok && mode != 8) ok = save(prefix + "-rope-" + names[mode] + ".rgba", color);
        if (ok) ok = save(prefix + "-rope-" + names[mode] + ".f32", bytes);
    }
    for (auto &target : outputs) if (target.fbo) rhi_target_free(&target);
    if (shadow.fbo) rhi_target_free(&shadow);
    if (fallback.id) rhi_texture_destroy(&fallback);
    if (rope_target.fbo) rhi_target_free(&rope_target);
    if (rope_texture.id) rhi_texture_destroy(&rope_texture);
    for (rhi_geometry_t *geometry : {&indexed, &unindexed, &dynamic, &clipped})
        if (geometry->vao) rhi_geometry_free(geometry);
    if (pipeline.id) rhi_pipeline_destroy(&pipeline);
    return ok;
}

bool render_mesh_surface(const char *backend, const std::string &prefix, int window_w, int window_h,
                         bool tessellated_ground = false) {
    using namespace mare::engine::render;
    constexpr int width = 128, height = 128, texsize = 16, table_width = 420, table_height = 2;
    enum Mode : size_t {
        base, hull_cpu, hull_target, hull_mixed, hull_reslot, cutouts_cpu, cutouts_target, dither,
        shadowed, wave, finish, sail_front, sail_back, sail_new, sail_target, sail_mixed,
        sail_untextured, ground_cpu, ground_target, ground_mixed, ground_reslot, ground_dry,
        ground_untextured
    };
    const char *uniforms[] = {
        "u_vp", "u_time", "u_wave_amp", "u_wave_scale", "u_local_depth", "u_hm", "u_geo", "u_wk",
        "u_wave", "u_wave_phase", "u_wave_blend", "u_campos", "u_campos_v", "u_nearfade", "u_cutp",
        "u_sky", "u_mapness", "u_sun", "u_suncol", "u_ambsky", "u_ambgnd", "u_cloud", "u_fog",
        "u_gatlas", "u_gaux", "u_gmat", "u_gover", "u_grain", "u_holetab", "u_has_holes",
        "u_hull_a", "u_hull_n", "u_hull_surface", "u_has_hulltex", "u_has_surface", "u_depth_scale",
        "u_rip_a", "u_rip_n", "u_rope_a", "u_rope_a2", "u_sail_a", "u_sail_a2", "u_sail_n", "u_sail_n2",
        "u_has_sail", "u_has_rip", "u_ground", "u_grect", "u_gclim", "u_shadowmap", "u_shadowvp0", "u_shadowvp1",
        "u_shadowvp2", "u_shadowsplit", "u_shadow_viewdepth", "u_shadow_on", "u_shadow_texel",
        "u_shadow_wtexel", "u_shadow_debug", nullptr,
    };
    const char *samplers[] = {
        "u_gatlas", "u_gaux", "u_gmat", "u_gover", "u_grain", "u_hm", "u_holetab",
        "u_hull_a", "u_hull_n", "u_hull_surface", "u_rip_a", "u_rip_n", "u_rope_a", "u_rope_a2",
        "u_sail_a", "u_sail_a2", "u_sail_n", "u_sail_n2", "u_shadowmap",
    };
    const char *names[] = {"base", "hull-cpu", "hull-target", "hull-mixed", "hull-reslot",
                           "cutouts-cpu", "cutouts-target", "dither", "shadow", "wave", "finish",
                           "sail-front", "sail-back", "sail-new", "sail-target", "sail-mixed",
                           "sail-untextured", "ground-cpu", "ground-target", "ground-mixed",
                           "ground-reslot", "ground-dry", "ground-untextured"};
    rhi_pipeline_desc_t desc = {};
    desc.vs = shader_source("meshes/meshes.vert");
    desc.fs = shader_source("meshes/meshes.frag");
    desc.layout = &game_mesh_layout; desc.uniforms = uniforms; desc.depth_test = 1; desc.depth_write = 1;
    rhi_pipeline_t pipeline = rhi_pipeline_make(&desc);
    rhi_pipeline_t ground_pipeline = {};
    if (tessellated_ground) {
        desc.vs = shader_source("meshes/ground_tess.vert");
        desc.tcs = shader_source("meshes/ground.tesc");
        desc.tes = shader_source("meshes/ground.tese");
        desc.patch_verts = 3;
        ground_pipeline = rhi_pipeline_make(&desc);
    }
    float vertices[6][12] = {};
    const float corners[6][2] = {{-0.9f, -0.9f}, {0.9f, -0.9f}, {0.9f, 0.9f},
                                  {-0.9f, -0.9f}, {0.9f, 0.9f}, {-0.9f, 0.9f}};
    for (size_t i = 0; i < 6; ++i) {
        vertices[i][0] = corners[i][0]; vertices[i][1] = corners[i][1]; vertices[i][2] = 0.2f;
        vertices[i][5] = 1.f;
        vertices[i][6] = corners[i][0] / 1.8f + 0.5f;
        vertices[i][7] = corners[i][1] / 1.8f + 0.5f;
        vertices[i][8] = 0.5f; vertices[i][10] = 0.8f;
    }
    rhi_geometry_t geometry = rhi_geometry_make(&game_mesh_layout, vertices, 6, nullptr, 0);
    float sail_vertices[6][12] = {};
    for (size_t i = 0; i < 6; ++i) {
        sail_vertices[i][0] = corners[i][0]; sail_vertices[i][1] = corners[i][1]; sail_vertices[i][2] = 0.2f;
        sail_vertices[i][5] = 1.f;
        sail_vertices[i][6] = 0.75f; sail_vertices[i][7] = 0.68f; sail_vertices[i][8] = 0.55f;
        sail_vertices[i][11] = ((corners[i][1] < 0.f ? 2.f : 28.f) +
                                (corners[i][0] < 0.f ? 0.1f : 0.9f)) / 32.f;
    }
    rhi_geometry_t sail_front_geometry = rhi_geometry_make(&game_mesh_layout, sail_vertices, 6, nullptr, 0);
    for (int first : {0, 3})
        for (size_t component = 0; component < 12; ++component)
            std::swap(sail_vertices[first + 1][component], sail_vertices[first + 2][component]);
    rhi_geometry_t sail_back_geometry = rhi_geometry_make(&game_mesh_layout, sail_vertices, 6, nullptr, 0);
    float ground_vertices[6][12] = {};
    for (size_t i = 0; i < 6; ++i) {
        ground_vertices[i][0] = corners[i][0]; ground_vertices[i][1] = 0.1f; ground_vertices[i][2] = corners[i][1];
        ground_vertices[i][4] = 1.f;
        ground_vertices[i][6] = 0.6f; ground_vertices[i][7] = 0.55f; ground_vertices[i][8] = 0.45f;
        ground_vertices[i][10] = 0.85f;
    }
    rhi_geometry_t ground_geometry = rhi_geometry_make(&game_mesh_layout, ground_vertices, 6, nullptr, 0);
    ShadowDepthFixture depth;
    depth.make();
    rhi_target_t shadow = rhi_target_depth_make(3 * width, height);
    rhi_target_t inactive_shadow = rhi_target_depth_make(1, 1);
    const uint32_t far_depth = UINT32_MAX;
    if (inactive_shadow.fbo) rhi_texture_update(&inactive_shadow.depth, &far_depth);
    std::array<rhi_target_t, sizeof names / sizeof names[0]> outputs = {};
    for (auto &target : outputs) target = rhi_target_make(width, height, RHI_FMT_RGBA8, 1);
    std::array<rhi_texture_t, 3> hull = {};
    std::array<rhi_target_t, 3> hull_targets = {};
    for (size_t kind = 0; kind < hull.size(); ++kind) {
        std::vector<unsigned char> data((size_t)texsize * texsize * 4);
        for (int y = 0; y < texsize; ++y)
            for (int x = 0; x < texsize; ++x) {
                const size_t p = ((size_t)y * texsize + x) * 4;
                data[p] = (unsigned char)(kind == 0 ? 60 + x * 8 : kind == 1 ? 100 + x * 3 : 70 + y * 6);
                data[p + 1] = (unsigned char)(kind == 0 ? 55 + y * 9 : kind == 1 ? 94 + y * 4 : 20 + x * 3);
                data[p + 2] = (unsigned char)(kind == 0 ? 45 + (x + y) * 4 : kind == 1 ? 240 : 180 + y * 4);
                data[p + 3] = (unsigned char)(kind == 2 ? 64 + x * 8 : 255);
            }
        hull[kind] = rhi_texture_make(texsize, texsize, RHI_FMT_RGBA8, RHI_FILTER_LINEAR, RHI_WRAP_CLAMP,
                                      data.data());
        hull_targets[kind] = rhi_target_make(texsize, texsize, RHI_FMT_RGBA8, 0);
        if (hull_targets[kind].fbo) rhi_texture_update(&hull_targets[kind].color, data.data());
    }
    std::array<rhi_texture_t, 5> ground_textures = {};
    std::array<rhi_target_t, 5> ground_targets = {};
    for (size_t kind = 0; kind < ground_textures.size(); ++kind) {
        const int tw = kind == 0 ? texsize * 6 : texsize;
        const int th = kind == 0 ? texsize * 3 : texsize;
        std::vector<unsigned char> data((size_t)tw * th * 4);
        for (int y = 0; y < th; ++y)
            for (int x = 0; x < tw; ++x) {
                const size_t p = ((size_t)y * tw + x) * 4;
                const int cell = (y / texsize) * 6 + x / texsize;
                if (kind == 0) {
                    data[p] = (unsigned char)(35 + (cell * 11 + x * 3 + y) % 180);
                    data[p + 1] = (unsigned char)(45 + (cell * 7 + x + y * 4) % 160);
                    data[p + 2] = (unsigned char)(30 + (cell * 13 + x * 2 + y * 3) % 150);
                    data[p + 3] = 255;
                } else if (kind == 1) {
                    data[p] = (unsigned char)(y < texsize / 2 ? 1 : 4);
                    data[p + 1] = (unsigned char)(8 + x * 4);
                    data[p + 2] = (unsigned char)(10 + x * 2);
                    data[p + 3] = (unsigned char)(12 + y * 2);
                } else if (kind == 2) {
                    data[p] = (unsigned char)(x * 2);
                    data[p + 1] = (unsigned char)(y * 2);
                    data[p + 2] = (unsigned char)(x < texsize / 2 ? 0 : 80);
                    data[p + 3] = (unsigned char)(y < texsize / 2 ? 180 : 210);
                } else if (kind == 3) {
                    data[p] = (unsigned char)(80 + x * 6);
                    data[p + 1] = (unsigned char)(110 + y * 5);
                    data[p + 2] = (unsigned char)(50 + (x + y) * 3);
                    data[p + 3] = (unsigned char)(20 + y * 5);
                } else {
                    data[p] = (unsigned char)(96 + x * 3);
                    data[p + 1] = (unsigned char)(96 + y * 3);
                    data[p + 2] = (unsigned char)(150 + (x + y) * 2);
                    data[p + 3] = 255;
                }
            }
        ground_textures[kind] = rhi_texture_make(tw, th, RHI_FMT_RGBA8, RHI_FILTER_LINEAR, RHI_WRAP_CLAMP,
                                                  data.data());
        ground_targets[kind] = rhi_target_make(tw, th, RHI_FMT_RGBA8, 0);
        if (ground_targets[kind].fbo) rhi_texture_update(&ground_targets[kind].color, data.data());
    }
    std::vector<float> hole_table((size_t)table_width * table_height, 0.f);
    hole_table[96] = -0.65f; hole_table[97] = -0.35f;
    hole_table[98] = 0.5f; hole_table[99] = -1.f;
    hole_table[100] = 0.35f; hole_table[101] = 0.1f; hole_table[102] = 0.f;
    hole_table[103] = 0.15f; hole_table[104] = 0.2f;
    rhi_texture_t table = rhi_texture_make(table_width, table_height, RHI_FMT_R32F, RHI_FILTER_NEAREST,
                                           RHI_WRAP_CLAMP, hole_table.data());
    rhi_target_t table_target = rhi_target_make(table_width, table_height, RHI_FMT_R32F, 0);
    if (table_target.fbo) rhi_texture_update(&table_target.color, hole_table.data());
    const float deep = -2.f;
    rhi_texture_t heightmap = rhi_texture_make(1, 1, RHI_FMT_R32F, RHI_FILTER_NEAREST, RHI_WRAP_CLAMP, &deep);
    const unsigned char neutral[] = {128, 128, 255, 255};
    rhi_texture_t fallback = rhi_texture_make(1, 1, RHI_FMT_RGBA8, RHI_FILTER_LINEAR, RHI_WRAP_CLAMP, neutral);
    bool ok = check(pipeline.id && (!tessellated_ground || ground_pipeline.id) &&
                    geometry.vao && sail_front_geometry.vao && sail_back_geometry.vao &&
                    ground_geometry.vao && depth.pipeline.id && depth.geometry.vao &&
                    shadow.fbo && inactive_shadow.fbo && table.id && table_target.fbo && heightmap.id && fallback.id &&
                    std::all_of(hull.begin(), hull.end(), [](const rhi_texture_t &t) { return t.id != 0; }) &&
                    std::all_of(hull_targets.begin(), hull_targets.end(), [](const rhi_target_t &t) { return t.fbo != 0; }) &&
                    std::all_of(ground_textures.begin(), ground_textures.end(), [](const rhi_texture_t &t) { return t.id != 0; }) &&
                    std::all_of(ground_targets.begin(), ground_targets.end(), [](const rhi_target_t &t) { return t.fbo != 0; }) &&
                    std::all_of(outputs.begin(), outputs.end(), [](const rhi_target_t &t) { return t.fbo != 0; }),
                    "mesh-surface resources were not created");
    if (ok) ok = check(rhi_frame_begin(window_w, window_h, 0, 0, 0) == RHI_FRAME_READY,
                       "mesh-surface frame did not begin");
    if (ok) {
        const float identity[] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        const float ground_vp[] = {1, 0, 0, 0, 0, 0, tessellated_ground ? 1.f : 0.f, 0,
                                  0, 1, 0, 0, 0, 0, 0.2f, 1};
        float waves[40] = {}, phases[10] = {};
        waves[0] = 1.f; waves[2] = 8.f; waves[3] = 1.f;
        phases[0] = -1.5707963f;
        rhi_target_clear_depth(&shadow);
        rhi_scissor(0, 0, 3 * width, height / 2);
        depth.draw();
        rhi_scissor_off();
        rhi_pipeline_t &surface_pipeline = pipeline;
        for (size_t mode = 0; mode < outputs.size(); ++mode) {
            const bool is_sail = mode >= sail_front && mode <= sail_untextured;
            const bool is_ground = mode >= ground_cpu;
            rhi_pipeline_t &pipeline = is_ground && tessellated_ground ? ground_pipeline : surface_pipeline;
            rhi_geometry_t *draw_geometry = is_ground ? &ground_geometry :
                is_sail ? (mode == sail_back ? &sail_back_geometry : &sail_front_geometry) : &geometry;
            float instance[28] = {};
            instance[4] = 1.f;
            instance[10] = mode == wave ? 1.f : 0.f;
            instance[12] = mode == dither ? 0.5f : 0.f;
            instance[13] = is_sail ? (mode == sail_new ? 2.f : 1.f) : 0.f;
            instance[20] = mode == cutouts_cpu || mode == cutouts_target ? 1.f : 0.f;
            instance[24] = mode == finish ? 2.f : 0.f;
            rhi_geometry_instances(draw_geometry, instance, 1);
            rhi_target_begin(&outputs[mode], 0.03f, 0.05f, 0.07f);
            rhi_pipeline_bind(&pipeline);
            if (is_ground && tessellated_ground) rhi_set_f2(rhi_uniform(&pipeline, "u_tess"), 512, 7);
            rhi_set_mat4(rhi_uniform(&pipeline, "u_vp"), is_ground ? ground_vp : identity);
            rhi_set_f1(rhi_uniform(&pipeline, "u_time"), 0.f);
            rhi_set_f1(rhi_uniform(&pipeline, "u_wave_amp"), mode == wave ? 1.f : 0.f);
            rhi_set_f1(rhi_uniform(&pipeline, "u_wave_scale"), 1.f);
            rhi_set_f1(rhi_uniform(&pipeline, "u_local_depth"), 0.f);
            rhi_set_f4(rhi_uniform(&pipeline, "u_geo"), -1, 1, -1, 1);
            rhi_set_f1(rhi_uniform(&pipeline, "u_wk"), 1.f);
            rhi_set_f4v(rhi_uniform(&pipeline, "u_wave"), waves, 10);
            rhi_set_f1v(rhi_uniform(&pipeline, "u_wave_phase"), phases, 10);
            rhi_set_f1(rhi_uniform(&pipeline, "u_wave_blend"), 0.f);
            rhi_set_f3(rhi_uniform(&pipeline, "u_campos"), 0, is_ground ? 4.f : 0.f, is_ground ? 0.f : 4.f);
            rhi_set_f3(rhi_uniform(&pipeline, "u_campos_v"), 0, is_ground ? 4.f : 0.f, is_ground ? 0.f : 4.f);
            rhi_set_f2(rhi_uniform(&pipeline, "u_nearfade"), 0, 0);
            rhi_set_f4(rhi_uniform(&pipeline, "u_cutp"), 0, 0, 0, 0);
            rhi_set_f3(rhi_uniform(&pipeline, "u_sky"), 0, 0, 0);
            rhi_set_f1(rhi_uniform(&pipeline, "u_mapness"), 1);
            rhi_set_f3(rhi_uniform(&pipeline, "u_sun"), 0, is_ground ? 1.f : 0.f, is_ground ? 0.f : 1.f);
            rhi_set_f3(rhi_uniform(&pipeline, "u_suncol"), 0.8f, 0.8f, 0.8f);
            rhi_set_f3(rhi_uniform(&pipeline, "u_ambsky"), 0.4f, 0.4f, 0.4f);
            rhi_set_f3(rhi_uniform(&pipeline, "u_ambgnd"), 0.2f, 0.2f, 0.2f);
            rhi_set_f4(rhi_uniform(&pipeline, "u_cloud"), 0, 0, 0, 0);
            rhi_set_f2(rhi_uniform(&pipeline, "u_fog"), 0, 0);
            rhi_set_f1(rhi_uniform(&pipeline, "u_has_holes"), mode == cutouts_cpu || mode == cutouts_target ? 1.f : 0.f);
            rhi_set_f1(rhi_uniform(&pipeline, "u_has_hulltex"), mode > base && mode <= finish ? 1.f : 0.f);
            rhi_set_f1(rhi_uniform(&pipeline, "u_has_surface"), mode > base && mode <= finish ? 1.f : 0.f);
            rhi_set_f1(rhi_uniform(&pipeline, "u_depth_scale"), 0.1f);
            rhi_set_f1(rhi_uniform(&pipeline, "u_has_sail"), is_sail && mode != sail_untextured ? 1.f : 0.f);
            rhi_set_f1(rhi_uniform(&pipeline, "u_has_rip"), 0.f);
            rhi_set_f1(rhi_uniform(&pipeline, "u_ground"), is_ground && mode != ground_untextured ? 1.f : 0.f);
            rhi_set_f4(rhi_uniform(&pipeline, "u_grect"), -1, -1, 0.5f, 0.5f);
            rhi_set_f4(rhi_uniform(&pipeline, "u_gclim"), mode == ground_dry ? 0.9f : 0.1f, 100, 0, 0);
            rhi_set_mat4(rhi_uniform(&pipeline, "u_shadowvp0"), identity);
            rhi_set_mat4(rhi_uniform(&pipeline, "u_shadowvp1"), identity);
            rhi_set_mat4(rhi_uniform(&pipeline, "u_shadowvp2"), identity);
            rhi_set_f3(rhi_uniform(&pipeline, "u_shadowsplit"), 10, 20, 0);
            rhi_set_f4(rhi_uniform(&pipeline, "u_shadow_viewdepth"), 0, 0, 0, 0);
            rhi_set_f1(rhi_uniform(&pipeline, "u_shadow_on"), mode == shadowed ? 1.f : 0.f);
            rhi_set_f2(rhi_uniform(&pipeline, "u_shadow_texel"), 1.f / (3 * width), 1.f / height);
            rhi_set_f3(rhi_uniform(&pipeline, "u_shadow_wtexel"), 0, 0, 0);
            rhi_set_f1(rhi_uniform(&pipeline, "u_shadow_debug"), 0);
            const rhi_texture_t *bound[sizeof samplers / sizeof samplers[0]];
            std::fill(std::begin(bound), std::end(bound), &fallback);
            bound[5] = &heightmap;
            bound[6] = mode == cutouts_target ? &table_target.color : &table;
            for (size_t i = 0; i < hull.size(); ++i)
                bound[7 + i] = mode == hull_target || mode == hull_reslot || (mode == hull_mixed && i == 1) ?
                    &hull_targets[i].color : &hull[i];
            if (is_sail) {
                bound[14] = &hull[mode == sail_new ? 2 : 0];
                bound[15] = mode == sail_target ? &hull_targets[0].color : &hull[0];
                bound[16] = &hull[1];
                bound[17] = mode == sail_target || mode == sail_mixed ? &hull_targets[1].color : &hull[1];
            }
            if (is_ground)
                for (size_t i = 0; i < ground_textures.size(); ++i)
                    bound[i] = mode == ground_target || mode == ground_reslot || (mode == ground_mixed && i % 2) ?
                        &ground_targets[i].color : &ground_textures[i];
            bound[18] = &shadow.depth;
            const int game_slots[] = {22, 24, 23, 25, 2, 4, 18, 20, 21, 19, 16, 17, 14, 15, 10, 12, 11, 13, 3};
            const bool reslot = mode == hull_reslot || mode == ground_reslot;
            for (size_t i = 0; i < sizeof samplers / sizeof samplers[0]; ++i) {
                if (!reslot && (i < 4 || (i >= 7 && i <= 9) || i == 18)) continue;
                const int slot = reslot ? (int)i + 10 : game_slots[i];
                rhi_set_i1(rhi_uniform(&pipeline, samplers[i]), slot);
                rhi_texture_bind(slot, bound[i]);
            }
            if (!reslot) {
                const bool hull_on = mode > base && mode <= finish;
                const bool ground_on = is_ground && mode != ground_untextured;
                bind_mesh_hull_samplers(&pipeline, hull_on ? bound[7] : nullptr,
                                        hull_on ? bound[8] : nullptr, &fallback);
                bind_mesh_surface_sampler(&pipeline, hull_on ? bound[9] : nullptr, 0.1f, &fallback);
                bind_mesh_ground_samplers(&pipeline, ground_on, bound[0], bound[2], bound[1], bound[3], &fallback);
                bind_optional_sampler(&pipeline, "u_shadowmap", 3, mode == shadowed,
                                      &shadow.depth, &inactive_shadow.depth);
            }
            rhi_draw(draw_geometry, 1);
        }
        if (std::strcmp(backend, "gl")) {
            rhi_pipeline_t &validation_pipeline = tessellated_ground ? ground_pipeline : pipeline;
            const rhi_texture_t invalid = {};
            bind_mesh_surface_sampler(&validation_pipeline, &invalid, 0.1f, &fallback);
            ok = check(rhi_check_errors("invalid active mesh texture") == 1,
                       "invalid active mesh texture was not reported") && ok;
            const int before = rhi_frame_stats().draws;
            rhi_draw(&ground_geometry, 1);
            ok = check(rhi_check_errors("invalid active mesh draw") == 1 &&
                       rhi_frame_stats().draws == before,
                       "draw reused a stale texture after an invalid active bind") && ok;
            bind_mesh_surface_sampler(&validation_pipeline, nullptr, 0.f, &fallback);
            rhi_draw(&ground_geometry, 1);
            ok = check(rhi_check_errors("mesh sampler recovery") == 0 &&
                       rhi_frame_stats().draws == before + 1,
                       "valid inactive sampler did not restore drawing") && ok;
        }
        rhi_target_free(&shadow);
        rhi_target_free(&inactive_shadow);
        rhi_target_free(&table_target);
        for (auto &target : hull_targets) rhi_target_free(&target);
        for (auto &texture : hull) rhi_texture_destroy(&texture);
        for (auto &target : ground_targets) rhi_target_free(&target);
        for (auto &texture : ground_textures) rhi_texture_destroy(&texture);
        rhi_texture_destroy(&table);
        rhi_texture_destroy(&heightmap);
        rhi_texture_destroy(&fallback);
        rhi_geometry_free(&geometry);
        rhi_geometry_free(&sail_front_geometry);
        rhi_geometry_free(&sail_back_geometry);
        rhi_geometry_free(&ground_geometry);
        if (ground_pipeline.id) rhi_pipeline_destroy(&ground_pipeline);
        rhi_pipeline_destroy(&pipeline);
        depth.free();
        rhi_backbuffer(window_w, window_h);
        ok = check(rhi_frame_end() == RHI_FRAME_READY, "mesh-surface frame did not present") && ok;
        for (size_t i = 0; i < outputs.size() && ok; ++i) {
            std::vector<unsigned char> pixels((size_t)width * height * 4);
            ok = read_target(backend, outputs[i], RHI_FMT_RGBA8, pixels) &&
                 save(prefix + "-mesh-surface-" + names[i] + ".rgba", pixels);
        }
        for (size_t i : {size_t(1), size_t(5), size_t(6), size_t(7)}) {
            std::vector<float> depth_values((size_t)width * height);
            std::vector<unsigned char> bytes(depth_values.size() * sizeof(float));
            rhi_read_depth(&outputs[i], depth_values.data());
            std::memcpy(bytes.data(), depth_values.data(), bytes.size());
            ok = save(prefix + "-mesh-surface-" + names[i] + ".f32", bytes) && ok;
        }
        if (tessellated_ground)
            for (size_t i = ground_cpu; i < outputs.size(); ++i) {
                std::vector<float> depth_values((size_t)width * height);
                std::vector<unsigned char> bytes(depth_values.size() * sizeof(float));
                rhi_read_depth(&outputs[i], depth_values.data());
                std::memcpy(bytes.data(), depth_values.data(), bytes.size());
                ok = save(prefix + "-mesh-surface-" + names[i] + ".f32", bytes) && ok;
            }
    }
    if (shadow.fbo) rhi_target_free(&shadow);
    if (inactive_shadow.fbo) rhi_target_free(&inactive_shadow);
    if (table_target.fbo) rhi_target_free(&table_target);
    for (auto &target : hull_targets) if (target.fbo) rhi_target_free(&target);
    for (auto &texture : hull) if (texture.id) rhi_texture_destroy(&texture);
    for (auto &target : ground_targets) if (target.fbo) rhi_target_free(&target);
    for (auto &texture : ground_textures) if (texture.id) rhi_texture_destroy(&texture);
    if (table.id) rhi_texture_destroy(&table);
    if (heightmap.id) rhi_texture_destroy(&heightmap);
    if (fallback.id) rhi_texture_destroy(&fallback);
    if (geometry.vao) rhi_geometry_free(&geometry);
    if (sail_front_geometry.vao) rhi_geometry_free(&sail_front_geometry);
    if (sail_back_geometry.vao) rhi_geometry_free(&sail_back_geometry);
    if (ground_geometry.vao) rhi_geometry_free(&ground_geometry);
    if (ground_pipeline.id) rhi_pipeline_destroy(&ground_pipeline);
    if (pipeline.id) rhi_pipeline_destroy(&pipeline);
    depth.free();
    for (auto &target : outputs) if (target.fbo) rhi_target_free(&target);
    return check(rhi_check_errors("experimental mesh surface") == 0, "mesh-surface draw reported RHI errors") && ok;
}

bool render_shadow_caster(const char *backend, const std::string &prefix, int window_w, int window_h) {
    constexpr int width = 128, height = 128, table_width = 420, table_height = 2;
    const char *uniforms[] = {
        "u_vp", "u_time", "u_wave_amp", "u_wave_scale", "u_local_depth", "u_hm", "u_geo", "u_wk",
        "u_grain", "u_holetab", "u_has_holes", "u_wave", "u_wave_phase", "u_wave_blend", nullptr,
    };
    rhi_pipeline_desc_t desc = {};
    desc.vs = shader_source("meshes/depth.vert");
    desc.fs = shader_source("meshes/depth.frag");
    desc.layout = &game_mesh_layout; desc.uniforms = uniforms;
    desc.depth_test = 1; desc.depth_write = 1;
    rhi_pipeline_t pipeline = rhi_pipeline_make(&desc);
    float vertices[6][12] = {};
    const float corners[6][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, -1}, {1, 1}, {-1, 1}};
    for (size_t i = 0; i < 6; ++i) {
        vertices[i][0] = corners[i][0];
        vertices[i][1] = corners[i][1];
    }
    rhi_geometry_t geometry = rhi_geometry_make(&game_mesh_layout, vertices, 6, nullptr, 0);
    std::array<rhi_target_t, 12> outputs = {};
    for (auto &target : outputs) target = rhi_target_depth_make(width, height);
    std::vector<float> hole_table((size_t)table_width * table_height, 0.f);
    hole_table[96] = -0.65f; hole_table[97] = -0.35f;
    hole_table[98] = 0.5f; hole_table[99] = -1.f;
    hole_table[100] = 0.35f; hole_table[101] = 0.1f; hole_table[102] = 0.f;
    hole_table[103] = 0.15f; hole_table[104] = 0.2f;
    rhi_texture_t table = rhi_texture_make(table_width, table_height, RHI_FMT_R32F, RHI_FILTER_NEAREST,
                                           RHI_WRAP_CLAMP, hole_table.data());
    rhi_target_t table_target = rhi_target_make(table_width, table_height, RHI_FMT_R32F, 0);
    if (table_target.fbo) rhi_texture_update(&table_target.color, hole_table.data());
    const float shallow = -0.02f, deep = -2.f;
    rhi_texture_t shallow_map = rhi_texture_make(1, 1, RHI_FMT_R32F, RHI_FILTER_NEAREST, RHI_WRAP_CLAMP, &shallow);
    rhi_texture_t deep_map = rhi_texture_make(1, 1, RHI_FMT_R32F, RHI_FILTER_NEAREST, RHI_WRAP_CLAMP, &deep);
    const float layered_depth[] = {shallow, shallow, deep, deep};
    rhi_texture_t layered_map = rhi_texture_make(2, 2, RHI_FMT_R32F, RHI_FILTER_NEAREST, RHI_WRAP_CLAMP,
                                                 layered_depth);
    rhi_target_t layered_target = rhi_target_make(2, 2, RHI_FMT_R32F, 0);
    if (layered_target.fbo) rhi_texture_update(&layered_target.color, layered_depth);
    const unsigned char white[] = {255, 255, 255, 255};
    rhi_texture_t grain = rhi_texture_make(1, 1, RHI_FMT_RGBA8, RHI_FILTER_NEAREST, RHI_WRAP_CLAMP, white);
    bool ok = check(pipeline.id && geometry.vao && table.id && table_target.fbo && shallow_map.id && deep_map.id &&
                    layered_map.id && layered_target.fbo && grain.id &&
                    std::all_of(outputs.begin(), outputs.end(), [](const rhi_target_t &t) { return t.fbo != 0; }),
                    "shadow-caster resources were not created");
    if (ok) ok = check(rhi_frame_begin(window_w, window_h, 0, 0, 0) == RHI_FRAME_READY,
                       "shadow-caster frame did not begin");
    if (ok) {
        const float identity[] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        float waves[40] = {}, phases[10] = {};
        waves[0] = 1.f; waves[2] = 8.f; waves[3] = 1.f;
        phases[0] = -1.5707963f;
        const char *names[] = {"solid", "hatch-cpu", "hatch-target", "row-two",
                               "dither-positive", "dither-negative", "wave-shallow", "wave-deep",
                               "wave-row-shallow-cpu", "wave-row-shallow-target",
                               "wave-row-deep-cpu", "wave-row-deep-target"};
        for (size_t mode = 0; mode < outputs.size(); ++mode) {
            float instance[28] = {};
            instance[4] = 1.f;
            instance[10] = mode >= 6 ? 1.f : 0.f;
            instance[12] = mode == 4 ? 0.5f : mode == 5 ? -0.5f : 0.f;
            instance[17] = mode >= 8 ? (mode < 10 ? -0.6f : 0.6f) : 0.f;
            instance[20] = mode == 3 ? 2.f : 1.f;
            rhi_geometry_instances(&geometry, instance, 1);
            rhi_target_clear_depth(&outputs[mode]);
            rhi_pipeline_bind(&pipeline);
            rhi_set_mat4(rhi_uniform(&pipeline, "u_vp"), identity);
            rhi_set_f1(rhi_uniform(&pipeline, "u_time"), 0.f);
            rhi_set_f1(rhi_uniform(&pipeline, "u_wave_amp"), mode >= 6 ? 1.f : 0.f);
            rhi_set_f1(rhi_uniform(&pipeline, "u_wave_scale"), 1.f);
            rhi_set_f1(rhi_uniform(&pipeline, "u_local_depth"), 0.f);
            rhi_set_f4(rhi_uniform(&pipeline, "u_geo"), -1, 1, -1, 1);
            rhi_set_f1(rhi_uniform(&pipeline, "u_wk"), 1.f);
            rhi_set_f4v(rhi_uniform(&pipeline, "u_wave"), waves, 10);
            rhi_set_f1v(rhi_uniform(&pipeline, "u_wave_phase"), phases, 10);
            rhi_set_f1(rhi_uniform(&pipeline, "u_wave_blend"), 0.f);
            rhi_set_f1(rhi_uniform(&pipeline, "u_has_holes"), mode >= 1 && mode <= 3 ? 1.f : 0.f);
            rhi_set_i1(rhi_uniform(&pipeline, "u_grain"), 2);
            rhi_set_i1(rhi_uniform(&pipeline, "u_hm"), 4);
            rhi_set_i1(rhi_uniform(&pipeline, "u_holetab"), 18);
            rhi_texture_bind(2, &grain);
            rhi_texture_bind(4, mode >= 8 ? (mode % 2 ? &layered_target.color : &layered_map) :
                               mode == 7 ? &deep_map : &shallow_map);
            rhi_texture_bind(18, mode == 2 ? &table_target.color : &table);
            rhi_draw(&geometry, 1);
        }
        rhi_target_free(&table_target);
        rhi_target_free(&layered_target);
        rhi_texture_destroy(&table);
        rhi_texture_destroy(&shallow_map);
        rhi_texture_destroy(&deep_map);
        rhi_texture_destroy(&layered_map);
        rhi_texture_destroy(&grain);
        rhi_geometry_free(&geometry);
        rhi_pipeline_destroy(&pipeline);
        rhi_backbuffer(window_w, window_h);
        ok = check(rhi_frame_end() == RHI_FRAME_READY, "shadow-caster frame did not present") && ok;
        for (size_t i = 0; i < outputs.size() && ok; ++i) {
            std::vector<float> depth((size_t)width * height);
            std::vector<unsigned char> bytes(depth.size() * sizeof(float));
            rhi_read_depth(&outputs[i], depth.data());
            std::memcpy(bytes.data(), depth.data(), bytes.size());
            ok = save(prefix + "-caster-" + names[i] + ".f32", bytes);
        }
    }
    if (table_target.fbo) rhi_target_free(&table_target);
    if (layered_target.fbo) rhi_target_free(&layered_target);
    if (table.id) rhi_texture_destroy(&table);
    if (shallow_map.id) rhi_texture_destroy(&shallow_map);
    if (deep_map.id) rhi_texture_destroy(&deep_map);
    if (layered_map.id) rhi_texture_destroy(&layered_map);
    if (grain.id) rhi_texture_destroy(&grain);
    if (geometry.vao) rhi_geometry_free(&geometry);
    if (pipeline.id) rhi_pipeline_destroy(&pipeline);
    for (auto &target : outputs) if (target.fbo) rhi_target_free(&target);
    return check(rhi_check_errors("experimental shadow caster") == 0,
                 "shadow-caster draw reported RHI errors") && ok;
}

bool render_sea_detail(const char *backend, const std::string &prefix, rhi_pipeline_t &copy,
                       rhi_geometry_t &triangle, int window_w, int window_h, bool tessellated = false) {
    using namespace mare::engine::render;
    constexpr int width = 128, height = 128, grid = 32, wake_size = 16;
    enum Mode : size_t {
        no_wake, wake_cpu, wake_target, wake_reslot, wake_reversed,
        surface_plain, surface_wake_cpu, surface_wake_target,
        refract_cpu, refract_target, refract_color_target, refract_depth_target,
        world_cpu, world_target, displacement_off, displacement_on, displacement_missing, displacement_target,
        map_normal, map_normal_fast, map_depth, map_depth_fast, map_thematic, map_thematic_fast,
        map_debug, map_debug_fast
    };
    const char *names[] = {"no-wake", "wake-cpu", "wake-target", "wake-reslot", "wake-reversed",
                           "surface-plain", "surface-wake-cpu", "surface-wake-target", "refract-cpu", "refract-target",
                           "refract-color-target", "refract-depth-target", "world-cpu", "world-target",
                           "displacement-off", "displacement-on", "displacement-missing", "displacement-target",
                           "map-normal", "map-normal-fast", "map-depth", "map-depth-fast",
                           "map-thematic", "map-thematic-fast", "map-debug", "map-debug-fast"};
    const rhi_attr_t attrs[] = {{"a_pos", 0, 2, 0, 0}};
    const rhi_layout_t layout = {attrs, 1, {2 * (int)sizeof(float), 0}};
    const char *uniforms[] = {"u_vp", "u_center", "u_detail", "u_wake", "u_wake_rect",
                              "u_has_wake", "u_scene", "u_scene_depth", "u_refract", nullptr};
    rhi_pipeline_desc_t desc = {};
    desc.vs = shader_source(tessellated ? "sea/sea_tess.vert" : "sea/sea_detail.vert");
    desc.fs = shader_source("sea/sea.frag");
    if (tessellated) {
        desc.tcs = shader_source("sea/sea.tesc");
        desc.tes = shader_source("sea/sea.tese");
        desc.patch_verts = 4;
    }
    desc.layout = &layout; desc.uniforms = uniforms; desc.depth_test = 1; desc.depth_write = 1;
    desc.blend = RHI_BLEND_ALPHA;
    rhi_pipeline_t detail_pipeline = rhi_pipeline_make(&desc);
    desc.vs = shader_source("sea/sea.vert");
    desc.tcs = nullptr; desc.tes = nullptr; desc.patch_verts = 0;
    rhi_pipeline_t world_pipeline = rhi_pipeline_make(&desc);
    std::vector<float> vertices;
    std::vector<unsigned> indices;
    for (int y = 0; y <= grid; ++y)
        for (int x = 0; x <= grid; ++x) {
            vertices.push_back(-1.f + 2.f * x / grid);
            vertices.push_back(-1.f + 2.f * y / grid);
        }
    for (int y = 0; y < grid; ++y)
        for (int x = 0; x < grid; ++x) {
            const unsigned a = (unsigned)(y * (grid + 1) + x), b = a + 1;
            const unsigned c = a + grid + 1, d = c + 1;
            indices.insert(indices.end(), {a, c, b, b, c, d});
        }
    rhi_geometry_t geometry = rhi_geometry_make(&layout, vertices.data(), (int)vertices.size() / 2,
                                                 indices.data(), (int)indices.size());
    rhi_geometry_t patches = {};
    if (tessellated) {
        indices.clear();
        for (int y = 0; y < grid; ++y)
            for (int x = 0; x < grid; ++x) {
                const unsigned a = (unsigned)(y * (grid + 1) + x), b = a + 1;
                const unsigned c = a + grid + 1, d = c + 1;
                indices.insert(indices.end(), {a, b, d, c});
            }
        patches = rhi_geometry_make(&layout, vertices.data(), (int)vertices.size() / 2,
                                    indices.data(), (int)indices.size());
    }
    std::vector<unsigned char> wake_data((size_t)wake_size * wake_size * 4);
    std::vector<unsigned char> reversed_data(wake_data.size());
    for (int y = 0; y < wake_size; ++y)
        for (int x = 0; x < wake_size; ++x) {
            const size_t p = ((size_t)y * wake_size + x) * 4;
            wake_data[p] = wake_data[p + 1] = (unsigned char)(y < wake_size / 2 ? 20 : 200);
            reversed_data[p] = reversed_data[p + 1] = (unsigned char)(y < wake_size / 2 ? 200 : 20);
            wake_data[p + 2] = (unsigned char)(y < wake_size / 2 ? 20 : 235);
            reversed_data[p + 2] = (unsigned char)(y < wake_size / 2 ? 235 : 20);
            wake_data[p + 3] = reversed_data[p + 3] = 255;
        }
    rhi_texture_t wake = rhi_texture_make(wake_size, wake_size, RHI_FMT_RGBA8, RHI_FILTER_LINEAR,
                                          RHI_WRAP_CLAMP, wake_data.data());
    rhi_texture_t reversed = rhi_texture_make(wake_size, wake_size, RHI_FMT_RGBA8, RHI_FILTER_LINEAR,
                                              RHI_WRAP_CLAMP, reversed_data.data());
    rhi_target_t wake_map = rhi_target_make(wake_size, wake_size, RHI_FMT_RGBA8, 0);
    std::vector<unsigned char> scene_data((size_t)width * height * 4);
    std::vector<float> scene_depth_data((size_t)width * height);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            const size_t p = ((size_t)y * width + x) * 4;
            scene_data[p] = (unsigned char)(y < height / 2 ? 180 : 30);
            scene_data[p + 1] = (unsigned char)(30 + x);
            scene_data[p + 2] = (unsigned char)(y < height / 2 ? 40 : 200);
            scene_data[p + 3] = 255;
            scene_depth_data[(size_t)y * width + x] = y < height / 2 ? 0.8f : 1.f;
        }
    rhi_texture_t scene = rhi_texture_make(width, height, RHI_FMT_RGBA8, RHI_FILTER_LINEAR,
                                           RHI_WRAP_CLAMP, scene_data.data());
    rhi_texture_t scene_depth = rhi_texture_make(width, height, RHI_FMT_R32F, RHI_FILTER_LINEAR,
                                                 RHI_WRAP_CLAMP, scene_depth_data.data());
    rhi_target_t scene_map = rhi_target_make(width, height, RHI_FMT_RGBA8, 0);
    rhi_target_t depth_map = rhi_target_make(width, height, RHI_FMT_R32F, 0);
    const float deep = -2.f;
    rhi_texture_t heightmap = rhi_texture_make(1, 1, RHI_FMT_R32F, RHI_FILTER_NEAREST, RHI_WRAP_CLAMP, &deep);
    std::vector<float> height_data((size_t)wake_size * wake_size);
    for (int y = 0; y < wake_size; ++y)
        std::fill(height_data.begin() + (size_t)y * wake_size, height_data.begin() + (size_t)(y + 1) * wake_size,
                  y < wake_size / 2 ? -0.5f : -1.5f);
    rhi_texture_t world_height = rhi_texture_make(wake_size, wake_size, RHI_FMT_R32F, RHI_FILTER_LINEAR,
                                                  RHI_WRAP_CLAMP, height_data.data());
    std::vector<float> map_height_data = height_data;
    for (int y = 3 * wake_size / 4; y < wake_size; ++y)
        std::fill(map_height_data.begin() + (size_t)y * wake_size,
                  map_height_data.begin() + (size_t)(y + 1) * wake_size, 0.8f);
    rhi_texture_t map_height = rhi_texture_make(wake_size, wake_size, RHI_FMT_R32F, RHI_FILTER_LINEAR,
                                                RHI_WRAP_CLAMP, map_height_data.data());
    rhi_target_t world_height_map = rhi_target_make(wake_size, wake_size, RHI_FMT_R32F, 0);
    const unsigned char normal_pixel[] = {128, 128, 255, 255};
    rhi_texture_t fallback = rhi_texture_make(1, 1, RHI_FMT_RGBA8, RHI_FILTER_LINEAR,
                                              RHI_WRAP_CLAMP, normal_pixel);
    rhi_target_t shadow = rhi_target_depth_make(1, 1);
    const uint32_t far_depth = UINT32_MAX;
    if (shadow.fbo) rhi_texture_update(&shadow.depth, &far_depth);
    std::array<rhi_target_t, sizeof names / sizeof names[0]> outputs = {};
    for (auto &target : outputs) target = rhi_target_make(width, height, RHI_FMT_RGBA8, 1);
    rhi_target_t scratch = rhi_target_make(width, height, RHI_FMT_RGBA8, 1);
    bool ok = check(detail_pipeline.id && world_pipeline.id && geometry.vao && (!tessellated || patches.vao) &&
                    wake.id && reversed.id && wake_map.fbo &&
                    scene.id && scene_depth.id && scene_map.fbo && depth_map.fbo && heightmap.id &&
                    world_height.id && map_height.id && world_height_map.fbo && fallback.id && shadow.fbo && scratch.fbo &&
                    std::all_of(outputs.begin(), outputs.end(), [](const rhi_target_t &t) { return t.fbo != 0; }),
                    "sea-detail resources were not created");
    if (ok) ok = check(rhi_frame_begin(window_w, window_h, 0, 0, 0) == RHI_FRAME_READY,
                       "sea-detail frame did not begin");
    if (ok) {
        copy_wake_identity(wake_map, wake, copy, triangle);
        copy_wake_identity(scene_map, scene, copy, triangle);
        copy_wake_identity(depth_map, scene_depth, copy, triangle);
        copy_wake_identity(world_height_map, world_height, copy, triangle);
        const float projection[] = {1, 0, 0, 0, 0, 0, 1, 0, 0, 1, 0, 0, 0, 0, 0, 1};
        const float ship[] = {0, 0, 0, 0};
        const float ship_length[] = {1.3f}, ship_beam[] = {0.8f};
        for (size_t mode = 0; mode < outputs.size(); ++mode) {
            const bool map = mode >= map_normal;
            const bool world = mode == world_cpu || mode == world_target || map;
            const bool displacement = mode >= displacement_off && mode <= displacement_target;
            rhi_pipeline_t &pipeline = world ? world_pipeline : detail_pipeline;
            const bool has_wake = (mode >= wake_cpu && mode <= wake_reversed) ||
                                  mode == surface_wake_cpu || mode == surface_wake_target;
            const bool refract = mode >= refract_cpu && mode <= refract_depth_target;
            rhi_target_begin(&outputs[mode], 0.07f, 0.10f, 0.15f);
            rhi_pipeline_bind(&pipeline);
            if (tessellated && !world) {
                rhi_set_f3(rhi_uniform(&pipeline, "u_origin"), 0, 0, 1);
                rhi_set_f1(rhi_uniform(&pipeline, "u_patch"), 2.f / grid);
                rhi_set_f2(rhi_uniform(&pipeline, "u_tess"), 512, 7);
            }
            rhi_set_mat4(rhi_uniform(&pipeline, "u_vp"), projection);
            rhi_set_f3(rhi_uniform(&pipeline, "u_center"), 0, 0, 0);
            rhi_set_f3(rhi_uniform(&pipeline, "u_detail"), 1, 1, 2.f / grid);
            rhi_set_f1(rhi_uniform(&pipeline, "u_wave_amp"), displacement ? 1.f : 0.f);
            rhi_set_f1(rhi_uniform(&pipeline, "u_wave_scale"), 1);
            rhi_set_f1(rhi_uniform(&pipeline, "u_fallback_disp"), mode == displacement_off ? 0.f : 1.f);
            rhi_set_f1(rhi_uniform(&pipeline, "u_has_disp"),
                       displacement && mode != displacement_missing &&
                       (!tessellated || mode != displacement_off) ? 1.f : 0.f);
            rhi_set_f2(rhi_uniform(&pipeline, "u_drift1"), 0.1f, 0.2f);
            rhi_set_f2(rhi_uniform(&pipeline, "u_drift2"), 0.3f, 0.4f);
            rhi_set_f1(rhi_uniform(&pipeline, "u_local_depth"), world ? 0.f : mode >= surface_plain ? 0.4f : 2.f);
            rhi_set_f1(rhi_uniform(&pipeline, "u_shallow"), 1);
            rhi_set_f1(rhi_uniform(&pipeline, "u_time"), 1);
            rhi_set_f4(rhi_uniform(&pipeline, "u_geo"), -1, 1, -1, 1);
            rhi_set_f1(rhi_uniform(&pipeline, "u_k"), 1);
            rhi_set_f1(rhi_uniform(&pipeline, "u_shipwave"), has_wake ? 1.f : 0.f);
            rhi_set_i1(rhi_uniform(&pipeline, "u_nships"), refract ? 1 : 0);
            rhi_set_f1(rhi_uniform(&pipeline, "u_shipmask"), refract ? 1.f : 0.f);
            rhi_set_f4v(rhi_uniform(&pipeline, "u_ships"), ship, 1);
            rhi_set_f1v(rhi_uniform(&pipeline, "u_shiplen"), ship_length, 1);
            rhi_set_f1v(rhi_uniform(&pipeline, "u_shipbeam"), ship_beam, 1);
            rhi_set_i1(rhi_uniform(&pipeline, "u_nblast"), 0);
            rhi_set_f1(rhi_uniform(&pipeline, "u_has_wake"), has_wake ? 1.f : 0.f);
            rhi_set_f4(rhi_uniform(&pipeline, "u_wake_rect"), -1.2f, -1.2f, 1.f / 2.4f, 1.f / 2.4f);
            rhi_set_f3(rhi_uniform(&pipeline, "u_campos"), 0, 3, -2);
            rhi_set_f3(rhi_uniform(&pipeline, "u_cam_right"), 1, 0, 0);
            rhi_set_f3(rhi_uniform(&pipeline, "u_cam_up"), 0, 0, 1);
            rhi_set_f3(rhi_uniform(&pipeline, "u_sky"), 0.6f, 0.7f, 0.8f);
            rhi_set_f1(rhi_uniform(&pipeline, "u_mapness"), world ? 1.f : 0.f);
            rhi_set_f1(rhi_uniform(&pipeline, "u_map_fast"), map && (mode - map_normal) % 2 ? 1.f : 0.f);
            rhi_set_i1(rhi_uniform(&pipeline, "u_mapmode"), map && mode >= map_depth && mode < map_debug
                       ? (mode >= map_thematic ? 2 : 1) : 0);
            rhi_set_f4(rhi_uniform(&pipeline, "u_hole"), 0, 0, 0.3f, world && !map ? 1.f : 0.f);
            rhi_set_f3(rhi_uniform(&pipeline, "u_sun"), 0.3f, 0.85f, 0.4f);
            rhi_set_f3(rhi_uniform(&pipeline, "u_suncol"), 0.8f, 0.8f, 0.8f);
            rhi_set_f3(rhi_uniform(&pipeline, "u_ambsky"), 0.4f, 0.45f, 0.5f);
            rhi_set_f3(rhi_uniform(&pipeline, "u_ambgnd"), 0.2f, 0.2f, 0.2f);
            rhi_set_f1(rhi_uniform(&pipeline, "u_daylight"), 1);
            rhi_set_f1(rhi_uniform(&pipeline, "u_detail_far"), 400);
            rhi_set_f1(rhi_uniform(&pipeline, "u_shorescale"), 1);
            rhi_set_f1(rhi_uniform(&pipeline, "u_foam"), mode >= surface_plain ? 1.f : 0.f);
            rhi_set_f2(rhi_uniform(&pipeline, "u_zrange"), 0.1f, 100);
            rhi_set_f2(rhi_uniform(&pipeline, "u_scene_size"), width, height);
            rhi_set_f1(rhi_uniform(&pipeline, "u_sea_debug"),
                       map ? (mode >= map_debug ? 1.f : 0.f) :
                       (mode < surface_plain || world || displacement ? 1.f : 0.f));
            rhi_set_i1(rhi_uniform(&pipeline, "u_hm"), 0);
            rhi_texture_bind(0, map ? &map_height : mode == world_target ? &world_height_map.color :
                                world ? &world_height : &heightmap);
            rhi_set_i1(rhi_uniform(&pipeline, "u_waves"), 1); rhi_texture_bind(1, &fallback);
            rhi_set_i1(rhi_uniform(&pipeline, "u_albedo"), 2); rhi_texture_bind(2, &fallback);
            rhi_set_i1(rhi_uniform(&pipeline, "u_disp"), 5);
            rhi_texture_bind(5, mode == displacement_target ? &wake_map.color : displacement ? &wake : &fallback);
            bind_optional_sampler(&pipeline, "u_shadowmap", 3, false, nullptr, &shadow.depth);
            bind_sea_refraction_samplers(&pipeline, refract,
                mode == refract_target || mode == refract_color_target ? &scene_map.color : &scene,
                mode == refract_target || mode == refract_depth_target ? &depth_map.color : &scene_depth,
                &fallback);
            for (const auto &entry : std::array<std::pair<const char *, int>, 10>{{
                     {"u_det", 8}, {"u_det_far", 9}, {"u_shore", 10}, {"u_shore_far", 11},
                     {"u_reginfo", 16}, {"u_terr", 17}, {"u_river", 21}, {"u_river_far", 22},
                     {"u_landuse", 24}, {"u_landuse_far", 25}}})
                bind_optional_sampler(&pipeline, entry.first, entry.second, false, nullptr, &fallback);
            rhi_set_i1(rhi_uniform(&pipeline, "u_city_far_hm"), 23); rhi_texture_bind(23, &heightmap);
            rhi_set_i1(rhi_uniform(&pipeline, "u_foamw"), 19); rhi_texture_bind(19, &fallback);
            rhi_set_i1(rhi_uniform(&pipeline, "u_foamc"), 20); rhi_texture_bind(20, &fallback);
            const int wake_slot = mode == wake_reslot ? 14 : 18;
            rhi_set_i1(rhi_uniform(&pipeline, "u_wake"), wake_slot);
            rhi_texture_bind(wake_slot, mode == wake_target || mode == surface_wake_target ? &wake_map.color :
                                       mode == wake_reversed ? &reversed : &wake);
            rhi_draw(tessellated && !world ? &patches : &geometry, 0);
        }
        if (std::strcmp(backend, "gl")) {
            const rhi_texture_t invalid = {};
            rhi_target_begin(&scratch, 0, 0, 0);
            rhi_pipeline_bind(&detail_pipeline);
            bind_sea_refraction_samplers(&detail_pipeline, true, &scene, &invalid, &fallback);
            ok = check(rhi_check_errors("invalid active sea depth") == 1,
                       "invalid active sea depth was not reported") && ok;
            const int before = rhi_frame_stats().draws;
            rhi_draw(tessellated ? &patches : &geometry, 0);
            ok = check(rhi_check_errors("invalid active sea draw") == 1 &&
                       rhi_frame_stats().draws == before,
                       "sea draw reused stale depth after an invalid bind") && ok;
            bind_sea_refraction_samplers(&detail_pipeline, false, &scene, &scene_depth, &fallback);
            rhi_draw(tessellated ? &patches : &geometry, 0);
            ok = check(rhi_check_errors("sea sampler recovery") == 0 &&
                       rhi_frame_stats().draws == before + 1,
                       "valid inactive sea samplers did not restore drawing") && ok;
        }
        rhi_backbuffer(window_w, window_h);
        ok = check(rhi_frame_end() == RHI_FRAME_READY, "sea-detail frame did not present") && ok;
        for (size_t i = 0; i < outputs.size() && ok; ++i) {
            std::vector<unsigned char> pixels((size_t)width * height * 4);
            std::vector<float> depth((size_t)width * height);
            std::vector<unsigned char> depth_bytes(depth.size() * sizeof(float));
            ok = read_target(backend, outputs[i], RHI_FMT_RGBA8, pixels) &&
                 save(prefix + "-sea-" + names[i] + ".rgba", pixels);
            rhi_read_depth(&outputs[i], depth.data());
            std::memcpy(depth_bytes.data(), depth.data(), depth_bytes.size());
            if (ok) ok = save(prefix + "-sea-" + names[i] + ".f32", depth_bytes);
        }
    }
    for (auto &target : outputs) if (target.fbo) rhi_target_free(&target);
    if (scratch.fbo) rhi_target_free(&scratch);
    if (shadow.fbo) rhi_target_free(&shadow);
    if (fallback.id) rhi_texture_destroy(&fallback);
    if (world_height_map.fbo) rhi_target_free(&world_height_map);
    if (map_height.id) rhi_texture_destroy(&map_height);
    if (world_height.id) rhi_texture_destroy(&world_height);
    if (heightmap.id) rhi_texture_destroy(&heightmap);
    if (depth_map.fbo) rhi_target_free(&depth_map);
    if (scene_map.fbo) rhi_target_free(&scene_map);
    if (scene_depth.id) rhi_texture_destroy(&scene_depth);
    if (scene.id) rhi_texture_destroy(&scene);
    if (wake_map.fbo) rhi_target_free(&wake_map);
    if (reversed.id) rhi_texture_destroy(&reversed);
    if (wake.id) rhi_texture_destroy(&wake);
    if (patches.vao) rhi_geometry_free(&patches);
    if (geometry.vao) rhi_geometry_free(&geometry);
    if (world_pipeline.id) rhi_pipeline_destroy(&world_pipeline);
    if (detail_pipeline.id) rhi_pipeline_destroy(&detail_pipeline);
    return check(rhi_check_errors("experimental sea detail") == 0,
                 "sea-detail draw reported RHI errors") && ok;
}

bool render_terrain_grid(const char *backend, const std::string &prefix, rhi_pipeline_t &copy,
                         rhi_geometry_t &triangle, int window_w, int window_h, bool tessellated = false) {
    using namespace mare::engine::render;
    constexpr int width = 128, height = 128, grid = 32, map_size = 16;
    enum Mode : size_t {
        flat, height_cpu, height_target, height_reslot, detail_cpu, detail_target,
        atlas_cpu, atlas_target, ao_cpu, ao_target, river_cpu, river_target, landuse_cpu, landuse_target,
        chunk_cpu, chunk_target, chunk_snow_base, chunk_snow_cpu, chunk_snow_target,
        atlas_srgb_linear, atlas_srgb_mip, terrain_cloudy
    };
    const char *names[] = {"flat", "height-cpu", "height-target", "height-reslot", "detail-cpu",
                           "detail-target", "atlas-cpu", "atlas-target", "ao-cpu", "ao-target",
                           "river-cpu", "river-target", "landuse-cpu", "landuse-target",
                           "chunk-cpu", "chunk-target", "chunk-snow-base", "chunk-snow-cpu",
                           "chunk-snow-target", "atlas-srgb-linear", "atlas-srgb-mip", "cloudy"};
    const rhi_attr_t attrs[] = {{"a_pos", 0, 3, 0, 0}};
    const rhi_layout_t layout = {attrs, 1, {3 * (int)sizeof(float), 0}};
    const char *uniforms[] = {"u_vp", "u_origin", "u_size", "u_hm", "u_geo", "u_k",
                              "u_det", "u_det_on", "u_atlas", "u_has_atlas", "u_ao", "u_ao_on", nullptr};
    rhi_pipeline_desc_t desc = {};
    desc.vs = shader_source(tessellated ? "terrain/terrain_tess.vert" : "terrain/terrain.vert");
    desc.fs = shader_source("terrain/terrain.frag");
    if (tessellated) {
        desc.tcs = shader_source("terrain/terrain.tesc");
        desc.tes = shader_source("terrain/terrain.tese");
        desc.patch_verts = 4;
    }
    desc.layout = &layout; desc.uniforms = uniforms; desc.depth_test = 1; desc.depth_write = 1;
    rhi_pipeline_t pipeline = rhi_pipeline_make(&desc);
    const rhi_attr_t copy_attrs[] = {{"a_pos", 0, 2, 0, 0}};
    const rhi_layout_t copy_layout = {copy_attrs, 1, {2 * (int)sizeof(float), 0}};
    const char *copy_uniforms[] = {"u_src", nullptr};
    rhi_pipeline_desc_t copy_desc = {};
    copy_desc.vs = shader_source("common/fullscreen.vert");
    copy_desc.fs = shader_source("terrain/rgba_copy_probe.frag");
    copy_desc.layout = &copy_layout; copy_desc.uniforms = copy_uniforms;
    rhi_pipeline_t rgba_copy = rhi_pipeline_make(&copy_desc);
    std::vector<float> vertices;
    std::vector<unsigned> indices;
    for (int y = 0; y <= grid; ++y)
        for (int x = 0; x <= grid; ++x) {
            vertices.push_back((float)x / grid);
            vertices.push_back((float)y / grid);
            vertices.push_back(0);
        }
    for (int y = 0; y < grid; ++y)
        for (int x = 0; x < grid; ++x) {
            const unsigned a = (unsigned)(y * (grid + 1) + x), b = a + 1;
            const unsigned c = a + grid + 1, d = c + 1;
            if (tessellated) indices.insert(indices.end(), {a, b, d, c});
            else indices.insert(indices.end(), {a, c, b, b, c, d});
        }
    rhi_geometry_t geometry = rhi_geometry_make(&layout, vertices.data(), (int)vertices.size() / 3,
                                                 indices.data(), (int)indices.size());
    std::vector<float> height_data((size_t)map_size * map_size);
    std::vector<float> detail_data(height_data.size()), ao_data(height_data.size());
    std::vector<unsigned char> river_data(height_data.size() * 4), landuse_data(river_data.size());
    std::vector<unsigned char> class_data(river_data.size()), splat_data(river_data.size()), normal_data(river_data.size());
    std::vector<unsigned char> snow_data(river_data.size()), snow_base_data(river_data.size());
    for (int y = 0; y < map_size; ++y)
        for (int x = 0; x < map_size; ++x) {
            const size_t p = (size_t)y * map_size + x;
            height_data[p] = y < map_size / 2 ? 0.2f : 0.7f;
            detail_data[p] = y < map_size / 2 ? 0.04f : 0.31f;
            ao_data[p] = y < map_size / 2 ? 0.16f : 0.94f;
            const size_t rgba = p * 4;
            const bool upper = y < map_size / 2;
            river_data[rgba] = upper ? 220 : 0;
            river_data[rgba + 1] = 180; river_data[rgba + 2] = 100;
            landuse_data[rgba] = upper ? 220 : 0; landuse_data[rgba + 1] = upper ? 100 : 0;
            class_data[rgba] = upper ? 70 : 10; class_data[rgba + 1] = 255;
            splat_data[rgba] = upper ? 0 : 255; splat_data[rgba + 1] = upper ? 255 : 0;
            snow_data[rgba] = upper ? 0 : 255; snow_data[rgba + 3] = upper ? 255 : 0;
            snow_base_data[rgba] = 255;
            normal_data[rgba] = 128; normal_data[rgba + 1] = 255;
            normal_data[rgba + 2] = upper ? 50 : 205; normal_data[rgba + 3] = 255;
        }
    constexpr int atlas_w = 48, atlas_h = 24;
    std::vector<unsigned char> atlas_data((size_t)atlas_w * atlas_h * 4);
    for (int y = 0; y < atlas_h; ++y)
        for (int x = 0; x < atlas_w; ++x) {
            const size_t p = ((size_t)y * atlas_w + x) * 4;
            atlas_data[p] = (unsigned char)(60 + (x / 8) * 25);
            atlas_data[p + 1] = (unsigned char)(80 + (y / 8) * 60);
            atlas_data[p + 2] = (unsigned char)(180 - (x / 8) * 20);
            atlas_data[p + 3] = 255;
        }
    constexpr int srgb_w = 768, srgb_h = 384;
    std::vector<unsigned char> srgb_data((size_t)srgb_w * srgb_h * 3);
    for (int y = 0; y < srgb_h; ++y)
        for (int x = 0; x < srgb_w; ++x) {
            const size_t p = ((size_t)y * srgb_w + x) * 3;
            const bool bright = ((x / 2 + y / 2) & 1) != 0;
            srgb_data[p] = (unsigned char)((bright ? 210 : 20) + (x / 128) * 5);
            srgb_data[p + 1] = (unsigned char)((bright ? 175 : 35) + (y / 128) * 5);
            srgb_data[p + 2] = bright ? 105 : 205;
        }
    const float flat_pixel[] = {0.4f};
    const unsigned char zero_pixel[] = {0, 0, 0, 0};
    const unsigned char normal_pixel[] = {128, 128, 255, 255};
    const unsigned char slot_pixel[] = {1, 0, 0, 255};
    const unsigned char snow_class_pixel[] = {10, 255, 0, 255};
    rhi_texture_t flat_map = rhi_texture_make(1, 1, RHI_FMT_R32F, RHI_FILTER_LINEAR, RHI_WRAP_CLAMP, flat_pixel);
    rhi_texture_t zero_map = rhi_texture_make(1, 1, RHI_FMT_RGBA8, RHI_FILTER_LINEAR, RHI_WRAP_CLAMP, zero_pixel);
    rhi_texture_t normal_map = rhi_texture_make(1, 1, RHI_FMT_RGBA8, RHI_FILTER_LINEAR, RHI_WRAP_CLAMP, normal_pixel);
    rhi_texture_t height_map = rhi_texture_make(map_size, map_size, RHI_FMT_R32F, RHI_FILTER_LINEAR,
                                                RHI_WRAP_CLAMP, height_data.data());
    rhi_texture_t detail_map = rhi_texture_make(map_size, map_size, RHI_FMT_R32F, RHI_FILTER_LINEAR,
                                                RHI_WRAP_CLAMP, detail_data.data());
    rhi_texture_t ao_map = rhi_texture_make(map_size, map_size, RHI_FMT_R32F, RHI_FILTER_LINEAR,
                                            RHI_WRAP_CLAMP, ao_data.data());
    rhi_texture_t atlas = rhi_texture_make(atlas_w, atlas_h, RHI_FMT_RGBA8, RHI_FILTER_LINEAR,
                                           RHI_WRAP_CLAMP, atlas_data.data());
    rhi_texture_t srgb_linear = rhi_texture_make(srgb_w, srgb_h, RHI_FMT_SRGB8, RHI_FILTER_LINEAR,
                                                 RHI_WRAP_CLAMP, srgb_data.data());
    rhi_texture_t srgb_mip = rhi_texture_make(srgb_w, srgb_h, RHI_FMT_SRGB8, RHI_FILTER_MIPMAP,
                                              RHI_WRAP_CLAMP, srgb_data.data());
    rhi_texture_t river = rhi_texture_make(map_size, map_size, RHI_FMT_RGBA8, RHI_FILTER_LINEAR,
                                           RHI_WRAP_CLAMP, river_data.data());
    rhi_texture_t landuse = rhi_texture_make(map_size, map_size, RHI_FMT_RGBA8, RHI_FILTER_LINEAR,
                                             RHI_WRAP_CLAMP, landuse_data.data());
    rhi_texture_t classes = rhi_texture_make(map_size, map_size, RHI_FMT_RGBA8, RHI_FILTER_NEAREST,
                                             RHI_WRAP_CLAMP, class_data.data());
    rhi_texture_t splat = rhi_texture_make(map_size, map_size, RHI_FMT_RGBA8, RHI_FILTER_LINEAR,
                                           RHI_WRAP_CLAMP, splat_data.data());
    rhi_texture_t snow_splat = rhi_texture_make(map_size, map_size, RHI_FMT_RGBA8, RHI_FILTER_LINEAR,
                                                RHI_WRAP_CLAMP, snow_data.data());
    rhi_texture_t snow_base_splat = rhi_texture_make(map_size, map_size, RHI_FMT_RGBA8, RHI_FILTER_LINEAR,
                                                     RHI_WRAP_CLAMP, snow_base_data.data());
    rhi_texture_t snow_classes = rhi_texture_make(1, 1, RHI_FMT_RGBA8, RHI_FILTER_NEAREST,
                                                  RHI_WRAP_CLAMP, snow_class_pixel);
    rhi_texture_t normals = rhi_texture_make(map_size, map_size, RHI_FMT_RGBA8, RHI_FILTER_LINEAR,
                                             RHI_WRAP_CLAMP, normal_data.data());
    rhi_texture_t slots = rhi_texture_make(1, 1, RHI_FMT_RGBA8, RHI_FILTER_NEAREST, RHI_WRAP_CLAMP, slot_pixel);
    rhi_target_t height_drawn = rhi_target_make(map_size, map_size, RHI_FMT_R32F, 0);
    rhi_target_t detail_drawn = rhi_target_make(map_size, map_size, RHI_FMT_R32F, 0);
    rhi_target_t ao_drawn = rhi_target_make(map_size, map_size, RHI_FMT_R32F, 0);
    rhi_target_t atlas_drawn = rhi_target_make(atlas_w, atlas_h, RHI_FMT_RGBA8, 0);
    rhi_target_t river_drawn = rhi_target_make(map_size, map_size, RHI_FMT_RGBA8, 0);
    rhi_target_t landuse_drawn = rhi_target_make(map_size, map_size, RHI_FMT_RGBA8, 0);
    rhi_target_t classes_drawn = rhi_target_make(map_size, map_size, RHI_FMT_RGBA8, 0);
    rhi_target_t splat_drawn = rhi_target_make(map_size, map_size, RHI_FMT_RGBA8, 0);
    rhi_target_t snow_drawn = rhi_target_make(map_size, map_size, RHI_FMT_RGBA8, 0);
    rhi_target_t normals_drawn = rhi_target_make(map_size, map_size, RHI_FMT_RGBA8, 0);
    rhi_target_t slots_drawn = rhi_target_make(1, 1, RHI_FMT_RGBA8, 0);
    rhi_target_t shadow = rhi_target_depth_make(4, 4);
    std::array<rhi_target_t, sizeof(names) / sizeof(names[0])> outputs = {};
    for (auto &target : outputs) target = rhi_target_make(width, height, RHI_FMT_RGBA8, 1);
    bool ok = check(pipeline.id && rgba_copy.id && geometry.vao && flat_map.id && zero_map.id && normal_map.id &&
                    height_map.id && detail_map.id && ao_map.id && atlas.id && height_drawn.fbo &&
                    srgb_linear.id && srgb_mip.id && snow_splat.id && snow_base_splat.id && snow_classes.id &&
                    detail_drawn.fbo && ao_drawn.fbo && atlas_drawn.fbo && shadow.depth.id &&
                    river.id && landuse.id && classes.id && splat.id && normals.id && slots.id &&
                    river_drawn.fbo && landuse_drawn.fbo && classes_drawn.fbo && splat_drawn.fbo && snow_drawn.fbo &&
                    normals_drawn.fbo && slots_drawn.fbo &&
                    std::all_of(outputs.begin(), outputs.end(), [](const rhi_target_t &t) { return t.fbo != 0; }),
                    "terrain-grid resources were not created");
    if (ok) ok = check(rhi_frame_begin(window_w, window_h, 0, 0, 0) == RHI_FRAME_READY,
                       "terrain-grid frame did not begin");
    if (ok) {
        copy_wake_identity(height_drawn, height_map, copy, triangle);
        copy_wake_identity(detail_drawn, detail_map, copy, triangle);
        copy_wake_identity(ao_drawn, ao_map, copy, triangle);
        copy_wake_identity(atlas_drawn, atlas, copy, triangle);
        copy_wake_identity(river_drawn, river, copy, triangle);
        copy_wake_identity(landuse_drawn, landuse, copy, triangle);
        copy_wake_identity(classes_drawn, classes, copy, triangle);
        copy_wake_identity(splat_drawn, splat, copy, triangle);
        copy_wake_identity(normals_drawn, normals, copy, triangle);
        copy_wake_identity(slots_drawn, slots, copy, triangle);
        rhi_target_begin(&snow_drawn, 0, 0, 0);
        rhi_pipeline_bind(&rgba_copy);
        rhi_set_i1(rhi_uniform(&rgba_copy, "u_src"), 0);
        rhi_texture_bind(0, &snow_splat);
        rhi_draw(&triangle, 0);
        const float projection[] = {1, 0, 0, 0, 0, 0, 1, 0, 0, 1, 0, 0, 0, 0, 0, 1};
        for (size_t mode = 0; mode < outputs.size(); ++mode) {
            const bool height_enabled = mode >= height_cpu && mode <= height_reslot;
            const bool river_enabled = mode == river_cpu || mode == river_target;
            const bool landuse_enabled = mode == landuse_cpu || mode == landuse_target;
            const bool snow_enabled = mode >= chunk_snow_base && mode <= chunk_snow_target;
            const bool chunk_enabled = mode == chunk_cpu || mode == chunk_target || snow_enabled;
            const bool detail_enabled = mode == detail_cpu || mode == detail_target || river_enabled || landuse_enabled;
            const bool atlas_enabled = mode == atlas_cpu || mode == atlas_target ||
                                       mode == atlas_srgb_linear || mode == atlas_srgb_mip;
            const bool ao_enabled = mode == ao_cpu || mode == ao_target;
            rhi_target_begin(&outputs[mode], 0.07f, 0.10f, 0.15f);
            rhi_pipeline_bind(&pipeline);
            if (tessellated) rhi_set_f2(rhi_uniform(&pipeline, "u_tess"), 512, 7);
            rhi_set_mat4(rhi_uniform(&pipeline, "u_vp"), projection);
            rhi_set_f2(rhi_uniform(&pipeline, "u_origin"), -1, -1);
            rhi_set_f1(rhi_uniform(&pipeline, "u_size"), 2);
            rhi_set_f4(rhi_uniform(&pipeline, "u_geo"), -1, 1, -1, 1);
            rhi_set_f1(rhi_uniform(&pipeline, "u_k"), 1);
            rhi_set_f1(rhi_uniform(&pipeline, "u_flatten"), 0);
            rhi_set_f2(rhi_uniform(&pipeline, "u_texel"), 1.f / map_size, 1.f / map_size);
            rhi_set_f1(rhi_uniform(&pipeline, "u_texel_world"), 2.f / map_size);
            rhi_set_f2(rhi_uniform(&pipeline, "u_terr_texel"), 1.f / map_size, 1.f / map_size);
            rhi_set_f4(rhi_uniform(&pipeline, "u_det_rect"), -1.25f, -1.25f, 0.4f, 0.4f);
            rhi_set_f4(rhi_uniform(&pipeline, "u_det_far_rect"), -1.25f, -1.25f, 0.4f, 0.4f);
            rhi_set_f2(rhi_uniform(&pipeline, "u_det_texel"), 2.f / map_size, chunk_enabled ? 0.4f : 2.f / map_size);
            rhi_set_f2(rhi_uniform(&pipeline, "u_det_on"), detail_enabled ? 1.f : 0.f, 0);
            rhi_set_f1(rhi_uniform(&pipeline, "u_ao_on"), ao_enabled ? 1.f : 0.f);
            rhi_set_f1(rhi_uniform(&pipeline, "u_has_atlas"), atlas_enabled ? 1.f : 0.f);
            rhi_set_f2(rhi_uniform(&pipeline, "u_con"), chunk_enabled ? 1.f : 0.f, 1);
            rhi_set_f4(rhi_uniform(&pipeline, "u_cgeo"), -1, 1, 0.5f, 0.5f);
            rhi_set_f4(rhi_uniform(&pipeline, "u_cgrid"), 1, 1, map_size - 1.f, 0);
            rhi_set_f4(rhi_uniform(&pipeline, "u_cslot"), 1, 1, map_size, 1.f / map_size);
            rhi_set_f1(rhi_uniform(&pipeline, "u_hscale"), 1);
            rhi_set_f1(rhi_uniform(&pipeline, "u_time"), 1);
            rhi_set_f1(rhi_uniform(&pipeline, "u_daylight"), 1);
            rhi_set_f3(rhi_uniform(&pipeline, "u_campos"), 0, 3, -2);
            rhi_set_f3(rhi_uniform(&pipeline, "u_sky"), 0.6f, 0.7f, 0.8f);
            rhi_set_f3(rhi_uniform(&pipeline, "u_sun"), 0.3f, 0.85f, 0.4f);
            rhi_set_f3(rhi_uniform(&pipeline, "u_suncol"), 0.8f, 0.8f, 0.8f);
            rhi_set_f3(rhi_uniform(&pipeline, "u_ambsky"), 0.4f, 0.45f, 0.5f);
            rhi_set_f3(rhi_uniform(&pipeline, "u_ambgnd"), 0.2f, 0.2f, 0.2f);
            rhi_set_f4(rhi_uniform(&pipeline, "u_cloud"), 0.2f, 0.1f, mode == terrain_cloudy ? 0.8f : 0.f, 60.f);
            const int height_slot = mode == height_reslot ? 25 : 0;
            rhi_set_i1(rhi_uniform(&pipeline, "u_hm"), height_slot);
            rhi_texture_bind(height_slot, mode == height_target ? &height_drawn.color :
                                          height_enabled ? &height_map : &flat_map);
            rhi_set_i1(rhi_uniform(&pipeline, "u_det"), 6);
            rhi_texture_bind(6, mode == detail_target ? &detail_drawn.color : &detail_map);
            rhi_set_i1(rhi_uniform(&pipeline, "u_ao"), 5);
            rhi_texture_bind(5, mode == ao_target ? &ao_drawn.color : &ao_map);
            rhi_set_i1(rhi_uniform(&pipeline, "u_atlas"), 8);
            rhi_texture_bind(8, mode == atlas_target ? &atlas_drawn.color :
                                mode == atlas_srgb_linear ? &srgb_linear :
                                mode == atlas_srgb_mip ? &srgb_mip : &atlas);
            rhi_set_i1(rhi_uniform(&pipeline, "u_grain"), 9);
            rhi_texture_bind(9, &normal_map);
            bind_optional_sampler(&pipeline, "u_shadowmap", 3, false, nullptr, &shadow.depth);
            rhi_set_i1(rhi_uniform(&pipeline, "u_ccls"), 10);
            rhi_texture_bind(10, snow_enabled ? &snow_classes :
                                 mode == chunk_target ? &classes_drawn.color : &classes);
            rhi_set_i1(rhi_uniform(&pipeline, "u_csplat"), 11);
            rhi_texture_bind(11, mode == chunk_snow_base ? &snow_base_splat :
                                 mode == chunk_snow_cpu ? &snow_splat :
                                 mode == chunk_snow_target ? &snow_drawn.color :
                                 mode == chunk_target ? &splat_drawn.color : &splat);
            rhi_set_i1(rhi_uniform(&pipeline, "u_cnrm"), 12);
            rhi_texture_bind(12, mode == chunk_target ? &normals_drawn.color : &normals);
            rhi_set_i1(rhi_uniform(&pipeline, "u_cslots"), 13);
            rhi_texture_bind(13, mode == chunk_target ? &slots_drawn.color : &slots);
            rhi_set_i1(rhi_uniform(&pipeline, "u_river"), 18);
            rhi_texture_bind(18, mode == river_target ? &river_drawn.color : river_enabled ? &river : &zero_map);
            rhi_set_i1(rhi_uniform(&pipeline, "u_landuse"), 20);
            rhi_texture_bind(20, mode == landuse_target ? &landuse_drawn.color :
                                 landuse_enabled ? &landuse : &zero_map);
            for (const auto &entry : std::array<std::pair<const char *, int>, 6>{{
                     {"u_terr", 1}, {"u_det_far", 7}, {"u_shore", 14}, {"u_shore_far", 15},
                     {"u_reginfo", 16}, {"u_river_far", 19}}})
                bind_optional_sampler(&pipeline, entry.first, entry.second, false, nullptr, &zero_map);
            bind_optional_sampler(&pipeline, "u_landuse_far", 21, false, nullptr, &zero_map);
            rhi_draw(&geometry, 0);
        }
        rhi_backbuffer(window_w, window_h);
        ok = check(rhi_frame_end() == RHI_FRAME_READY, "terrain-grid frame did not present") && ok;
        for (size_t i = 0; i < outputs.size() && ok; ++i) {
            std::vector<unsigned char> pixels((size_t)width * height * 4);
            std::vector<float> depth((size_t)width * height);
            std::vector<unsigned char> depth_bytes(depth.size() * sizeof(float));
            ok = read_target(backend, outputs[i], RHI_FMT_RGBA8, pixels) &&
                 save(prefix + "-terrain-" + names[i] + ".rgba", pixels);
            rhi_read_depth(&outputs[i], depth.data());
            std::memcpy(depth_bytes.data(), depth.data(), depth_bytes.size());
            if (ok) ok = save(prefix + "-terrain-" + names[i] + ".f32", depth_bytes);
        }
    }
    for (auto &target : outputs) if (target.fbo) rhi_target_free(&target);
    if (shadow.fbo) rhi_target_free(&shadow);
    if (slots_drawn.fbo) rhi_target_free(&slots_drawn);
    if (normals_drawn.fbo) rhi_target_free(&normals_drawn);
    if (snow_drawn.fbo) rhi_target_free(&snow_drawn);
    if (splat_drawn.fbo) rhi_target_free(&splat_drawn);
    if (classes_drawn.fbo) rhi_target_free(&classes_drawn);
    if (landuse_drawn.fbo) rhi_target_free(&landuse_drawn);
    if (river_drawn.fbo) rhi_target_free(&river_drawn);
    if (atlas_drawn.fbo) rhi_target_free(&atlas_drawn);
    if (ao_drawn.fbo) rhi_target_free(&ao_drawn);
    if (detail_drawn.fbo) rhi_target_free(&detail_drawn);
    if (height_drawn.fbo) rhi_target_free(&height_drawn);
    if (slots.id) rhi_texture_destroy(&slots);
    if (normals.id) rhi_texture_destroy(&normals);
    if (snow_classes.id) rhi_texture_destroy(&snow_classes);
    if (snow_base_splat.id) rhi_texture_destroy(&snow_base_splat);
    if (snow_splat.id) rhi_texture_destroy(&snow_splat);
    if (splat.id) rhi_texture_destroy(&splat);
    if (classes.id) rhi_texture_destroy(&classes);
    if (landuse.id) rhi_texture_destroy(&landuse);
    if (river.id) rhi_texture_destroy(&river);
    if (atlas.id) rhi_texture_destroy(&atlas);
    if (srgb_mip.id) rhi_texture_destroy(&srgb_mip);
    if (srgb_linear.id) rhi_texture_destroy(&srgb_linear);
    if (ao_map.id) rhi_texture_destroy(&ao_map);
    if (detail_map.id) rhi_texture_destroy(&detail_map);
    if (height_map.id) rhi_texture_destroy(&height_map);
    if (normal_map.id) rhi_texture_destroy(&normal_map);
    if (zero_map.id) rhi_texture_destroy(&zero_map);
    if (flat_map.id) rhi_texture_destroy(&flat_map);
    if (geometry.vao) rhi_geometry_free(&geometry);
    if (rgba_copy.id) rhi_pipeline_destroy(&rgba_copy);
    if (pipeline.id) rhi_pipeline_destroy(&pipeline);
    return check(rhi_check_errors("experimental terrain grid") == 0,
                 "terrain-grid draw reported RHI errors") && ok;
}

bool render_terrain_hash(const char *backend, rhi_geometry_t &triangle, int window_w, int window_h) {
    constexpr int width = 128, height = 128;
    const rhi_attr_t attrs[] = {{"a_pos", 0, 2, 0, 0}};
    const rhi_layout_t layout = {attrs, 1, {2 * (int)sizeof(float), 0}};
    const char *uniforms[] = {"u_base", "u_resolution", nullptr};
    rhi_pipeline_desc_t desc = {};
    desc.vs = shader_source("common/fullscreen.vert");
    desc.fs = shader_source("terrain/material_hash_probe.frag");
    desc.layout = &layout; desc.uniforms = uniforms; desc.blend = RHI_BLEND_NONE;
    rhi_pipeline_t pipeline = rhi_pipeline_make(&desc);
    const std::array<std::pair<float, float>, 2> origins = {{{-64.63f, -64.63f}, {1234.37f, -876.63f}}};
    std::array<rhi_target_t, 2> targets = {};
    for (auto &target : targets) target = rhi_target_make(width, height, RHI_FMT_RGBA8, 0);
    bool ok = check(pipeline.id &&
                    std::all_of(targets.begin(), targets.end(), [](const rhi_target_t &t) { return t.fbo != 0; }),
                    "terrain hash probe resources were not created");
    if (ok) ok = check(rhi_frame_begin(window_w, window_h, 0, 0, 0) == RHI_FRAME_READY,
                       "terrain hash probe frame did not begin");
    if (ok) {
        for (size_t i = 0; i < targets.size(); ++i) {
            rhi_target_begin(&targets[i], 0, 0, 0);
            rhi_pipeline_bind(&pipeline);
            rhi_set_f2(rhi_uniform(&pipeline, "u_base"), origins[i].first, origins[i].second);
            rhi_set_f2(rhi_uniform(&pipeline, "u_resolution"), width, height);
            rhi_draw(&triangle, 0);
        }
        rhi_backbuffer(window_w, window_h);
        ok = check(rhi_frame_end() == RHI_FRAME_READY, "terrain hash probe frame did not present") && ok;
        for (size_t i = 0; i < targets.size() && ok; ++i) {
            std::vector<unsigned char> pixels((size_t)width * height * 4);
            ok = read_target(backend, targets[i], RHI_FMT_RGBA8, pixels);
            for (int y = 0; y < height && ok; ++y)
                for (int x = 0; x < width; ++x) {
                    const float px = (float)x + origins[i].first;
                    const float py = (float)(height - 1 - y) + origins[i].second;
                    const std::uint32_t h = (std::uint32_t)(
                        mare_liberum::view::terrain_material_hash(px, py) * 16777216.f);
                    const size_t p = ((size_t)y * width + x) * 4;
                    if (pixels[p] != (unsigned char)(h >> 16) ||
                        pixels[p + 1] != (unsigned char)(h >> 8) ||
                        pixels[p + 2] != (unsigned char)h || pixels[p + 3] != 255) {
                        std::fprintf(stderr, "%s terrain hash mismatch at (%d,%d), origin %zu\n", backend, x, y, i);
                        ok = false;
                        break;
                    }
                }
        }
    }
    for (auto &target : targets) if (target.fbo) rhi_target_free(&target);
    if (pipeline.id) rhi_pipeline_destroy(&pipeline);
    if (ok) std::printf("%s terrain material hash matched CPU for %d samples\n", backend,
                        (int)origins.size() * width * height);
    return check(rhi_check_errors("terrain hash probe") == 0, "terrain hash probe reported RHI errors") && ok;
}

bool render_sky(const char *backend, const std::string &prefix, rhi_geometry_t &triangle,
                int window_w, int window_h) {
    constexpr int width = 128, height = 128;
    const char *names[] = {"clear", "cloudy", "overhead-clear", "overhead-cpu", "overhead-target",
                           "overhead-snapshot", "overhead-resnapshot", "overhead-reslot",
                           "overhead-below", "overhead-far", "overhead-unoccluded", "overhead-prewater"};
    const rhi_attr_t attrs[] = {{"a_pos", 0, 2, 0, 0}};
    const rhi_layout_t layout = {attrs, 1, {2 * (int)sizeof(float), 0}};
    const char *sky_uniforms[] = {"u_inv_vp", "u_campos", "u_sun", "u_sky", "u_suncol",
                                  "u_daylight", "u_haze", "u_overcast", "u_cloud", nullptr};
    const char *over_uniforms[] = {"u_inv_vp", "u_campos", "u_sun", "u_daylight", "u_overcast",
                                   "u_depth", "u_far", "u_cloud", nullptr};
    rhi_pipeline_desc_t desc = {};
    desc.vs = shader_source("common/fullscreen.vert");
    desc.fs = shader_source("sky/sky.frag");
    desc.layout = &layout; desc.uniforms = sky_uniforms;
    rhi_pipeline_t sky = rhi_pipeline_make(&desc);
    desc.fs = shader_source("sky/overhead.frag");
    desc.uniforms = over_uniforms; desc.blend = RHI_BLEND_ALPHA;
    rhi_pipeline_t overhead = rhi_pipeline_make(&desc);
    ShadowDepthFixture depth;
    depth.make();
    std::vector<uint32_t> occluded((size_t)width * height);
    std::vector<uint32_t> clear((size_t)width * height, UINT32_MAX);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            occluded[(size_t)y * width + x] = y < height / 2 ? UINT32_MAX / 4 : UINT32_MAX;
    rhi_texture_t upload = rhi_texture_make(width, height, RHI_FMT_DEPTH24, RHI_FILTER_NEAREST,
                                             RHI_WRAP_CLAMP, occluded.data());
    rhi_texture_t unoccluded = rhi_texture_make(width, height, RHI_FMT_DEPTH24, RHI_FILTER_NEAREST,
                                                 RHI_WRAP_CLAMP, clear.data());
    rhi_target_t depth_target = rhi_target_make(width, height, RHI_FMT_RGBA8, 1);
    std::array<rhi_target_t, sizeof names / sizeof names[0]> outputs = {};
    for (auto &target : outputs) target = rhi_target_make(width, height, RHI_FMT_RGBA8, 1);
    rhi_texture_t snapshot = {}, prewater = {};
    bool ok = check(sky.id && overhead.id && depth.pipeline.id && depth.geometry.vao &&
                    upload.id && unoccluded.id && depth_target.fbo &&
                    std::all_of(outputs.begin(), outputs.end(), [](const rhi_target_t &t) { return t.fbo != 0; }),
                    "sky resources were not created");
    if (ok) ok = check(rhi_frame_begin(window_w, window_h, 0, 0, 0) == RHI_FRAME_READY,
                       "sky frame did not begin");
    if (ok) {
        rhi_target_begin(&depth_target, 0.03f, 0.05f, 0.07f);
        const int expected_errors = std::strcmp(backend, "gl") ? 1 : 0;
        const int no_destination = rhi_target_snapshot_depth(&depth_target, nullptr);
        ok = check(!no_destination && rhi_check_errors("missing sky snapshot destination") == expected_errors,
                   "missing sky snapshot destination was not rejected") && ok;
        const int self_copy = rhi_target_snapshot_depth(&depth_target, &depth_target.depth);
        ok = check(!self_copy && rhi_check_errors("sky snapshot feedback") == expected_errors,
                   "sky snapshot feedback was not rejected") && ok;
        rhi_target_begin(&outputs[2], 0, 0, 0);
        const int inactive_target = rhi_target_snapshot_depth(&depth_target, &snapshot);
        ok = check(!inactive_target && !snapshot.id &&
                   rhi_check_errors("inactive sky snapshot target") == expected_errors,
                   "inactive sky snapshot target was not rejected") && ok;
        rhi_target_begin(&depth_target, 0.03f, 0.05f, 0.07f);
        rhi_scissor(0, 0, width, height / 2);
        depth.draw();
        rhi_scissor_off();
        const float identity[] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        const float overhead_inverse[] = {500, 0, 0, 0, 0, 0, 500, 0, 0, -200, 0, -2, 0, 220, 0, 3};
        for (size_t mode = 0; mode < outputs.size() && ok; ++mode) {
            rhi_target_begin(&outputs[mode], 0.03f, 0.05f, 0.07f);
            if (mode < 2) {
                rhi_pipeline_bind(&sky);
                rhi_set_mat4(rhi_uniform(&sky, "u_inv_vp"), identity);
                rhi_set_f3(rhi_uniform(&sky, "u_campos"), 0, 0, 0);
                rhi_set_f3(rhi_uniform(&sky, "u_sun"), 0.4f, 0.7f, 0.591608f);
                rhi_set_f3(rhi_uniform(&sky, "u_sky"), 0.55f, 0.7f, 0.86f);
                rhi_set_f3(rhi_uniform(&sky, "u_suncol"), 1.f, 0.92f, 0.8f);
                rhi_set_f1(rhi_uniform(&sky, "u_daylight"), 1.f);
                rhi_set_f1(rhi_uniform(&sky, "u_haze"), 0.25f);
                rhi_set_f1(rhi_uniform(&sky, "u_overcast"), 0.35f);
                rhi_set_f4(rhi_uniform(&sky, "u_cloud"), 0.2f, 0.1f, mode == 0 ? 0.f : 0.8f, 60.f);
                rhi_draw(&triangle, 0);
                continue;
            }
            if (mode == 6 || mode == 11) {
                rhi_texture_t *copy = mode == 6 ? &snapshot : &prewater;
                ok = check(rhi_target_snapshot_depth(&outputs[mode], copy) != 0,
                           "pre-water sky depth snapshot failed");
            }
            rhi_scissor(0, 0, width, height / 2);
            depth.draw();
            rhi_scissor_off();
            if (mode == 5 || mode == 6)
                ok = check(rhi_target_snapshot_depth(&outputs[mode], &snapshot) != 0,
                           "post-water sky depth snapshot failed") && ok;
            if (!ok) break;
            const rhi_texture_t *input = mode == 4 ? &depth_target.depth :
                                         (mode == 5 || mode == 6) ? &snapshot :
                                         mode == 10 ? &unoccluded : mode == 11 ? &prewater : &upload;
            const int slot = mode == 7 ? 9 : 0;
            rhi_pipeline_bind(&overhead);
            rhi_set_mat4(rhi_uniform(&overhead, "u_inv_vp"), overhead_inverse);
            rhi_set_f3(rhi_uniform(&overhead, "u_campos"), 0, mode == 8 ? 55.f : 100.f, 0);
            rhi_set_f3(rhi_uniform(&overhead, "u_sun"), 0.4f, 0.7f, 0.591608f);
            rhi_set_f1(rhi_uniform(&overhead, "u_daylight"), 1.f);
            rhi_set_f1(rhi_uniform(&overhead, "u_overcast"), 0.35f);
            rhi_set_i1(rhi_uniform(&overhead, "u_depth"), slot);
            rhi_texture_bind(slot, input);
            rhi_set_f1(rhi_uniform(&overhead, "u_far"), mode == 9 ? 1.f : 1500.f);
            rhi_set_f4(rhi_uniform(&overhead, "u_cloud"), 0.2f, 0.1f, mode == 2 ? 0.f : 0.8f, 60.f);
            rhi_draw(&triangle, 0);
        }
        rhi_backbuffer(window_w, window_h);
        ok = check(rhi_frame_end() == RHI_FRAME_READY, "sky frame did not present") && ok;
    }
    for (size_t i = 0; i < outputs.size() && ok; ++i) {
        std::vector<unsigned char> pixels((size_t)width * height * 4);
        ok = read_target(backend, outputs[i], RHI_FMT_RGBA8, pixels) &&
             save(prefix + "-sky-" + names[i] + ".rgba", pixels);
    }
    if (snapshot.id) rhi_texture_destroy(&snapshot);
    if (prewater.id) rhi_texture_destroy(&prewater);
    for (auto &target : outputs) if (target.fbo) rhi_target_free(&target);
    if (depth_target.fbo) rhi_target_free(&depth_target);
    if (upload.id) rhi_texture_destroy(&upload);
    if (unoccluded.id) rhi_texture_destroy(&unoccluded);
    depth.free();
    if (overhead.id) rhi_pipeline_destroy(&overhead);
    if (sky.id) rhi_pipeline_destroy(&sky);
    return check(rhi_check_errors("experimental sky") == 0, "sky draw reported RHI errors") && ok;
}

bool render_hdr_filters(const char *backend, const std::string &prefix, rhi_geometry_t &triangle,
                        int window_w, int window_h) {
    constexpr int width = 128, height = 128;
    enum Mode : size_t {
        ao_off, ao_cpu, ao_target, ao_reslot, bright_cpu, bright_target, bright_reslot, bright_threshold,
        bright_nonfinite, blur_horizontal_cpu, blur_horizontal_target, blur_vertical, blur_zero, blur_chain_h, blur_chain_v,
        tonemap_chain, tonemap_no_ao, tonemap_no_bloom, fxaa_chain, fxaa_cpu, fxaa_target, fxaa_reslot, fxaa_zero
    };
    const char *names[] = {"ao-off", "ao-cpu", "ao-target", "ao-reslot", "bright-cpu", "bright-target",
                           "bright-reslot", "bright-threshold", "bright-nonfinite", "blur-horizontal-cpu",
                           "blur-horizontal-target", "blur-vertical", "blur-zero", "blur-chain-h", "blur-chain-v",
                           "tonemap-chain", "tonemap-no-ao", "tonemap-no-bloom", "fxaa-chain", "fxaa-cpu", "fxaa-target",
                           "fxaa-reslot", "fxaa-zero"};
    const rhi_attr_t attrs[] = {{"a_pos", 0, 2, 0, 0}};
    const rhi_layout_t layout = {attrs, 1, {2 * (int)sizeof(float), 0}};
    const char *ao_uniforms[] = {"u_depth", "u_inv_vp", "u_vp", "u_campos", "u_texel", "u_on", nullptr};
    const char *bright_uniforms[] = {"u_scene", "u_threshold", "u_exposure", nullptr};
    const char *blur_uniforms[] = {"u_src", "u_dir", nullptr};
    const char *fxaa_uniforms[] = {"u_scene", "u_texel", nullptr};
    const char *tonemap_uniforms[] = {"u_scene", "u_exposure", "u_ao", "u_ao_mix", "u_ao_texel", "u_bloom",
                                     "u_bloom_mix", "u_depth", "u_inv_vp", "u_campos", "u_sun", "u_suncol",
                                     "u_vfog", "u_vfogcol", "u_shock", "u_nshock", "u_screen", "u_blurred",
                                     "u_blur", "u_under", nullptr};
    const char *copy_uniforms[] = {"u_src", nullptr};
    rhi_pipeline_desc_t desc = {};
    desc.vs = shader_source("common/fullscreen.vert"); desc.layout = &layout;
    desc.fs = shader_source("hdr/ao.frag"); desc.uniforms = ao_uniforms;
    rhi_pipeline_t ao = rhi_pipeline_make(&desc);
    desc.fs = shader_source("hdr/bright.frag"); desc.uniforms = bright_uniforms;
    rhi_pipeline_t bright = rhi_pipeline_make(&desc);
    desc.fs = shader_source("hdr/blur.frag"); desc.uniforms = blur_uniforms;
    rhi_pipeline_t blur = rhi_pipeline_make(&desc);
    desc.fs = shader_source("hdr/fxaa.frag"); desc.uniforms = fxaa_uniforms;
    rhi_pipeline_t fxaa = rhi_pipeline_make(&desc);
    desc.fs = shader_source("hdr/tonemap.frag"); desc.uniforms = tonemap_uniforms;
    rhi_pipeline_t tonemap = rhi_pipeline_make(&desc);
    desc.fs = shader_source("terrain/rgba_copy_probe.frag"); desc.uniforms = copy_uniforms;
    rhi_pipeline_t copy = rhi_pipeline_make(&desc);
    ShadowDepthFixture depth;
    depth.make();
    std::vector<uint32_t> depth_data((size_t)width * height);
    std::vector<uint16_t> scene_data((size_t)width * height * 4);
    std::vector<unsigned char> fxaa_data((size_t)width * height * 4);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            const size_t p = (size_t)y * width + x;
            depth_data[p] = ((x / 16 + y / 16) & 1) ? UINT32_MAX / 4 : UINT32_MAX / 2;
            const bool hot = x >= 32 && x < 96 && y >= 16 && y < 64;
            scene_data[p * 4] = hot ? 0x4400 : 0x3400;
            scene_data[p * 4 + 1] = hot ? 0x4000 : 0x3400;
            scene_data[p * 4 + 2] = hot ? 0x3c00 : 0x3400;
            scene_data[p * 4 + 3] = 0x3c00;
            const bool light = x > 16 + y * 3 / 4;
            fxaa_data[p * 4] = light ? 230 : 20;
            fxaa_data[p * 4 + 1] = light ? 170 : 40;
            fxaa_data[p * 4 + 2] = light ? 90 : 15;
            fxaa_data[p * 4 + 3] = 255;
        }
    const uint16_t nonfinite_data[] = {
        0x7e00, 0x7e00, 0x7e00, 0x3c00,
        0x7c00, 0x7c00, 0x7c00, 0x3c00,
        0xbc00, 0xbc00, 0xbc00, 0x3c00,
        0x0000, 0x0000, 0x0000, 0x3c00
    };
    rhi_texture_t upload_depth = rhi_texture_make(width, height, RHI_FMT_DEPTH24, RHI_FILTER_NEAREST,
                                                   RHI_WRAP_CLAMP, depth_data.data());
    rhi_texture_t scene = rhi_texture_make(width, height, RHI_FMT_RGBA16F, RHI_FILTER_LINEAR,
                                           RHI_WRAP_CLAMP, scene_data.data());
    rhi_texture_t invalid = rhi_texture_make(4, 1, RHI_FMT_RGBA16F, RHI_FILTER_NEAREST,
                                             RHI_WRAP_CLAMP, nonfinite_data);
    rhi_texture_t fxaa_upload = rhi_texture_make(width, height, RHI_FMT_RGBA8, RHI_FILTER_LINEAR,
                                                 RHI_WRAP_CLAMP, fxaa_data.data());
    rhi_target_t depth_target = rhi_target_make(width, height, RHI_FMT_RGBA8, 1);
    rhi_target_t scene_target = rhi_target_make(width, height, RHI_FMT_RGBA16F, 0);
    rhi_target_t fxaa_input_target = rhi_target_make(width, height, RHI_FMT_RGBA8, 0);
    std::array<rhi_target_t, sizeof names / sizeof names[0]> outputs = {};
    for (size_t mode = 0; mode < outputs.size(); ++mode) {
        const rhi_format_t format = mode <= ao_reslot ? RHI_FMT_R32F :
                                    mode <= blur_chain_v ? RHI_FMT_RGBA16F : RHI_FMT_RGBA8;
        outputs[mode] = rhi_target_make(width, height, format, 0);
    }
    bool ok = check(ao.id && bright.id && blur.id && fxaa.id && tonemap.id && copy.id && depth.pipeline.id &&
                    depth.geometry.vao && upload_depth.id && scene.id && invalid.id && fxaa_upload.id &&
                    depth_target.fbo && scene_target.fbo && fxaa_input_target.fbo &&
                    std::all_of(outputs.begin(), outputs.end(), [](const rhi_target_t &t) { return t.fbo != 0; }),
                    "HDR filter resources were not created");
    if (ok) ok = check(rhi_frame_begin(window_w, window_h, 0, 0, 0) == RHI_FRAME_READY,
                       "HDR filter frame did not begin");
    if (ok) {
        rhi_target_begin(&depth_target, 0, 0, 0);
        depth.draw(0);
        for (int y = 0; y < height; y += 16)
            for (int x = 0; x < width; x += 16)
                if ((x / 16 + y / 16) & 1) {
                    rhi_scissor(x, y, 16, 16);
                    depth.draw();
                }
        rhi_scissor_off();
        auto copy_color = [&](const rhi_target_t &target, const rhi_texture_t &texture) {
            rhi_target_begin(&target, 0, 0, 0);
            rhi_pipeline_bind(&copy);
            rhi_set_i1(rhi_uniform(&copy, "u_src"), 0);
            rhi_texture_bind(0, &texture);
            rhi_draw(&triangle, 0);
        };
        copy_color(scene_target, scene);
        copy_color(fxaa_input_target, fxaa_upload);
        const float identity[] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        for (size_t mode = 0; mode < outputs.size(); ++mode) {
            rhi_target_begin(&outputs[mode], 0, 0, 0);
            if (mode <= ao_reslot) {
                rhi_pipeline_bind(&ao);
                const int slot = mode == ao_reslot ? 7 : 0;
                rhi_set_i1(rhi_uniform(&ao, "u_depth"), slot);
                rhi_texture_bind(slot, mode == ao_target ? &depth_target.depth : &upload_depth);
                rhi_set_mat4(rhi_uniform(&ao, "u_inv_vp"), identity);
                rhi_set_mat4(rhi_uniform(&ao, "u_vp"), identity);
                rhi_set_f3(rhi_uniform(&ao, "u_campos"), 0, 0, -3);
                rhi_set_f2(rhi_uniform(&ao, "u_texel"), 1.f / width, 1.f / height);
                rhi_set_f1(rhi_uniform(&ao, "u_on"), mode == ao_off ? 0.f : 1.f);
                rhi_draw(&triangle, 0);
            } else if (mode <= bright_nonfinite) {
                rhi_pipeline_bind(&bright);
                const int slot = mode == bright_reslot ? 7 : 0;
                rhi_set_i1(rhi_uniform(&bright, "u_scene"), slot);
                rhi_texture_bind(slot, mode == bright_target ? &scene_target.color :
                                       mode == bright_nonfinite ? &invalid : &scene);
                rhi_set_f1(rhi_uniform(&bright, "u_threshold"), mode == bright_threshold ? 4.f : 1.f);
                rhi_set_f1(rhi_uniform(&bright, "u_exposure"), 1.f);
                rhi_draw(&triangle, 0);
            } else if (mode <= blur_chain_v) {
                rhi_pipeline_bind(&blur);
                rhi_set_i1(rhi_uniform(&blur, "u_src"), 0);
                rhi_texture_bind(0, mode == blur_horizontal_target ? &scene_target.color :
                                    mode == blur_chain_h ? &outputs[bright_cpu].color :
                                    mode == blur_chain_v ? &outputs[blur_chain_h].color : &scene);
                rhi_set_f2(rhi_uniform(&blur, "u_dir"),
                           mode == blur_vertical || mode == blur_zero || mode == blur_chain_v ? 0.f : 1.f / width,
                           mode == blur_vertical || mode == blur_chain_v ? 1.f / height : 0.f);
                rhi_draw(&triangle, 0);
            } else if (mode <= tonemap_no_bloom) {
                rhi_pipeline_bind(&tonemap);
                const char *samplers[] = {"u_scene", "u_ao", "u_bloom", "u_depth", "u_blurred"};
                const rhi_texture_t *textures[] = {&scene_target.color, &outputs[ao_cpu].color,
                                                   &outputs[blur_chain_v].color, &depth_target.depth,
                                                   &scene_target.color};
                for (int i = 0; i < 5; ++i) {
                    rhi_set_i1(rhi_uniform(&tonemap, samplers[i]), i);
                    rhi_texture_bind(i, textures[i]);
                }
                rhi_set_f1(rhi_uniform(&tonemap, "u_exposure"), 1.f);
                rhi_set_f1(rhi_uniform(&tonemap, "u_ao_mix"), mode == tonemap_no_ao ? 0.f : 1.f);
                rhi_set_f2(rhi_uniform(&tonemap, "u_ao_texel"), 1.f / width, 1.f / height);
                rhi_set_f1(rhi_uniform(&tonemap, "u_bloom_mix"), mode == tonemap_no_bloom ? 0.f : 0.65f);
                rhi_set_mat4(rhi_uniform(&tonemap, "u_inv_vp"), identity);
                rhi_set_f3(rhi_uniform(&tonemap, "u_campos"), 0.f, 0.f, -3.f);
                rhi_set_f3(rhi_uniform(&tonemap, "u_sun"), 0.f, 1.f, 0.f);
                rhi_set_f3(rhi_uniform(&tonemap, "u_suncol"), 1.f, 1.f, 1.f);
                rhi_set_f4(rhi_uniform(&tonemap, "u_vfog"), 0.f, 1.f, 0.f, 1.f);
                rhi_set_f3(rhi_uniform(&tonemap, "u_vfogcol"), 0.f, 0.f, 0.f);
                rhi_set_f4(rhi_uniform(&tonemap, "u_under"), 0.f, 0.f, 0.f, 0.f);
                rhi_set_i1(rhi_uniform(&tonemap, "u_nshock"), 0);
                rhi_set_f2(rhi_uniform(&tonemap, "u_screen"), width, height);
                rhi_set_f1(rhi_uniform(&tonemap, "u_blur"), 0.f);
                rhi_draw(&triangle, 0);
            } else {
                rhi_pipeline_bind(&fxaa);
                const int slot = mode == fxaa_reslot ? 7 : 0;
                rhi_set_i1(rhi_uniform(&fxaa, "u_scene"), slot);
                rhi_texture_bind(slot, mode == fxaa_chain ? &outputs[tonemap_chain].color :
                                       mode == fxaa_target ? &fxaa_input_target.color : &fxaa_upload);
                const float texel = mode == fxaa_zero ? 0.f : 1.f / width;
                rhi_set_f2(rhi_uniform(&fxaa, "u_texel"), texel, texel);
                rhi_draw(&triangle, 0);
            }
        }
        rhi_backbuffer(window_w, window_h);
        ok = check(rhi_frame_end() == RHI_FRAME_READY, "HDR filter frame did not present") && ok;
    }
    for (size_t mode = 0; mode < outputs.size() && ok; ++mode) {
        if (mode <= ao_reslot) {
            std::vector<float> pixels((size_t)width * height);
            std::vector<unsigned char> bytes(pixels.size() * sizeof(float));
            ok = read_float_target(backend, outputs[mode], pixels);
            std::memcpy(bytes.data(), pixels.data(), bytes.size());
            if (ok) ok = save(prefix + "-hdr-" + names[mode] + ".f32", bytes);
        } else {
            const rhi_format_t format = mode <= blur_chain_v ? RHI_FMT_RGBA16F : RHI_FMT_RGBA8;
            std::vector<unsigned char> pixels((size_t)width * height * (format == RHI_FMT_RGBA16F ? 8 : 4));
            ok = read_target(backend, outputs[mode], format, pixels) &&
                 save(prefix + "-hdr-" + names[mode] + (format == RHI_FMT_RGBA16F ? ".f16" : ".rgba"), pixels);
        }
    }
    for (auto &target : outputs) if (target.fbo) rhi_target_free(&target);
    if (fxaa_input_target.fbo) rhi_target_free(&fxaa_input_target);
    if (scene_target.fbo) rhi_target_free(&scene_target);
    if (depth_target.fbo) rhi_target_free(&depth_target);
    if (fxaa_upload.id) rhi_texture_destroy(&fxaa_upload);
    if (invalid.id) rhi_texture_destroy(&invalid);
    if (scene.id) rhi_texture_destroy(&scene);
    if (upload_depth.id) rhi_texture_destroy(&upload_depth);
    depth.free();
    if (copy.id) rhi_pipeline_destroy(&copy);
    if (fxaa.id) rhi_pipeline_destroy(&fxaa);
    if (tonemap.id) rhi_pipeline_destroy(&tonemap);
    if (blur.id) rhi_pipeline_destroy(&blur);
    if (bright.id) rhi_pipeline_destroy(&bright);
    if (ao.id) rhi_pipeline_destroy(&ao);
    return check(rhi_check_errors("experimental HDR filters") == 0, "HDR filters reported RHI errors") && ok;
}

bool render_remaining_passes(const char *backend, const std::string &prefix, rhi_geometry_t &triangle,
                             int window_w, int window_h) {
    constexpr int width = 128, height = 128, max_blobs = 128;
    enum Mode : size_t {
        clouds_clear, clouds_cover, clouds_time, rain_clear, rain_storm, rain_slant,
        smoke_empty, smoke_sphere, smoke_cpu_depth, smoke_target_depth, smoke_reslot,
        smoke_torus, smoke_last_blob, smoke_debug
    };
    const char *names[] = {"clouds-clear", "clouds-cover", "clouds-time", "rain-clear", "rain-storm", "rain-slant",
                           "smoke-empty", "smoke-sphere", "smoke-cpu-depth", "smoke-target-depth", "smoke-reslot",
                           "smoke-torus", "smoke-last-blob", "smoke-debug"};
    const rhi_attr_t attrs[] = {{"a_pos", 0, 2, 0, 0}};
    const rhi_layout_t layout = {attrs, 1, {2 * (int)sizeof(float), 0}};
    const char *cloud_uniforms[] = {"u_cover", "u_time", "u_aspect", nullptr};
    const char *rain_uniforms[] = {"u_rain", "u_time", "u_aspect", "u_slant", nullptr};
    const char *smoke_uniforms[] = {"u_inv_vp", "u_campos", "u_scene_depth", "u_soft_on", "u_blob", "u_blobp",
                                    "u_blobq", "u_nblob", "u_time", "u_sky", "u_mapness", "u_wind", "u_debug",
                                    "u_sun", "u_suncol", "u_ambsky", "u_ambgnd", "u_cloud", "u_shadowmap", nullptr};
    rhi_pipeline_desc_t desc = {};
    desc.vs = shader_source("common/fullscreen.vert"); desc.layout = &layout; desc.blend = RHI_BLEND_ALPHA;
    desc.fs = shader_source("detailview/clouds.frag"); desc.uniforms = cloud_uniforms;
    rhi_pipeline_t clouds = rhi_pipeline_make(&desc);
    desc.fs = shader_source("weather/rain.frag"); desc.uniforms = rain_uniforms;
    rhi_pipeline_t rain = rhi_pipeline_make(&desc);
    desc.fs = shader_source("fx/volsmoke.frag"); desc.uniforms = smoke_uniforms;
    rhi_pipeline_t smoke = rhi_pipeline_make(&desc);
    ShadowDepthFixture depth;
    depth.make();
    std::vector<uint32_t> depth_pixels((size_t)width * height, UINT32_MAX);
    for (int y = 0; y < 80; ++y)
        for (int x = 0; x < width / 2; ++x)
            depth_pixels[(size_t)y * width + x] = 0;
    rhi_texture_t upload_depth = rhi_texture_make(width, height, RHI_FMT_DEPTH24, RHI_FILTER_NEAREST,
                                                   RHI_WRAP_CLAMP, depth_pixels.data());
    rhi_target_t depth_target = rhi_target_make(width, height, RHI_FMT_RGBA8, 1);
    rhi_target_t shadow_target = rhi_target_depth_make(1, 1);
    std::array<rhi_target_t, sizeof names / sizeof names[0]> outputs = {};
    for (rhi_target_t &target : outputs) target = rhi_target_make(width, height, RHI_FMT_RGBA8, 0);
    bool ok = check(clouds.id && rain.id && smoke.id && depth.pipeline.id && depth.geometry.vao &&
                    upload_depth.id && depth_target.fbo && shadow_target.fbo &&
                    std::all_of(outputs.begin(), outputs.end(), [](const rhi_target_t &t) { return t.fbo != 0; }),
                    "remaining game pass resources were not created");
    if (ok) ok = check(rhi_frame_begin(window_w, window_h, 0, 0, 0) == RHI_FRAME_READY,
                       "remaining game pass frame did not begin");
    if (ok) {
        rhi_target_begin(&depth_target, 0, 0, 0);
        rhi_scissor(0, 0, width / 2, 80);
        depth.draw(-1.f);
        rhi_scissor_off();
        const float smoke_inverse[] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 4, -2, 0, 0, -5, 3};
        for (size_t mode = 0; mode < outputs.size(); ++mode) {
            rhi_target_begin(&outputs[mode], 0.08f, 0.12f, 0.18f);
            if (mode <= clouds_time) {
                rhi_pipeline_bind(&clouds);
                rhi_set_f1(rhi_uniform(&clouds, "u_cover"), mode == clouds_clear ? 0.f : 0.75f);
                rhi_set_f1(rhi_uniform(&clouds, "u_time"), mode == clouds_time ? 13.f : 4.f);
                rhi_set_f1(rhi_uniform(&clouds, "u_aspect"), 1.25f);
            } else if (mode <= rain_slant) {
                rhi_pipeline_bind(&rain);
                rhi_set_f1(rhi_uniform(&rain, "u_rain"), mode == rain_clear ? 0.f : 1.f);
                rhi_set_f1(rhi_uniform(&rain, "u_time"), 4.f);
                rhi_set_f1(rhi_uniform(&rain, "u_aspect"), 1.25f);
                rhi_set_f1(rhi_uniform(&rain, "u_slant"), mode == rain_slant ? -0.5f : 0.35f);
            } else {
                std::array<float, max_blobs * 4> blobs = {}, params = {}, shape = {};
                const int count = mode == smoke_empty ? 0 : mode == smoke_last_blob ? max_blobs : 1;
                for (int i = 0; i < count; ++i) { blobs[i * 4] = 1000.f; blobs[i * 4 + 3] = 0.01f; }
                const int index = mode == smoke_last_blob ? max_blobs - 1 : 0;
                blobs[index * 4] = 0; blobs[index * 4 + 1] = 0; blobs[index * 4 + 2] = 0; blobs[index * 4 + 3] = 0.8f;
                params[index * 4] = 2.5f; params[index * 4 + 1] = 0.15f; params[index * 4 + 2] = 0.35f;
                params[index * 4 + 3] = 0.8f;
                shape[index * 4] = 1.f; shape[index * 4 + 2] = mode == smoke_torus ? 3.f : 0.f;
                rhi_pipeline_bind(&smoke);
                rhi_set_mat4(rhi_uniform(&smoke, "u_inv_vp"), smoke_inverse);
                rhi_set_f3(rhi_uniform(&smoke, "u_campos"), 0, 0, -2);
                rhi_set_i1(rhi_uniform(&smoke, "u_scene_depth"), mode == smoke_reslot ? 7 : 0);
                rhi_texture_bind(mode == smoke_reslot ? 7 : 0,
                                 mode == smoke_target_depth ? &depth_target.depth : &upload_depth);
                rhi_set_i1(rhi_uniform(&smoke, "u_shadowmap"), 1);
                rhi_texture_bind(1, &shadow_target.depth);
                rhi_set_f1(rhi_uniform(&smoke, "u_soft_on"),
                           mode == smoke_cpu_depth || mode == smoke_target_depth || mode == smoke_reslot ? 1.f : 0.f);
                rhi_set_f4v(rhi_uniform(&smoke, "u_blob"), blobs.data(), count);
                rhi_set_f4v(rhi_uniform(&smoke, "u_blobp"), params.data(), count);
                rhi_set_f4v(rhi_uniform(&smoke, "u_blobq"), shape.data(), count);
                rhi_set_i1(rhi_uniform(&smoke, "u_nblob"), count);
                rhi_set_f1(rhi_uniform(&smoke, "u_time"), 3.f);
                rhi_set_f3(rhi_uniform(&smoke, "u_sky"), 0.6f, 0.7f, 0.8f);
                rhi_set_f1(rhi_uniform(&smoke, "u_mapness"), 0.f);
                rhi_set_f3(rhi_uniform(&smoke, "u_wind"), 0.1f, 0.f, 0.2f);
                rhi_set_f1(rhi_uniform(&smoke, "u_debug"), mode == smoke_debug ? 1.f : 0.f);
                rhi_set_f3(rhi_uniform(&smoke, "u_sun"), 0.f, 1.f, 0.f);
                rhi_set_f3(rhi_uniform(&smoke, "u_suncol"), 1.f, 1.f, 1.f);
                rhi_set_f3(rhi_uniform(&smoke, "u_ambsky"), 0.5f, 0.5f, 0.5f);
                rhi_set_f3(rhi_uniform(&smoke, "u_ambgnd"), 0.2f, 0.2f, 0.2f);
                rhi_set_f4(rhi_uniform(&smoke, "u_cloud"), 0, 0, 0, 120);
            }
            rhi_draw(&triangle, 0);
        }
        rhi_backbuffer(window_w, window_h);
        ok = check(rhi_frame_end() == RHI_FRAME_READY, "remaining game pass frame failed");
    }
    if (ok) {
        for (size_t mode = 0; mode < outputs.size() && ok; ++mode) {
            std::vector<unsigned char> pixels((size_t)width * height * 4);
            ok = read_target(backend, outputs[mode], RHI_FMT_RGBA8, pixels) &&
                 save(prefix + "-remaining-" + names[mode] + ".rgba", pixels);
        }
    }
    for (rhi_target_t &target : outputs) if (target.fbo) rhi_target_free(&target);
    if (shadow_target.fbo) rhi_target_free(&shadow_target);
    if (depth_target.fbo) rhi_target_free(&depth_target);
    if (upload_depth.id) rhi_texture_destroy(&upload_depth);
    depth.free();
    if (smoke.id) rhi_pipeline_destroy(&smoke);
    if (rain.id) rhi_pipeline_destroy(&rain);
    if (clouds.id) rhi_pipeline_destroy(&clouds);
    return check(rhi_check_errors("experimental remaining game passes") == 0,
                 "remaining game passes reported RHI errors") && ok;
}

bool render_research_ui(const char *backend, const std::string &prefix, rhi_geometry_t &triangle,
                        int window_w, int window_h) {
    constexpr int width = 128, height = 128;
    enum Mode : size_t { cpu, target, reslot, translated, scissored, transparent, empty, empty_height, outside };
    const char *names[] = {"cpu", "target", "reslot", "translated", "scissored", "transparent",
                           "empty", "empty-height", "outside"};
    using namespace mare_liberum::research_ui::shader;
    const char *uniforms[] = {"u_screen", "u_translate", "u_texture", nullptr};
    rhi_pipeline_desc_t desc = {};
    desc.vs = vs; desc.fs = fs; desc.layout = &layout; desc.uniforms = uniforms; desc.blend = RHI_BLEND_ALPHA;
    rhi_pipeline_t research = rhi_pipeline_make(&desc);
    const rhi_attr_t copy_attrs[] = {{"a_pos", 0, 2, 0, 0}};
    const rhi_layout_t copy_layout = {copy_attrs, 1, {2 * (int)sizeof(float), 0}};
    const char *copy_uniforms[] = {"u_src", nullptr};
    desc = {}; desc.vs = shader_source("common/fullscreen.vert"); desc.fs = shader_source("terrain/rgba_copy_probe.frag");
    desc.layout = &copy_layout; desc.uniforms = copy_uniforms;
    rhi_pipeline_t copy = rhi_pipeline_make(&desc);
    const float vertices[] = {
        16, 20, 0, 0, 0.25f, 0.125f, 0.125f, 0.5f,
        112, 20, 1, 0, 0.25f, 0.125f, 0.125f, 0.5f,
        112, 108, 1, 1, 0.25f, 0.125f, 0.125f, 0.5f,
        16, 108, 0, 1, 0.25f, 0.125f, 0.125f, 0.5f,
    };
    const float zero_vertices[] = {
        16, 20, 0, 0, 0, 0, 0, 0, 112, 20, 1, 0, 0, 0, 0, 0,
        112, 108, 1, 1, 0, 0, 0, 0, 16, 108, 0, 1, 0, 0, 0, 0,
    };
    const unsigned indices[] = {0, 1, 2, 0, 2, 3};
    float nonindexed_vertices[6 * 8];
    for (size_t i = 0; i < 6; ++i)
        std::memcpy(nonindexed_vertices + i * 8, vertices + indices[i] * 8, 8 * sizeof(float));
    rhi_geometry_t quad = rhi_geometry_make(&layout, vertices, 4, indices, 6);
    rhi_geometry_t nonindexed_quad = rhi_geometry_make(&layout, nonindexed_vertices, 6, nullptr, 0);
    rhi_geometry_t zero_quad = rhi_geometry_make(&layout, zero_vertices, 4, indices, 6);
    std::array<unsigned char, 8 * 8 * 4> pixels = {};
    for (int y = 0; y < 8; ++y)
        for (int x = 0; x < 8; ++x) {
            const size_t p = ((size_t)y * 8 + x) * 4;
            pixels[p] = y < 4 ? 220 : 60; pixels[p + 1] = x < 4 ? 180 : 40;
            pixels[p + 2] = (x + y) % 2 ? 80 : 160; pixels[p + 3] = 128;
        }
    rhi_texture_t upload = rhi_texture_make(8, 8, RHI_FMT_RGBA8, RHI_FILTER_LINEAR, RHI_WRAP_CLAMP, pixels.data());
    rhi_target_t source_target = rhi_target_make(8, 8, RHI_FMT_RGBA8, 0);
    std::array<rhi_target_t, sizeof names / sizeof names[0]> outputs = {};
    for (rhi_target_t &out : outputs) out = rhi_target_make(width, height, RHI_FMT_RGBA8, 0);
    bool ok = check(research.id && copy.id && quad.vao && nonindexed_quad.vao && zero_quad.vao && upload.id && source_target.fbo &&
                    std::all_of(outputs.begin(), outputs.end(), [](const rhi_target_t &t) { return t.fbo != 0; }),
                    "research UI resources were not created");
    if (ok) ok = check(rhi_frame_begin(window_w, window_h, 0, 0, 0) == RHI_FRAME_READY,
                       "research UI frame did not begin");
    if (ok) {
        rhi_target_begin(&source_target, 0, 0, 0);
        rhi_pipeline_bind(&copy);
        rhi_set_i1(rhi_uniform(&copy, "u_src"), 0);
        rhi_texture_bind(0, &upload);
        rhi_draw(&triangle, 0);
        for (size_t mode = 0; mode < outputs.size(); ++mode) {
            rhi_target_begin(&outputs[mode], 0.08f, 0.12f, 0.18f);
            rhi_pipeline_bind(&research);
            rhi_set_f2(rhi_uniform(&research, "u_screen"), width, height);
            rhi_set_f2(rhi_uniform(&research, "u_translate"), mode == translated ? 8.f : 0.f,
                       mode == translated ? -12.f : 0.f);
            const int slot = mode == reslot ? 7 : 0;
            rhi_set_i1(rhi_uniform(&research, "u_texture"), slot);
            rhi_texture_bind(slot, mode == target ? &source_target.color : &upload);
            if (mode == scissored) rhi_scissor(32, 32, 32, 32);
            if (mode == empty) rhi_scissor(0, 0, 0, 32);
            if (mode == empty_height) rhi_scissor(0, 0, 32, 0);
            if (mode == outside) rhi_scissor(width + 10, 0, 32, 32);
            rhi_draw(mode == transparent ? &zero_quad : &quad, 0);
            if (mode == empty || mode == empty_height || mode == outside) rhi_draw(&nonindexed_quad, 0);
            if (mode == scissored || mode == empty || mode == empty_height || mode == outside) rhi_scissor_off();
        }
        rhi_backbuffer(window_w, window_h);
        ok = check(rhi_frame_end() == RHI_FRAME_READY, "research UI frame did not present");
    }
    for (size_t mode = 0; mode < outputs.size() && ok; ++mode) {
        std::vector<unsigned char> capture((size_t)width * height * 4);
        ok = read_target(backend, outputs[mode], RHI_FMT_RGBA8, capture) &&
             save(prefix + "-research-" + names[mode] + ".rgba", capture);
    }
    for (rhi_target_t &out : outputs) if (out.fbo) rhi_target_free(&out);
    if (source_target.fbo) rhi_target_free(&source_target);
    if (upload.id) rhi_texture_destroy(&upload);
    if (zero_quad.vao) rhi_geometry_free(&zero_quad);
    if (nonindexed_quad.vao) rhi_geometry_free(&nonindexed_quad);
    if (quad.vao) rhi_geometry_free(&quad);
    if (copy.id) rhi_pipeline_destroy(&copy);
    if (research.id) rhi_pipeline_destroy(&research);
    return check(rhi_check_errors("experimental research UI") == 0, "research UI reported RHI errors") && ok;
}

bool render_anisotropy(const char *backend, const std::string &prefix, rhi_geometry_t &triangle,
                       int window_w, int window_h) {
    constexpr int width = 128, height = 128, strip_height = 16;
    enum Mode : size_t { mip_off, mip_existing_on, mip_new_on, linear_on, linear_off, mip_off_again };
    const char *names[] = {"mip-off", "mip-existing-on", "mip-new-on", "linear-on", "linear-off", "mip-off-again"};
    const rhi_attr_t attrs[] = {{"a_pos", 0, 2, 0, 0}};
    const rhi_layout_t layout = {attrs, 1, {2 * (int)sizeof(float), 0}};
    const char *uniforms[] = {"u_src", nullptr};
    rhi_pipeline_desc_t desc = {};
    desc.vs = shader_source("common/fullscreen.vert"); desc.fs = shader_source("terrain/rgba_copy_probe.frag");
    desc.layout = &layout; desc.uniforms = uniforms;
    rhi_pipeline_t copy = rhi_pipeline_make(&desc);
    std::vector<unsigned char> stripes((size_t)width * height * 4);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            const size_t p = ((size_t)y * width + x) * 4;
            stripes[p] = stripes[p + 1] = stripes[p + 2] = x % 2 ? 255 : 0;
            stripes[p + 3] = 255;
        }
    const float initial = rhi_anisotropy(), maximum = rhi_anisotropy_max();
    const float high = std::min(8.f, maximum);
    rhi_set_anisotropy(1.f);
    rhi_texture_t old_mip = rhi_texture_make(width, height, RHI_FMT_RGBA8, RHI_FILTER_MIPMAP,
                                              RHI_WRAP_CLAMP, stripes.data());
    rhi_texture_t linear = rhi_texture_make(width, height, RHI_FMT_RGBA8, RHI_FILTER_LINEAR,
                                             RHI_WRAP_CLAMP, stripes.data());
    rhi_texture_t new_mip = {};
    std::array<rhi_target_t, sizeof names / sizeof names[0]> outputs = {};
    for (rhi_target_t &out : outputs) out = rhi_target_make(width, height, RHI_FMT_RGBA8, 0);
    bool ok = check(copy.id && old_mip.id && linear.id && maximum >= 1.f && initial >= 1.f && initial <= maximum &&
                    std::all_of(outputs.begin(), outputs.end(), [](const rhi_target_t &t) { return t.fbo != 0; }),
                    "anisotropy resources or capabilities are invalid");
    if (ok && std::strcmp(backend, "gl")) {
        rhi_set_anisotropy(std::numeric_limits<float>::quiet_NaN());
        ok = check(rhi_anisotropy() == 1.f && rhi_check_errors("invalid anisotropy") == 1,
                   "invalid anisotropy did not preserve the previous setting") && ok;
    }
    if (ok) ok = check(rhi_frame_begin(window_w, window_h, 0, 0, 0) == RHI_FRAME_READY,
                       "anisotropy frame did not begin");
    if (ok) {
        for (size_t mode = 0; mode < outputs.size() && ok; ++mode) {
            if (mode == mip_existing_on) rhi_set_anisotropy(high);
            if (mode == mip_new_on)
                new_mip = rhi_texture_make(width, height, RHI_FMT_RGBA8, RHI_FILTER_MIPMAP,
                                           RHI_WRAP_CLAMP, stripes.data());
            if (mode == linear_off) rhi_set_anisotropy(1.f);
            ok = check((mode != mip_new_on || new_mip.id) &&
                       rhi_anisotropy() == (mode >= mip_existing_on && mode < linear_off ? high : 1.f),
                       "anisotropy setting or in-frame texture creation failed") && ok;
            if (!ok) break;
            rhi_target_begin(&outputs[mode], 0, 0, 0);
            rhi_viewport(0, 0, width, strip_height);
            rhi_pipeline_bind(&copy);
            rhi_set_i1(rhi_uniform(&copy, "u_src"), 0);
            rhi_texture_bind(0, mode == mip_new_on ? &new_mip :
                                mode == linear_on || mode == linear_off ? &linear : &old_mip);
            rhi_draw(&triangle, 0);
        }
        if (old_mip.id) rhi_texture_destroy(&old_mip);
        if (new_mip.id) rhi_texture_destroy(&new_mip);
        rhi_set_anisotropy(initial);
        rhi_backbuffer(window_w, window_h);
        ok = check(rhi_frame_end() == RHI_FRAME_READY, "anisotropy frame did not present") && ok;
    }
    for (size_t mode = 0; mode < outputs.size() && ok; ++mode) {
        std::vector<unsigned char> capture((size_t)width * height * 4);
        ok = read_target(backend, outputs[mode], RHI_FMT_RGBA8, capture) &&
             save(prefix + "-aniso-" + names[mode] + ".rgba", capture);
    }
    if (ok) {
        const float capabilities[] = {initial, maximum};
        std::vector<unsigned char> data(sizeof capabilities);
        std::memcpy(data.data(), capabilities, data.size());
        ok = save(prefix + "-aniso-capabilities.bin", data);
    }
    if (ok) {
        ok = check(rhi_frame_begin(window_w, window_h, 0, 0, 0) == RHI_FRAME_READY,
                   "anisotropy retirement frame did not begin");
        if (ok) ok = check(rhi_frame_end() == RHI_FRAME_READY, "anisotropy retirement frame did not present");
    }
    for (rhi_target_t &out : outputs) if (out.fbo) rhi_target_free(&out);
    if (old_mip.id) rhi_texture_destroy(&old_mip);
    if (new_mip.id) rhi_texture_destroy(&new_mip);
    if (linear.id) rhi_texture_destroy(&linear);
    if (copy.id) rhi_pipeline_destroy(&copy);
    return check(rhi_check_errors("experimental anisotropy") == 0, "anisotropy reported RHI errors") && ok;
}

bool render_tessellation(const char *backend, const std::string &prefix, int window_w, int window_h) {
    constexpr int size = 128;
    const rhi_attr_t attrs[] = {{"a_pos", 0, 2, 0, 0}};
    const rhi_layout_t layout = {attrs, 1, {2 * (int)sizeof(float), 0}};
    std::vector<unsigned char> pixels(8 * 8 * 4);
    for (int y = 0; y < 8; ++y)
        for (int x = 0; x < 8; ++x) {
            size_t i = (size_t)(y * 8 + x) * 4;
            pixels[i] = (unsigned char)(y * 28 + x * 3);
            pixels[i + 3] = 255;
        }
    for (int points : {3, 4}) {
        rhi_pipeline_desc_t desc = {};
        desc.vs = shader_source("tests/tess.vert");
        desc.fs = shader_source("tests/tess.frag");
        desc.tcs = shader_source(points == 3 ? "tests/tess_tri.tesc" : "tests/tess_quad.tesc");
        desc.tes = shader_source(points == 3 ? "tests/tess_tri.tese" : "tests/tess_quad.tese");
        desc.layout = &layout; desc.patch_verts = points; desc.depth_test = desc.depth_write = 1;
        rhi_pipeline_t pipeline = rhi_pipeline_make(&desc);
        const float triangle[] = {-0.8f, -0.75f, 0.75f, -0.65f, -0.15f, 0.75f};
        const float quad[] = {-0.8f, -0.75f, 0.75f, -0.65f, 0.65f, 0.75f, -0.7f, 0.65f};
        const unsigned indices[] = {0, 1, 2, 3};
        rhi_geometry_t geometry = rhi_geometry_make(&layout, points == 3 ? triangle : quad, points, nullptr, 0);
        rhi_geometry_t indexed = rhi_geometry_make(&layout, points == 3 ? triangle : quad, points, indices, points);
        rhi_texture_t texture = rhi_texture_make(8, 8, RHI_FMT_RGBA8, RHI_FILTER_LINEAR,
                                                RHI_WRAP_CLAMP, pixels.data());
        rhi_target_t height = rhi_target_make(8, 8, RHI_FMT_RGBA8, 0);
        if (height.fbo) rhi_texture_update(&height.color, pixels.data());
        std::array<rhi_target_t, 6> targets = {};
        for (auto &target : targets) target = rhi_target_make(size, size, RHI_FMT_RGBA8, 1);
        bool ok = check(pipeline.id && pipeline.patches == points && geometry.vao && indexed.vao && texture.id &&
                        height.fbo && std::all_of(targets.begin(), targets.end(),
                            [](const rhi_target_t &target) { return target.fbo != 0; }),
                        "tessellation resources were not created");
        if (ok) ok = check(rhi_frame_begin(window_w, window_h, 0, 0, 0) == RHI_FRAME_READY,
                           "tessellation frame did not begin");
        if (ok) {
            for (size_t mode = 0; mode < targets.size(); ++mode) {
                rhi_target_begin(&targets[mode], 0, 0, 0);
                rhi_pipeline_bind(&pipeline);
                rhi_set_f1(rhi_uniform(&pipeline, "u_scale"), 1.f);
                rhi_set_f1(rhi_uniform(&pipeline, "u_level"), mode == 0 ? 1.f : 7.f);
                rhi_set_f1(rhi_uniform(&pipeline, "u_bend"), mode == 1 ? 0.f : 0.2f);
                rhi_set_i1(rhi_uniform(&pipeline, "u_height"), mode == 4 ? 3 : 1);
                rhi_texture_bind(mode == 4 ? 3 : 1, mode == 3 || mode == 4 ? &height.color : &texture);
                rhi_draw(mode == 5 ? &indexed : &geometry, 0);
            }
            rhi_backbuffer(window_w, window_h);
            rhi_geometry_free(&geometry); rhi_geometry_free(&indexed);
            rhi_texture_destroy(&texture); rhi_target_free(&height);
            rhi_pipeline_destroy(&pipeline);
            ok = check(rhi_frame_end() == RHI_FRAME_READY &&
                       rhi_check_errors("tessellation draw and retirement") == 0,
                       "tessellation draw, submit or deferred retirement failed") && ok;
        }
        for (size_t mode = 0; mode < targets.size() && ok; ++mode) {
            std::vector<unsigned char> color((size_t)size * size * 4);
            std::vector<float> depth((size_t)size * size);
            ok = read_target(backend, targets[mode], RHI_FMT_RGBA8, color);
            rhi_read_depth(&targets[mode], depth.data());
            for (int y = 0; y < size / 2; ++y)
                for (int x = 0; x < size; ++x)
                    std::swap(depth[(size_t)y * size + x], depth[(size_t)(size - 1 - y) * size + x]);
            std::vector<unsigned char> depth_bytes(depth.size() * sizeof(float));
            std::memcpy(depth_bytes.data(), depth.data(), depth_bytes.size());
            const std::string name = prefix + "-tess-" + std::to_string(points) + "-" + std::to_string(mode);
            ok = save(name + ".rgba", color) && save(name + ".f32", depth_bytes) && ok;
        }
        for (auto &target : targets) if (target.fbo) rhi_target_free(&target);
        if (pipeline.id) rhi_pipeline_destroy(&pipeline);
        if (geometry.vao) rhi_geometry_free(&geometry);
        if (indexed.vao) rhi_geometry_free(&indexed);
        if (texture.id) rhi_texture_destroy(&texture);
        if (height.fbo) rhi_target_free(&height);
        if (!ok) return false;
    }
    return check(rhi_check_errors("tessellation probe") == 0, "tessellation probe reported errors");
}

} // namespace

int main(int argc, char **argv) {
    if ((argc != 3 && (argc != 4 || (std::strcmp(argv[3], "--anisotropy-only") &&
                                                   std::strcmp(argv[3], "--tessellation-only")))) ||
        (std::strcmp(argv[1], "gl") && std::strcmp(argv[1], "vulkan") &&
                      std::strcmp(argv[1], "dx12"))) {
        std::fprintf(stderr, "expected backend (gl, vulkan or dx12), capture prefix and optional --anisotropy-only\n");
        return 2;
    }
    const char *backend = argv[1];
    mare::platform::WindowDesc desc;
    desc.title = "Mare experimental wake shader smoke";
    desc.width = 320; desc.height = 240; desc.no_client_api = std::strcmp(backend, "gl") != 0;
    if (argc == 4 && !std::strcmp(argv[3], "--tessellation-only")) {
        desc.gl_major = 4;
        desc.gl_minor = 0;
    }
    std::unique_ptr<mare::platform::Window> window = mare::platform::create_window(desc);
    if (!check((bool)window, "wake test window creation failed")) return 2;
    rhi_register_backends();
    rhi_select(backend);
    if (!std::strcmp(backend, "gl")) {
        window->make_current();
        if (!check(rhi_gl_load() != 0, "OpenGL entry-point loading failed")) return 2;
    }
    rhi_set_native_window(window->native_window_handle(), window->native_instance_handle());
    rhi_init();
    bool ok = check(rhi_gameplay_supported() == 1,
                    "a backend built with every native game pass must report full gameplay support");
    const rhi_attr_t attrs[] = {{"a_pos", 0, 2, 0, 0}};
    const rhi_layout_t layout = {attrs, 1, {2 * (int)sizeof(float), 0}};
    if (argc == 4 && !std::strcmp(argv[3], "--tessellation-only")) {
        int width = 0, height = 0;
        window->framebuffer_size(&width, &height);
        ok = check(width > 0 && height > 0, "tessellation window has no framebuffer") && ok;
        if (ok) ok = render_tessellation(backend, argv[2], width, height);
        const float vertices[] = {-1, -1, 3, -1, -1, 3};
        rhi_geometry_t triangle = rhi_geometry_make(&layout, vertices, 3, nullptr, 0);
        const char *copy_uniforms[] = {"u_fade", "u_src", "u_texel", "u_offset", nullptr};
        rhi_pipeline_desc_t copy_desc = {};
        copy_desc.vs = shader_source("common/fullscreen.vert");
        copy_desc.fs = shader_source("fx/wake_decay.frag");
        copy_desc.layout = &layout; copy_desc.uniforms = copy_uniforms;
        rhi_pipeline_t copy = rhi_pipeline_make(&copy_desc);
        ok = check(triangle.vao && copy.id, "tessellation scene copy resources were not created") && ok;
        if (ok) ok = render_sea_detail(backend, argv[2], copy, triangle, width, height, true);
        if (ok) ok = render_terrain_grid(backend, argv[2], copy, triangle, width, height, true);
        if (ok) ok = render_mesh_surface(backend, argv[2], width, height, true);
        if (triangle.vao) rhi_geometry_free(&triangle);
        if (copy.id) rhi_pipeline_destroy(&copy);
        if (!std::strcmp(backend, "dx12") && std::getenv("MARE_DX12_DEBUG"))
            ok = check(mare::engine::rhi::dx12_debug_errors() == 0, "DX12 tessellation validation failed") && ok;
        rhi_shutdown();
        return ok ? 0 : 1;
    }
    if (argc == 4) {
        const float vertices[] = {-1, -1, 3, -1, -1, 3};
        rhi_geometry_t triangle = rhi_geometry_make(&layout, vertices, 3, nullptr, 0);
        int width = 0, height = 0;
        window->framebuffer_size(&width, &height);
        ok = check(triangle.vao && width > 0 && height > 0, "anisotropy fixture creation failed") && ok;
        if (ok) ok = render_anisotropy(backend, argv[2], triangle, width, height);
        if (triangle.vao) rhi_geometry_free(&triangle);
        if (!std::strcmp(backend, "dx12") && std::getenv("MARE_DX12_DEBUG"))
            ok = check(mare::engine::rhi::dx12_debug_errors() == 0, "DX12 anisotropy validation reported errors") && ok;
        rhi_shutdown();
        return ok ? 0 : 1;
    }
    const char *uniforms[] = {"u_rect", "u_quad", "u_ship", "u_wave_scale", nullptr};
    rhi_pipeline_desc_t shader = {};
    shader.vs = shader_source("fx/wake_stamp.vert");
    shader.fs = shader_source("fx/wake_stamp.frag");
    shader.layout = &layout; shader.uniforms = uniforms; shader.blend = RHI_BLEND_MAX;
    rhi_pipeline_t pipeline = rhi_pipeline_make(&shader);
    ok = check(pipeline.id != 0, "real wake shader pipeline creation failed") && ok;
    if (pipeline.id && std::strcmp(backend, "gl")) {
        shader.blend = RHI_BLEND_ALPHA;
        const rhi_pipeline_t wrong_blend = rhi_pipeline_make(&shader);
        ok = check(!wrong_blend.id && rhi_check_errors("invalid wake blend") == 1,
                   "incompatible wake blend was not rejected") && ok;
        shader.blend = RHI_BLEND_MAX;
        const char *vertex = shader.vs;
        const std::string changed_vertex = std::string(vertex) + "\n// changed";
        shader.vs = changed_vertex.c_str();
        const rhi_pipeline_t stale = rhi_pipeline_make(&shader);
        ok = check(!stale.id && rhi_check_errors("stale wake shader") == 1,
                   "changed wake shader source was not rejected") && ok;
        shader.vs = vertex;
        rhi_pipeline_bind(&pipeline);
        rhi_set_f1(rhi_uniform(&pipeline, "u_rect"), 1.f);
        ok = check(rhi_check_errors("invalid wake uniform type") == 1,
                   "incompatible wake uniform type was not rejected") && ok;
        rhi_set_f4(-1, 0, 0, 0, 0);
        ok = check(rhi_check_errors("inactive wake uniform") == 0, "inactive uniform was not ignored") && ok;
    }
    const float vertices[] = {-1, -1, 1, -1, 1, 1, -1, -1, 1, 1, -1, 1};
    rhi_geometry_t geometry = rhi_geometry_make(&layout, vertices, 6, nullptr, 0);
    ok = check(geometry.vao != 0, "wake geometry creation failed") && ok;
    const char *decay_uniforms[] = {"u_fade", "u_src", "u_texel", "u_offset", nullptr};
    rhi_pipeline_desc_t decay_desc = {};
    decay_desc.vs = shader_source("common/fullscreen.vert");
    decay_desc.fs = shader_source("fx/wake_decay.frag");
    decay_desc.layout = &layout; decay_desc.uniforms = decay_uniforms; decay_desc.blend = RHI_BLEND_NONE;
    rhi_pipeline_t decay = rhi_pipeline_make(&decay_desc);
    ok = check(decay.id != 0, "real wake decay pipeline creation failed") && ok;
    if (decay.id && std::strcmp(backend, "gl")) {
        decay_desc.blend = RHI_BLEND_ALPHA;
        const rhi_pipeline_t wrong_blend = rhi_pipeline_make(&decay_desc);
        ok = check(!wrong_blend.id && rhi_check_errors("invalid wake decay blend") == 1,
                   "incompatible wake decay blend was not rejected") && ok;
        rhi_pipeline_bind(&decay);
        rhi_set_i1(rhi_uniform(&decay, "u_fade"), 0);
        ok = check(rhi_check_errors("invalid wake decay uniform type") == 1,
                   "incompatible wake decay uniform type was not rejected") && ok;
    }
    const float triangle_vertices[] = {-1, -1, 3, -1, -1, 3};
    rhi_geometry_t triangle = rhi_geometry_make(&layout, triangle_vertices, 3, nullptr, 0);
    ok = check(triangle.vao != 0, "wake decay geometry creation failed") && ok;
    int width = 0, height = 0;
    window->framebuffer_size(&width, &height);
    ok = check(width > 0 && height > 0, "invalid wake window dimensions") && ok;
    const char *names[] = {"clear", "first", "second", "combined", "stationary"};
    for (rhi_format_t format : {RHI_FMT_RGBA8, RHI_FMT_RGBA16F}) {
        int cached_buffers = 0;
        for (int mode = 0; mode < 5 && ok; ++mode) {
            std::string path = std::string(argv[2]) + (format == RHI_FMT_RGBA8 ? "-rgba8-" : "-rgba16f-") +
                               names[mode] + ".bin";
            ok = render(backend, path, pipeline, geometry, format, mode, width, height);
            if (ok && std::strcmp(backend, "gl") && mode == 1) {
                cached_buffers = rhi_memory().nbuffers;
                ok = check(rhi_frame_begin(width, height, 0, 0, 0) == RHI_FRAME_READY &&
                           rhi_frame_end() == RHI_FRAME_READY &&
                           rhi_frame_begin(width, height, 0, 0, 0) == RHI_FRAME_READY &&
                           rhi_frame_end() == RHI_FRAME_READY &&
                           rhi_memory().nbuffers == cached_buffers &&
                           rhi_check_errors("native draw cache retirement") == 0,
                           "native backend did not retain the completed draw buffer") && ok;
            } else if (ok && std::strcmp(backend, "gl") && mode == 2) {
                ok = check(rhi_memory().nbuffers == cached_buffers,
                           "native backend did not reuse the completed draw buffer") && ok;
            }
        }
        if (ok) {
            const std::string prefix = std::string(argv[2]) + (format == RHI_FMT_RGBA8 ? "-rgba8" : "-rgba16f");
            ok = render_decay(backend, prefix, decay, triangle, format, width, height);
            if (ok) ok = render_history(backend, prefix, pipeline, decay, geometry, triangle, format, width, height);
        }
    }
    if (ok) ok = render_icons(backend, argv[2], width, height);
    if (ok) ok = render_depth_state(backend, argv[2], pipeline, geometry, width, height);
    if (ok) ok = render_tonemap(backend, argv[2], decay, triangle, width, height);
    if (ok) ok = render_puff(backend, argv[2], width, height);
    if (ok) ok = render_mesh_smoke(backend, argv[2], width, height);
    if (ok) ok = render_mesh_surface(backend, argv[2], width, height);
    if (ok) ok = render_rope(backend, argv[2], width, height);
    if (ok) ok = render_shadow_caster(backend, argv[2], width, height);
    if (ok) ok = render_sea_detail(backend, argv[2], decay, triangle, width, height);
    if (ok) ok = render_terrain_hash(backend, triangle, width, height);
    if (ok) ok = render_terrain_grid(backend, argv[2], decay, triangle, width, height);
    if (ok) ok = render_sky(backend, argv[2], triangle, width, height);
    if (ok) ok = render_hdr_filters(backend, argv[2], triangle, width, height);
    if (ok) ok = render_remaining_passes(backend, argv[2], triangle, width, height);
    if (ok) ok = render_research_ui(backend, argv[2], triangle, width, height);
    if (ok) ok = render_anisotropy(backend, argv[2], triangle, width, height);
    if (triangle.vao) rhi_geometry_free(&triangle);
    if (decay.id) rhi_pipeline_destroy(&decay);
    if (geometry.vao) rhi_geometry_free(&geometry);
    if (pipeline.id) rhi_pipeline_destroy(&pipeline);
    if (!std::strcmp(backend, "dx12") && std::getenv("MARE_DX12_DEBUG"))
        ok = check(mare::engine::rhi::dx12_debug_errors() == 0, "DX12 wake validation reported errors") && ok;
    if (ok && !std::strcmp(backend, "vulkan") && std::getenv("MARE_TEST_NATIVE_COMPARE_VULKAN_BACKBUFFER")) {
        std::vector<unsigned char> pixels((size_t)width * height * 4, 17);
        ok = check(rhi_frame_begin(width, height, 0, 0, 0) == RHI_FRAME_READY &&
                   mare::engine::rhi::vulkan_backbuffer_capture_record() == 1 &&
                   mare::engine::rhi::vulkan_backbuffer_submit_failure_probe() == 1 &&
                   rhi_check_errors("expected Vulkan probe submission failure") == 1,
                   "Vulkan probe submission failure was not reported") && ok;
        ok = check(!mare::engine::rhi::vulkan_backbuffer_capture_read(pixels.data(), pixels.size()) &&
                   std::all_of(pixels.begin(), pixels.end(), [](unsigned char p) { return p == 17; }) &&
                   rhi_check_errors("expected failed Vulkan probe read") == 1,
                   "Vulkan failed submission exposed probe output") && ok;
        ok = check(mare::engine::rhi::vulkan_shutdown_wait_failure_probe() == 1 &&
                   rhi_check_errors("expected Vulkan probe shutdown failure") == 1,
                   "Vulkan failed shutdown did not retain the probe") && ok;
        if (ok) ok = check(rhi_shutdown_checked() != 0, "Vulkan probe shutdown retry failed");
        else rhi_shutdown();
        if (ok) {
            rhi_init();
            ok = check(rhi_frame_begin(width, height, 0, 0, 0) == RHI_FRAME_READY &&
                       mare::engine::rhi::vulkan_backbuffer_capture_record() == 1 &&
                       rhi_frame_end() == RHI_FRAME_READY &&
                       mare::engine::rhi::vulkan_backbuffer_wait_failure_probe() == 1 &&
                       rhi_check_errors("expected Vulkan probe wait failure") == 1,
                       "Vulkan probe wait failure was not reported") && ok;
            ok = check(mare::engine::rhi::vulkan_shutdown_wait_failure_probe() == 1 &&
                       rhi_check_errors("expected Vulkan probe wait shutdown failure") == 1,
                       "Vulkan failed shutdown did not retain the submitted probe") && ok;
        }
        if (ok) ok = check(rhi_shutdown_checked() != 0, "Vulkan probe wait shutdown retry failed");
        else rhi_shutdown();
        if (ok) {
            rhi_init();
            ok = check(rhi_frame_begin(width, height, 0, 0, 0) == RHI_FRAME_READY &&
                       rhi_frame_end() == RHI_FRAME_READY &&
                       rhi_check_errors("after Vulkan probe shutdown retry") == 0,
                       "Vulkan did not recover after probe shutdown retry") && ok;
        }
    }
#ifdef _WIN32
    if (ok && !std::strcmp(backend, "dx12")) {
        ok = test_dx12_backbuffer_resize(*window, width, height);
        window->framebuffer_size(&width, &height);
    }
#endif
    if (ok && !std::strcmp(backend, "dx12")) {
        std::vector<unsigned char> pixels((size_t)width * height * 4, 17);
        ok = check(rhi_frame_begin(width, height, 0, 0, 0) == RHI_FRAME_READY &&
                   mare::engine::rhi::dx12_backbuffer_capture_record() == 1,
                   "DX12 failure probe could not record backbuffer") && ok;
        if (ok) {
            ok = check(mare::engine::rhi::dx12_signal_failure_probe() == 1 &&
                       rhi_check_errors("expected probe submission failure") == 1,
                       "DX12 probe submission failure was not reported") && ok;
            ok = check(!mare::engine::rhi::dx12_backbuffer_capture_read(pixels.data(), pixels.size()) &&
                       std::all_of(pixels.begin(), pixels.end(), [](unsigned char p) { return p == 17; }) &&
                       rhi_check_errors("expected failed probe read") == 1,
                       "DX12 failed submission exposed probe output") && ok;
            ok = check(mare::engine::rhi::dx12_shutdown_wait_failure_probe() == 1 &&
                       rhi_check_errors("expected probe shutdown failure") == 1,
                       "DX12 failed shutdown did not retain the probe") && ok;
        }
        if (ok) ok = check(rhi_shutdown_checked() != 0, "DX12 probe shutdown retry failed");
        else rhi_shutdown();
        if (ok) {
            rhi_init();
            ok = check(rhi_frame_begin(width, height, 0, 0, 0) == RHI_FRAME_READY &&
                       rhi_frame_end() == RHI_FRAME_READY &&
                       rhi_check_errors("after probe shutdown retry") == 0,
                       "DX12 did not recover after probe shutdown retry") && ok;
        }
        if (ok) {
            ok = check(rhi_frame_begin(width, height, 0, 0, 0) == RHI_FRAME_READY &&
                       mare::engine::rhi::dx12_backbuffer_capture_record() == 1 &&
                       rhi_frame_end() == RHI_FRAME_READY &&
                       mare::engine::rhi::dx12_backbuffer_wait_failure_probe() == 1 &&
                       rhi_check_errors("expected probe wait failure") == 1,
                       "DX12 probe read did not preserve output on simulated wait failure") && ok;
            ok = check(mare::engine::rhi::dx12_shutdown_wait_failure_probe() == 1 &&
                       rhi_check_errors("expected probe wait shutdown failure") == 1,
                       "DX12 failed shutdown did not retain the submitted probe") && ok;
        }
        if (ok) ok = check(rhi_shutdown_checked() != 0, "DX12 probe wait shutdown retry failed");
        else rhi_shutdown();
        if (ok) {
            rhi_init();
            ok = check(rhi_frame_begin(width, height, 0, 0, 0) == RHI_FRAME_READY &&
                       rhi_frame_end() == RHI_FRAME_READY &&
                       rhi_check_errors("after probe wait shutdown retry") == 0,
                       "DX12 did not recover after probe wait shutdown retry") && ok;
        }
    }
    rhi_shutdown();
    if (std::strcmp(backend, "gl")) {
        const rhi_mem_t remaining = rhi_memory();
        ok = check(remaining.buffers == 0 && remaining.nbuffers == 0 &&
                   remaining.textures == 0 && remaining.ntextures == 0 && remaining.targets == 0,
                   "native draw resources remained after shutdown") && ok;
    }
    if (ok) std::printf("%s real wake shader render and readback passed\n", backend);
    return ok ? 0 : 1;
}
