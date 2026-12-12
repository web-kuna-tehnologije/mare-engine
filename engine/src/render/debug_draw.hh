// mare::render debug draw - lines, circles and arrows in world space (0.23.8, todo 428).
//
// The game drew its selection rings, fleet routes, trade lanes and wind arrows with the v3
// framework's `dd` module. This is the engine's own, through the RHI: the same call shapes
// (dd_line / dd_circle / dd_arrow / dd_opts) so the call sites read unchanged, and the same
// packed 0xAABBGGRR colours, but no framework and no raw GL.
//
// Everything is batched until dd_flush(), which takes the combined view-projection the caller
// already has (v3 took projection and view separately and multiplied them itself).
#ifndef MARE_RENDER_DEBUG_DRAW_HH
#define MARE_RENDER_DEBUG_DRAW_HH

#include "../core/math.hh"

namespace mare::render {

// The builder the call sites use: dd_opts().with_color(c).with_top(1).with_dashed(1)
struct dd_opts {
    unsigned color = 0xFFFFFFFFu;    // 0xAABBGGRR, as everything else in this tree
    int   top = 0;                   // 1: drawn over the scene (depth test off)
    int   dashed = 0;
    float scale = 1.f;               // arrow head size, as a fraction of its length
    int   segments = 48;             // circle resolution
    dd_opts &with_color(unsigned c) { color = c; return *this; }
    dd_opts &with_top(int v) { top = v & 1; return *this; }
    dd_opts &with_dashed(int v) { dashed = v & 1; return *this; }
    dd_opts &with_scale(float v) { scale = v; return *this; }
};

void dd_line(vec3 a, vec3 b, const dd_opts &o = dd_opts());
void dd_circle(vec3 centre, vec3 normal, float radius, const dd_opts &o = dd_opts());
void dd_arrow(vec3 from, vec3 to, const dd_opts &o = dd_opts());
void dd_aabb(vec3 lo, vec3 hi, const dd_opts &o = dd_opts());

// Draw and empty the batches. `vp` is view * projection in the row-vector convention the rest
// of this tree uses (what a shader receives as u_vp). Safe to call with nothing queued.
void dd_flush(const mat44 &vp);
void dd_shutdown();
// Recovery retains pending CPU batches; GPU objects are recreated lazily.
bool dd_release_for_recovery();
int  dd_lines_queued();

}  // namespace mare::render

#endif
