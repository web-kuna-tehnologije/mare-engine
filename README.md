# Mare Engine

Standalone C++20 engine extracted from Mare. This repository includes the
engine, its C SDK, selected headless tests and the third-party sources needed to
build them; it does not include Mare Liberum, its editor, or its game assets.
The original Mare checkout remains independent of this repository.

## Build

Requires CMake 3.16 or later and a C11/C++20 toolchain. On Windows, Visual
Studio 2022 with the C++ desktop workload is supported. On Linux, a compiler
and standard library are required; the GLFW backend additionally needs OpenGL,
X11, Xcursor, Xrandr, Xinerama and XInput development headers.

```text
cmake -S . -B build -DMARE_PLATFORM_BACKEND=null
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

Use `MARE_PLATFORM_BACKEND=glfw` for a window and OpenGL rendering. `auto`
selects GLFW when its build dependencies are present and otherwise selects
the null backend; `none` omits the selected window backend and requires
`MARE_BUILD_SDK=OFF`. Selecting `glfw` explicitly fails configuration when
its dependencies are unavailable. A display is required to run GLFW programs.

Other CMake options:

| Option | Default | Purpose |
| --- | --- | --- |
| `MARE_BUILD_SDK` | ON | Build the C SDK and its samples |
| `MARE_BUILD_TESTS` | ON | Build the engine test suites |
| `MARE_BUILD_2D` | ON | Include the C++ 2D module |
| `MARE_BUILD_RENDER_BACKENDS` | ON | Build graphics backends when GLFW is available |
| `MARE_HRTF` | ON on Windows | Fetch Steam Audio and use binaural HRTF mixing |
| `MARE_TEST_GRAPHICS` | OFF | Add the display-dependent OpenGL pixel test |

Consumers can use `add_subdirectory` and link `mare_engine`, along with
`mare_platform_glfw` or `mare_platform_null` when a window is needed. Drawing
also requires `mare_render_backends`: make a GLFW context current, call
`rhi_gl_load()`, `rhi_register_backends()` and `rhi_init()` before drawing.
The Vulkan and DX12 backends are bring-up implementations and delegate drawing
to OpenGL, not independent production renderers.

`mare::runtime::EngineConfig` configures logging, worker count, asset root and
extra manifest; `mare::platform::WindowDesc` configures window and GL context
settings. `MARE_ASSETS`, `MARE_ASSET_EXTRA`, `MARE_SHADERS`, `MARE_JOBS`, and
`MARE_RHI` provide existing environment overrides. Asset and shader defaults
retain Mare-specific search paths; standalone applications should set their own
paths. The engine is not an asset bundle.

## 2D

`engine/src/2d/scene2d.hh` provides textured, tinted, rotated sprites with an
orthographic camera; frame-duration animation; tilemap-to-sprite generation;
and a small adapter to the existing planar disc contact solver. Coordinates use
a top-left origin. `Renderer` borrows textures, and must be created and
destroyed while the same graphics context and RHI device are current. Textures
are created and destroyed through the RHI by the caller. Draw order is call
order; tilemap sprites may be passed to `Renderer::draw`.

The physics adapter exposes disc contacts and simple linear integration, not a
general-purpose physics world, broadphase, box colliders or tile collisions.
The underlying disc solver does not resolve exactly coincident centers.
Animation selection is time-based; callers own the playback clock. There is no
tilemap file format or editor integration yet.

## Audio

`engine/src/audio` holds a software mixer and sound-event layer:

- `spatial_audio.hh`: `Mixer` with 256 positional voices, distance attenuation,
  stereo panning (or Steam Audio HRTF when `MARE_HRTF` is on, Windows only),
  delayed starts, 8 gain buses and priority-based voice stealing. `play()`
  returns a `VoiceHandle` that can be stopped or re-gained while it is alive.
- `sound_events.hh`: `EventPool` describes named events (clip variants, gain,
  range, priority, bus) and limits them. Each event and group has a maximum
  number of live instances. A trigger near a live instance of the same event
  merges into it (louder, not another voice). A quieter trigger over the limit
  is dropped, and `min_interval` rate-limits rapid repeats. Call `update(dt)`
  once per mixed block.
- `propagation.hh`: speed-of-sound delay and two early reflections for loud
  outdoor sources such as cannon.
- `wav_clip`, `mp3_clip` and `audio_stream` decode files. On Windows,
  `mare_audio_output` sends the mix to the device through sokol_audio.

## Naval physics and terrain helpers

`engine/src/physics/naval` is a C API (`nphys_*`) for fixed-step ship
simulation: hull bodies made of compound discs on the `rigid2d` solver, sail and
wind drive, leeway, shoals, round-shot ballistics, damage, flooding, fire and
wreckage. `engine/src/render/terrain` holds header-only river-bank profile and
scatter-grid helpers for heightfield renderers.

## License

The project license is in `LICENSE`; third-party components retain the notices
and licenses distributed in their sources under `ext/` and `docs/LICENSE`.
