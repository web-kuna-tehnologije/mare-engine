// mare::platform - the engine's window, input and clock, with no framework behind it.
//
// Scope item 6: "Replace the v3 framework integration with a proper platform layer. Use GLFW or
// SDL for low-level window/input support instead of rewriting OS APIs." The game reaches the
// outside world through v3 today (app_create / app_swap / app_state, its keyboard and mouse,
// its clock) - and v3's own app backend is the GLFW3 that is already vendored in ext/, so the
// framework is a wrapper around the library we would pick anyway. This is that library, behind
// an interface the engine owns.
//
// Deliberately thin, and deliberately an interface:
//   * the engine never includes a windowing header - only this one;
//   * the backend lives in its own target (mare_platform_glfw), so a headless build, a server
//     or a test links the engine and never pulls GLFW, a window or a GL context in;
//   * key and mouse-button codes ARE GLFW's codes. The game already writes GLFW_KEY_F6, every
//     backend worth having maps to them, and a translation table nobody reads is a bug farm.
//
// Nothing here is Mare-specific, and nothing here knows the game exists.

#ifndef MARE_PLATFORM_PLATFORM_HH
#define MARE_PLATFORM_PLATFORM_HH

#include <memory>

namespace mare::platform {

struct WindowDesc {
    const char *title = "mare";
    int  width = 1280, height = 720;
    bool resizable = true;
    bool visible = true;         // false: created hidden (offscreen capture, tests, CI)
    bool no_client_api = false;  // native swapchains: create no OpenGL context
    int  msaa = 0;               // 0 = off
    int  gl_major = 3, gl_minor = 3;
    bool gl_core = true;
    int  swap_interval = 1;      // 0 off, 1 vsync, -1 adaptive where supported
    // 0.23.7 ([426] the game's window): what the game's renderer asks of its context. The
    // defaults leave every existing caller exactly as it was.
    bool gl_any_version = false; // true: no version/profile hint - the driver's newest context (the game's GL path)
    int  depth_bits = 0;         // 0 = the backend default; a failed request retries at 24
    bool srgb = false;           // an sRGB-capable default framebuffer
    bool debug = false;          // a debug context
    bool no_error = false;       // a no-error context (retail)
    bool gl_robust = false;      // request reset notification for recoverable GL contexts
    bool decorated = true;
    bool transparent = false;    // a transparent framebuffer
    bool centered = false;       // centred on the primary monitor's work area
    bool maximized = false;      // maximised once created
    bool fullscreen = false;     // on the primary monitor at its own mode
    bool positioned = false;     // place the content area at (x, y) instead of the system default
    int  x = 0, y = 0;
};

// 0.23.8: what happened to a key since the last poll, in GLFW's vocabulary - a UI needs the
// events (a key repeat is a keystroke), not just the current state.
struct KeyEvent {
    int key;                     // GLFW key code
    int action;                  // 0 release, 1 press, 2 repeat
    int mods;                    // GLFW modifier bits
};

struct MouseState {
    double x = 0, y = 0;         // window coordinates, top-left origin
    double scroll = 0;           // accumulated wheel since the last poll()
    bool left = false, right = false, middle = false;
};

// One window with its graphics context. Create it through create_window(); the backend owns
// everything behind the interface and tears it down in the destructor.
class Window {
public:
    virtual ~Window() = default;

    virtual bool should_close() const = 0;
    virtual void request_close() = 0;
    virtual void cancel_close() {}                   // withdraw a close (the X button) the program wants to confirm first
    virtual void poll() = 0;                         // pump events, refresh input state
    virtual void swap() = 0;                         // present the back buffer
    virtual void make_current() = 0;                 // bind this window's context to this thread

    virtual void framebuffer_size(int *w, int *h) const = 0;   // pixels (what the renderer uses)
    virtual void window_size(int *w, int *h) const = 0;        // screen coordinates (what the UI uses)
    virtual void set_title(const char *title) = 0;
    virtual void set_swap_interval(int interval) = 0;
    virtual float refresh_hz() const = 0;            // 0 when unknown
    virtual void *native_handle() const = 0;         // GLFWwindow* for the GLFW backend
    // OS handles, distinct from the backend handle above. On Windows these are HWND and
    // HINSTANCE; unsupported backends/platforms return null. Valid for the window's lifetime.
    virtual void *native_window_handle() const { return nullptr; }
    virtual void *native_instance_handle() const { return nullptr; }

    virtual bool key_down(int key) const = 0;        // GLFW key codes
    virtual MouseState mouse() const = 0;

    // 0.23.8: the event queues filled since the last poll(). Both drain what they return, and
    // both are how a UI gets keystrokes and typed text without the backend knowing what a UI is.
    virtual int poll_key_events(KeyEvent *dst, int cap) = 0;
    virtual int poll_text(unsigned *codepoints, int cap) = 0;   // Unicode code points typed

    // Clear the back buffer. A platform layer has no business drawing, and this goes the moment
    // the RHI moves into the engine (scope items 8-9) - until then it is what lets a program
    // prove the context is live without linking a renderer.
    virtual void clear(float r, float g, float b) = 0;

    // Read the front buffer back as 8-bit RGB, bottom-up rows flipped to top-down. Used by the
    // standalone sample and by any test that wants a picture without a screenshot tool.
    virtual bool capture_rgb(unsigned char *dst, int w, int h) = 0;

    // How the window sits on its monitor: windowed (decorated, the rect it had last time it was
    // windowed), borderless (undecorated, covering the monitor it is on) or exclusive fullscreen
    // (the monitor's current video mode). Backends without a desktop leave these as no-ops.
    enum DisplayMode { kWindowed = 0, kBorderless = 1, kFullscreen = 2 };
    virtual void set_display_mode(int mode) { (void)mode; }
    virtual int display_mode() const { return kWindowed; }
    virtual void show() {}                           // map a window created with visible=false
    // Custom mouse cursors (0.23.48): create_cursor takes RGBA8 pixels and the hotspot and returns
    // an id (-1 when unsupported); set_cursor(-1) restores the system arrow.
    virtual int create_cursor(const unsigned char *rgba, int w, int h, int hot_x, int hot_y) { (void)rgba; (void)w; (void)h; (void)hot_x; (void)hot_y; return -1; }
    virtual void set_cursor(int id) { (void)id; }
    // GL context loss (GL_LOSE_CONTEXT_ON_RESET): a context cannot be swapped out from under a
    // window, so this makes a replacement WINDOW with a fresh context from `desc` (the renderer's
    // hints) that keeps this one's title, position, size, maximised state, display mode,
    // visibility, swap interval and pending close. The new context is current on return; this
    // window is untouched (the caller destroys it once the replacement is usable, or keeps it
    // when this returns null). Custom cursors are not carried over. Null when unsupported.
    virtual std::unique_ptr<Window> recreate(const WindowDesc &desc) { (void)desc; return nullptr; }
    // GL context loss, in place (preferred over recreate): a new context on THIS window's native
    // drawable (Windows: the same HWND/HDC and pixel format, through wglCreateContextAttribsARB
    // with the version, profile, debug/no-error and robustness `desc` asks for). The window is not
    // touched - input callbacks, display mode, position, size and cursors stay as they are, so
    // nothing flickers. The new context is current when `ready(user)` runs (the place to reload GL
    // entry points); if ready returns false, or the context cannot be made, the new context is
    // deleted, the old one is current again and this returns false (the caller reloads the old
    // entry points and may fall back to recreate). On success the old context is deleted and the
    // window's swap interval is applied to the new one. False when unsupported (non-Windows).
    virtual bool recreate_context(const WindowDesc &desc, bool (*ready)(void *), void *user) {
        (void)desc; (void)ready; (void)user; return false;
    }
};

// Defined by the backend target that is linked (mare_platform_glfw today). A program that links
// only mare_engine never references these, so it never needs a backend at all.
std::unique_ptr<Window> create_window(const WindowDesc &desc);
const char *backend_name();

double clock_seconds();     // monotonic, from the backend's high-resolution timer

}  // namespace mare::platform

#endif
