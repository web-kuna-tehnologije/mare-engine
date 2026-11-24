// mare::ui - the engine's immediate-mode UI (0.23.8, todo 427).
//
// microui (rxi, MIT - vendored at ext/ext-ui/ext-microui) with a context, an input feed and a
// renderer the engine owns. It used to come through the v3 framework: v3 created the context,
// fed it GLFW input and drew its command list with raw GL. All three now live here, and the
// drawing goes through the RHI like every other pass, so the UI works on whichever backend is
// selected and the editor can use it as readily as the game.
//
// Usage, once a frame:
//     mare::ui::init();                       // after the RHI has a device (once)
//     mare::ui::feed(mare::platform::input(), window_w, window_h);
//     mare::ui::begin();
//     ... mu_begin_window(mare::ui::context(), ...) and the rest of microui ...
//     mare::ui::end_and_draw(fb_w, fb_h);
#ifndef MARE_UI_UI_HH
#define MARE_UI_UI_HH

extern "C" {
#include "../../../ext/ext-ui/ext-microui/3rd/microui.h"
}

namespace mare::platform { class Input; }

namespace mare::ui {

bool init();                         // atlas texture + pipeline through the RHI; false if it could not
void shutdown();
mu_Context *context();               // NULL until init()

// One frame. feed() turns an Input's state into microui's events (mouse, wheel, the keys a UI
// cares about, typed text); scale is window pixels -> framebuffer pixels for a HiDPI display.
void feed(const platform::Input &in, int window_w, int window_h);
void begin();
void end_and_draw(int fb_w, int fb_h);

// A container that exists without creating it (the game asks before drawing into one).
mu_Container *exists(mu_Context *ctx, const char *name);

void quads_bbox(float *x0, float *y0, float *x1, float *y1);   // where they landed, in UI pixels
int  quads_last_frame();             // what the last end_and_draw() put on screen (a UI health check)
int  text_width(const char *text, int len);
int  text_height();

}  // namespace mare::ui

#endif
