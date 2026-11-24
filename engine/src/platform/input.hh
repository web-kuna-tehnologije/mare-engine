// mare::platform::Input - keyboard and mouse state with edges (0.23.8, todo 429).
//
// A window reports what is pressed *now*; a game asks "was this pressed this frame", "is it
// still held", "was it let go". That difference is the whole of this file: one sample per frame
// from a Window, four states per key and per button, the wheel and the typed text.
//
// The four states and the key codes are deliberately the ones the game already wrote against
// (the v3 framework's `key_idle/held/down/up` and GLFW's key codes), so moving onto this costs
// call sites nothing. ASCII letters are accepted in either case: key('d') and key(GLFW_KEY_D)
// are the same question.
#ifndef MARE_PLATFORM_INPUT_HH
#define MARE_PLATFORM_INPUT_HH

#include "platform.hh"

namespace mare::platform {

enum ButtonState { BTN_IDLE = 0, BTN_HELD = 1, BTN_DOWN = 2, BTN_UP = 3 };

class Input {
public:
    // once a frame, after Window::poll(): sample the keyboard and mouse and work out the edges
    void update(Window &w);

    // keyboard. `key` is a GLFW code; 'a'..'z' are folded to their GLFW (upper-case) codes
    ButtonState key(int key) const;
    bool key_held(int k) const { return key(k) != BTN_IDLE; }        // down, held or released this frame
    bool key_pressed(int k) const { return key(k) == BTN_DOWN; }
    bool key_repeat(int k) const;                                    // pressed, or auto-repeating

    // mouse. Position is in window coordinates (what the UI uses), top-left origin.
    double mouse_x() const { return mx_; }
    double mouse_y() const { return my_; }
    double mouse_dx() const { return mx_ - px_; }
    double mouse_dy() const { return my_ - py_; }
    double wheel() const { return wheel_; }                          // notches since the last update
    ButtonState button(int i) const { return i >= 0 && i < 3 ? (ButtonState)mb_[i] : BTN_IDLE; }   // 0 left, 1 right, 2 middle

    // what was typed since the last update, as Unicode code points (a UI's text input)
    int  text_count() const { return ntext_; }
    unsigned text_at(int i) const { return i >= 0 && i < ntext_ ? text_[i] : 0; }
    // ... and the key events, for a UI that needs the keystrokes rather than the state
    int  event_count() const { return nev_; }
    const KeyEvent &event_at(int i) const { return ev_[i]; }

    static int fold_key(int k) { return k >= 'a' && k <= 'z' ? k - 'a' + 'A' : k; }

    // 0.23.9: scripted input, for unattended UI tests. "t:cmd;t:cmd;..." with t in seconds since
    // the first update after the call. Commands: `move X,Y` (window coordinates), `down l|r|m`,
    // `up l|r|m`, `click X,Y` (move, press, release over three frames), `key K` (a GLFW code or
    // one ASCII character, pressed for one frame), `wheel N`. Once a script is playing the mouse
    // comes from it, not from the window, so a real cursor cannot disturb the test.
    void play_script(const char *script);
    bool scripted() const { return script_on_; }
    int  script_done() const { return script_next_ >= nscript_ ? 1 : 0; }

private:
    enum { NKEYS = 512, MAXEV = 64, MAXTEXT = 32 };
    unsigned char now_[NKEYS] = {}, was_[NKEYS] = {};
    unsigned char rep_[NKEYS] = {};          // a repeat arrived this frame
    unsigned char mb_[3] = {};
    bool mdown_[3] = {}, mprev_[3] = {};
    double mx_ = 0, my_ = 0, px_ = 0, py_ = 0, wheel_ = 0;
    KeyEvent ev_[MAXEV] = {}; int nev_ = 0;
    unsigned text_[MAXTEXT] = {}; int ntext_ = 0;
    bool first_ = true;

    struct ScriptCmd { double t; int kind; int a, b; };   // kind: 1 move 2 down 3 up 4 key 5 wheel
    enum { MAXSCRIPT = 128 };
    ScriptCmd script_[MAXSCRIPT] = {}; int nscript_ = 0, script_next_ = 0;
    bool script_on_ = false; double script_t0_ = -1.0;
    double smx_ = 0, smy_ = 0; bool sbtn_[3] = {}; int skey_ = -1; double swheel_ = 0;
    void apply_script(double now);
};

// The input the game's window feeds; a program with two windows makes its own Input per window.
Input &input();

}  // namespace mare::platform

#endif
