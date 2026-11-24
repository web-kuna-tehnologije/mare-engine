// mare_standalone - the engine on its own (scope item 5).
//
// "Keep the engine standalone: usable as a native library, in a headless simulation, in a game
// executable or inside the editor." This program is the proof for the first two, and the window
// it opens is the proof the third has a path: it links mare_engine and the GLFW platform
// backend and NOTHING else - no v3 framework, no Mare Liberum, no renderer, no simulation. If
// this builds and runs, the engine is a library rather than a half of one executable.
//
//   mare_standalone --headless            engine up, asset store opened, one asset loaded, out
//   mare_standalone [--frames N] [--shot out.ppm] [--hidden]
//   mare_standalone --draw [--asset NAME]  0.23.7: the engine DRAWS - an asset from its own pipeline,
//                                          through its own RHI and GL backend, in its own window
//
// What it exercises, in order: EngineContext (lifecycle and ownership), the job system, the
// asset registry and the glTF loader with no GPU, and then mare::platform - a window, a GL
// context, the frame loop, input, and a framebuffer read back to a file.

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

#include "core/diag.h"
#include "assets/asset.h"
#include "runtime/engine_context.hh"
#include "platform/platform.hh"
#ifdef MARE_STANDALONE_DRAW
#include <cmath>
#include "render/rhi.h"
#include "render/backends/rhi_backends.h"
#endif

namespace {

int write_ppm(const char *path, const unsigned char *rgb, int w, int h) {
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    fwrite(rgb, 1, (size_t)w * h * 3, f);
    fclose(f);
    return 1;
}

// The engine's asset path with no GPU anywhere in it: register whatever store is reachable,
// then load the first asset of a type and report what the loader made of it.
void exercise_assets(mare::runtime::EngineContext &engine) {
    int store = 0, extra = 0;
    int n = engine.open_asset_stores(&store, &extra);
    printf("assets     : %d registered (%d store + %d extra) from %s\n", n, store, extra, asset_root());
    if (n <= 0) { printf("             (no store reachable from here - the engine is up all the same)\n"); return; }
    for (int i = 0; i < asset_count(); ++i) {
        asset_t *a = asset_at(i);
        if (!a) continue;
        if (!asset_load(a)) continue;                 // skip the ones whose meshes are missing
        printf("             loaded '%s' (%s): %d LODs, %d tris at LOD0, %.2f x %.2f x %.2f, scale %.4f\n",
               a->desc.name, asset_type_name(a->desc.type), a->nlods, a->lod[0].nidx / 3,
               a->bmax[0] - a->bmin[0], a->bmax[1] - a->bmin[1], a->bmax[2] - a->bmin[2], a->scale);
        asset_unload(a);
        break;
    }
}


#ifdef MARE_STANDALONE_DRAW
// ---- 0.23.7: the engine draws on its own -------------------------------------------------
// Everything below is engine: the asset comes out of the asset pipeline (CPU LODs, the embedded
// albedo), the GPU objects are made through the RHI, and the GL backend that makes them is the
// engine's (mare_render_backends) on the engine's window. No game code, no framework.
static void m4_mul(float *o, const float *a, const float *b) {          // column-major o = a * b
    float t[16];
    for (int c = 0; c < 4; ++c) for (int r = 0; r < 4; ++r) {
        float v = 0.f; for (int k = 0; k < 4; ++k) v += a[k * 4 + r] * b[c * 4 + k]; t[c * 4 + r] = v; }
    memcpy(o, t, sizeof t);
}
static void m4_persp(float *m, float fovy, float aspect, float n, float f) {
    float t = 1.f / tanf(fovy * 0.5f); memset(m, 0, 16 * sizeof(float));
    m[0] = t / aspect; m[5] = t; m[10] = (f + n) / (n - f); m[11] = -1.f; m[14] = 2.f * f * n / (n - f);
}
static void m4_look(float *m, const float *e, const float *c, const float *up) {
    float f[3] = { c[0] - e[0], c[1] - e[1], c[2] - e[2] }; float fl = sqrtf(f[0]*f[0] + f[1]*f[1] + f[2]*f[2]); for (float &v : f) v /= fl;
    float s[3] = { f[1]*up[2] - f[2]*up[1], f[2]*up[0] - f[0]*up[2], f[0]*up[1] - f[1]*up[0] }; float sl = sqrtf(s[0]*s[0] + s[1]*s[1] + s[2]*s[2]); for (float &v : s) v /= sl;
    float u[3] = { s[1]*f[2] - s[2]*f[1], s[2]*f[0] - s[0]*f[2], s[0]*f[1] - s[1]*f[0] };
    float r[16] = { s[0], u[0], -f[0], 0, s[1], u[1], -f[1], 0, s[2], u[2], -f[2], 0,
                    -(s[0]*e[0] + s[1]*e[1] + s[2]*e[2]), -(u[0]*e[0] + u[1]*e[1] + u[2]*e[2]), f[0]*e[0] + f[1]*e[1] + f[2]*e[2], 1 };
    memcpy(m, r, sizeof r);
}

static const char *VIEW_VS =
    "in vec3 a_pos; in vec3 a_nrm; in vec3 a_col;\n"
    "uniform mat4 u_vp; uniform mat4 u_model;\n"
    "out vec3 v_n; out vec3 v_col;\n"
    "void main() { v_n = mat3(u_model) * a_nrm; v_col = a_col; gl_Position = u_vp * (u_model * vec4(a_pos, 1.0)); }\n";
static const char *VIEW_FS =
    "in vec3 v_n; in vec3 v_col; out vec4 fragColor;\n"
    "uniform sampler2D u_tex; uniform float u_textured; uniform vec3 u_sun;\n"
    "void main() {\n"
    "  vec3 n = normalize(v_n); if (!gl_FrontFacing) n = -n;\n"
    "  vec3 base = u_textured > 0.5 ? texture(u_tex, v_col.xy).rgb : v_col;\n"   // a uv_tex asset carries its UVs in the colour channel
    "  float l = 0.30 + 0.70 * max(dot(n, u_sun), 0.0) + 0.15 * max(n.y, 0.0);\n"
    "  fragColor = vec4(base * l, 1.0);\n"
    "}\n";

struct Viewer {
    rhi_pipeline_t prg{}; rhi_geometry_t geo{}; rhi_texture_t tex{}; int textured = 0;
    float radius = 1.f, cy = 0.f; int ok = 0; const char *name = "";
};

static int viewer_open(Viewer &v, const char *want) {
    asset_t *a = nullptr;
    if (want) { a = asset_find(want); if (a && !asset_load(a)) a = nullptr; }
    for (int i = 0; !a && i < asset_count(); ++i) {               // otherwise the first ship hull that loads
        asset_t *c = asset_at(i);
        if (c && c->desc.type == ASSET_SHIP && asset_load(c)) a = c;
    }
    if (!a) { printf("draw       : no drawable asset reachable\n"); return 0; }
    int li = a->nlods > 1 && a->lod[1].verts ? 1 : 0;
    const asset_lod_t &L = a->lod[li];
    if (!L.verts || !L.nverts) { printf("draw       : '%s' has no CPU vertices\n", a->desc.name); return 0; }
    static const rhi_attr_t attrs[] = { { "a_pos", 0, 3, 0, 0 }, { "a_nrm", 0, 3, 12, 0 }, { "a_col", 0, 3, 24, 0 } };
    static const rhi_layout_t layout = { attrs, 3, { 12 * (int)sizeof(float), 0 } };
    static const char *unis[] = { "u_vp", "u_model", "u_tex", "u_textured", "u_sun", NULL };
    rhi_pipeline_desc_t pd{}; pd.vs = VIEW_VS; pd.fs = VIEW_FS; pd.layout = &layout; pd.uniforms = unis;
    pd.depth_test = 1; pd.depth_write = 1; pd.blend = RHI_BLEND_NONE;
    v.prg = rhi_pipeline_make(&pd);
    v.geo = rhi_geometry_make(&layout, L.verts, L.nverts, L.idx, L.nidx);
    if (a->desc.uv_tex == 2 && a->albedo.px) {
        v.tex = rhi_texture_make(a->albedo.w, a->albedo.h, RHI_FMT_RGB8, RHI_FILTER_MIPMAP, RHI_WRAP_REPEAT, a->albedo.px);
        v.textured = 1;
    }
    v.radius = a->radius > 0.f ? a->radius : 1.f;
    v.cy = 0.5f * (a->bmin[1] + a->bmax[1]);
    v.name = a->desc.name; v.ok = 1;
    printf("draw       : '%s' LOD %d, %d tris, %s, through the engine's RHI (%s backend)\n",
           a->desc.name, li, L.nidx / 3, v.textured ? "its embedded albedo" : "vertex colours", "gl");
    return 1;
}

static void viewer_frame(Viewer &v, int w, int h, float t) {
    rhi_frame_begin(w, h, 0.42f, 0.55f, 0.68f);
    if (!v.ok) return;
    float vp[16], P[16], V[16], M[16];
    float yaw = 0.6f + 0.35f * t, d = v.radius * 1.45f;
    float eye[3] = { d * 0.82f, v.cy + d * 0.32f, d * 0.57f }, ctr[3] = { 0.f, v.cy, 0.f }, up[3] = { 0.f, 1.f, 0.f };
    m4_persp(P, 0.75f, (float)w / (float)(h ? h : 1), v.radius * 0.05f, v.radius * 10.f);
    m4_look(V, eye, ctr, up); m4_mul(vp, P, V);
    float c = cosf(yaw), s = sinf(yaw);
    float m[16] = { c, 0, -s, 0,  0, 1, 0, 0,  s, 0, c, 0,  0, 0, 0, 1 }; memcpy(M, m, sizeof m);
    rhi_pipeline_bind(&v.prg);
    rhi_set_mat4(rhi_uniform(&v.prg, "u_vp"), vp);
    rhi_set_mat4(rhi_uniform(&v.prg, "u_model"), M);
    rhi_set_f1(rhi_uniform(&v.prg, "u_textured"), v.textured ? 1.f : 0.f);
    rhi_set_f3(rhi_uniform(&v.prg, "u_sun"), 0.48f, 0.78f, 0.40f);
    rhi_set_i1(rhi_uniform(&v.prg, "u_tex"), 0);
    if (v.textured) rhi_texture_bind(0, &v.tex);
    rhi_draw(&v.geo, 0);
}
#endif

}  // namespace

int main(int argc, char **argv) {
    bool headless = false, hidden = false, draw = false;
    const char *asset_name = nullptr;   // 0.23.14: read only by the viewer below (clang: set-but-unused in a headless build)
    int frames = 120;
    const char *shot = nullptr, *assets_dir = nullptr;
    (void)asset_name;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--headless")) headless = true;
        else if (!strcmp(argv[i], "--hidden")) hidden = true;
        else if (!strcmp(argv[i], "--frames") && i + 1 < argc) frames = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--shot") && i + 1 < argc) shot = argv[++i];
        else if (!strcmp(argv[i], "--assets") && i + 1 < argc) assets_dir = argv[++i];
        else if (!strcmp(argv[i], "--draw")) draw = true;
        else if (!strcmp(argv[i], "--asset") && i + 1 < argc) asset_name = argv[++i];
        else { printf("usage: mare_standalone [--headless] [--hidden] [--frames N] [--shot out.ppm] [--assets DIR] [--draw [--asset NAME]]\n"); return 2; }
    }

    // 1. The engine, as a library. One object, one lifetime, everything it owns underneath it.
    mare::runtime::EngineConfig cfg;
    cfg.diag.logdir = "logs";
    cfg.diag.console_level = LOG_INFO;
    cfg.workers = -1;
    cfg.asset_root = assets_dir;
    cfg.name = "mare_standalone";
    auto engine = std::make_unique<mare::runtime::EngineContext>(cfg);
    printf("engine     : up, %d worker threads, context %p\n", engine->worker_count(), (void *)mare::runtime::EngineContext::current());

    // 2. The asset pipeline, with no GPU and no renderer.
    exercise_assets(*engine);

    if (headless) { printf("headless   : done - the engine ran with no window and no graphics API\n"); return 0; }

    // 3. The platform layer: a window and a GL context that owe nothing to any framework.
    mare::platform::WindowDesc wd;
    wd.title = "mare_standalone - the engine on its own";
    wd.width = 960; wd.height = 540;
    wd.visible = !hidden;
    wd.swap_interval = 1;
    auto win = mare::platform::create_window(wd);
    if (!win) { fprintf(stderr, "platform   : no window (backend %s)\n", mare::platform::backend_name()); return 1; }
    int fw = 0, fh = 0; win->framebuffer_size(&fw, &fh);
    printf("platform   : %s, %dx%d framebuffer, %.0f Hz monitor\n", mare::platform::backend_name(), fw, fh, win->refresh_hz());
#ifdef MARE_STANDALONE_DRAW
    Viewer viewer;
    if (draw) {
        // 4. The engine's renderer: glad on this context, the engine's backends in the registry
        int glv = rhi_gl_load();
        rhi_register_backends();
        rhi_init();
        printf("render     : GL %d.%d through mare_render_backends\n", glv / 10000, glv % 10000);
        viewer_open(viewer, asset_name);
    }
#else
    if (draw) printf("render     : this build has no render backends (mare_render_backends not configured)\n");
#endif

    const double t0 = mare::platform::clock_seconds();
    int drawn = 0;
    for (int i = 0; i < frames && !win->should_close(); ++i) {
        win->poll();
        if (win->key_down(256 /* GLFW_KEY_ESCAPE */)) break;
        // A horizon that drifts: enough to prove the context is live and the swap chain runs.
        float t = (float)(mare::platform::clock_seconds() - t0);
        float s = 0.5f + 0.5f * (float)((t * 0.6) - (int)(t * 0.6));
#ifdef MARE_STANDALONE_DRAW
        if (draw) viewer_frame(viewer, fw, fh, t); else
#endif
        win->clear(0.05f + 0.10f * s, 0.09f + 0.16f * s, 0.16f + 0.22f * s);
        ++drawn;
        if (shot && i == frames - 2) {               // capture before the last swap
            std::unique_ptr<unsigned char[]> px(new unsigned char[(size_t)fw * fh * 3]);
            if (win->capture_rgb(px.get(), fw, fh) && write_ppm(shot, px.get(), fw, fh))
                printf("screenshot : %s (%dx%d)\n", shot, fw, fh);
        }
        win->swap();
    }
    double secs = mare::platform::clock_seconds() - t0;
    printf("frames     : %d in %.2f s (%.1f fps)\n", drawn, secs, secs > 0 ? drawn / secs : 0.0);
    win.reset();
    printf("done       : engine and platform both down cleanly\n");
    return 0;
}
