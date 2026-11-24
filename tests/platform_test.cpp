// The platform layer, tested on whatever platform this is (0.23.3).
//
// mare::platform::sys is the only place in the engine that knows which operating system it is
// on, so it is the only place a port can break. This suite runs the same assertions on every
// platform: the clocks move and agree about order, a directory can be made, the environment
// round-trips, the path splitter gives one answer for both separators, and the null window -
// the backend for machines with no display - reports what it was asked for and hands back the
// frame it was told to clear.
//
// No GL, no framework, no display: this is the suite that proves a headless build is a build.

#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <memory>

#include "platform/sys.hh"
#include "platform/platform.hh"
#include "platform/input.hh"
#include "runtime/scene.hh"
#include <vector>
#include "core/services.hh"
#include "runtime/engine_context.hh"

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

using namespace mare::platform;

static void test_clocks() {
    double a = sys::monotonic_seconds();
    sys::sleep_seconds(0.02);
    double b = sys::monotonic_seconds();
    CHECK(b > a, "monotonic clock did not advance (%.6f -> %.6f)", a, b);
    CHECK(b - a < 2.0, "a 20 ms sleep took %.3f s", b - a);

    double w = sys::wall_seconds();
    CHECK(w > 1.6e9, "wall clock %.0f is not seconds since 1970", w);     // ~2020 and later
    CHECK(w < 4.0e9, "wall clock %.0f is implausibly far ahead", w);

    // the engine's one clock: the platform backend reports the same seconds as sys
    double c = clock_seconds(), d = sys::monotonic_seconds();
    CHECK(d - c < 1.0 && c > 0.0, "backend clock %.6f and sys clock %.6f disagree", c, d);
}

// portability-check: allow backslash path - the fixtures below ARE Windows paths on purpose:
// the whole point is that path_dirname splits them the same way on every platform.
static void test_paths() {
    struct { const char *in, *want; } cases[] = {
        { "a/b/c.glb",            "a/b" },
        { "a\\b\\c.glb",          "a\\b" },      // a Windows path, split correctly anywhere
        { "mixed/dir\\file.json", "mixed/dir" },
        { "file.json",            "." },
        { "",                     "." },
        { "/abs/path/x",          "/abs/path" },
    };
    for (auto &c : cases) {
        char buf[64];
        snprintf(buf, sizeof buf, "%s", c.in);
        sys::path_dirname(buf);
        CHECK(!strcmp(buf, c.want), "path_dirname('%s') = '%s', want '%s'", c.in, buf, c.want);
    }
    CHECK(sys::is_path_separator('/') && sys::is_path_separator('\\'), "both separators must split");
    CHECK(!sys::is_path_separator('a'), "'a' is not a separator");
}

static void test_process() {
    CHECK(sys::cpu_count() >= 1, "cpu_count %d", sys::cpu_count());
    const char *name = sys::platform_name();
    CHECK(name && *name, "platform_name is empty");
    size_t ram = sys::process_ram_bytes();
    CHECK(ram == 0 || ram > 256u * 1024u, "process RAM %zu bytes is implausible", ram);   // 0 = platform will not say
    printf("platform   : %s, %d cpus, %.1f MB resident\n", name, sys::cpu_count(), ram / (1024.0 * 1024.0));
}

static void test_env_and_dirs() {
    CHECK(sys::set_env("MARE_PLATFORM_TEST", "yes"), "set_env failed");
    const char *v = getenv("MARE_PLATFORM_TEST");
    CHECK(v && !strcmp(v, "yes"), "environment round-trip: got '%s'", v ? v : "(null)");
    sys::set_env("MARE_PLATFORM_TEST", nullptr);

    const char *dir = "platform_test_dir";
    CHECK(sys::make_directory(dir), "make_directory('%s') failed", dir);
    CHECK(sys::make_directory(dir), "make_directory is not idempotent");   // already there = success
    char f[128]; snprintf(f, sizeof f, "%s/probe.txt", dir);
    FILE *fp = fopen(f, "wb");
    CHECK(fp != nullptr, "cannot write inside the directory just made");
    if (fp) { fputs("ok", fp); fclose(fp); remove(f); }
}

// The null backend is linked by this suite, so create_window() must give a window with no
// display behind it - the contract a headless build depends on.
static void test_null_window() {
    WindowDesc d;
    d.title = "platform_test";
    d.width = 320; d.height = 200;
    d.visible = false;
    auto win = create_window(d);
    CHECK(win != nullptr, "create_window returned nothing (backend %s)", backend_name());
    if (!win) return;
    printf("backend    : %s\n", backend_name());

    int w = 0, h = 0;
    win->framebuffer_size(&w, &h);
    CHECK(w == 320 && h == 200, "framebuffer %dx%d, asked for 320x200", w, h);
    CHECK(!win->should_close(), "a fresh window should not want to close");
    win->poll();
    win->clear(0.25f, 0.50f, 0.75f);
    win->swap();

    std::unique_ptr<unsigned char[]> px(new unsigned char[(size_t)w * h * 3]);
    memset(px.get(), 0, (size_t)w * h * 3);
    CHECK(win->capture_rgb(px.get(), w, h), "capture_rgb failed");
    CHECK(px[0] == 64 && px[1] == 128 && px[2] == 191, "captured (%d,%d,%d), cleared (64,128,191)", px[0], px[1], px[2]);
    size_t last = ((size_t)w * h - 1) * 3;
    CHECK(px[last] == 64 && px[last + 2] == 191, "the last pixel does not match the clear");

    win->request_close();
    CHECK(win->should_close(), "request_close had no effect");
}

// Scope item 4: while an EngineContext is alive the subsystems have an owner, and nothing
// should be reaching them any other way. The context turns strict ownership on; the counter
// says whether anything fell through to an ownerless default while it was up.
static void test_ownership() {
    CHECK(!mare::core::services_strict(), "strict ownership before any context");
    mare::core::services_reset_counters();
    {
        mare::runtime::EngineConfig cfg;
        cfg.name = "platform_test";
        cfg.workers = 0;                      // synchronous: a test needs no thread pool
        cfg.diag.console_level = LOG_ERROR;   // and no chatter
        mare::runtime::EngineContext engine(cfg);
        CHECK(mare::core::services_strict(), "a live context declares strict ownership");
        CHECK(mare::runtime::EngineContext::current() == &engine, "current() is this context");
        CHECK(engine.worker_count() == 0, "asked for 0 workers, got %d", engine.worker_count());
        // touching the subsystems through the context must not trip the fallback
        engine.diag(); engine.jobs(); engine.entities(); engine.assets();
        CHECK(mare::core::services_fallback_count() == 0,
              "%d subsystem(s) were reached without the context", mare::core::services_fallback_count());
    }
    CHECK(!mare::core::services_strict(), "strict ownership ends with the context");
    CHECK(mare::runtime::EngineContext::current() == nullptr, "no context after it dies");
}


// 0.23.8 (todo 429): mare::platform::Input - the four-state keyboard and mouse the game's UI is
// written against. A stub Window drives it, so the edges are tested with no display at all.
namespace {
class StubWindow final : public mare::platform::Window {
public:
    bool down[512] = {}; mare::platform::MouseState ms; 
    std::vector<mare::platform::KeyEvent> events; std::vector<unsigned> text;
    bool should_close() const override { return false; }
    void request_close() override {}
    void poll() override {}
    void swap() override {}
    void make_current() override {}
    void framebuffer_size(int *w, int *h) const override { if (w) *w = 100; if (h) *h = 100; }
    void window_size(int *w, int *h) const override { if (w) *w = 100; if (h) *h = 100; }
    void set_title(const char *) override {}
    void set_swap_interval(int) override {}
    float refresh_hz() const override { return 60.f; }
    void *native_handle() const override { return nullptr; }
    bool key_down(int k) const override { return k >= 0 && k < 512 && down[k]; }
    mare::platform::MouseState mouse() const override { return ms; }
    void clear(float, float, float) override {}
    bool capture_rgb(unsigned char *, int, int) override { return false; }
    int poll_key_events(mare::platform::KeyEvent *dst, int cap) override {
        int n = (int)events.size() < cap ? (int)events.size() : cap;
        for (int i = 0; i < n; ++i) dst[i] = events[i];
        return n;
    }
    int poll_text(unsigned *dst, int cap) override {
        int n = (int)text.size() < cap ? (int)text.size() : cap;
        for (int i = 0; i < n; ++i) dst[i] = text[i];
        return n;
    }
};
}  // namespace

static void test_input() {
    using namespace mare::platform;
    StubWindow w;
    Input in;
    in.update(w);                                        // nothing pressed
    CHECK(in.key('D') == BTN_IDLE, "an untouched key is idle");

    w.down['D'] = true; in.update(w);
    CHECK(in.key('D') == BTN_DOWN, "first frame of a press is DOWN");
    CHECK(in.key('d') == BTN_DOWN, "ASCII case is folded: 'd' is 'D'");
    CHECK(in.key_pressed('D') && in.key_held('D'), "DOWN counts as pressed and as held");

    in.update(w);
    CHECK(in.key('D') == BTN_HELD, "second frame of a press is HELD");
    CHECK(!in.key_pressed('D') && in.key_held('D'), "HELD is held but not a fresh press");

    w.down['D'] = false; in.update(w);
    CHECK(in.key('D') == BTN_UP, "the frame a key is let go is UP");
    in.update(w);
    CHECK(in.key('D') == BTN_IDLE, "and idle after that");

    // mouse: the same four states, plus position, delta and wheel
    w.ms.x = 10; w.ms.y = 20; w.ms.left = true; w.ms.scroll = 2.0;
    in.update(w);
    CHECK(in.button(0) == BTN_DOWN, "mouse press is DOWN");
    CHECK((int)in.mouse_x() == 10 && (int)in.mouse_y() == 20, "mouse position passes through");
    CHECK(in.wheel() == 2.0, "the wheel passes through");
    w.ms.x = 15; in.update(w);
    CHECK(in.button(0) == BTN_HELD, "a held button is HELD");
    CHECK((int)in.mouse_dx() == 5, "the delta is this frame minus last (%f)", in.mouse_dx());
    w.ms.left = false; in.update(w);
    CHECK(in.button(0) == BTN_UP, "release is UP");

    // a key outside the sampled range arrives as an event, and repeats count as keystrokes
    w.events.push_back(mare::platform::KeyEvent{ 290 /*F1*/, 1, 0 });
    in.update(w);
    CHECK(in.key(290) == BTN_DOWN, "a key event presses the key");
    w.events.clear(); w.events.push_back(mare::platform::KeyEvent{ 290, 2, 0 });
    w.down[290] = true; in.update(w);
    CHECK(in.key_repeat(290), "an auto-repeat reads as a keystroke");
    w.text.push_back('A'); w.events.clear(); in.update(w);
    CHECK(in.text_count() == 1 && in.text_at(0) == 'A', "typed text is handed on");

    // 0.23.9: scripted input - a click is a move, a press and a release, in that order, each on
    // its own frame; the script owns the mouse while it plays
    Input sc;
    StubWindow w2; w2.ms.x = 999; w2.ms.y = 999;           // a real cursor elsewhere must not leak in
    sc.play_script("0:click 30,40;0.3:key Q");
    CHECK(sc.scripted(), "a script is playing");
    int saw_down = 0, saw_up = 0, saw_q = 0;
    for (int f = 0; f < 40 && !(saw_up && saw_q); ++f) {
        sc.update(w2);
        if (sc.button(0) == BTN_DOWN) { saw_down = 1; CHECK((int)sc.mouse_x() == 30 && (int)sc.mouse_y() == 40, "the press is where the click was aimed (%f,%f)", sc.mouse_x(), sc.mouse_y()); }
        if (sc.button(0) == BTN_UP) saw_up = saw_down;
        if (sc.key('q') == BTN_DOWN) saw_q = 1;
        mare::platform::sys::sleep_seconds(0.03);
    }
    CHECK(saw_down && saw_up, "the scripted click pressed and released (down %d up %d)", saw_down, saw_up);
    CHECK(saw_q, "the scripted key arrived as a fresh press");
    CHECK(sc.script_done(), "the script ran to its end");
}

// 0.23.8 (todo 431): one engine after another in the same process. Simultaneous contexts are
// still refused by design (the subsystems are reached through one current pointer each, and the
// C ABI has no handle to pass); what must hold is that a context leaves NOTHING behind, so the
// next one starts clean. That is what this checks, twice over.
static void test_two_engines_in_sequence() {
    for (int round = 0; round < 2; ++round) {
        mare::runtime::EngineConfig cfg;
        cfg.name = round ? "second engine" : "first engine";
        cfg.workers = 0;
        cfg.diag.console_level = LOG_ERROR;
        mare::core::services_reset_counters();
        mare::runtime::EngineContext engine(cfg);
        CHECK(mare::runtime::EngineContext::current() == &engine, "round %d: current() is this context", round);
        engine.diag(); engine.jobs(); engine.entities(); engine.assets(); engine.modules();
        // the scene this context owns is its own, and empty
        CHECK(engine.scene().count() == 0, "round %d: a fresh context has an empty scene (%d)", round, engine.scene().count());
        mare::runtime::NodeId n = engine.scene().create("node");
        CHECK(engine.scene().count() == 1, "round %d: the scene takes nodes", round);
        CHECK(&mare::runtime::scene() == &engine.scene(), "round %d: scene() resolves to the context's", round);
        (void)n;
        CHECK(mare::core::services_fallback_count() == 0, "round %d: %d subsystem(s) reached without the context",
              round, mare::core::services_fallback_count());
    }
    CHECK(mare::runtime::EngineContext::current() == nullptr, "no context after the second one dies");
    CHECK(!mare::core::services_strict(), "strict ownership ends with the last context");
}

// 0.23.12 (todo 431): two engines ALIVE at once, one current at a time. Each keeps its own
// scene, entities and modules; the faces follow make_current(); destroying one hands the faces
// back to the other, in either order.
static void test_two_engines_at_once() {
    mare::runtime::EngineConfig ca, cb;
    ca.name = "engine A"; cb.name = "engine B"; ca.workers = cb.workers = 0;
    ca.diag.console_level = cb.diag.console_level = LOG_ERROR;
    mare::core::services_reset_counters();
    auto A = std::make_unique<mare::runtime::EngineContext>(ca);
    A->scene().create("a1"); A->scene().create("a2");
    auto B = std::make_unique<mare::runtime::EngineContext>(cb);
    CHECK(mare::runtime::EngineContext::current() == B.get(), "a new context is current");
    CHECK(B->scene().count() == 0 && A->scene().count() == 2, "each context keeps its own scene (B %d, A %d)", B->scene().count(), A->scene().count());
    CHECK(&mare::runtime::scene() == &B->scene(), "scene() resolves to the current context (B)");
    A->make_current();
    CHECK(A->is_current() && &mare::runtime::scene() == &A->scene(), "make_current switches every face to A");
    A->scene().create("a3");
    B->make_current();
    B->scene().create("b1");
    CHECK(A->scene().count() == 3 && B->scene().count() == 1, "edits land in the context that was current (A %d, B %d)", A->scene().count(), B->scene().count());
    // destroy the CURRENT one: the faces go back to A
    B.reset();
    CHECK(mare::runtime::EngineContext::current() == A.get() && &mare::runtime::scene() == &A->scene(), "destroying the current context hands the faces back to the other");
    CHECK(mare::core::services_strict(), "strict ownership holds while a context is alive");
    // and the other way round: a non-current context dying leaves the current one alone
    auto C = std::make_unique<mare::runtime::EngineContext>(cb);
    A->make_current();
    C.reset();
    CHECK(mare::runtime::EngineContext::current() == A.get() && A->scene().count() == 3, "a non-current context dying leaves the current one in place");
    A.reset();
    CHECK(mare::runtime::EngineContext::current() == nullptr && !mare::core::services_strict(), "no context, no strictness, after the last one");
    CHECK(mare::core::services_fallback_count() == 0, "%d subsystem(s) reached without a context", mare::core::services_fallback_count());
}

int main(void) {
    test_clocks();
    test_paths();
    test_process();
    test_env_and_dirs();
    test_null_window();
    test_input();
    test_ownership();
    test_two_engines_in_sequence();
    test_two_engines_at_once();
    printf(failures ? "platform_test: %d failure(s)\n" : "platform_test: all checks passed\n", failures);
    return failures ? 1 : 0;
}
