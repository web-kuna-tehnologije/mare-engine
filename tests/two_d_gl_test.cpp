#include "2d/scene2d.hh"
#include "platform/platform.hh"
#include "render/backends/rhi_backends.h"
#include <cstdio>

int main() {
    mare::platform::WindowDesc desc;
    desc.width = 64; desc.height = 64; desc.visible = false;
    auto window = mare::platform::create_window(desc);
    if (!window) { std::fprintf(stderr, "Cannot create a graphics test window\n"); return 1; }
    window->make_current();
    if (!rhi_gl_load()) { std::fprintf(stderr, "Cannot load OpenGL\n"); return 1; }
    rhi_register_backends();
    rhi_select("gl");
    rhi_init();
    int w = 0, h = 0;
    window->framebuffer_size(&w, &h);
    if (w < 16 || h < 16) { std::fprintf(stderr, "Framebuffer too small\n"); return 1; }
    const unsigned char red[] = { 255, 0, 0, 255 };
    auto texture = rhi_texture_make(1, 1, RHI_FMT_RGBA8, RHI_FILTER_NEAREST, RHI_WRAP_CLAMP, red);
    {
        mare::two_d::Renderer renderer;
        mare::two_d::Sprite sprite;
        sprite.bounds = { 0, 0, 32, 32 };
        rhi_frame_begin(w, h, 0, 0, 0);
        renderer.draw(sprite, texture, { 0, 0, 64, 64 });
        unsigned char inside[4] = {}, outside[4] = {};
        rhi_read_pixels(w / 4, h * 3 / 4, 1, 1, inside);
        rhi_read_pixels(w * 3 / 4, h / 4, 1, 1, outside);
        if (inside[0] < 200 || inside[1] > 10 || outside[0] > 10) {
            std::fprintf(stderr, "Unexpected pixels: inside %u,%u,%u; outside %u,%u,%u\n",
                         inside[0], inside[1], inside[2], outside[0], outside[1], outside[2]);
            return 1;
        }
    }
    rhi_texture_destroy(&texture);
    return rhi_check_errors("two_d_gl_test") ? 1 : 0;
}
