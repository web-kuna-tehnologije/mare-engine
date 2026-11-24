// mare::ui (see ui.hh) - microui's context, input feed and RHI renderer. 0.23.8, todo 427.
#include "ui.hh"

#include "../platform/input.hh"

extern "C" {
#include "../render/rhi.h"
#include "../core/diag.h"
}

#include <cstring>
#include <cstdlib>
#include <cstdio>

namespace mare::ui {
namespace {

// The atlas microui ships with: a 128x128 alpha sheet holding the font and the icons, and a
// rect per glyph. It is compiled as C (microui_atlas.c - designated initialisers) and read
// through these.
extern "C" {
const unsigned char *mare_ui_atlas_pixels(void);
const mu_Rect       *mare_ui_atlas_rects(void);
void mare_ui_atlas_size(int *w, int *h);
void mare_ui_atlas_ids(int *white, int *font);
}
const mu_Rect *atlas = nullptr;
int ATLAS_WIDTH = 0, ATLAS_HEIGHT = 0, ATLAS_WHITE = 0, ATLAS_FONT = 0;

mu_Context    g_ctx{};
bool          g_ready = false;
rhi_texture_t g_atlas{};
rhi_pipeline_t g_prg{};
rhi_geometry_t g_geo{};

// one quad = 6 vertices of (x, y, u, v, r, g, b, a)
enum { VFLOATS = 8, MAX_QUADS = 8192, MAX_VERTS = MAX_QUADS * 6 };
float *g_verts = nullptr;
int    g_nverts = 0;
int    g_fb_w = 0, g_fb_h = 0;
int    g_quads = 0, g_quads_last = 0;
float  g_bb[4] = { 1e9f, 1e9f, -1e9f, -1e9f }, g_bb_last[4] = {};
mu_Rect g_clip{ 0, 0, 0x1000000, 0x1000000 };

const char *UI_VS =
    "in vec2 a_pos; in vec2 a_uv; in vec4 a_col;\n"
    "uniform vec2 u_screen;\n"
    "out vec2 v_uv; out vec4 v_col;\n"
    "void main() {\n"
    "  v_uv = a_uv; v_col = a_col;\n"
    "  vec2 n = vec2(a_pos.x / u_screen.x * 2.0 - 1.0, 1.0 - a_pos.y / u_screen.y * 2.0);\n"
    "  gl_Position = vec4(n, 0.0, 1.0);\n"
    "}\n";
const char *UI_FS =
    "in vec2 v_uv; in vec4 v_col; out vec4 fragColor;\n"
    "uniform sampler2D u_atlas;\n"
    "void main() { fragColor = v_col * vec4(1.0, 1.0, 1.0, texture(u_atlas, v_uv).a); }\n";

int text_width_cb(mu_Font, const char *text, int len) { return text_width(text, len); }
int text_height_cb(mu_Font) { return text_height(); }

void flush() {
    if (!g_nverts || !g_ready) return;
    // the clip rect is in UI pixels with a top-left origin; the RHI's scissor is bottom-left
    int sx = g_clip.x, sy = g_fb_h - (g_clip.y + g_clip.h), sw = g_clip.w, sh = g_clip.h;
    if (sw < 0) sw = 0; if (sh < 0) sh = 0;
    rhi_scissor(sx, sy, sw, sh);
    rhi_geometry_update(&g_geo, g_verts, g_nverts);
    rhi_pipeline_bind(&g_prg);
    rhi_set_f2(rhi_uniform(&g_prg, "u_screen"), (float)g_fb_w, (float)g_fb_h);
    rhi_set_i1(rhi_uniform(&g_prg, "u_atlas"), 0);
    rhi_texture_bind(0, &g_atlas);
    rhi_draw(&g_geo, 0);
    g_quads += g_nverts / 6;
    g_nverts = 0;
}

void push_quad(mu_Rect dst, mu_Rect src, mu_Color color) {
    if (g_nverts + 6 > MAX_VERTS) flush();
    float u0 = src.x / (float)ATLAS_WIDTH, v0 = src.y / (float)ATLAS_HEIGHT;
    float u1 = (src.x + src.w) / (float)ATLAS_WIDTH, v1 = (src.y + src.h) / (float)ATLAS_HEIGHT;
    float x0 = (float)dst.x, y0 = (float)dst.y, x1 = (float)(dst.x + dst.w), y1 = (float)(dst.y + dst.h);
    float r = color.r / 255.f, g = color.g / 255.f, b = color.b / 255.f, a = color.a / 255.f;
    const float corner[6][4] = { { x0, y0, u0, v0 }, { x1, y0, u1, v0 }, { x0, y1, u0, v1 },
                                 { x1, y0, u1, v0 }, { x1, y1, u1, v1 }, { x0, y1, u0, v1 } };
    for (int i = 0; i < 6; ++i) {
        float *o = g_verts + (size_t)g_nverts * VFLOATS;
        o[0] = corner[i][0]; o[1] = corner[i][1]; o[2] = corner[i][2]; o[3] = corner[i][3];
        o[4] = r; o[5] = g; o[6] = b; o[7] = a;
        if (o[0] < g_bb[0]) g_bb[0] = o[0]; if (o[1] < g_bb[1]) g_bb[1] = o[1];
        if (o[0] > g_bb[2]) g_bb[2] = o[0]; if (o[1] > g_bb[3]) g_bb[3] = o[1];
        ++g_nverts;
    }
}

void draw_text(const char *text, mu_Vec2 pos, mu_Color color) {
    int x = pos.x;
    for (const char *p = text; *p; ++p) {
        if ((*p & 0xc0) == 0x80) continue;                    // a UTF-8 continuation byte
        int chr = (unsigned char)*p; if (chr > 127) chr = 127;
        mu_Rect src = atlas[ATLAS_FONT + chr];
        push_quad(mu_rect(x, pos.y, src.w, src.h), src, color);
        x += src.w;
    }
}

}  // namespace

int text_width(const char *text, int len) {
    int res = 0;
    for (const char *p = text; *p && len--; ++p) {
        if ((*p & 0xc0) == 0x80) continue;
        int chr = (unsigned char)*p; if (chr > 127) chr = 127;
        res += atlas[ATLAS_FONT + chr].w;
    }
    return res;
}
int text_height() { return 18; }
int quads_last_frame() { return g_quads_last; }
void quads_bbox(float *x0, float *y0, float *x1, float *y1) { *x0 = g_bb_last[0]; *y0 = g_bb_last[1]; *x1 = g_bb_last[2]; *y1 = g_bb_last[3]; }

mu_Context *context() { return g_ready ? &g_ctx : nullptr; }

mu_Container *exists(mu_Context *ctx, const char *name) {
    mu_Id id = mu_get_id(ctx, name, (int)strlen(name));
    int idx = mu_pool_get(ctx, ctx->container_pool, MU_CONTAINERPOOL_SIZE, id);
    return idx >= 0 ? &ctx->containers[idx] : nullptr;
}

bool init() {
    if (g_ready) return true;
    // the alpha sheet as RGBA: white everywhere, the sheet's value as alpha
    mare_ui_atlas_size(&ATLAS_WIDTH, &ATLAS_HEIGHT);
    mare_ui_atlas_ids(&ATLAS_WHITE, &ATLAS_FONT);
    atlas = mare_ui_atlas_rects();
    const unsigned char *atlas_texture = mare_ui_atlas_pixels();
    static unsigned char rgba[128 * 128 * 4];
    for (int i = 0; i < ATLAS_WIDTH * ATLAS_HEIGHT; ++i) {
        rgba[i * 4 + 0] = 255; rgba[i * 4 + 1] = 255; rgba[i * 4 + 2] = 255; rgba[i * 4 + 3] = atlas_texture[i];
    }
    g_atlas = rhi_texture_make(ATLAS_WIDTH, ATLAS_HEIGHT, RHI_FMT_RGBA8, RHI_FILTER_NEAREST, RHI_WRAP_CLAMP, rgba);

    static const rhi_attr_t attrs[] = { { "a_pos", 0, 2, 0, 0 }, { "a_uv", 0, 2, 8, 0 }, { "a_col", 0, 4, 16, 0 } };
    static const rhi_layout_t layout = { attrs, 3, { VFLOATS * (int)sizeof(float), 0 } };
    static const char *unis[] = { "u_screen", "u_atlas", nullptr };
    rhi_pipeline_desc_t pd{};
    pd.vs = UI_VS; pd.fs = UI_FS; pd.layout = &layout; pd.uniforms = unis;
    pd.depth_test = 0; pd.depth_write = 0; pd.blend = RHI_BLEND_ALPHA;
    g_prg = rhi_pipeline_make(&pd);

    g_verts = (float *)malloc((size_t)MAX_VERTS * VFLOATS * sizeof(float));
    if (!g_verts) return false;
    g_geo = rhi_geometry_make(&layout, g_verts, 6, nullptr, 0);   // grown by geometry_update

    mu_init(&g_ctx);
    g_ctx.text_width = text_width_cb;
    g_ctx.text_height = text_height_cb;
    g_ready = true;
    LOG_INFO("ui", "microui up: %dx%d atlas, RHI renderer, %d quads a batch", ATLAS_WIDTH, ATLAS_HEIGHT, MAX_QUADS);
    return true;
}

void shutdown() {
    if (!g_ready) return;
    rhi_geometry_free(&g_geo);
    rhi_texture_destroy(&g_atlas);
    free(g_verts); g_verts = nullptr;
    g_ready = false;
}

void feed(const platform::Input &in, int window_w, int window_h) {
    if (!g_ready) return;
    (void)window_w; (void)window_h;
    int mx = (int)in.mouse_x(), my = (int)in.mouse_y();
    mu_input_mousemove(&g_ctx, mx, my);
    if (in.wheel() != 0.0) mu_input_scroll(&g_ctx, 0, (int)(-in.wheel() * 30.0));
    static const int btn_map[3] = { MU_MOUSE_LEFT, MU_MOUSE_RIGHT, MU_MOUSE_MIDDLE };
    for (int i = 0; i < 3; ++i) {
        platform::ButtonState b = in.button(i);
        if (b == platform::BTN_DOWN) mu_input_mousedown(&g_ctx, mx, my, btn_map[i]);
        else if (b == platform::BTN_UP) mu_input_mouseup(&g_ctx, mx, my, btn_map[i]);
    }
    // the keys a UI acts on, from the events so a repeat counts as a keystroke
    struct { int glfw, mu; } keys[] = {
        { 341, MU_KEY_CTRL }, { 345, MU_KEY_CTRL }, { 340, MU_KEY_SHIFT }, { 344, MU_KEY_SHIFT },
        { 342, MU_KEY_ALT }, { 346, MU_KEY_ALT }, { 257, MU_KEY_RETURN }, { 259, MU_KEY_BACKSPACE },
    };
    for (auto &k : keys) {
        platform::ButtonState b = in.key(k.glfw);
        if (b == platform::BTN_DOWN) mu_input_keydown(&g_ctx, k.mu);
        else if (b == platform::BTN_UP) mu_input_keyup(&g_ctx, k.mu);
    }
    char text[64];
    int n = 0;
    for (int i = 0; i < in.text_count() && n < (int)sizeof text - 1; ++i) {
        unsigned cp = in.text_at(i);
        if (cp >= 32 && cp < 127) text[n++] = (char)cp;          // microui's font is ASCII
    }
    if (n) { text[n] = 0; mu_input_text(&g_ctx, text); }
}

void begin() { if (g_ready) mu_begin(&g_ctx); }

void end_and_draw(int fb_w, int fb_h) {
    if (!g_ready) return;
    mu_end(&g_ctx);
    // The UI is the last thing in a frame and owns where it goes: bind the window's backbuffer
    // and take the whole viewport. Without this it inherits whatever the previous pass left
    // bound - in a staged battle that is an offscreen target with its own viewport, and the
    // panels are drawn somewhere nobody can see.
    rhi_backbuffer(fb_w, fb_h);
    rhi_viewport(0, 0, fb_w, fb_h);
    g_fb_w = fb_w; g_fb_h = fb_h;
    g_clip = mu_rect(0, 0, fb_w, fb_h);
    g_nverts = 0; g_quads = 0;
    g_bb[0] = g_bb[1] = 1e9f; g_bb[2] = g_bb[3] = -1e9f;
    mu_Command *cmd = nullptr;
    while (mu_next_command(&g_ctx, &cmd)) {
        switch (cmd->type) {
        case MU_COMMAND_TEXT: draw_text(cmd->text.str, cmd->text.pos, cmd->text.color); break;
        case MU_COMMAND_RECT: push_quad(cmd->rect.rect, atlas[ATLAS_WHITE], cmd->rect.color); break;
        case MU_COMMAND_ICON: {
            mu_Rect src = atlas[cmd->icon.id];
            int x = cmd->icon.rect.x + (cmd->icon.rect.w - src.w) / 2;
            int y = cmd->icon.rect.y + (cmd->icon.rect.h - src.h) / 2;
            push_quad(mu_rect(x, y, src.w, src.h), src, cmd->icon.color);
            break;
        }
        case MU_COMMAND_CLIP: flush(); g_clip = cmd->clip.rect; break;
        default: break;
        }
    }
    flush();
    rhi_scissor_off();
    g_quads_last = g_quads;
    for (int i = 0; i < 4; ++i) g_bb_last[i] = g_bb[i];
}

}  // namespace mare::ui
