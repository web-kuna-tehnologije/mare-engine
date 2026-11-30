// The null platform backend (0.23.3, cross-platform).
//
// A Window that opens nothing: no display server, no GL context, no GLFW, no X11. It reports
// the size it was asked for, never closes on its own, and hands back a blank framebuffer when
// asked to capture. Link mare_platform_null instead of mare_platform_glfw and the same program
// runs on a build machine with no graphics stack at all - which is what a CI container, a
// headless Linux server and the editor's batch tooling are.
//
// It exists for the same reason the interface does: a program should not have to know whether
// there is a screen. mare_standalone links whichever backend CMake found, and its windowed path
// is exercised either way.

#include "platform.hh"
#include "sys.hh"

#include <cstring>

namespace mare::platform {
namespace {

class NullWindow final : public Window {
public:
    explicit NullWindow(const WindowDesc &d) : w_(d.width > 0 ? d.width : 1), h_(d.height > 0 ? d.height : 1) {}

    bool should_close() const override { return close_; }
    void request_close() override { close_ = true; }
    void cancel_close() override { close_ = false; }
    void poll() override { ++frames_; }
    void swap() override {}
    void make_current() override {}

    void framebuffer_size(int *w, int *h) const override { if (w) *w = w_; if (h) *h = h_; }
    void window_size(int *w, int *h) const override { if (w) *w = w_; if (h) *h = h_; }
    void set_title(const char *) override {}
    void set_swap_interval(int) override {}
    float refresh_hz() const override { return 0.f; }     // no monitor to ask
    void *native_handle() const override { return nullptr; }

    bool key_down(int) const override { return false; }
    int poll_key_events(KeyEvent *, int) override { return 0; }   // 0.23.8: no display, no keyboard
    int poll_text(unsigned *, int) override { return 0; }
    MouseState mouse() const override { return MouseState{}; }

    void clear(float r, float g, float b) override { cr_ = r; cg_ = g; cb_ = b; }

    // The "framebuffer" is the last clear colour, so a capture is still a picture of what the
    // program asked for - and a test can assert on it without a GPU.
    bool capture_rgb(unsigned char *dst, int w, int h) override {
        if (!dst || w <= 0 || h <= 0) return false;
        auto byte = [](float v) { return (unsigned char)(v <= 0.f ? 0 : v >= 1.f ? 255 : (int)(v * 255.f + 0.5f)); };
        const unsigned char px[3] = { byte(cr_), byte(cg_), byte(cb_) };
        for (int i = 0; i < w * h; ++i) memcpy(dst + (size_t)i * 3, px, 3);
        return true;
    }

private:
    int w_, h_;
    bool close_ = false;
    long frames_ = 0;
    float cr_ = 0.f, cg_ = 0.f, cb_ = 0.f;
};

}  // namespace

std::unique_ptr<Window> create_window(const WindowDesc &desc) { return std::unique_ptr<Window>(new NullWindow(desc)); }

const char *backend_name() { return "null"; }

double clock_seconds() { return sys::monotonic_seconds(); }

}  // namespace mare::platform
