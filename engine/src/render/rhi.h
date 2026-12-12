// RHI: the API-agnostic render hardware interface. Every render call goes through this header;
// select the active backend before initialization. The native Vulkan/DX12 bring-up pass owns
// presentation but deliberately reports game features it has not implemented as unsupported.
//
// Design notes for future backends:
// * Pipelines bake in blend/depth/primitive state at creation (no loose state switches).
// * Geometry objects own their vertex/index/instance buffers (a VAO on GL, plain buffer
//   bindings on Vulkan/DX12). Instance data is streamed per frame via rhi_geometry_instances.
// * Uniforms are set by cached location while a pipeline is bound; a non-GL backend maps the
//   same calls onto a per-pipeline uniform block updated at draw time.
// * All vertex attributes are float (matches every mesh in the game).

#ifndef MARE_RHI_H
#define MARE_RHI_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum rhi_format_t {               // texture formats (grows with HDR/sRGB work)
    RHI_FMT_R32F, RHI_FMT_RGB8, RHI_FMT_RGBA8, RHI_FMT_SRGB8, RHI_FMT_SRGB8_A8,
    RHI_FMT_RGBA16F, RHI_FMT_DEPTH24,
} rhi_format_t;
// MIPMAP builds a full mip chain and filters trilinearly: required for any texture that is
// minified (an unmipmapped normal map aliases into per-pixel specular sparkle at distance)
typedef enum rhi_filter_t { RHI_FILTER_NEAREST, RHI_FILTER_LINEAR, RHI_FILTER_MIPMAP } rhi_filter_t;
typedef enum rhi_wrap_t   { RHI_WRAP_CLAMP, RHI_WRAP_REPEAT } rhi_wrap_t;
typedef enum rhi_blend_t  { RHI_BLEND_NONE, RHI_BLEND_ALPHA, RHI_BLEND_MAX } rhi_blend_t;   // MAX: per-channel max(src, dst)
typedef enum rhi_usage_t  { RHI_USAGE_STATIC, RHI_USAGE_STREAM } rhi_usage_t;

// opaque handles: 'id' is backend-private, 0 = invalid
typedef struct rhi_texture_t  { unsigned id; int w, h; rhi_format_t fmt; } rhi_texture_t;
typedef struct rhi_pipeline_t {
    unsigned id;                                   // backend program/pipeline object
    int   depth_test, depth_write; rhi_blend_t blend;
    int   patches;                                 // >0: tessellated, draws GL_PATCHES of this many vertices
    int   nuniforms; const char *names[24]; int locs[24];   // cached uniform locations
    int   lines;                                   // 1: the geometry is a line list (a geometry stage expands it)
} rhi_pipeline_t;

// vertex layout: per-attribute buffer slot (0 = vertex, 1 = instance), float component count,
// byte offset in that buffer's stride, and divisor (0 per-vertex, 1 per-instance)
typedef struct rhi_attr_t   { const char *name; int buffer, components, offset, divisor; } rhi_attr_t;
typedef struct rhi_layout_t { const rhi_attr_t *attrs; int nattrs; int stride[2]; } rhi_layout_t;

typedef struct rhi_pipeline_desc_t {
    const char *vs, *fs;                 // GLSL bodies; the backend prepends its version header
    const char *tcs, *tes;               // optional tessellation control/evaluation stages (GL 4.0; rhi_tessellation_supported)
    int patch_verts;                     // control points per patch when tcs/tes are given (4 for quads)
    const rhi_layout_t *layout;          // attribute names bound in declaration order
    const char **uniforms;               // NULL-terminated names to pre-resolve (optional)
    int depth_test, depth_write;         // default off: set explicitly
    rhi_blend_t blend;
    // optional geometry stage (GL 3.2; rhi_geometry_shader_supported). The rig's cordage is
    // drawn as line segments the stage expands to screen-facing quads with a pixel minimum
    // (meshes/rope.geom); callers keep a plain-triangle fallback.
    const char *gs;
    int lines;                           // 1: draw the geometry as GL_LINES (pairs of vertices)
} rhi_pipeline_desc_t;

// offscreen render target: one colour attachment + optional depth
typedef struct rhi_target_t { unsigned fbo; rhi_texture_t color, depth; int w, h; } rhi_target_t;

// geometry: vertex buffer (+ optional u32 index buffer, + optional streamed instance buffer)
typedef struct rhi_geometry_t {
    unsigned vao, vbo, ebo, ibo;         // backend-private
    int nverts, nindices, inst_stride, inst_capacity, vstride;
} rhi_geometry_t;

// device
// Backend selection is fixed by the first rhi_init, rhi_shutdown_checked,
// rhi_info, or rhi_vk_sky_offscreen call, including after shutdown.
// Re-selecting that backend is allowed; attempted switches are reported by rhi_check_errors.
void        rhi_init(void);                            // after the window/context exists
// Returns 1 only when the backend verifies initialization. A failed attempt
// must be followed by checked shutdown before trying again.
int         rhi_init_checked(void);
// True only for a backend-confirmed device loss, not an arbitrary frame error.
int         rhi_device_lost(void);
// Whether the backend supports verified teardown and device recreation.
int         rhi_recovery_supported(void);
// Presentation pacing the native backends follow (GL uses the window's swap interval): 1 waits
// for vertical blank, 0 presents as soon as the frame is done and lets the game pace itself
// (OPT.fps_cap). Vulkan reads it when the swapchain is (re)created, DX12 at every Present.
void        rhi_set_swap_interval(int interval);
int         rhi_swap_interval(void);
void        rhi_shutdown(void);                        // before destroying the native window
// Returns 1 only when the backend confirms teardown completed; 0 means teardown
// failed or cannot be verified. On failure, rhi_init and initializing diagnostics
// are rejected until a later checked shutdown succeeds; the void shutdown cannot
// clear that guard. This does not rebuild or invalidate game resources and does
// not prevent other RHI calls or replace the caller's lifecycle coordination.
int         rhi_shutdown_checked(void);
// Supply the native Win32 window before rhi_init when using Vulkan or DX12 (HWND, HINSTANCE).
// The GL backend ignores these handles.
void        rhi_set_native_window(void *window, void *instance);
const char *rhi_info(void);                            // "<renderer> | <api version>" for logs
int         rhi_check_errors(const char *where);       // logs pending backend errors, returns count
int         rhi_gameplay_supported(void);              // backend implements the full game renderer

// frame & render targets
typedef enum rhi_frame_result_t {
    RHI_FRAME_ERROR = -1,
    RHI_FRAME_SKIPPED = 0,
    RHI_FRAME_READY = 1
} rhi_frame_result_t;
// Only issue frame rendering and call rhi_frame_end when READY is returned.
// An erroneous nested begin leaves the already-open frame owned by its original caller.
rhi_frame_result_t rhi_frame_begin(int w, int h, float r, float g, float b);
// READY means the backend finished the frame; SKIPPED means native presentation
// was deferred; ERROR means native submission, presentation, or recovery failed.
// Platform-owned swaps (e.g. GL) happen separately and are not reported here.
rhi_frame_result_t rhi_frame_end(void);
rhi_target_t rhi_target_make(int w, int h, rhi_format_t color_fmt, int with_depth);  // invalid handle on failure
rhi_target_t rhi_target_depth_make(int w, int h);                // depth-only target (shadow maps)
void rhi_viewport(int x, int y, int w, int h);                   // sub-rect of the bound target (shadow atlas tiles)
// 0.23.8: scissor, in the bound target's pixels with the origin bottom-left (the UI clips its
// panels with it). rhi_scissor_off() restores drawing to the whole target.
void rhi_scissor(int x, int y, int w, int h);
void rhi_scissor_off(void);
void rhi_target_clear_depth(const rhi_target_t *t);              // bind a depth-only target and clear it
void rhi_target_free(rhi_target_t *t);                           // for resize (recreate after)
void rhi_target_begin(const rhi_target_t *t, float r, float g, float b);  // bind + viewport + clear color/depth
void rhi_target_resume(const rhi_target_t *t);                             // bind + viewport, keep contents (continue drawing into it)
void rhi_backbuffer(int w, int h);                               // bind the window backbuffer, no clear
// Read w*h RGBA8 pixels of the bound target (backbuffer or offscreen colour target) at
// (x, y), origin bottom-left, rows bottom-up (glReadPixels order) on every backend. Native
// backends (Vulkan, DX12) read inside an open frame: they flush the work recorded so far,
// wait for the GPU and continue the frame, so this is a synchronous stall for screenshots
// and recording, not a per-frame path. Returns 1 on success, 0 on failure (unsupported
// backend, no open native frame, unreadable target, device loss) with the output untouched.
// Callers must not use desktop/window capture as a substitute for game-owned readback.
int rhi_read_pixels(int x, int y, int w, int h, unsigned char *rgba);
int rhi_read_pixels_supported(void);   // 1 when rhi_read_pixels can read the game's frame
// Synchronously read an RGBA8 offscreen target into top-to-bottom RGBA rows.
// Call outside an open frame. Returns 0 on error without modifying the output.
int rhi_target_read_rgba8(const rhi_target_t *t, unsigned char *rgba, size_t bytes);
void rhi_target_snapshot(const rhi_target_t *t, rhi_texture_t *dst);     // copy the bound target's colour into dst (created/resized to match): the scene behind the water
// Copy the active depth attachment before sampling it while drawing to the same target.
// Returns 1 when accepted; frame end reports later GPU failures.
int rhi_target_snapshot_depth(const rhi_target_t *t, rhi_texture_t *dst);
void rhi_read_depth(const rhi_target_t *t, float *depth);                 // whole depth attachment (shadow-map debugging)

// pipelines & uniforms (setters require the pipeline to be bound)
rhi_pipeline_t rhi_pipeline_make(const rhi_pipeline_desc_t *d);  // fatal on compile/link failure
void rhi_pipeline_destroy(rhi_pipeline_t *p);
void rhi_pipeline_bind(const rhi_pipeline_t *p);                 // program + its depth/blend state
int  rhi_uniform(const rhi_pipeline_t *p, const char *name);     // cached lookup (-1 if unknown)
void rhi_set_f1(int loc, float x);
void rhi_set_f2(int loc, float x, float y);
void rhi_set_f3(int loc, float x, float y, float z);
void rhi_set_f4(int loc, float x, float y, float z, float w);
void rhi_set_i1(int loc, int x);
void rhi_set_mat4(int loc, const float *m16);
void rhi_set_f3v(int loc, const float *v, int n);
void rhi_set_f4v(int loc, const float *v, int n);
void rhi_set_f1v(int loc, const float *v, int n);

// textures
rhi_texture_t rhi_texture_make(int w, int h, rhi_format_t fmt, rhi_filter_t filter, rhi_wrap_t wrap, const void *data);
void rhi_texture_update(rhi_texture_t *t, const void *data);     // full-size upload
void rhi_texture_destroy(rhi_texture_t *t);                      // 0.23.5: give it back to the driver (the cache evicts with this); clears *t
// Upload one sub-rectangle (the height atlas pages a 512x512 tile into a slot of a much
// larger texture without touching the rest of it).
void rhi_texture_update_rect(rhi_texture_t *t, int x, int y, int w, int h, const void *data);
// Returns 1 when the update was accepted by the backend, 0 on failure.
// In-frame uploads may still fail when the frame is subsequently submitted.
int rhi_texture_update_rect_checked(rhi_texture_t *t, int x, int y, int w, int h, const void *data);
void rhi_texture_bind(int slot, const rhi_texture_t *t);

// geometry & draws
rhi_geometry_t rhi_geometry_make(const rhi_layout_t *layout, const void *verts, int nverts,
                                 const unsigned *indices, int nindices);  // indices optional
void rhi_geometry_instances(rhi_geometry_t *g, const void *data, int n); // stream per-frame instance data (grows the buffer)
// Reports immediate upload success, not later submission or device-loss recovery.
int rhi_geometry_instances_checked(rhi_geometry_t *g, const void *data, int n);
void rhi_geometry_free(rhi_geometry_t *g);           // release the buffers (LOD streaming evicts meshes)
// Re-upload the vertex data of a *dynamic* geometry (a simulated flag, rebuilt every frame): the
// buffer is orphaned and refilled, growing when `nverts` outruns what was allocated.
void rhi_geometry_update(rhi_geometry_t *g, const void *verts, int nverts);
void rhi_draw(rhi_geometry_t *g, int ninstances);    // indexed if indices exist; ninstances 0 = plain draw

// per-frame statistics (draw calls, instances drawn, triangles, bytes streamed to the GPU);
// reset by rhi_frame_stats_reset at the top of the frame, shown in the dev dashboard
typedef struct rhi_stats_t { int draws, instances, tris; size_t upload_bytes; } rhi_stats_t;
void rhi_frame_stats_reset(void);
rhi_stats_t rhi_frame_stats(void);

// --------------------------------------------------------------------------
// GPU profiling (DESIGN_RENDERER.md step 10)
//
// Timer scopes measure how long the GPU actually spent on a pass. Results are read back a few
// frames late so the CPU never blocks waiting for the GPU; rhi_gpu_ms() returns the newest
// completed measurement for a scope. Backends without timer queries report 0 and set
// rhi_gpu_timers_supported() to 0.
#define RHI_GPU_SCOPES 12
int   rhi_gpu_scope(const char *name);        // stable id, created on first use
void  rhi_gpu_begin(int scope);               // scopes must not nest
void  rhi_gpu_end(void);
void  rhi_gpu_collect(void);                  // once per frame: harvest finished queries
float rhi_gpu_ms(int scope);                  // newest completed timing, ms
const char *rhi_gpu_scope_name(int scope);
int   rhi_gpu_scope_count(void);
int   rhi_gpu_timers_supported(void);

// GPU memory accounting: bytes the RHI has allocated for textures, render targets, vertex,
// index and instance buffers. This is what *we* asked for, not what the driver committed.
// occlusion queries (occquery.c): "did any sample of the draws between begin and end pass the
// depth test". Results arrive a frame or more later; poll with rhi_query_result.
int      rhi_occlusion_supported(void);
unsigned rhi_query_make(void);                 // 0 if unsupported
void     rhi_query_begin(unsigned q);
void     rhi_query_end(void);
int      rhi_query_result(unsigned q, int *passed);   // 1 when the result is in (passed = any sample drew)
void     rhi_query_destroy(unsigned q);        // release a rhi_query_make handle; 0 / unsupported: no-op
void     rhi_color_write(int on);              // colour mask for depth-only proxy draws (restore to 1)

// tessellation (DESIGN_VISUAL.md step 5): available on GL 4.0+ contexts; a pipeline with
// tcs/tes draws its geometry as patches. Callers keep a non-tessellated fallback.
int rhi_tessellation_supported(void);
// Geometry stage: a pipeline with `gs` runs it between the vertex and fragment stages.
// Supported on GL 3.2+ and by experimental native game packages when the device supports it.
// MARE_GEOM=0 disables it (every user has a vertex-only fallback).
int rhi_geometry_shader_supported(void);
// Vulkan-only offscreen sky comparison pass. Returns 1 when drawn and 0 when unavailable.
int rhi_vk_sky_offscreen(const float *ubo40, int w, int h, unsigned char *rgba);

// Backend selection: "gl" (default), "vulkan", "dx12". Must be called before rhi_init;
// also read from MARE_RHI. Vulkan/DX12 currently present a native triangle pass only; the
// game's remaining RHI calls report unsupported features and are never forwarded to GL.
void        rhi_select(const char *backend);
const char *rhi_backend(void);                       // the active backend's name

// anisotropic filtering (DESIGN_VISUAL.md step 2): applied to every mipmapped texture at
// creation. 1 = off/unsupported. Changing it affects textures made afterwards; rhi_reanisotropy
// re-applies the current level to the textures that already exist (dashboard knob).
float rhi_anisotropy(void);
float rhi_anisotropy_max(void);
void  rhi_set_anisotropy(float level);         // also re-applies to the mipmapped textures already made

typedef struct rhi_mem_t {
    size_t textures, targets, buffers;
    int ntextures, nbuffers;
    // Disjoint subsets of buffers, not additional allocations. Zero when not tracked.
    size_t cached_geometry_bytes, cached_draw_bytes, pending_dynamic_bytes;
    int cached_geometry_count, cached_draw_count, pending_dynamic_count;
    // Active geometry buffers; excluded from the subsets above.
    // Unsupported backends leave geometry_breakdown_supported at zero.
    size_t active_vertex_bytes, active_index_bytes, active_instance_bytes;
    int geometry_breakdown_supported;
} rhi_mem_t;
rhi_mem_t rhi_memory(void);

#ifdef __cplusplus
}
#endif

#endif
