# mare_engine - the core (docs/ENGINE_CORE.md, docs/archive/REWORK_AUDIT.md)
#
# What is in it is what carries no game state: measured before the split, none of these files
# mentions `G.`, game_t, sim/ or world/. The include root is engine/src, so a caller writes
# #include "core/diag.h", "assets/asset.h", "runtime/engine_context.hh", "platform/platform.hh".
#
#   core/      diagnostics, logging, the job system (WorkerPool), math, util   -> mare::core
#   assets/    descriptors, registry, glTF import, LOD ladders, normalisation  -> mare::assets
#   runtime/   EngineContext, the entity seam, the scene graph, the shader registry             -> mare::runtime
#   platform/  the OS surface (sys) and the window/input interface             -> mare::platform
#   ui/        microui (vendored) with an RHI renderer and an input feed          -> mare::ui
#   render/    the RHI interface, its device registry, the null device, the      -> mare::render
#              texture cache, the LOD selector and terrain occlusion (0.23.5).
#              0.23.7: the GL, Vulkan and DX12 backends are the engine's too
#              (render/backends, target mare_render_backends - linked only by programs
#              that draw, so mare_engine itself stays windowless and GL-free).
#
# 0.23.3: the v3 framework left for game/src/platform - it is the game's windowing, not the
# engine's - and the engine's own platform code is now one header plus one implementation file
# per OS. Nothing here includes windows.h, a GL header or a framework.
set(MARE_ENGINE_SYS_SRC src/platform/sys_posix.cc)
if(WIN32)
    set(MARE_ENGINE_SYS_SRC src/platform/sys_win32.cc)
endif()

set(MARE_ENGINE_CXX
    src/core/diag.cc
    src/core/strfmt.cc
    src/core/services.cc
    src/core/worker_pool.cc
    src/assets/asset.cc
    src/assets/asset_import.cc
    src/assets/asset_stream.cc
    src/physics/rigid2d.cc
    src/physics/naval/naval_physics.cc
    src/physics/naval/naval_damage.cc
    src/physics/naval/naval_wreckage.cc
    src/audio/spatial_audio.cc
    src/audio/sound_events.cc
    src/audio/mp3_clip.cc
    src/audio/audio_stream.cc
    src/audio/wav_clip.cc
    src/platform/input.cc
    src/render/debug_draw.cc
    src/ui/ui.cc
    src/ui/microui_impl.c
    src/ui/microui_atlas.c
    src/assets/gjson.cc
    src/assets/gltf.cc
    src/runtime/engine_context.cc
    src/runtime/entity_manager.cc
    src/runtime/module_registry.cc
    src/runtime/scene.cc
    src/runtime/shader_library.cc
    src/render/rhi.cc
    src/render/rhi_null.cc
    src/render/textures.cc
    src/render/lod.cc
    src/render/occlusion.cc
    ${MARE_ENGINE_SYS_SRC})
add_library(mare_engine STATIC ${MARE_ENGINE_CXX})
if(MARE_BUILD_2D)
    target_sources(mare_engine PRIVATE src/2d/scene2d.cc)
    target_compile_definitions(mare_engine PUBLIC MARE_HAS_2D=1)
endif()
if(NOT WIN32)
    target_link_libraries(mare_engine PUBLIC ${CMAKE_DL_LIBS})   # 0.23.7: sys::library_open (dlopen) - the Vulkan loader
endif()
target_include_directories(mare_engine PUBLIC "${MARE_ROOT}" "${CMAKE_CURRENT_SOURCE_DIR}/src")
mare_apply_common_flags(mare_engine)
if(NOT WIN32)
    find_package(Threads REQUIRED)
    target_link_libraries(mare_engine PUBLIC m Threads::Threads)
endif()

# stb_image for every consumer of the engine except the game (which gets it from the v3
# framework and would otherwise link it twice). See src/assets/stb_impl.cc.
add_library(mare_stb STATIC src/assets/stb_impl.cc)
target_include_directories(mare_stb PUBLIC "${MARE_ROOT}")
mare_apply_common_flags(mare_stb)
if(NOT MSVC)
    target_compile_options(mare_stb PRIVATE -Wno-unused-function)   # 0.23.14: stb_image's own unused helpers (vendored code, not ours to edit)
endif()
set(MARE_STB_TARGET mare_stb CACHE INTERNAL "")
# 0.23.14 (todo 457, the first POSIX build): the engine decodes images, so it links stb itself.
# On GNU ld a static library only resolves symbols for objects that came BEFORE it on the line;
# with stb a dependency of the engine the order is right for every consumer, and a target that
# also names mare_stb (the game, the tests) simply repeats it.
target_link_libraries(mare_engine PUBLIC mare_stb)

if(MARE_HRTF AND WIN32)
    include(FetchContent)
    FetchContent_Declare(steam_audio
        URL https://github.com/ValveSoftware/steam-audio/releases/download/v4.8.1/steamaudio_4.8.1.zip
        URL_HASH SHA256=4a0aa5ec1176f38f0b0993a37c2259d9e86f27e22d5e24f83ec4c3cb9a1d5449)
    FetchContent_GetProperties(steam_audio)
    if(NOT steam_audio_POPULATED)
        FetchContent_Populate(steam_audio)
    endif()
    if(CMAKE_SIZEOF_VOID_P EQUAL 8)
        set(MARE_STEAM_AUDIO_ARCH windows-x64)
    else()
        set(MARE_STEAM_AUDIO_ARCH windows-x86)
    endif()
    add_library(mare_steam_audio SHARED IMPORTED GLOBAL)
    set_target_properties(mare_steam_audio PROPERTIES
        IMPORTED_IMPLIB "${steam_audio_SOURCE_DIR}/lib/${MARE_STEAM_AUDIO_ARCH}/phonon.lib"
        IMPORTED_LOCATION "${steam_audio_SOURCE_DIR}/lib/${MARE_STEAM_AUDIO_ARCH}/phonon.dll"
        MARE_THIRD_PARTY_NOTICE "${steam_audio_SOURCE_DIR}/THIRDPARTY.md"
        INTERFACE_INCLUDE_DIRECTORIES "${steam_audio_SOURCE_DIR}/include")
    target_compile_definitions(mare_engine PRIVATE MARE_HRTF_ENABLED=1)
    target_link_libraries(mare_engine PUBLIC mare_steam_audio)
endif()

if(WIN32)
    add_library(mare_audio_output STATIC src/audio/output_sokol.cc)
    target_include_directories(mare_audio_output PUBLIC "${MARE_ROOT}" "${CMAKE_CURRENT_SOURCE_DIR}/src")
    mare_apply_common_flags(mare_audio_output)
endif()

# ---------------------------------------------------------------------------------------
# platform backends (scope item 6)
#
# mare::platform's interface lives in the engine and the engine never calls it, so a headless
# program links mare_engine with no window, no GL and no GLFW. A program that wants a window
# links one of these:
#
#   mare_platform_glfw  GLFW3 from ext/ (the same library the v3 framework uses) + an OpenGL
#                       context. Needs the platform's window/GL development libraries.
#   mare_platform_null  no display at all: the window reports its size, the frame loop runs,
#                       a capture returns the last clear colour. CI, servers, batch tooling.
add_library(mare_platform_null STATIC src/platform/window_null.cc)
target_link_libraries(mare_platform_null PUBLIC mare_engine)
mare_apply_common_flags(mare_platform_null)

set(MARE_GLFW_OK FALSE)
if(WIN32)
    set(MARE_GLFW_OK TRUE)
    set(MARE_GLFW_LIBS opengl32 user32 gdi32 shell32)
elseif(APPLE)
    set(MARE_GLFW_OK TRUE)
    set(MARE_GLFW_LIBS "-framework Cocoa" "-framework IOKit" "-framework CoreVideo" "-framework OpenGL")
else()
    find_package(OpenGL)
    find_package(X11)
    if(OPENGL_FOUND AND X11_FOUND)
        set(MARE_GLFW_OK TRUE)
        set(MARE_GLFW_LIBS OpenGL::GL ${X11_LIBRARIES} ${CMAKE_DL_LIBS})
    else()
        message(STATUS "mare: no OpenGL/X11 development libraries - the GLFW backend is skipped (null backend stands)")
    endif()
endif()

if(MARE_PLATFORM_BACKEND STREQUAL "null" OR MARE_PLATFORM_BACKEND STREQUAL "none")
    set(MARE_GLFW_OK FALSE)
endif()
if(MARE_GLFW_OK)
    add_library(mare_platform_glfw STATIC src/platform/window_glfw.cc src/platform/glfw_impl.c)
    target_include_directories(mare_platform_glfw PUBLIC "${MARE_ROOT}" "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(mare_platform_glfw PUBLIC mare_engine ${MARE_GLFW_LIBS})
    mare_apply_common_flags(mare_platform_glfw)
    # Vendored GLFW, not ours to correct: its own headers define APIENTRY before minwindef.h
    # does (C4005), and it has unused statics on some backends. Silenced for that unit alone,
    # as the vendored-warning precedent in this tree has it (issue20 [205]).
    if(MSVC)
        set_source_files_properties(src/platform/glfw_impl.c PROPERTIES COMPILE_OPTIONS "/wd4005")
    else()
        target_compile_options(mare_platform_glfw PRIVATE -Wno-unused-function -Wno-sign-compare)
    endif()
endif()

# ---------------------------------------------------------------------------------------
# render backends (scope items 8-9, todo 475, 0.23.7)
#
# The GL device and native Vulkan / DX12 pass devices, with glad compiled exactly once here
# (render/backends/glad_impl.c) - they used to live in the game because the GL device took its
# entry points from the v3 framework. A program that draws links this and calls
# rhi_register_backends() before its first frame; mare_engine never references it.
if(MARE_GLFW_OK)
    add_library(mare_render_backends STATIC
        src/render/backends/rhi_gl.cc src/render/backends/rhi_vk.cc src/render/backends/rhi_dx12.cc
        src/render/backends/rhi_backends.cc src/render/backends/glad_impl.c)
    target_include_directories(mare_render_backends PUBLIC "${MARE_ROOT}" "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(mare_render_backends PUBLIC mare_engine ${MARE_GLFW_LIBS})
    mare_apply_common_flags(mare_render_backends)
    if(MSVC)
        set_source_files_properties(src/render/backends/glad_impl.c PROPERTIES COMPILE_OPTIONS "/wd4005")
    endif()
    # rhi_vk.cc compiles against the real Vulkan headers when the SDK is present; it loads the
    # loader at run time, so there is no library to link either way.
    find_path(MARE_VULKAN_INCLUDE vulkan/vulkan.h HINTS "$ENV{VULKAN_SDK}/Include" "$ENV{VULKAN_SDK}/include")
    if(MARE_VULKAN_INCLUDE)
        target_include_directories(mare_render_backends PRIVATE "${MARE_VULKAN_INCLUDE}")
        message(STATUS "Vulkan headers: ${MARE_VULKAN_INCLUDE}")
    endif()
    # GLSL -> SPIR-V for the Vulkan swapchain pass (and the existing offscreen sky pass).
    get_filename_component(MARE_VULKAN_SDK_BIN "${MARE_VULKAN_INCLUDE}/../Bin" ABSOLUTE)
    find_program(MARE_GLSLANG glslangValidator HINTS "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin" "${MARE_VULKAN_SDK_BIN}")
    if(MARE_VULKAN_INCLUDE AND MARE_GLSLANG)
        set(VK_SPV_DIR "${CMAKE_CURRENT_BINARY_DIR}/vkspv")
        set(VK_SRC "${CMAKE_CURRENT_SOURCE_DIR}/src/render/backends/vk")
        file(MAKE_DIRECTORY "${VK_SPV_DIR}")
        add_custom_command(OUTPUT "${VK_SPV_DIR}/vk_native_vert_spv.h"
            COMMAND "${MARE_GLSLANG}" -V --vn vk_native_vert_spv "${VK_SRC}/native_pass.vert" -o "${VK_SPV_DIR}/vk_native_vert_spv.h"
            DEPENDS "${VK_SRC}/native_pass.vert" COMMENT "GLSL -> SPIR-V: Vulkan native pass vertex shader")
        add_custom_command(OUTPUT "${VK_SPV_DIR}/vk_native_frag_spv.h"
            COMMAND "${MARE_GLSLANG}" -V --vn vk_native_frag_spv "${VK_SRC}/native_pass.frag" -o "${VK_SPV_DIR}/vk_native_frag_spv.h"
            DEPENDS "${VK_SRC}/native_pass.frag" COMMENT "GLSL -> SPIR-V: Vulkan native pass fragment shader")
        add_custom_command(OUTPUT "${VK_SPV_DIR}/vk_sky_vert_spv.h"
            COMMAND "${MARE_GLSLANG}" -V --vn vk_sky_vert_spv "${VK_SRC}/sky_pass.vert" -o "${VK_SPV_DIR}/vk_sky_vert_spv.h"
            DEPENDS "${VK_SRC}/sky_pass.vert" COMMENT "GLSL -> SPIR-V: Vulkan offscreen sky vertex shader")
        add_custom_command(OUTPUT "${VK_SPV_DIR}/vk_sky_frag_spv.h"
            COMMAND "${MARE_GLSLANG}" -V --vn vk_sky_frag_spv "${VK_SRC}/sky_pass.frag" -o "${VK_SPV_DIR}/vk_sky_frag_spv.h"
            DEPENDS "${VK_SRC}/sky_pass.frag" COMMENT "GLSL -> SPIR-V: Vulkan offscreen sky fragment shader")
        target_sources(mare_render_backends PRIVATE
            "${VK_SPV_DIR}/vk_native_vert_spv.h" "${VK_SPV_DIR}/vk_native_frag_spv.h"
            "${VK_SPV_DIR}/vk_sky_vert_spv.h" "${VK_SPV_DIR}/vk_sky_frag_spv.h")
        target_include_directories(mare_render_backends PRIVATE "${VK_SPV_DIR}")
        target_compile_definitions(mare_render_backends PRIVATE MARE_VK_SKY_SPV=1 MARE_VK_NATIVE_PASS_SPV=1)
        message(STATUS "Vulkan GLSL -> SPIR-V passes: ${MARE_GLSLANG}")
    endif()

    # The DX12 pass is compiled to DXIL and embedded so runtime shader files/compiler paths are
    # not required. Without DXC/Python it remains explicitly unavailable; it never draws via GL.
    find_program(MARE_DXC dxc HINTS "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin")
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(WIN32 AND MARE_DXC AND Python3_Interpreter_FOUND)
        set(DX12_SPV_DIR "${CMAKE_CURRENT_BINARY_DIR}/dx12pass")
        set(DX12_SRC "${CMAKE_CURRENT_SOURCE_DIR}/src/render/backends/dx12/pass.hlsl")
        set(DX12_TOOL "${CMAKE_CURRENT_SOURCE_DIR}/tools/dxil2h.py")
        file(MAKE_DIRECTORY "${DX12_SPV_DIR}")
        foreach(stage vs ps)
            if(stage STREQUAL "vs")
                set(entry vs_main)
            else()
                set(entry ps_main)
            endif()
            add_custom_command(OUTPUT "${DX12_SPV_DIR}/dx12_${stage}.dxil"
                COMMAND "${MARE_DXC}" -T ${stage}_6_0 -E ${entry} -Fo "${DX12_SPV_DIR}/dx12_${stage}.dxil" "${DX12_SRC}"
                DEPENDS "${DX12_SRC}" COMMENT "DX12: compiling ${stage} native pass shader")
            add_custom_command(OUTPUT "${DX12_SPV_DIR}/dx12_${stage}.h"
                COMMAND "${Python3_EXECUTABLE}" "${DX12_TOOL}" "${DX12_SPV_DIR}/dx12_${stage}.dxil"
                    "${DX12_SPV_DIR}/dx12_${stage}.h" dx12_${stage}_dxil
                DEPENDS "${DX12_SPV_DIR}/dx12_${stage}.dxil" "${DX12_TOOL}"
                COMMENT "DX12: embedding ${stage} native pass shader")
            target_sources(mare_render_backends PRIVATE "${DX12_SPV_DIR}/dx12_${stage}.h")
        endforeach()
        target_include_directories(mare_render_backends PRIVATE "${DX12_SPV_DIR}")
        target_compile_definitions(mare_render_backends PRIVATE MARE_DX12_NATIVE_PASS=1)
        message(STATUS "DX12 native pass shaders: ${MARE_DXC}")
    endif()
endif()

# Optional standalone check for the native triangle pipelines and swapchains. It uses a GLFW
# no-client-API window and does not initialize or link a GL context for presentation.
option(MARE_BUILD_NATIVE_PASS_SMOKE "Build the Vulkan/DX12 native swapchain smoke executable" OFF)
if(MARE_BUILD_NATIVE_PASS_SMOKE)
    if(WIN32 AND MARE_GLFW_OK AND TARGET mare_render_backends)
        add_executable(mare_native_pass_smoke src/render/backends/native_pass_smoke.cc)
        target_link_libraries(mare_native_pass_smoke PRIVATE mare_render_backends mare_platform_glfw)
        mare_apply_common_flags(mare_native_pass_smoke)
    else()
        message(FATAL_ERROR "MARE_BUILD_NATIVE_PASS_SMOKE requires Windows and the GLFW render backend")
    endif()
endif()

# What a program that wants a window should link, resolved once here.
if(MARE_PLATFORM_BACKEND STREQUAL "none")
    set(MARE_PLATFORM_TARGET "" CACHE INTERNAL "")
elseif(MARE_GLFW_OK AND NOT MARE_PLATFORM_BACKEND STREQUAL "null")
    set(MARE_PLATFORM_TARGET mare_platform_glfw CACHE INTERNAL "")
else()
    set(MARE_PLATFORM_TARGET mare_platform_null CACHE INTERNAL "")
endif()
message(STATUS "mare: platform backend target = ${MARE_PLATFORM_TARGET}")

set(MARE_ENGINE_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/src" PARENT_SCOPE)
set(MARE_ENGINE_SYS_SRC "${CMAKE_CURRENT_SOURCE_DIR}/${MARE_ENGINE_SYS_SRC}" PARENT_SCOPE)
