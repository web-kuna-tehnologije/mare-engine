# sdk/ - the engine seen from outside.
#
# mare_standalone is the proof of scope item 5: a program that links mare_engine and the GLFW
# platform backend and nothing else - no v3 framework, no Mare Liberum, no renderer, no
# simulation - brings the engine up, runs the asset pipeline with no GPU, opens a window and
# reads a frame back. If it ever stops building, the engine has grown a dependency on the game.
#
# The versioned C API and its .NET wrapper (item 17) land here too, after the EngineContext work
# and the Mare Liberum extraction - an API over singletons and game globals would be rewritten
# the moment either of those moved.
add_executable(mare_standalone samples/standalone/main.cc)
# ${MARE_PLATFORM_TARGET} is the backend the engine resolved: GLFW where there is a display,
# the null backend where there is not. The sample's source does not change either way - which
# is the point of the interface.
target_link_libraries(mare_standalone PRIVATE mare_engine ${MARE_PLATFORM_TARGET} ${MARE_STB_TARGET})
mare_apply_common_flags(mare_standalone)
# 0.23.7: with the render backends configured, the sample can also DRAW (--draw): an asset out of
# the engine's pipeline, through the engine's RHI and GL backend - still no game, no framework.
if(TARGET mare_render_backends)
    target_link_libraries(mare_standalone PRIVATE mare_render_backends)
    target_compile_definitions(mare_standalone PRIVATE MARE_STANDALONE_DRAW=1)
endif()

# ---------------------------------------------------------------------------------------
# mare_sdk - the versioned native C API (scope item 17)
#
# Opaque handles, stated ownership, one version number. It is thin by design: each entry point
# is a handle cast and a call into the engine's C++. What makes it possible is that the engine
# has an owner (EngineContext) rather than four function-local statics - a C API over globals
# could never have had two engines, or a clean shutdown.
add_library(mare_sdk STATIC src/mare_c_api.cc)
target_include_directories(mare_sdk PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(mare_sdk PUBLIC mare_engine ${MARE_PLATFORM_TARGET} ${MARE_STB_TARGET})
mare_apply_common_flags(mare_sdk)

# The same API from C, compiled as C: if this links, the ABI is callable from anything that can
# call C - which is what the .NET wrapper will do next.
add_executable(mare_c_sample samples/c_api/main.c)
target_link_libraries(mare_c_sample PRIVATE mare_sdk)
mare_apply_common_flags(mare_c_sample)
