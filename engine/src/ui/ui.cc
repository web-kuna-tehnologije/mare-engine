// mare::ui (see ui.hh) - microui's context, input feed and RHI renderer. 0.23.8, todo 427.
// The skin (load_skin) adds baked TrueType faces and painted frames on top of the same renderer.
#include "ui.hh"

#include "../platform/input.hh"

extern "C" {
#include "../render/rhi.h"
#include "../core/diag.h"
}

#include <cstring>
#include <cstdlib>
#include <cstdio>
#include <cmath>
#include <limits>
#include <utility>
#include <vector>

#define STBRP_STATIC
#define STB_RECT_PACK_IMPLEMENTATION
#include "../../../ext/ext-ui/ext-cimgui/3rd/imgui/imstb_rectpack.h"
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include "../../../ext/ext-ui/ext-cimgui/3rd/imgui/imstb_truetype.h"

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
rhi_texture_t g_orphan_atlas{};
rhi_pipeline_t g_prg{};
rhi_geometry_t g_geo{};

// one quad = 6 vertices of (x, y, u, v, r, g, b, a)
enum { VFLOATS = 8, MAX_QUADS = 16384, MAX_VERTS = MAX_QUADS * 6 };
float *g_verts = nullptr;
int    g_nverts = 0;
int    g_fb_w = 0, g_fb_h = 0;
int    g_quads = 0, g_quads_last = 0;
float  g_bb[4] = { 1e9f, 1e9f, -1e9f, -1e9f }, g_bb_last[4] = {};
mu_Rect g_clip{ 0, 0, 0x1000000, 0x1000000 };

// ---- skin state ----------------------------------------------------------------------------
enum { SKIN_AW = 1024, SKIN_PACK_H = 2048, SKIN_AH = SKIN_PACK_H + 72 };
enum { CMD_SKIN = MU_COMMAND_MAX + 16 };
enum { KIND_FRAME, KIND_GLYPH, KIND_DISC, KIND_RING, KIND_DIAMOND, KIND_TRI, KIND_IMAGE };
struct SkinCommand { mu_BaseCommand base; int kind, style; mu_Rect rect; mu_Color color; unsigned cp; float p[6]; };

struct Face {
    bool ok = false;
    int line_h = 18; float base = 14.f;
    stbtt_packedchar ascii[95], latin[224], punct[44];
};
struct IconGlyph { unsigned cp; stbtt_packedchar small, large; };
const float ICON_SMALL = 22.f, ICON_LARGE = 40.f;

bool g_skin = false;
Face g_face[FONT_COUNT];
std::vector<IconGlyph> g_icons;
mu_Rect g_micon[MU_ICON_MAX];
mu_Rect g_white{}, g_disc{}, g_ring{}, g_diamond{};
bool g_selected = false;
mu_Rect g_title_text{ 0, 0, 0, 0 };   // the next text inside it is a window title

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
const char *IMG_FS =
    "in vec2 v_uv; in vec4 v_col; out vec4 fragColor;\n"
    "uniform sampler2D u_atlas;\n"
    "void main() { fragColor = v_col * texture(u_atlas, v_uv); }\n";

rhi_pipeline_t g_img_prg{};
std::vector<rhi_texture_t> g_images(1);   // slot 0 is "no image"
struct ImageSource { int w = 0, h = 0; std::vector<unsigned char> pixels; };
std::vector<ImageSource> g_image_sources(1);
std::vector<unsigned char> g_atlas_source;
bool g_recovery_active = false;
bool g_recovery_was_ready = false;

unsigned utf8_next(const char *&p, const char *end) {
    unsigned char c = (unsigned char)*p++;
    if (c < 0x80) return c;
    int extra = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : 0;
    unsigned cp = c & (0x3f >> extra);
    if (!extra) return '?';
    while (extra-- && p < end && ((unsigned char)*p & 0xc0) == 0x80) cp = (cp << 6) | ((unsigned char)*p++ & 0x3f);
    return cp;
}

const stbtt_packedchar *face_glyph(const Face &f, unsigned cp) {
    if (cp >= 32 && cp < 127) return &f.ascii[cp - 32];
    if (cp >= 160 && cp < 384) return &f.latin[cp - 160];
    if (cp >= 0x2010 && cp < 0x203C) return &f.punct[cp - 0x2010];
    return &f.ascii['?' - 32];
}

int face_of(mu_Font font) {
    intptr_t f = (intptr_t)font;
    return f >= 0 && f < FONT_COUNT && g_face[f].ok ? (int)f : FONT_BODY;
}

int skin_text_width(int font, const char *text, int len) {
    const Face &f = g_face[font];
    const char *end = text + (len < 0 ? strlen(text) : (size_t)len);
    float w = 0.f;
    for (const char *p = text; p < end && *p;) w += face_glyph(f, utf8_next(p, end))->xadvance;
    return (int)ceilf(w);
}

int text_width_cb(mu_Font font, const char *text, int len) {
    return g_skin ? skin_text_width(face_of(font), text, len) : text_width(text, len);
}
int text_height_cb(mu_Font font) { return g_skin ? g_face[face_of(font)].line_h : text_height(); }

void flush_with(rhi_pipeline_t *prg, rhi_texture_t *tex) {
    if (!g_nverts || !g_ready) return;
    // the clip rect is in UI pixels with a top-left origin; the RHI's scissor is bottom-left
    int sx = g_clip.x, sy = g_fb_h - (g_clip.y + g_clip.h), sw = g_clip.w, sh = g_clip.h;
    if (sw < 0) sw = 0; if (sh < 0) sh = 0;
    rhi_scissor(sx, sy, sw, sh);
    rhi_geometry_update(&g_geo, g_verts, g_nverts);
    rhi_pipeline_bind(prg);
    rhi_set_f2(rhi_uniform(prg, "u_screen"), (float)g_fb_w, (float)g_fb_h);
    rhi_set_i1(rhi_uniform(prg, "u_atlas"), 0);
    rhi_texture_bind(0, tex);
    rhi_draw(&g_geo, 0);
    g_quads += g_nverts / 6;
    g_nverts = 0;
}
void flush() { flush_with(&g_prg, &g_atlas); }

void vert(float x, float y, float u, float v, mu_Color c) {
    float *o = g_verts + (size_t)g_nverts * VFLOATS;
    o[0] = x; o[1] = y; o[2] = u; o[3] = v;
    o[4] = c.r / 255.f; o[5] = c.g / 255.f; o[6] = c.b / 255.f; o[7] = c.a / 255.f;
    if (x < g_bb[0]) g_bb[0] = x; if (y < g_bb[1]) g_bb[1] = y;
    if (x > g_bb[2]) g_bb[2] = x; if (y > g_bb[3]) g_bb[3] = y;
    ++g_nverts;
}

void quad_uv(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, mu_Color top, mu_Color bottom) {
    if (x1 <= x0 || y1 <= y0) return;
    if (g_nverts + 6 > MAX_VERTS) flush();
    vert(x0, y0, u0, v0, top); vert(x1, y0, u1, v0, top); vert(x0, y1, u0, v1, bottom);
    vert(x1, y0, u1, v0, top); vert(x1, y1, u1, v1, bottom); vert(x0, y1, u0, v1, bottom);
}

void push_quad(mu_Rect dst, mu_Rect src, mu_Color color) {
    float iw = 1.f / ATLAS_WIDTH, ih = 1.f / ATLAS_HEIGHT;
    quad_uv((float)dst.x, (float)dst.y, (float)(dst.x + dst.w), (float)(dst.y + dst.h),
            src.x * iw, src.y * ih, (src.x + src.w) * iw, (src.y + src.h) * ih, color, color);
}

// ---- painted primitives --------------------------------------------------------------------
mu_Color rgba(int r, int g, int b, int a = 255) { return mu_Color{ (unsigned char)r, (unsigned char)g, (unsigned char)b, (unsigned char)a }; }
mu_Color with_alpha(mu_Color c, int a) { c.a = (unsigned char)(a < 0 ? 0 : a > 255 ? 255 : a); return c; }
mu_Color scaled(mu_Color c, float k) {
    auto s = [k](unsigned char v) { float r = v * k; return (unsigned char)(r > 255.f ? 255.f : r); };
    return mu_Color{ s(c.r), s(c.g), s(c.b), c.a };
}

void fill(float x0, float y0, float x1, float y1, mu_Color top, mu_Color bottom) {
    float u = (g_white.x + g_white.w * 0.5f) / ATLAS_WIDTH, v = (g_white.y + g_white.h * 0.5f) / ATLAS_HEIGHT;
    quad_uv(x0, y0, x1, y1, u, v, u, v, top, bottom);
}
void fill(float x0, float y0, float x1, float y1, mu_Color c) { fill(x0, y0, x1, y1, c, c); }
void outline(float x0, float y0, float x1, float y1, float t, mu_Color c) {
    fill(x0, y0, x1, y0 + t, c); fill(x0, y1 - t, x1, y1, c);
    fill(x0, y0 + t, x0 + t, y1 - t, c); fill(x1 - t, y0 + t, x1, y1 - t, c);
}
void sprite(mu_Rect src, float x0, float y0, float x1, float y1, mu_Color top, mu_Color bottom) {
    float iw = 1.f / ATLAS_WIDTH, ih = 1.f / ATLAS_HEIGHT;
    quad_uv(x0, y0, x1, y1, src.x * iw, src.y * ih, (src.x + src.w) * iw, (src.y + src.h) * ih, top, bottom);
}
void tri(float x0, float y0, float x1, float y1, float x2, float y2, mu_Color c) {
    if (g_nverts + 3 > MAX_VERTS) flush();
    float u = (g_white.x + g_white.w * 0.5f) / ATLAS_WIDTH, v = (g_white.y + g_white.h * 0.5f) / ATLAS_HEIGHT;
    vert(x0, y0, u, v, c); vert(x1, y1, u, v, c); vert(x2, y2, u, v, c);
}

const mu_Color GOLD = { 196, 160, 98, 255 };

void corner_ornaments(float x0, float y0, float x1, float y1, mu_Color c) {
    const float L = 14.f, T = 2.f, D = 4.f;
    // heavier L brackets on the outer rule and a small diamond at each corner
    fill(x0, y0, x0 + L, y0 + T, c); fill(x0, y0, x0 + T, y0 + L, c);
    fill(x1 - L, y0, x1, y0 + T, c); fill(x1 - T, y0, x1, y0 + L, c);
    fill(x0, y1 - T, x0 + L, y1, c); fill(x0, y1 - L, x0 + T, y1, c);
    fill(x1 - L, y1 - T, x1, y1, c); fill(x1 - T, y1 - L, x1, y1, c);
    sprite(g_diamond, x0 + 3 - D + 2, y0 + 3 - D + 2, x0 + 3 + D + 2, y0 + 3 + D + 2, c, c);
    sprite(g_diamond, x1 - 5 - D, y0 + 5 - D, x1 - 5 + D, y0 + 5 + D, c, c);
    sprite(g_diamond, x0 + 5 - D, y1 - 5 - D, x0 + 5 + D, y1 - 5 + D, c, c);
    sprite(g_diamond, x1 - 5 - D, y1 - 5 - D, x1 - 5 + D, y1 - 5 + D, c, c);
}

void rule_with_diamond(float x0, float x1, float y, mu_Color c) {
    float cx = (x0 + x1) * 0.5f;
    fill(x0, y, cx - 7, y + 1, with_alpha(c, c.a / 2), c);
    fill(cx + 7, y, x1, y + 1, c, with_alpha(c, c.a / 2));
    sprite(g_diamond, cx - 4, y - 3.5f, cx + 4, y + 4.5f, c, c);
}

void button_face(float x0, float y0, float x1, float y1, mu_Color top, mu_Color bottom, mu_Color border) {
    fill(x0, y0, x1, y1, top, bottom);
    fill(x0 + 1, y0 + 1, x1 - 1, y0 + 2, rgba(255, 255, 255, 18));
    outline(x0, y0, x1, y1, 1, border);
}

void paint(int style, mu_Rect r, mu_Color tint) {
    float x0 = (float)r.x, y0 = (float)r.y, x1 = (float)(r.x + r.w), y1 = (float)(r.y + r.h);
    switch (style) {
    case SKIN_PANEL: {
        for (int k = 1; k <= 5; ++k) outline(x0 - k, y0 - k, x1 + k, y1 + k, 1, rgba(0, 0, 0, 70 - k * 12));
        mu_Color top = tint.a ? tint : rgba(24, 38, 46, 238), bottom = tint.a ? scaled(tint, 0.55f) : rgba(11, 19, 25, 244);
        fill(x0, y0, x1, y1, top, bottom);
        outline(x0, y0, x1, y1, 1, GOLD);
        outline(x0 + 4, y0 + 4, x1 - 4, y1 - 4, 1, with_alpha(GOLD, 85));
        corner_ornaments(x0, y0, x1, y1, GOLD);
        break; }
    case SKIN_TITLE:
        fill(x0 + 1, y0 + 1, x1 - 1, y1, rgba(40, 58, 66, 200), rgba(18, 29, 36, 120));
        rule_with_diamond(x0 + 10, x1 - 10, y1 - 1, with_alpha(GOLD, 190));
        break;
    case SKIN_TOPBAR:
        fill(x0, y0, x1, y1, rgba(22, 33, 40, 246), rgba(9, 15, 19, 246));
        fill(x0, y1 - 2, x1, y1 - 1, with_alpha(GOLD, 230));
        fill(x0, y1 - 1, x1, y1, rgba(0, 0, 0, 160));
        for (int k = 0; k < 4; ++k) fill(x0, y1 + k, x1, y1 + k + 1, rgba(0, 0, 0, 60 - k * 15));
        break;
    case SKIN_BUTTON:        button_face(x0, y0, x1, y1, rgba(42, 63, 67, 245), rgba(22, 35, 40, 245), with_alpha(GOLD, 140)); break;
    case SKIN_BUTTON_HOVER:  button_face(x0, y0, x1, y1, rgba(60, 86, 88, 250), rgba(31, 49, 54, 250), with_alpha(GOLD, 235)); break;
    case SKIN_BUTTON_ACTIVE:
    case SKIN_SELECTED:      button_face(x0, y0, x1, y1, rgba(142, 40, 44, 250), rgba(92, 21, 26, 250), with_alpha(GOLD, 225)); break;
    case SKIN_SELECTED_HOVER: button_face(x0, y0, x1, y1, rgba(166, 52, 56, 252), rgba(110, 28, 33, 252), with_alpha(GOLD, 255)); break;
    case SKIN_INPUT:         fill(x0, y0, x1, y1, rgba(6, 11, 15, 225)); outline(x0, y0, x1, y1, 1, with_alpha(GOLD, 80)); break;
    case SKIN_INPUT_HOVER:   fill(x0, y0, x1, y1, rgba(12, 20, 25, 230)); outline(x0, y0, x1, y1, 1, with_alpha(GOLD, 140)); break;
    case SKIN_INPUT_FOCUS:   fill(x0, y0, x1, y1, rgba(12, 20, 25, 235)); outline(x0, y0, x1, y1, 1, with_alpha(GOLD, 230)); break;
    case SKIN_SCROLL:        fill(x0 + 2, y0, x1 - 2, y1, rgba(4, 8, 10, 160)); break;
    case SKIN_THUMB:         fill(x0 + 2, y0, x1 - 2, y1, rgba(206, 170, 106, 230), rgba(128, 99, 58, 230)); break;
    case SKIN_WELL:          fill(x0, y0, x1, y1, tint.a ? tint : rgba(5, 10, 14, 150)); outline(x0, y0, x1, y1, 1, with_alpha(GOLD, 70)); break;
    case SKIN_ROW_HOVER:     fill(x0, y0, x1, y1, rgba(255, 236, 190, 20)); break;
    case SKIN_DIVIDER:       rule_with_diamond(x0, x1, floorf((y0 + y1) * 0.5f), with_alpha(GOLD, tint.a ? tint.a : 150)); break;
    case SKIN_PARCHMENT:
        fill(x0, y0, x1, y1, rgba(232, 216, 182, 250), rgba(203, 183, 144, 250));
        outline(x0, y0, x1, y1, 1, rgba(112, 84, 46, 255));
        outline(x0 + 3, y0 + 3, x1 - 3, y1 - 3, 1, rgba(140, 110, 66, 110));
        break;
    case SKIN_TINT:
        fill(x0, y0, x1, y1, tint, scaled(tint, 0.62f));
        fill(x0 + 1, y0 + 1, x1 - 1, y0 + 2, rgba(255, 255, 255, 22));
        outline(x0, y0, x1, y1, 1, with_alpha(GOLD, 200));
        break;
    case SKIN_BAR:           fill(x0, y0, x1, y1, rgba(3, 7, 9, 215)); outline(x0, y0, x1, y1, 1, rgba(0, 0, 0, 170)); break;
    case SKIN_CIRCLE: case SKIN_CIRCLE_HOVER: case SKIN_CIRCLE_ACTIVE: {
        mu_Color top = style == SKIN_CIRCLE_ACTIVE ? rgba(150, 44, 48) : style == SKIN_CIRCLE_HOVER ? rgba(62, 88, 92) : rgba(36, 55, 60);
        mu_Color bottom = style == SKIN_CIRCLE_ACTIVE ? rgba(88, 20, 25) : style == SKIN_CIRCLE_HOVER ? rgba(28, 44, 50) : rgba(12, 21, 27);
        sprite(g_disc, x0 - 2, y0 - 2, x1 + 2, y1 + 2, rgba(0, 0, 0, 120), rgba(0, 0, 0, 120));
        sprite(g_disc, x0, y0, x1, y1, rgba(222, 186, 118), rgba(150, 114, 62));
        sprite(g_disc, x0 + 2, y0 + 2, x1 - 2, y1 - 2, top, bottom);
        sprite(g_ring, x0 + 4, y0 + 4, x1 - 4, y1 - 4, with_alpha(GOLD, style == SKIN_CIRCLE ? 90 : 170), with_alpha(GOLD, style == SKIN_CIRCLE ? 90 : 170));
        break; }
    default: break;
    }
}

const IconGlyph *icon_glyph(unsigned cp) {
    for (const IconGlyph &g : g_icons) if (g.cp == cp) return &g;
    return nullptr;
}

void draw_icon_glyph(unsigned cp, mu_Rect r, mu_Color color) {
    const IconGlyph *g = icon_glyph(cp);
    if (!g) return;
    bool large = r.h > 30;
    const stbtt_packedchar &pc = large ? g->large : g->small;
    float em = large ? ICON_LARGE : ICON_SMALL, s = (float)(r.h < r.w ? r.h : r.w) / em;
    // Material Symbols draw inside a square em box sitting on the baseline
    float ox = r.x + (r.w - em * s) * 0.5f, oy = r.y + (r.h - em * s) * 0.5f;
    float x0 = ox + pc.xoff * s, x1 = ox + pc.xoff2 * s;
    float y0 = oy + (em + pc.yoff) * s - em * 0.12f * s, y1 = oy + (em + pc.yoff2) * s - em * 0.12f * s;
    float iw = 1.f / ATLAS_WIDTH, ih = 1.f / ATLAS_HEIGHT;
    quad_uv(x0, y0, x1, y1, pc.x0 * iw, pc.y0 * ih, pc.x1 * iw, pc.y1 * ih, color, color);
}

void draw_text(const char *text, mu_Font font, mu_Vec2 pos, mu_Color color) {
    if (g_skin) {
        int fi = face_of(font);
        // a window's title: microui draws it with the body face; the skin letters it in capitals
        if (g_title_text.w && pos.x >= g_title_text.x && pos.y >= g_title_text.y - 4 &&
            pos.x < g_title_text.x + g_title_text.w && pos.y < g_title_text.y + g_title_text.h && g_face[FONT_HEAD].ok) {
            fi = FONT_HEAD; color = rgba(236, 214, 164, color.a);
        }
        g_title_text = mu_Rect{ 0, 0, 0, 0 };
        const Face &f = g_face[fi];
        float x = (float)pos.x, y = (float)pos.y + f.base;
        float iw = 1.f / ATLAS_WIDTH, ih = 1.f / ATLAS_HEIGHT;
        const char *end = text + strlen(text);
        for (const char *p = text; p < end;) {
            const stbtt_packedchar *pc = face_glyph(f, utf8_next(p, end));
            if (pc->x1 > pc->x0)
                quad_uv(x + pc->xoff, y + pc->yoff, x + pc->xoff2, y + pc->yoff2,
                        pc->x0 * iw, pc->y0 * ih, pc->x1 * iw, pc->y1 * ih, color, color);
            x += pc->xadvance;
        }
        return;
    }
    int x = pos.x;
    for (const char *p = text; *p; ++p) {
        if ((*p & 0xc0) == 0x80) continue;                    // a UTF-8 continuation byte
        int chr = (unsigned char)*p; if (chr > 127) chr = 127;
        mu_Rect src = atlas[ATLAS_FONT + chr];
        push_quad(mu_rect(x, pos.y, src.w, src.h), src, color);
        x += src.w;
    }
}

void execute_skin(const SkinCommand &c) {
    switch (c.kind) {
    case KIND_FRAME:
        paint(c.style, c.rect, c.color);
        g_title_text = c.style == SKIN_TITLE ? c.rect : mu_Rect{ 0, 0, 0, 0 };
        break;
    case KIND_GLYPH: draw_icon_glyph(c.cp, c.rect, c.color); break;
    case KIND_DISC: case KIND_RING: case KIND_DIAMOND:
        sprite(c.kind == KIND_DISC ? g_disc : c.kind == KIND_RING ? g_ring : g_diamond,
               (float)c.rect.x, (float)c.rect.y, (float)(c.rect.x + c.rect.w), (float)(c.rect.y + c.rect.h), c.color, c.color);
        break;
    case KIND_TRI: tri(c.p[0], c.p[1], c.p[2], c.p[3], c.p[4], c.p[5], c.color); break;
    case KIND_IMAGE:
        if (c.cp > 0 && c.cp < g_images.size() && g_img_prg.id) {
            flush();
            quad_uv((float)c.rect.x, (float)c.rect.y, (float)(c.rect.x + c.rect.w), (float)(c.rect.y + c.rect.h),
                    c.p[0], c.p[1], c.p[2], c.p[3], c.color, c.color);
            flush_with(&g_img_prg, &g_images[c.cp]);
        }
        break;
    default: break;
    }
}

// microui's frames, painted
void skin_frame(mu_Context *ctx, mu_Rect rect, int colorid) {
    int style = -1;
    switch (colorid) {
    case MU_COLOR_WINDOWBG:    style = SKIN_PANEL; break;
    case MU_COLOR_TITLEBG:     style = SKIN_TITLE; break;
    case MU_COLOR_BUTTON:      style = g_selected ? SKIN_SELECTED : SKIN_BUTTON; break;
    case MU_COLOR_BUTTONHOVER: style = g_selected ? SKIN_SELECTED_HOVER : SKIN_BUTTON_HOVER; break;
    case MU_COLOR_BUTTONFOCUS: style = SKIN_BUTTON_ACTIVE; break;
    case MU_COLOR_BASE:        style = SKIN_INPUT; break;
    case MU_COLOR_BASEHOVER:   style = SKIN_INPUT_HOVER; break;
    case MU_COLOR_BASEFOCUS:   style = SKIN_INPUT_FOCUS; break;
    case MU_COLOR_SCROLLBASE:  style = SKIN_SCROLL; break;
    case MU_COLOR_SCROLLTHUMB: style = SKIN_THUMB; break;
    case MU_COLOR_PANELBG:     if (ctx->style->colors[MU_COLOR_PANELBG].a) style = SKIN_WELL; break;
    default: break;
    }
    if (style >= 0) draw_skin(ctx, rect, style);
    else mu_draw_rect(ctx, rect, ctx->style->colors[colorid]);
}

template <class Fill>
void push_skin(mu_Context *ctx, mu_Rect bounds, Fill &&fill_cmd) {
    if (!g_skin || !ctx) return;
    int clipped = mu_check_clip(ctx, bounds);
    if (clipped == MU_CLIP_ALL) return;
    if (clipped == MU_CLIP_PART) mu_set_clip(ctx, mu_get_clip_rect(ctx));
    auto *cmd = (SkinCommand *)mu_push_command(ctx, CMD_SKIN, sizeof(SkinCommand));
    cmd->kind = KIND_FRAME; cmd->style = 0; cmd->rect = bounds; cmd->color = mu_Color{ 0, 0, 0, 0 }; cmd->cp = 0;
    for (float &v : cmd->p) v = 0.f;
    fill_cmd(*cmd);
    if (clipped) mu_set_clip(ctx, mu_rect(0, 0, 0x1000000, 0x1000000));
}

std::vector<unsigned char> read_file(const char *path) {
    std::vector<unsigned char> data;
    if (!path) return data;
    FILE *f = fopen(path, "rb");
    if (!f) return data;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    if (n > 0) { data.resize((size_t)n); if (fread(data.data(), 1, (size_t)n, f) != (size_t)n) data.clear(); }
    fclose(f);
    return data;
}

bool bake_face(stbtt_pack_context &pc, const std::vector<unsigned char> &ttf, Face &face, float em, int line_h, int oversample) {
    stbtt_fontinfo info;
    if (ttf.empty() || !stbtt_InitFont(&info, ttf.data(), stbtt_GetFontOffsetForIndex(ttf.data(), 0))) return false;
    stbtt_PackSetOversampling(&pc, (unsigned)oversample, 1);
    stbtt_pack_range ranges[3] = {};
    ranges[0].font_size = STBTT_POINT_SIZE(em); ranges[0].first_unicode_codepoint_in_range = 32;     ranges[0].num_chars = 95;  ranges[0].chardata_for_range = face.ascii;
    ranges[1].font_size = STBTT_POINT_SIZE(em); ranges[1].first_unicode_codepoint_in_range = 160;    ranges[1].num_chars = 224; ranges[1].chardata_for_range = face.latin;
    ranges[2].font_size = STBTT_POINT_SIZE(em); ranges[2].first_unicode_codepoint_in_range = 0x2010; ranges[2].num_chars = 44;  ranges[2].chardata_for_range = face.punct;
    if (!stbtt_PackFontRanges(&pc, ttf.data(), 0, ranges, 3)) return false;
    float scale = stbtt_ScaleForMappingEmToPixels(&info, em);
    int bx0, by0, bx1, by1;
    float cap = stbtt_GetCodepointBox(&info, 'H', &bx0, &by0, &bx1, &by1) ? by1 * scale : em * 0.68f;
    face.line_h = line_h;
    face.base = floorf((line_h + cap) * 0.5f + 0.5f);   // capitals sit centred in the line
    face.ok = true;
    return true;
}

void make_sprites(std::vector<unsigned char> &alpha) {
    auto put = [&](int x, int y, unsigned char a) { alpha[(size_t)y * SKIN_AW + x] = a; };
    const int row = SKIN_PACK_H + 2;
    g_white = mu_rect(2, row, 8, 8);
    for (int y = 0; y < 12; ++y) for (int x = 0; x < 12; ++x) put(x, row - 2 + y, 255);
    // microui's own icons (close, check, collapsed, expanded), copied across
    int ix = 16;
    const unsigned char *old = mare_ui_atlas_pixels();
    int ow = 0, oh = 0; mare_ui_atlas_size(&ow, &oh);
    for (int id = 1; id < MU_ICON_MAX; ++id) {
        mu_Rect s = atlas[id];
        if (s.w > 32 || s.h > 32) { g_micon[id] = g_white; continue; }   // MU_ICON_ATLAS is the whole sheet
        for (int y = 0; y < s.h; ++y) for (int x = 0; x < s.w; ++x) put(ix + x, row + y, old[(s.y + y) * ow + s.x + x]);
        g_micon[id] = mu_rect(ix, row, s.w, s.h);
        ix += s.w + 2;
    }
    const int S = 64;
    auto shape = [&](int ox, auto &&coverage) {
        for (int y = 0; y < S; ++y) for (int x = 0; x < S; ++x) {
            float a = 0.f;
            for (int sy = 0; sy < 4; ++sy) for (int sx = 0; sx < 4; ++sx)
                a += coverage((x + (sx + 0.5f) / 4.f) - S * 0.5f, (y + (sy + 0.5f) / 4.f) - S * 0.5f) ? 1.f : 0.f;
            put(ox + x, row + y, (unsigned char)(a / 16.f * 255.f + 0.5f));
        }
        return mu_rect(ox, row, S, S);
    };
    g_disc = shape(200, [](float x, float y) { return x * x + y * y <= 31.f * 31.f; });
    g_ring = shape(270, [](float x, float y) { float d = sqrtf(x * x + y * y); return d <= 31.f && d >= 28.f; });
    g_diamond = shape(340, [](float x, float y) { return fabsf(x) + fabsf(y) <= 31.f; });
}

}  // namespace

int text_width(const char *text, int len) {
    if (g_skin) return skin_text_width(FONT_BODY, text, len);
    int res = 0;
    for (const char *p = text; *p && len--; ++p) {
        if ((*p & 0xc0) == 0x80) continue;
        int chr = (unsigned char)*p; if (chr > 127) chr = 127;
        res += atlas[ATLAS_FONT + chr].w;
    }
    return res;
}
int text_height() { return g_skin ? g_face[FONT_BODY].line_h : 18; }
int text_width_font(int font, const char *text, int len) {
    return g_skin ? skin_text_width(face_of((mu_Font)(intptr_t)font), text, len) : text_width(text, len);
}
int text_height_font(int font) { return g_skin ? g_face[face_of((mu_Font)(intptr_t)font)].line_h : 18; }
int quads_last_frame() { return g_quads_last; }
void quads_bbox(float *x0, float *y0, float *x1, float *y1) { *x0 = g_bb_last[0]; *y0 = g_bb_last[1]; *x1 = g_bb_last[2]; *y1 = g_bb_last[3]; }

mu_Context *context() { return g_ready ? &g_ctx : nullptr; }

mu_Container *exists(mu_Context *ctx, const char *name) {
    mu_Id id = mu_get_id(ctx, name, (int)strlen(name));
    int idx = mu_pool_get(ctx, ctx->container_pool, MU_CONTAINERPOOL_SIZE, id);
    return idx >= 0 ? &ctx->containers[idx] : nullptr;
}

bool skinned() { return g_skin; }
void set_selected(bool on) { g_selected = on; }

bool load_skin(const SkinDesc &desc) {
    if (!g_ready) return false;
    if (g_orphan_atlas.id) {
        LOG_ERROR("ui", "cannot load skin while a rejected atlas is retained");
        return false;
    }
    std::vector<unsigned char> body = read_file(desc.body_ttf), head = read_file(desc.head_ttf), icons = read_file(desc.icon_ttf);
    if (body.empty() || head.empty()) {
        LOG_WARN("ui", "skin fonts missing (%s, %s): keeping the bitmap font", desc.body_ttf ? desc.body_ttf : "-", desc.head_ttf ? desc.head_ttf : "-");
        return false;
    }
    std::vector<unsigned char> alpha((size_t)SKIN_AW * SKIN_AH, 0);
    stbtt_pack_context pc;
    if (!stbtt_PackBegin(&pc, alpha.data(), SKIN_AW, SKIN_PACK_H, SKIN_AW, 1, nullptr)) return false;
    std::vector<Face> faces((size_t)FONT_COUNT);
    bool ok = bake_face(pc, body, faces[FONT_BODY], 19.f, 18, 2) &&
              bake_face(pc, body, faces[FONT_SMALL], 16.f, 15, 2) &&
              bake_face(pc, head, faces[FONT_HEAD], 15.f, 18, 2) &&
              bake_face(pc, head, faces[FONT_TITLE], 25.f, 30, 2) &&
              bake_face(pc, body, faces[FONT_BIG], 25.f, 28, 2);
    std::vector<IconGlyph> glyphs;
    if (ok && !icons.empty() && desc.icons && desc.icon_count > 0) {
        glyphs.resize((size_t)desc.icon_count);
        std::vector<int> cps((size_t)desc.icon_count);
        std::vector<stbtt_packedchar> small((size_t)desc.icon_count), large((size_t)desc.icon_count);
        for (int i = 0; i < desc.icon_count; ++i) cps[(size_t)i] = (int)desc.icons[i];
        stbtt_PackSetOversampling(&pc, 1, 1);
        stbtt_pack_range r[2] = {};
        r[0].font_size = STBTT_POINT_SIZE(ICON_SMALL); r[0].array_of_unicode_codepoints = cps.data(); r[0].num_chars = desc.icon_count; r[0].chardata_for_range = small.data();
        r[1].font_size = STBTT_POINT_SIZE(ICON_LARGE); r[1].array_of_unicode_codepoints = cps.data(); r[1].num_chars = desc.icon_count; r[1].chardata_for_range = large.data();
        if (stbtt_PackFontRanges(&pc, icons.data(), 0, r, 2))
            for (int i = 0; i < desc.icon_count; ++i) glyphs[(size_t)i] = IconGlyph{ desc.icons[i], small[(size_t)i], large[(size_t)i] };
        else { LOG_WARN("ui", "skin: icon font did not fit the atlas"); glyphs.clear(); }
    }
    stbtt_PackEnd(&pc);
    if (!ok) { LOG_WARN("ui", "skin: a face failed to bake; keeping the bitmap font"); return false; }

    make_sprites(alpha);
    std::vector<unsigned char> rgba_px((size_t)SKIN_AW * SKIN_AH * 4);
    for (size_t i = 0; i < alpha.size(); ++i) { rgba_px[i * 4] = rgba_px[i * 4 + 1] = rgba_px[i * 4 + 2] = 255; rgba_px[i * 4 + 3] = alpha[i]; }
    rhi_texture_t replacement = rhi_texture_make(SKIN_AW, SKIN_AH, RHI_FMT_RGBA8,
                                                  RHI_FILTER_LINEAR, RHI_WRAP_CLAMP, rgba_px.data());
    if (!replacement.id) {
        LOG_ERROR("ui", "failed to create skin atlas");
        return false;
    }
    rhi_texture_destroy(&g_atlas);
    if (g_atlas.id) {
        LOG_ERROR("ui", "cannot replace retained UI atlas");
        rhi_texture_destroy(&replacement);
        if (replacement.id) g_orphan_atlas = replacement;
        return false;
    }
    g_atlas = replacement;
    g_atlas_source = std::move(rgba_px);
    ATLAS_WIDTH = SKIN_AW; ATLAS_HEIGHT = SKIN_AH;
    for (int i = 0; i < FONT_COUNT; ++i) g_face[i] = faces[i];
    g_icons.swap(glyphs);
    g_skin = true;
    g_ctx.draw_frame = skin_frame;
    LOG_INFO("ui", "skin up: %dx%d atlas, %d faces, %d icons", SKIN_AW, SKIN_AH, (int)FONT_COUNT, (int)g_icons.size());
    return true;
}

void draw_skin(mu_Context *ctx, mu_Rect r, int skin, mu_Color tint) {
    // a panel's shadow and a circle's halo reach a few pixels past its rect
    mu_Rect bounds = skin == SKIN_PANEL ? mu_rect(r.x - 6, r.y - 6, r.w + 12, r.h + 12) : mu_rect(r.x - 2, r.y - 2, r.w + 4, r.h + 6);
    push_skin(ctx, bounds, [&](SkinCommand &c) { c.kind = KIND_FRAME; c.style = skin; c.rect = r; c.color = tint; });
}
void draw_glyph(mu_Context *ctx, unsigned codepoint, mu_Rect r, mu_Color color) {
    push_skin(ctx, r, [&](SkinCommand &c) { c.kind = KIND_GLYPH; c.cp = codepoint; c.rect = r; c.color = color; });
}
void draw_disc(mu_Context *ctx, mu_Rect r, mu_Color color, bool ring) {
    push_skin(ctx, r, [&](SkinCommand &c) { c.kind = ring ? KIND_RING : KIND_DISC; c.rect = r; c.color = color; });
}
void draw_diamond(mu_Context *ctx, mu_Rect r, mu_Color color) {
    push_skin(ctx, r, [&](SkinCommand &c) { c.kind = KIND_DIAMOND; c.rect = r; c.color = color; });
}
void draw_triangle(mu_Context *ctx, float x0, float y0, float x1, float y1, float x2, float y2, mu_Color color) {
    float lx = fminf(x0, fminf(x1, x2)), ly = fminf(y0, fminf(y1, y2));
    float hx = fmaxf(x0, fmaxf(x1, x2)), hy = fmaxf(y0, fmaxf(y1, y2));
    mu_Rect b = mu_rect((int)floorf(lx), (int)floorf(ly), (int)ceilf(hx - lx) + 1, (int)ceilf(hy - ly) + 1);
    push_skin(ctx, b, [&](SkinCommand &c) {
        c.kind = KIND_TRI; c.color = color;
        c.p[0] = x0; c.p[1] = y0; c.p[2] = x1; c.p[3] = y1; c.p[4] = x2; c.p[5] = y2;
    });
}

int image_make(int w, int h, const unsigned char *rgba) {
    if (!g_ready || w <= 0 || h <= 0 || !rgba) return 0;
    if ((size_t)w > std::numeric_limits<size_t>::max() / 4 / (size_t)h) {
        LOG_ERROR("ui", "image dimensions overflow");
        return 0;
    }
    rhi_texture_t t = rhi_texture_make(w, h, RHI_FMT_RGBA8, RHI_FILTER_LINEAR, RHI_WRAP_CLAMP, rgba);
    if (!t.id) return 0;
    ImageSource source;
    source.w = w; source.h = h;
    source.pixels.assign(rgba, rgba + (size_t)w * (size_t)h * 4);
    for (size_t i = 1; i < g_images.size(); ++i)
        if (!g_images[i].id) { g_images[i] = t; g_image_sources[i] = std::move(source); return (int)i; }
    g_images.push_back(t);
    g_image_sources.push_back(std::move(source));
    return (int)g_images.size() - 1;
}
void image_free(int image) {
    if (image <= 0 || (size_t)image >= g_images.size() || !g_images[image].id) return;
    rhi_texture_destroy(&g_images[image]);
    if (!g_images[image].id) g_image_sources[image] = {};
}
void draw_image(mu_Context *ctx, int image, mu_Rect r, float u0, float v0, float u1, float v1, mu_Color tint) {
    if (!ctx || image <= 0) return;
    int clipped = mu_check_clip(ctx, r);
    if (clipped == MU_CLIP_ALL) return;
    if (clipped == MU_CLIP_PART) mu_set_clip(ctx, mu_get_clip_rect(ctx));
    auto *cmd = (SkinCommand *)mu_push_command(ctx, CMD_SKIN, sizeof(SkinCommand));
    cmd->kind = KIND_IMAGE; cmd->style = 0; cmd->rect = r; cmd->color = tint; cmd->cp = (unsigned)image;
    cmd->p[0] = u0; cmd->p[1] = v0; cmd->p[2] = u1; cmd->p[3] = v1; cmd->p[4] = cmd->p[5] = 0.f;
    if (clipped) mu_set_clip(ctx, mu_rect(0, 0, 0x1000000, 0x1000000));
}

static bool create_renderer() {
    g_atlas = rhi_texture_make(ATLAS_WIDTH, ATLAS_HEIGHT, RHI_FMT_RGBA8,
                               g_skin ? RHI_FILTER_LINEAR : RHI_FILTER_NEAREST, RHI_WRAP_CLAMP,
                               g_atlas_source.data());
    if (!g_atlas.id) {
        LOG_ERROR("ui", "failed to create UI atlas");
        return false;
    }

    static const rhi_attr_t attrs[] = { { "a_pos", 0, 2, 0, 0 }, { "a_uv", 0, 2, 8, 0 }, { "a_col", 0, 4, 16, 0 } };
    static const rhi_layout_t layout = { attrs, 3, { VFLOATS * (int)sizeof(float), 0 } };
    static const char *unis[] = { "u_screen", "u_atlas", nullptr };
    rhi_pipeline_desc_t pd{};
    pd.vs = UI_VS; pd.fs = UI_FS; pd.layout = &layout; pd.uniforms = unis;
    pd.depth_test = 0; pd.depth_write = 0; pd.blend = RHI_BLEND_ALPHA;
    g_prg = rhi_pipeline_make(&pd);
    if (!g_prg.id) {
        LOG_ERROR("ui", "failed to create UI atlas pipeline");
        return false;
    }
    pd.fs = IMG_FS;
    g_img_prg = rhi_pipeline_make(&pd);
    if (!g_img_prg.id) {
        LOG_ERROR("ui", "failed to create UI image pipeline");
        return false;
    }

    if (!g_verts) g_verts = (float *)malloc((size_t)MAX_VERTS * VFLOATS * sizeof(float));
    if (!g_verts) {
        LOG_ERROR("ui", "failed to allocate UI vertex buffer");
        return false;
    }
    g_geo = rhi_geometry_make(&layout, g_verts, 6, nullptr, 0);   // grown by geometry_update
    if (!g_geo.vao) {
        LOG_ERROR("ui", "failed to create UI geometry");
        return false;
    }
    return true;
}

bool init() {
    if (g_ready) return true;
    bool images_remain = false;
    for (size_t i = 1; i < g_images.size(); ++i) images_remain |= g_images[i].id != 0;
    if (g_recovery_active || g_atlas.id || g_orphan_atlas.id || g_prg.id || g_img_prg.id || g_geo.vao || g_verts || images_remain) {
        LOG_ERROR("ui", "cannot initialize UI while previous renderer resources remain");
        return false;
    }
    mare_ui_atlas_size(&ATLAS_WIDTH, &ATLAS_HEIGHT);
    mare_ui_atlas_ids(&ATLAS_WHITE, &ATLAS_FONT);
    atlas = mare_ui_atlas_rects();
    const unsigned char *atlas_texture = mare_ui_atlas_pixels();
    g_atlas_source.resize((size_t)ATLAS_WIDTH * ATLAS_HEIGHT * 4);
    for (int i = 0; i < ATLAS_WIDTH * ATLAS_HEIGHT; ++i) {
        g_atlas_source[i * 4] = g_atlas_source[i * 4 + 1] = g_atlas_source[i * 4 + 2] = 255;
        g_atlas_source[i * 4 + 3] = atlas_texture[i];
    }
    if (!create_renderer()) {
        shutdown();
        return false;
    }
    mu_init(&g_ctx);
    g_ctx.text_width = text_width_cb;
    g_ctx.text_height = text_height_cb;
    g_ready = true;
    LOG_INFO("ui", "microui up: %dx%d atlas, RHI renderer, %d quads a batch", ATLAS_WIDTH, ATLAS_HEIGHT, MAX_QUADS);
    return true;
}

void shutdown() {
    if (g_geo.vao) rhi_geometry_free(&g_geo);
    if (g_prg.id) rhi_pipeline_destroy(&g_prg);
    if (g_img_prg.id) rhi_pipeline_destroy(&g_img_prg);
    if (g_atlas.id) rhi_texture_destroy(&g_atlas);
    if (g_orphan_atlas.id) rhi_texture_destroy(&g_orphan_atlas);
    for (size_t i = 1; i < g_images.size(); ++i) if (g_images[i].id) rhi_texture_destroy(&g_images[i]);
    bool images_remain = false;
    for (size_t i = 1; i < g_images.size(); ++i) images_remain |= g_images[i].id != 0;
    if (!images_remain) {
        g_images.assign(1, rhi_texture_t{});
        g_image_sources.assign(1, ImageSource{});
    }
    free(g_verts); g_verts = nullptr;
    g_skin = false;
    g_ready = false;
    g_atlas_source.clear();
    g_recovery_active = g_recovery_was_ready = false;
}

bool release_for_recovery() {
    if (!g_recovery_active) {
        g_recovery_active = true;
        g_recovery_was_ready = g_ready;
    }
    g_ready = false;
    if (g_geo.vao) rhi_geometry_free(&g_geo);
    if (g_prg.id) rhi_pipeline_destroy(&g_prg);
    if (g_img_prg.id) rhi_pipeline_destroy(&g_img_prg);
    if (g_atlas.id) rhi_texture_destroy(&g_atlas);
    if (g_orphan_atlas.id) rhi_texture_destroy(&g_orphan_atlas);
    for (size_t i = 1; i < g_images.size(); ++i)
        if (g_images[i].id) rhi_texture_destroy(&g_images[i]);
    bool remaining = g_geo.vao || g_prg.id || g_img_prg.id || g_atlas.id || g_orphan_atlas.id;
    for (size_t i = 1; i < g_images.size(); ++i) remaining |= g_images[i].id != 0;
    if (remaining) LOG_ERROR("ui", "renderer resources retained during recovery");
    return !remaining;
}

bool restore_after_recovery() {
    if (!g_recovery_active) return true;
    if (!g_recovery_was_ready) {
        g_recovery_active = false;
        return true;
    }
    if ((g_atlas.id || g_prg.id || g_img_prg.id || g_geo.vao) &&
        !(g_atlas.id && g_prg.id && g_img_prg.id && g_geo.vao)) {
        if (!release_for_recovery()) return false;
    }
    if (!g_atlas.id && !g_prg.id && !g_img_prg.id && !g_geo.vao) {
        if (!create_renderer()) {
            release_for_recovery();
            return false;
        }
    }
    for (size_t i = 1; i < g_images.size(); ++i) {
        const ImageSource &source = g_image_sources[i];
        if (!source.pixels.empty() && !g_images[i].id) {
            g_images[i] = rhi_texture_make(source.w, source.h, RHI_FMT_RGBA8,
                                           RHI_FILTER_LINEAR, RHI_WRAP_CLAMP, source.pixels.data());
            if (!g_images[i].id) {
                LOG_ERROR("ui", "failed to restore image %zu", i);
                return false;
            }
        }
    }
    g_ready = true;
    g_recovery_active = g_recovery_was_ready = false;
    return true;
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
    for (int i = 0; i < in.text_count() && n < (int)sizeof text - 4; ++i) {
        unsigned cp = in.text_at(i);
        if (cp >= 32 && cp < 127) text[n++] = (char)cp;
        else if (g_skin && cp >= 160 && cp < 384) {               // the skin's faces carry Latin-1 and Extended-A
            text[n++] = (char)(0xc0 | (cp >> 6)); text[n++] = (char)(0x80 | (cp & 0x3f));
        }
    }
    if (n) { text[n] = 0; mu_input_text(&g_ctx, text); }
}

void begin() { if (g_ready) { g_selected = false; mu_begin(&g_ctx); } }

static void end_and_draw_into(int fb_w, int fb_h, const rhi_target_t *target) {
    mu_end(&g_ctx);
    if (target) rhi_target_resume(target);
    else rhi_backbuffer(fb_w, fb_h);
    rhi_viewport(0, 0, fb_w, fb_h);
    g_fb_w = fb_w; g_fb_h = fb_h;
    g_clip = mu_rect(0, 0, fb_w, fb_h);
    g_nverts = 0; g_quads = 0;
    g_bb[0] = g_bb[1] = 1e9f; g_bb[2] = g_bb[3] = -1e9f;
    g_title_text = mu_Rect{ 0, 0, 0, 0 };
    mu_Command *cmd = nullptr;
    while (mu_next_command(&g_ctx, &cmd)) {
        switch (cmd->type) {
        case MU_COMMAND_TEXT: draw_text(cmd->text.str, cmd->text.font, cmd->text.pos, cmd->text.color); break;
        case MU_COMMAND_RECT:
            if (g_skin) fill((float)cmd->rect.rect.x, (float)cmd->rect.rect.y, (float)(cmd->rect.rect.x + cmd->rect.rect.w),
                             (float)(cmd->rect.rect.y + cmd->rect.rect.h), cmd->rect.color);
            else push_quad(cmd->rect.rect, atlas[ATLAS_WHITE], cmd->rect.color);
            break;
        case MU_COMMAND_ICON: {
            mu_Rect src = g_skin && cmd->icon.id > 0 && cmd->icon.id < MU_ICON_MAX ? g_micon[cmd->icon.id] : atlas[cmd->icon.id];
            int x = cmd->icon.rect.x + (cmd->icon.rect.w - src.w) / 2;
            int y = cmd->icon.rect.y + (cmd->icon.rect.h - src.h) / 2;
            push_quad(mu_rect(x, y, src.w, src.h), src, cmd->icon.color);
            break;
        }
        case MU_COMMAND_CLIP: flush(); g_clip = cmd->clip.rect; break;
        case CMD_SKIN: { const SkinCommand &sc = *(const SkinCommand *)cmd; if (g_skin || sc.kind == KIND_IMAGE) execute_skin(sc); break; }
        default: break;
        }
    }
    flush();
    rhi_scissor_off();
    g_quads_last = g_quads;
    for (int i = 0; i < 4; ++i) g_bb_last[i] = g_bb[i];
}

void end_and_draw(int fb_w, int fb_h) {
    if (g_ready) end_and_draw_into(fb_w, fb_h, nullptr);
}

void end_and_draw_to_target(const rhi_target_t *target) {
    if (!g_ready || !target || !target->fbo || !target->color.id || target->w <= 0 || target->h <= 0) {
        LOG_ERROR("ui", "cannot draw UI to an invalid target or before initialization");
        return;
    }
    end_and_draw_into(target->w, target->h, target);
}

void end_without_draw() {
    if (!g_ready) return;
    mu_end(&g_ctx);              // layout, hover and focus still run: only the draw is skipped
    g_quads_last = 0;
    g_bb_last[0] = g_bb_last[1] = 1e9f; g_bb_last[2] = g_bb_last[3] = -1e9f;
}

}  // namespace mare::ui
