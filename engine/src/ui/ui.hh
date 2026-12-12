// mare::ui - the engine's immediate-mode UI (0.23.8, todo 427).
//
// microui (rxi, MIT - vendored at ext/ext-ui/ext-microui) with a context, an input feed and a
// renderer the engine owns. It used to come through the v3 framework: v3 created the context,
// fed it GLFW input and drew its command list with raw GL. All three now live here, and the
// drawing goes through the RHI like every other pass. A backend must support the UI pipelines
// and resources before the editor or game can use it.
//
// Usage, once a frame:
//     mare::ui::init();                       // after the RHI has a device (once)
//     mare::ui::feed(mare::platform::input(), window_w, window_h);
//     mare::ui::begin();
//     ... mu_begin_window(mare::ui::context(), ...) and the rest of microui ...
//     mare::ui::end_and_draw(fb_w, fb_h);
#ifndef MARE_UI_UI_HH
#define MARE_UI_UI_HH

#include <cstdint>

extern "C" {
#include "../../../ext/ext-ui/ext-microui/3rd/microui.h"
}

namespace mare::platform { class Input; }
struct rhi_target_t;

namespace mare::ui {

bool init();                         // false if any renderer resource could not be created
void shutdown();                     // releases resources, including after a partial initialization
// Render thread, between frames. Preserve UI context, skin and image handles
// while releasing and subsequently rebuilding the renderer.
bool release_for_recovery();
bool restore_after_recovery();
mu_Context *context();               // NULL until init()

// One frame. feed() turns an Input's state into microui's events (mouse, wheel, the keys a UI
// cares about, typed text); scale is window pixels -> framebuffer pixels for a HiDPI display.
void feed(const platform::Input &in, int window_w, int window_h);
void begin();
void end_and_draw(int fb_w, int fb_h);
void end_and_draw_to_target(const rhi_target_t *target);
void end_without_draw();             // ends the frame without drawing (test captures of the scene alone)

// A container that exists without creating it (the game asks before drawing into one).
mu_Container *exists(mu_Context *ctx, const char *name);

void quads_bbox(float *x0, float *y0, float *x1, float *y1);   // where they landed, in UI pixels
int  quads_last_frame();             // what the last end_and_draw() put on screen (a UI health check)
int  text_width(const char *text, int len);
int  text_height();

// ---- the skin (opt-in; the editor keeps microui's bitmap font and flat frames) -------------
// load_skin() bakes TrueType faces into one linear-filtered atlas and replaces microui's frame
// drawing with painted panels: a navy gradient, a double gold rule with corner ornaments,
// crimson for the selected/pressed state. Text then goes through the baked faces (UTF-8, Latin-1
// and Latin Extended-A, so "Gundulić" is spelled right). mu_Font carries the face as an index.
enum Font { FONT_BODY = 0, FONT_SMALL, FONT_HEAD, FONT_TITLE, FONT_BIG, FONT_COUNT };
inline mu_Font font(int f) { return (mu_Font)(intptr_t)f; }

struct SkinDesc {
    const char *body_ttf = nullptr;      // running text (a book face)
    const char *head_ttf = nullptr;      // headings and titles (an inscriptional capital face)
    const char *icon_ttf = nullptr;      // an icon font addressed by codepoint (optional)
    const unsigned *icons = nullptr; int icon_count = 0;
};
bool load_skin(const SkinDesc &desc);
bool skinned();
int  text_width_font(int font, const char *text, int len);
int  text_height_font(int font);

enum Skin {
    SKIN_PANEL = 0, SKIN_TITLE, SKIN_BUTTON, SKIN_BUTTON_HOVER, SKIN_BUTTON_ACTIVE,
    SKIN_SELECTED, SKIN_SELECTED_HOVER, SKIN_INPUT, SKIN_INPUT_HOVER, SKIN_INPUT_FOCUS,
    SKIN_SCROLL, SKIN_THUMB, SKIN_WELL, SKIN_ROW_HOVER, SKIN_DIVIDER, SKIN_PARCHMENT,
    SKIN_TINT,              // a gradient of the given colour with a gold rule (banners, crests)
    SKIN_BAR,               // a progress bar's track; the fill is SKIN_TINT or a plain rect
    SKIN_CIRCLE, SKIN_CIRCLE_HOVER, SKIN_CIRCLE_ACTIVE,
    SKIN_TOPBAR,            // a full-width strip with a gold foot rule
    SKIN_COUNT
};
// Painted primitives, clipped like microui's own commands. They are only drawn when skinned().
void draw_skin(mu_Context *ctx, mu_Rect r, int skin, mu_Color tint = mu_Color{ 0, 0, 0, 0 });
void draw_glyph(mu_Context *ctx, unsigned codepoint, mu_Rect r, mu_Color color);   // icon font, centred and scaled to r.h
void draw_disc(mu_Context *ctx, mu_Rect r, mu_Color color, bool ring = false);
void draw_diamond(mu_Context *ctx, mu_Rect r, mu_Color color);
void draw_triangle(mu_Context *ctx, float x0, float y0, float x1, float y1, float x2, float y2, mu_Color color);
// The next microui button frames are drawn as selected (crimson) until cleared.
void set_selected(bool on);

// Pictures (loading screens, the menu backdrop): RGBA8 pixels uploaded once, drawn as a clipped
// quad with the given texture coordinates and tint (alpha fades it). Drawn in either mode.
int  image_make(int w, int h, const unsigned char *rgba);   // 0 if it could not
void image_free(int image);
void draw_image(mu_Context *ctx, int image, mu_Rect r, float u0 = 0.f, float v0 = 0.f, float u1 = 1.f, float v1 = 1.f,
                mu_Color tint = mu_Color{ 255, 255, 255, 255 });

}  // namespace mare::ui

#endif
