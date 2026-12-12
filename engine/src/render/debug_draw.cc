// mare::render debug draw (see debug_draw.hh) - 0.23.8, todo 428.
#include "debug_draw.hh"

extern "C" {
#include "core/diag.h"
#include "rhi.h"
}

#include <cmath>
#include <vector>

namespace mare::render {
namespace {

struct Vtx { float x, y, z, r, g, b, a; };
std::vector<Vtx> g_depth, g_top;          // in the scene, and over it
rhi_pipeline_t   g_prg{};
rhi_geometry_t   g_geo{};
bool             g_ready = false;

const char *DD_VS =
    "in vec3 a_pos; in vec4 a_col;\n"
    "uniform mat4 u_vp;\n"
    "out vec4 v_col;\n"
    "void main() { v_col = a_col; gl_Position = u_vp * vec4(a_pos, 1.0); }\n";
const char *DD_FS =
    "in vec4 v_col; out vec4 fragColor;\n"
    "void main() { fragColor = v_col; }\n";

void unpack(unsigned c, float *r, float *g, float *b, float *a) {   // 0xAABBGGRR
    *r = (c & 0xFFu) / 255.f; *g = ((c >> 8) & 0xFFu) / 255.f;
    *b = ((c >> 16) & 0xFFu) / 255.f; *a = ((c >> 24) & 0xFFu) / 255.f;
}

void segment(vec3 a, vec3 b, const dd_opts &o) {
    float r, g, bl, al; unpack(o.color, &r, &g, &bl, &al);
    std::vector<Vtx> &out = o.top ? g_top : g_depth;
    out.push_back({ a.x, a.y, a.z, r, g, bl, al });
    out.push_back({ b.x, b.y, b.z, r, g, bl, al });
}

bool ensure() {
    if (g_ready) return true;
    if (g_prg.id || g_geo.vao) {
        LOG_ERROR("gpu", "debug draw resources were retained after a failed cleanup");
        return false;
    }
    static const rhi_attr_t attrs[] = { { "a_pos", 0, 3, 0, 0 }, { "a_col", 0, 4, 12, 0 } };
    static const rhi_layout_t layout = { attrs, 2, { (int)sizeof(Vtx), 0 } };
    static const char *unis[] = { "u_vp", nullptr };
    rhi_pipeline_desc_t pd{};
    pd.vs = DD_VS; pd.fs = DD_FS; pd.layout = &layout; pd.uniforms = unis;
    pd.depth_test = 1; pd.depth_write = 0; pd.blend = RHI_BLEND_ALPHA; pd.lines = 1;
    g_prg = rhi_pipeline_make(&pd);
    if (!g_prg.id) {
        LOG_ERROR("gpu", "debug draw pipeline creation failed");
        return false;
    }
    Vtx seed[2] = {};
    g_geo = rhi_geometry_make(&layout, seed, 2, nullptr, 0);
    if (!g_geo.vao) {
        LOG_ERROR("gpu", "debug draw geometry creation failed");
        rhi_pipeline_destroy(&g_prg);
        return false;
    }
    g_ready = true;
    return true;
}

void draw_batch(std::vector<Vtx> &v, const mat44 &vp, bool depth) {
    if (v.empty()) return;
    rhi_pipeline_t p = g_prg;
    p.depth_test = depth ? 1 : 0;              // the only state a "top" line changes
    rhi_geometry_update(&g_geo, v.data(), (int)v.size());
    rhi_pipeline_bind(&p);
    rhi_set_mat4(rhi_uniform(&g_prg, "u_vp"), &vp.x.x);
    rhi_draw(&g_geo, 0);
    v.clear();
}

}  // namespace

void dd_line(vec3 a, vec3 b, const dd_opts &o) {
    if (!o.dashed) { segment(a, b, o); return; }
    // a dash every ~1.6 units of the segment, so a long route reads as a dashed line at any zoom
    vec3 d = b - a;
    float len = len3(d);
    int n = (int)(len / 1.6f); if (n < 1) n = 1; if (n > 256) n = 256;
    for (int i = 0; i < n; ++i) {
        float t0 = i / (float)n, t1 = (i + 0.55f) / (float)n;
        segment(a + d * t0, a + d * t1, o);
    }
}

void dd_circle(vec3 centre, vec3 normal, float radius, const dd_opts &o) {
    vec3 n = norm3(normal);
    vec3 up = (fabsf(n.y) > 0.9f) ? vec3{ 1, 0, 0 } : vec3{ 0, 1, 0 };
    vec3 t = norm3(cross3(up, n)), s = cross3(n, t);
    int seg = o.segments < 3 ? 3 : o.segments;
    vec3 prev = centre + t * radius;
    for (int i = 1; i <= seg; ++i) {
        float a = (float)i / seg * 6.28318531f;
        vec3 p = centre + (t * (cosf(a) * radius)) + (s * (sinf(a) * radius));
        segment(prev, p, o);
        prev = p;
    }
}

void dd_arrow(vec3 from, vec3 to, const dd_opts &o) {
    segment(from, to, o);
    vec3 d = to - from;
    float len = len3(d);
    if (len < 1e-5f) return;
    vec3 dir = d * (1.f / len);
    vec3 up = (fabsf(dir.y) > 0.9f) ? vec3{ 1, 0, 0 } : vec3{ 0, 1, 0 };
    vec3 side = norm3(cross3(dir, up));
    float h = len * 0.18f * (o.scale > 0.f ? o.scale : 1.f);
    vec3 base = to - dir * h;
    segment(to, base + side * (h * 0.5f), o);
    segment(to, base - side * (h * 0.5f), o);
}

void dd_aabb(vec3 lo, vec3 hi, const dd_opts &o) {
    vec3 c[8] = { { lo.x, lo.y, lo.z }, { hi.x, lo.y, lo.z }, { hi.x, lo.y, hi.z }, { lo.x, lo.y, hi.z },
                  { lo.x, hi.y, lo.z }, { hi.x, hi.y, lo.z }, { hi.x, hi.y, hi.z }, { lo.x, hi.y, hi.z } };
    static const int e[12][2] = { {0,1},{1,2},{2,3},{3,0},{4,5},{5,6},{6,7},{7,4},{0,4},{1,5},{2,6},{3,7} };
    for (auto &pair : e) segment(c[pair[0]], c[pair[1]], o);
}

void dd_flush(const mat44 &vp) {
    if (g_depth.empty() && g_top.empty()) return;
    if (!ensure()) {
        LOG_ERROR("gpu", "discarding debug draw batches because initialization failed");
        g_depth.clear(); g_top.clear();
        return;
    }
    draw_batch(g_depth, vp, true);
    draw_batch(g_top, vp, false);
}

void dd_shutdown() {
    if (g_geo.vao) rhi_geometry_free(&g_geo);
    if (g_prg.id) rhi_pipeline_destroy(&g_prg);
    if (g_geo.vao || g_prg.id)
        LOG_ERROR("gpu", "debug draw resources could not be released");
    g_ready = false;
    g_depth.clear(); g_top.clear();
}

bool dd_release_for_recovery() {
    if (g_geo.vao) rhi_geometry_free(&g_geo);
    if (g_prg.id) rhi_pipeline_destroy(&g_prg);
    g_ready = false;
    if (g_geo.vao || g_prg.id) {
        LOG_ERROR("gpu", "debug draw resources could not be released for recovery");
        return false;
    }
    return true;
}

int dd_lines_queued() { return (int)((g_depth.size() + g_top.size()) / 2); }

}  // namespace mare::render
