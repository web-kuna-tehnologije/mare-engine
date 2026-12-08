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

int    texture_request(const char *path, rhi_format_t fmt, rhi_filter_t filter, rhi_wrap_t wrap);
// Re-requesting a failed entry with matching dimensions/format and retained pixels
// retries its GPU upload no sooner than 60 frames after the previous failure.
int    texture_from_pixels(const char *key, int w, int h, const unsigned char *rgb, rhi_format_t fmt, rhi_filter_t filter, rhi_wrap_t wrap);
// Pixels with a way back. `source` is called on a DECODE worker when an evicted
// entry is asked for again and must return freshly malloc'd RGB(A) pixels of the same size and
// format, or NULL; the cache frees them after the budgeted MAIN upload. The callback must
// not access GPU objects or unsynchronized mutable render-thread state; user data must outlive pending jobs.
// Synchronous/headless job mode still calls it inline. Such an entry is
// evictable like a file - before this an embedded hull map was pinned for the whole session.
typedef unsigned char *(*texture_source_fn)(void *user, int *w, int *h);
int    texture_from_pixels_src(const char *key, int w, int h, const unsigned char *rgb, rhi_format_t fmt, rhi_filter_t filter, rhi_wrap_t wrap,
                               texture_source_fn source, void *user);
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

#ifdef __cplusplus
}
#endif

#endif
