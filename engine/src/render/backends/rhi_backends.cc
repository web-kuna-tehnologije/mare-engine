// Handing the game's backends to the engine's registry (0.23.5).
//
// The engine owns the RHI interface, the device registry and the resources; it names no
// backend. The game owns the three devices it can build - GL through the framework's loader,
// Vulkan and DX12 against the SDKs its CMake finds - and registers them here, once, before
// anything draws. Registration order is the fallback order: GL first, so a build that asks for
// nothing gets what it always had.

#include "rhi_backends.h"

extern "C" {
#include "core/diag.h"
}

extern "C" void rhi_register_backends(void) {
    using namespace mare::engine::rhi;
    register_device("gl", &gl_device());
    register_device("vulkan", &vulkan_device());
    register_device("dx12", &dx12_device());
    LOG_DEBUG("rhi", "%d render backend(s) registered", device_count());
}
