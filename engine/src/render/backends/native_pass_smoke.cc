#include "platform/platform.hh"
#include "render/rhi.h"
#include "render/backends/rhi_backends.h"

#include <cstdio>
#include <cstring>
#include <memory>

int main(int argc, char **argv) {
    const char *backend = argc > 1 ? argv[1] : "vulkan";
    mare::platform::WindowDesc desc;
    desc.title = "Mare native RHI smoke test";
    desc.width = 640;
    desc.height = 360;
    desc.no_client_api = true;
    std::unique_ptr<mare::platform::Window> window = mare::platform::create_window(desc);
    if (!window) {
        std::fprintf(stderr, "window creation failed\n");
        return 2;
    }

    rhi_register_backends();
    rhi_select(backend);
    rhi_set_native_window(window->native_window_handle(), window->native_instance_handle());
    rhi_init();

    int result = 0;
    const char *info = rhi_info();
    std::printf("%s\n", info ? info : "(no backend info)");
    if (!info || std::strstr(info, "unavailable")) {
        result = 3;
    } else {
        rhi_pipeline_desc_t pipeline = {};
        if (rhi_pipeline_make(&pipeline).id != 0 ||
            rhi_texture_make(1, 1, RHI_FMT_RGBA8, RHI_FILTER_NEAREST, RHI_WRAP_CLAMP, nullptr).id != 0) {
            std::fprintf(stderr, "unsupported game resources returned successful handles\n");
            result = 4;
        }
        for (int i = 0; i < 6 && result == 0 && !window->should_close(); ++i) {
            window->poll();
            int w = 0, h = 0;
            window->framebuffer_size(&w, &h);
            rhi_frame_begin(w, h, 0.02f, 0.03f, 0.05f);
        }
        info = rhi_info();
        std::printf("after frames: %s\n", info ? info : "(no backend info)");
        if (!info || std::strstr(info, "unavailable")) result = 5;
    }

    rhi_shutdown();
    window.reset();
    return result;
}
