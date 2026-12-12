// The GLFW backend for mare::platform (scope item 6).
//
// GLFW3 is vendored at ext/ext-3rd/ext-glfw3 and is what the v3 framework's own app backend
// uses, so this is the same library the game has always run on - reached directly, through our
// interface, with no framework in between. The compilation of GLFW itself is one TU of its own
// (glfw_impl.c) so that a program can link this backend exactly once.
//
// Everything Mare asked of v3's app layer is here: a window with a GL context, the frame swap,
// the framebuffer and window sizes, vsync, the monitor's refresh rate, the key and mouse state,
// and a clock. The one addition is capture_rgb(), because an engine that can show a picture
// should be able to hand you one without a screenshot tool.

#include "platform.hh"
#include "sys.hh"
#include "core/diag.h"

// windows.h first: glfw3.h defines APIENTRY for itself when nothing has, and minwindef.h then
// redefines it (C4005). In this order both agree.
#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif
#include <GL/gl.h>

#define GLFW_INCLUDE_NONE
#include "../../../ext/ext-3rd/ext-glfw3/include/GLFW/glfw3.h"
#if defined(_WIN32)
#define GLFW_EXPOSE_NATIVE_WIN32
#include "../../../ext/ext-3rd/ext-glfw3/include/GLFW/glfw3native.h"
#endif

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#if defined(_WIN32)
// glfw_impl.c: a new WGL context on a GLFW window's own HDC (see there for why that is enough)
extern "C" {
struct mare_wgl_request { int major, minor; int core, debug, no_error, robust; };
void *mare_glfw_wgl_create_context(GLFWwindow *window, const mare_wgl_request *req);
void  mare_glfw_wgl_adopt_context(GLFWwindow *window, void *context);
void  mare_glfw_wgl_discard_context(GLFWwindow *window, void *context);
}
#endif

namespace mare::platform {
namespace {

int  g_windows = 0;        // live windows: GLFW is initialised with the first, terminated with the last
bool g_glfw_up = false;

void error_cb(int code, const char *desc) { fprintf(stderr, "glfw error %d: %s\n", code, desc ? desc : "?"); }

class GlfwWindow final : public Window {
public:
    explicit GlfwWindow(GLFWwindow *w, bool has_context) : w_(w), has_context_(has_context) {
        glfwSetWindowUserPointer(w_, this);
        glfwSetScrollCallback(w_, [](GLFWwindow *win, double, double dy) {
            auto *self = (GlfwWindow *)glfwGetWindowUserPointer(win);
            if (self) self->scroll_ += dy;
        });
        // 0.23.8: the key and character queues a UI needs (see platform.hh). Both are small
        // rings: anything that overruns one frame's worth of typing was never going to be read.
        glfwSetKeyCallback(w_, [](GLFWwindow *win, int key, int, int action, int mods) {
            auto *self = (GlfwWindow *)glfwGetWindowUserPointer(win);
            if (self && self->nkeys_ < (int)(sizeof self->keys_ / sizeof self->keys_[0]))
                self->keys_[self->nkeys_++] = KeyEvent{ key, action, mods };
        });
        glfwSetCharCallback(w_, [](GLFWwindow *win, unsigned cp) {
            auto *self = (GlfwWindow *)glfwGetWindowUserPointer(win);
            if (self && self->ntext_ < (int)(sizeof self->text_ / sizeof self->text_[0]))
                self->text_[self->ntext_++] = cp;
        });
        ++g_windows;
    }
    ~GlfwWindow() override {
        if (w_) glfwSetCursor(w_, nullptr);
        for (GLFWcursor *c : cursors_) if (c) glfwDestroyCursor(c);
        cursors_.clear();
        if (w_) glfwDestroyWindow(w_);
        if (--g_windows <= 0 && g_glfw_up) { glfwTerminate(); g_glfw_up = false; }
    }
    int create_cursor(const unsigned char *rgba, int w, int h, int hot_x, int hot_y) override {
        if (!rgba || w <= 0 || h <= 0) return -1;
        GLFWimage img; img.width = w; img.height = h; img.pixels = const_cast<unsigned char *>(rgba);
        GLFWcursor *c = glfwCreateCursor(&img, hot_x, hot_y);
        if (!c) return -1;
        cursors_.push_back(c);
        return (int)cursors_.size() - 1;
    }
    void set_cursor(int id) override {
        if (id == cursor_id_ || !w_) return;
        GLFWcursor *c = (id >= 0 && id < (int)cursors_.size()) ? cursors_[id] : nullptr;
        glfwSetCursor(w_, c);
        cursor_id_ = c ? id : -1;
    }

    bool should_close() const override { return glfwWindowShouldClose(w_) != 0; }
    void request_close() override { glfwSetWindowShouldClose(w_, 1); }
    void cancel_close() override { glfwSetWindowShouldClose(w_, 0); }
    void poll() override { scroll_ = 0; nkeys_ = 0; ntext_ = 0; glfwPollEvents(); }
    void swap() override { if (has_context_) glfwSwapBuffers(w_); }
    void make_current() override { if (has_context_) glfwMakeContextCurrent(w_); }

    void framebuffer_size(int *w, int *h) const override { int a = 0, b = 0; glfwGetFramebufferSize(w_, &a, &b); if (w) *w = a; if (h) *h = b; }
    void window_size(int *w, int *h) const override { int a = 0, b = 0; glfwGetWindowSize(w_, &a, &b); if (w) *w = a; if (h) *h = b; }
    void set_title(const char *title) override { title_ = title ? title : ""; glfwSetWindowTitle(w_, title_.c_str()); }
    void set_swap_interval(int interval) override { swap_interval_ = interval; if (has_context_) { glfwMakeContextCurrent(w_); glfwSwapInterval(interval); } }
    float refresh_hz() const override {
        GLFWmonitor *m = glfwGetPrimaryMonitor();
        const GLFWvidmode *mode = m ? glfwGetVideoMode(m) : nullptr;
        return mode ? (float)mode->refreshRate : 0.f;
    }
    void *native_handle() const override { return w_; }
    void *native_window_handle() const override {
#if defined(_WIN32)
        return glfwGetWin32Window(w_);
#else
        return nullptr;
#endif
    }
    void *native_instance_handle() const override {
#if defined(_WIN32)
        HWND hwnd = glfwGetWin32Window(w_);
        return hwnd ? reinterpret_cast<void *>(GetWindowLongPtr(hwnd, GWLP_HINSTANCE)) : nullptr;
#else
        return nullptr;
#endif
    }

    bool key_down(int key) const override { return glfwGetKey(w_, key) == GLFW_PRESS; }
    int poll_key_events(KeyEvent *dst, int cap) override {
        int n = nkeys_ < cap ? nkeys_ : cap;
        for (int i = 0; i < n; ++i) dst[i] = keys_[i];
        return n;
    }
    int poll_text(unsigned *dst, int cap) override {
        int n = ntext_ < cap ? ntext_ : cap;
        for (int i = 0; i < n; ++i) dst[i] = text_[i];
        return n;
    }
    MouseState mouse() const override {
        MouseState m;
        glfwGetCursorPos(w_, &m.x, &m.y);
        m.left   = glfwGetMouseButton(w_, GLFW_MOUSE_BUTTON_LEFT)   == GLFW_PRESS;
        m.right  = glfwGetMouseButton(w_, GLFW_MOUSE_BUTTON_RIGHT)  == GLFW_PRESS;
        m.middle = glfwGetMouseButton(w_, GLFW_MOUSE_BUTTON_MIDDLE) == GLFW_PRESS;
        m.scroll = scroll_;
        return m;
    }

    void clear(float r, float g, float b) override {
        if (!has_context_) return;
        int w = 0, h = 0; glfwGetFramebufferSize(w_, &w, &h);
        glViewport(0, 0, w, h);
        glClearColor(r, g, b, 1.f);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    }

    // Front buffer -> RGB8, rows flipped so the caller gets top-down (what every image format
    // and every screenshot path here already expects).
    bool capture_rgb(unsigned char *dst, int w, int h) override {
        if (!has_context_ || !dst || w <= 0 || h <= 0) return false;
        glfwMakeContextCurrent(w_);
        std::vector<unsigned char> row((size_t)w * 3);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadBuffer(GL_FRONT);
        glReadPixels(0, 0, w, h, GL_RGB, GL_UNSIGNED_BYTE, dst);
        for (int y = 0; y < h / 2; ++y) {           // bottom-up -> top-down
            unsigned char *a = dst + (size_t)y * w * 3, *b = dst + (size_t)(h - 1 - y) * w * 3;
            memcpy(row.data(), a, row.size()); memcpy(a, b, row.size()); memcpy(b, row.data(), row.size());
        }
        return true;
    }

    void show() override { glfwShowWindow(w_); }
    int display_mode() const override { return mode_; }
    void set_display_mode(int mode) override {
        if (mode < kWindowed || mode > kFullscreen || mode == mode_) return;
        if (mode_ == kWindowed) {                    // remember where the window was, to come back to
            was_max_ = glfwGetWindowAttrib(w_, GLFW_MAXIMIZED) != 0;
            if (was_max_) glfwRestoreWindow(w_);
            glfwGetWindowPos(w_, &wx_, &wy_); glfwGetWindowSize(w_, &ww_, &wh_);
            have_rect_ = true;
        }
        GLFWmonitor *mon = current_monitor();
        const GLFWvidmode *vm = mon ? glfwGetVideoMode(mon) : nullptr;
        if (mode == kFullscreen && mon && vm) {
            glfwSetWindowMonitor(w_, mon, 0, 0, vm->width, vm->height, vm->refreshRate);
        } else if (mode == kBorderless && mon && vm) {
            int mx = 0, my = 0; glfwGetMonitorPos(mon, &mx, &my);
            if (glfwGetWindowMonitor(w_)) glfwSetWindowMonitor(w_, nullptr, mx, my, vm->width, vm->height, GLFW_DONT_CARE);
            glfwSetWindowAttrib(w_, GLFW_DECORATED, GLFW_FALSE);
            glfwSetWindowAttrib(w_, GLFW_FLOATING, GLFW_FALSE);
            glfwSetWindowMonitor(w_, nullptr, mx, my, vm->width, vm->height, GLFW_DONT_CARE);
        } else {
            mode = kWindowed;
            int x = wx_, y = wy_, w = ww_, h = wh_;
            if (!have_rect_ && vm) { w = vm->width * 3 / 4; h = vm->height * 3 / 4; int mx = 0, my = 0; glfwGetMonitorPos(mon, &mx, &my); x = mx + (vm->width - w) / 2; y = my + (vm->height - h) / 2; }
            glfwSetWindowMonitor(w_, nullptr, x, y, w, h, GLFW_DONT_CARE);
            glfwSetWindowAttrib(w_, GLFW_DECORATED, GLFW_TRUE);
            glfwSetWindowPos(w_, x, y);              // decorating moves the client area; put it back
            if (was_max_) glfwMaximizeWindow(w_);
        }
        mode_ = mode;
        glfwFocusWindow(w_);
    }

    void remember(const char *title, int swap_interval) { title_ = title; swap_interval_ = swap_interval; }
    std::unique_ptr<Window> recreate(const WindowDesc &base) override {
        if (!has_context_ || base.no_client_api) return nullptr;
        WindowDesc desc = base;
        desc.title = title_.c_str();
        desc.swap_interval = swap_interval_;
        desc.visible = glfwGetWindowAttrib(w_, GLFW_VISIBLE) != 0;
        desc.centered = false;
        desc.fullscreen = false;                    // re-entered below through set_display_mode
        // Windowed: where the window is now. Borderless/fullscreen: the windowed rect it came
        // from, so leaving that mode later still returns to the user's window.
        int x = 0, y = 0, w = 0, h = 0;
        bool maximized = false;
        if (mode_ != kWindowed && have_rect_) {
            x = wx_; y = wy_; w = ww_; h = wh_; maximized = was_max_;
        } else {
            glfwGetWindowPos(w_, &x, &y); glfwGetWindowSize(w_, &w, &h);
            maximized = mode_ == kWindowed && glfwGetWindowAttrib(w_, GLFW_MAXIMIZED) != 0;
        }
        if (w > 0 && h > 0) { desc.width = w; desc.height = h; }
        desc.positioned = true; desc.x = x; desc.y = y;
        desc.maximized = maximized;
        std::unique_ptr<Window> replacement = create_window(desc);
        if (!replacement) return nullptr;
        auto *next = static_cast<GlfwWindow *>(replacement.get());
        if (mode_ != kWindowed) next->set_display_mode(mode_);
        if (should_close()) next->request_close();
        return replacement;
    }

    bool recreate_context(const WindowDesc &desc, bool (*ready)(void *), void *user) override {
#if defined(_WIN32)
        if (!has_context_ || desc.no_client_api || (desc.gl_robust && desc.no_error)) return false;
        mare_wgl_request req = {};
        req.major = desc.gl_any_version ? 1 : desc.gl_major;
        req.minor = desc.gl_any_version ? 0 : desc.gl_minor;
        req.core = !desc.gl_any_version && desc.gl_core;
        req.debug = desc.debug; req.no_error = desc.no_error; req.robust = desc.gl_robust;
        void *context = mare_glfw_wgl_create_context(w_, &req);
        if (!context) {
            LOG_WARN("platform", "could not make a replacement GL context on the window (Windows error %lu)", GetLastError());
            return false;
        }
        if (ready && !ready(user)) {
            mare_glfw_wgl_discard_context(w_, context);
            return false;
        }
        mare_glfw_wgl_adopt_context(w_, context);
        glfwSwapInterval(swap_interval_);
        return true;
#else
        (void)desc; (void)ready; (void)user;
        return false;                               // GLX/EGL/NSGL: the window is replaced instead
#endif
    }

private:
    // The monitor holding the window's centre (the primary one when it is off every screen).
    GLFWmonitor *current_monitor() const {
        if (GLFWmonitor *m = glfwGetWindowMonitor(w_)) return m;
        int x = 0, y = 0, w = 0, h = 0; glfwGetWindowPos(w_, &x, &y); glfwGetWindowSize(w_, &w, &h);
        int cx = x + w / 2, cy = y + h / 2, n = 0;
        GLFWmonitor **mons = glfwGetMonitors(&n);
        for (int i = 0; i < n; ++i) {
            const GLFWvidmode *vm = glfwGetVideoMode(mons[i]); int mx = 0, my = 0; glfwGetMonitorPos(mons[i], &mx, &my);
            if (vm && cx >= mx && cy >= my && cx < mx + vm->width && cy < my + vm->height) return mons[i];
        }
        return glfwGetPrimaryMonitor();
    }

    GLFWwindow *w_ = nullptr;
    bool has_context_ = true;
    std::vector<GLFWcursor *> cursors_;
    int cursor_id_ = -1;
    std::string title_;
    int swap_interval_ = 1;
    int mode_ = kWindowed;
    int wx_ = 0, wy_ = 0, ww_ = 0, wh_ = 0; bool have_rect_ = false, was_max_ = false;
    double scroll_ = 0;
    KeyEvent keys_[64] = {}; int nkeys_ = 0;      // filled by the callbacks between poll()s
    unsigned text_[32] = {}; int ntext_ = 0;
};

}  // namespace

std::unique_ptr<Window> create_window(const WindowDesc &desc) {
    if (desc.gl_robust && (desc.no_client_api || desc.no_error)) {
        LOG_ERROR("platform", "GL reset notification requires an error-reporting OpenGL context");
        return nullptr;
    }
    if (!g_glfw_up) {
        glfwSetErrorCallback(error_cb);
        if (!glfwInit()) return nullptr;
        g_glfw_up = true;
    }
    glfwDefaultWindowHints();
    if (desc.no_client_api) glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    if (!desc.no_client_api && !desc.gl_any_version) {
        glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, desc.gl_major);
        glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, desc.gl_minor);
        if (desc.gl_core) glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    }
    glfwWindowHint(GLFW_RESIZABLE, desc.resizable ? GLFW_TRUE : GLFW_FALSE);
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);                 // shown below, once placed
    glfwWindowHint(GLFW_DECORATED, desc.decorated ? GLFW_TRUE : GLFW_FALSE);
    glfwWindowHint(GLFW_TRANSPARENT_FRAMEBUFFER, desc.transparent ? GLFW_TRUE : GLFW_FALSE);
    glfwWindowHint(GLFW_WIN32_KEYBOARD_MENU, GLFW_FALSE);
    // 0.23.26: MARE_NO_FOCUS=1 - a scripted capture opens behind whatever the user is working in
    // instead of taking the keyboard from it (stray keys landed in the game, and the game in the way)
    { const char *nf = getenv("MARE_NO_FOCUS"); int quiet = nf && atoi(nf);
      glfwWindowHint(GLFW_FOCUS_ON_SHOW, quiet ? GLFW_FALSE : GLFW_TRUE); if (quiet) glfwWindowHint(GLFW_FOCUSED, GLFW_FALSE); }
    glfwWindowHint(GLFW_DOUBLEBUFFER, GLFW_TRUE);
    if (desc.msaa > 0) glfwWindowHint(GLFW_SAMPLES, desc.msaa);
    if (desc.srgb) glfwWindowHint(GLFW_SRGB_CAPABLE, GLFW_TRUE);
    if (desc.debug) glfwWindowHint(GLFW_CONTEXT_DEBUG, GLFW_TRUE);
    if (desc.no_error) glfwWindowHint(GLFW_CONTEXT_NO_ERROR, GLFW_TRUE);
    if (desc.gl_robust) glfwWindowHint(GLFW_CONTEXT_ROBUSTNESS, GLFW_LOSE_CONTEXT_ON_RESET);
    if (desc.depth_bits > 0) glfwWindowHint(GLFW_DEPTH_BITS, desc.depth_bits);
    GLFWmonitor *mon = glfwGetPrimaryMonitor();
    const GLFWvidmode *mode = mon ? glfwGetVideoMode(mon) : nullptr;
    if (desc.centered && mon && mode && !desc.fullscreen) {
        int xpos = 0, ypos = 0; glfwGetMonitorWorkarea(mon, &xpos, &ypos, nullptr, nullptr);
        glfwWindowHint(GLFW_POSITION_X, xpos + (mode->width - desc.width) / 2);
        glfwWindowHint(GLFW_POSITION_Y, ypos + (mode->height - desc.height) / 2);
    }
    if (desc.positioned && !desc.fullscreen) {
        glfwWindowHint(GLFW_POSITION_X, desc.x);
        glfwWindowHint(GLFW_POSITION_Y, desc.y);
    }
    if (desc.fullscreen && mode) {
        glfwWindowHint(GLFW_RED_BITS, mode->redBits); glfwWindowHint(GLFW_GREEN_BITS, mode->greenBits);
        glfwWindowHint(GLFW_BLUE_BITS, mode->blueBits); glfwWindowHint(GLFW_REFRESH_RATE, mode->refreshRate);
    }
    GLFWmonitor *fs = desc.fullscreen ? mon : nullptr;
    GLFWwindow *w = glfwCreateWindow(desc.width, desc.height, desc.title ? desc.title : "mare", fs, nullptr);
    if (!w && !desc.no_client_api && desc.depth_bits > 24) { // retry smaller depth (Intel)
        glfwWindowHint(GLFW_DEPTH_BITS, 24);
        w = glfwCreateWindow(desc.width, desc.height, desc.title ? desc.title : "mare", fs, nullptr);
    }
    if (!w) { if (g_windows <= 0) { glfwTerminate(); g_glfw_up = false; } return nullptr; }
    if (desc.gl_robust && glfwGetWindowAttrib(w, GLFW_CONTEXT_ROBUSTNESS) != GLFW_LOSE_CONTEXT_ON_RESET) {
        LOG_WARN("platform", "GL reset notification is not supported by this context");
        glfwDestroyWindow(w);
        if (g_windows <= 0) { glfwTerminate(); g_glfw_up = false; }
        return nullptr;
    }
    if (desc.maximized) glfwMaximizeWindow(w);
    if (desc.visible) glfwShowWindow(w);
    if (!desc.no_client_api) {
        glfwMakeContextCurrent(w);
        glfwSwapInterval(desc.swap_interval);
    }
    auto *window = new GlfwWindow(w, !desc.no_client_api);
    window->remember(desc.title ? desc.title : "mare", desc.swap_interval);
    return std::unique_ptr<Window>(window);
}

const char *backend_name() { return "glfw3"; }

double clock_seconds() {
    // 0.23.3: the engine's one clock, so a program that swaps the backend (or runs with none)
    // gets the same seconds. GLFW's own timer would start only once a window had been asked for.
    return sys::monotonic_seconds();
}

}  // namespace mare::platform
