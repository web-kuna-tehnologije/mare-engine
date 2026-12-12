// The streamed texture cache (0.23.5: moved into the engine with the RHI).
//
// Textures arrive one of two ways - a path read and decoded on the IO/DECODE lanes, or pixels
// a caller already has (an asset's embedded albedo, a generated normal map) uploaded on the
// spot. Either way the caller holds a handle, not a pointer: the cache owns the GPU object and
// can give it back to the driver when the budget says so.
#ifndef MARE_RENDER_TEXTURES_H
#define MARE_RENDER_TEXTURES_H

#include <stddef.h>

#include "rhi.h"

#ifdef __cplusplus
extern "C" {
#endif

// Cache operations and shutdown are render-thread owned. Once shutdown starts,
// new requests and uploads return -1; evicted entries cannot schedule reloads.
// Paths and keys must be nonempty and fit in 511 bytes plus a terminating NUL.
// Names share one namespace. Reuse requires the same source kind, format,
// filter and wrap; memory entries also require the same dimensions, callback
// and user pointer. Conflicting registrations are logged and return -1.
// Failed file reads and decodes retry on a subsequent texture_get(), no sooner
// than 60 texture_frame_begin() calls after the previous failure.
int    texture_request(const char *path, rhi_format_t fmt, rhi_filter_t filter, rhi_wrap_t wrap);
// Re-requesting a failed entry with matching dimensions/format and retained pixels
// retries its GPU upload no sooner than 60 frames after the previous failure.
int    texture_from_pixels(const char *key, int w, int h, const unsigned char *rgb, rhi_format_t fmt, rhi_filter_t filter, rhi_wrap_t wrap);
// Keep a private CPU copy for lazy restoration when no other source exists.
// Supports RGB8, SRGB8, RGBA8 and SRGB8_A8; retained bytes live until cache destruction.
// Reusing a key requires matching dimensions, format, filter, wrap and pixels.
int    texture_from_pixels_copy(const char *key, int w, int h, const unsigned char *pixels,
                                rhi_format_t fmt, rhi_filter_t filter, rhi_wrap_t wrap);
// Pixels with a way back. `source` is called on a DECODE worker when an evicted
// entry is asked for again and must return freshly malloc'd RGB(A) pixels of the same size and
// format, or NULL; the cache frees them after the budgeted MAIN upload. The callback must
// not access GPU objects or unsynchronized mutable render-thread state. The callback and
// user data must remain valid while the cache can schedule reloads, including after resume;
// shutdown followed by draining jobs is required before destroying their sources.
// A failed source reload is retried on a later texture_get(), no sooner than
// 60 texture_frame_begin() calls after the previous failure.
// Synchronous/headless job mode still calls it inline. Such an entry is
// evictable like a file - before this an embedded hull map was pinned for the whole session.
typedef unsigned char *(*texture_source_fn)(void *user, int *w, int *h);
int    texture_from_pixels_src(const char *key, int w, int h, const unsigned char *rgb, rhi_format_t fmt, rhi_filter_t filter, rhi_wrap_t wrap,
                               texture_source_fn source, void *user);
// The cache retains user for a new entry and releases it on cache destruction.
// On reuse the same callback, user and ownership functions are required.
typedef void (*texture_source_owner_fn)(void *user);
int    texture_from_pixels_src_owned(const char *key, int w, int h, const unsigned char *rgb,
                                     rhi_format_t fmt, rhi_filter_t filter, rhi_wrap_t wrap,
                                     texture_source_fn source, void *user,
                                     texture_source_owner_fn retain, texture_source_owner_fn release);
const rhi_texture_t *texture_get(int handle);   // NULL until resident, or after eviction
int    texture_state(int handle);               // 1 loading, 2 ready (nonzero GPU handle), 3 failed, 4 evicted
int    texture_count(void);
const char *texture_path(int handle);
void   texture_size(int handle, int *w, int *h);

// 0.23.5 (todo 447): residency. The cache accounts every upload (mip chain included) and, past
// the budget, gives the least recently used textures back to the driver; asking for an evicted
// handle again reloads or re-uploads it. Over-budget eviction retries periodically as recently
// used textures age, even without new uploads. Call texture_frame_begin once per frame.
size_t texture_vram_bytes(void);
void   texture_frame_begin(void);               // once a frame, before anything binds
void   texture_set_budget(size_t bytes);        // 0 = the default (MARE_TEX_BUDGET_MB or 2048 MB)
int    texture_evictions(void);                 // how many have been given back this session
void   texture_shutdown(void);                  // stop streamed uploads; drain jobs before destroying their sources or the renderer
int    texture_is_active(void);                 // nonzero while new cache requests are accepted
// Render thread only, after texture_shutdown() and jobs_wait_idle(). Retains failed
// releases for retry. This does not restart the cache or restore pinned textures.
int    texture_release_gpu(void);
// Like texture_release_gpu, but preflights all entries and rejects without destroying
// anything if an in-memory entry has no restoration source, including a failed upload.
// Destruction can still fail partially after preflight; retry before resuming or replacing
// the device.
int    texture_release_gpu_for_recovery(void);
// After successful release and device recreation, resume only if every in-memory
// entry has a restoration source. Source callbacks and user data must remain valid.
// Reloads are lazy; success does not mean textures are resident yet.
int    texture_resume(void);

#ifdef __cplusplus
}
#endif

#endif
