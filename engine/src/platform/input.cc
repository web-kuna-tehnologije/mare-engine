// mare::platform::Input (see input.hh) - 0.23.8.
#include "input.hh"
#include "sys.hh"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace mare::platform {

// The keys worth sampling every frame: the printable range the game binds its hotkeys in, plus
// the named keys. Sampling 512 codes would mean 512 GLFW lookups a frame for nothing; this is
// the set a key() call can be asked about, and anything outside it is answered from the events.
static const int g_named[] = {
    256 /*ESCAPE*/, 257 /*ENTER*/, 258 /*TAB*/, 259 /*BACKSPACE*/, 260 /*INSERT*/, 261 /*DELETE*/,
    262 /*RIGHT*/, 263 /*LEFT*/, 264 /*DOWN*/, 265 /*UP*/, 266 /*PAGE_UP*/, 267 /*PAGE_DOWN*/,
    268 /*HOME*/, 269 /*END*/, 280 /*CAPS*/, 290, 291, 292, 293, 294, 295, 296, 297, 298, 299,
    300, 301 /*F1..F12*/, 340 /*LSHIFT*/, 341 /*LCTRL*/, 342 /*LALT*/, 344 /*RSHIFT*/,
    345 /*RCTRL*/, 346 /*RALT*/,
};

void Input::update(Window &w) {
    for (int i = 0; i < NKEYS; ++i) was_[i] = now_[i];
    for (int i = 0; i < NKEYS; ++i) now_[i] = 0;
    for (int i = 0; i < NKEYS; ++i) rep_[i] = 0;

    for (int c = 32; c < 97; ++c) now_[c] = w.key_down(c) ? 1 : 0;              // space .. `
    for (int k : g_named) if (k < NKEYS) now_[k] = w.key_down(k) ? 1 : 0;

    nev_ = w.poll_key_events(ev_, MAXEV);
    for (int i = 0; i < nev_; ++i) {
        int k = ev_[i].key;
        if (k < 0 || k >= NKEYS) continue;
        if (ev_[i].action == 2) rep_[k] = 1;                                    // auto-repeat
        if (ev_[i].action != 0) now_[k] = 1;                                    // a key outside the sampled set
    }
    ntext_ = w.poll_text(text_, MAXTEXT);

    MouseState m = w.mouse();
    if (script_on_) {                                       // 0.23.9: the script drives the mouse and the keys it names
        double now = sys::monotonic_seconds();   // the engine's clock, not a backend's
        if (script_t0_ < 0.0) script_t0_ = now;
        apply_script(now - script_t0_);
        m.x = smx_; m.y = smy_; m.left = sbtn_[0]; m.right = sbtn_[1]; m.middle = sbtn_[2];
        m.scroll = swheel_; swheel_ = 0;
        if (skey_ >= 0 && skey_ < NKEYS) { now_[skey_] = 1; skey_ = -1; }
    }
    px_ = first_ ? m.x : mx_; py_ = first_ ? m.y : my_;
    mx_ = m.x; my_ = m.y; wheel_ = m.scroll;
    bool down[3] = { m.left, m.right, m.middle };
    for (int i = 0; i < 3; ++i) {
        mprev_[i] = mdown_[i]; mdown_[i] = down[i];
        mb_[i] = (unsigned char)(down[i] ? (mprev_[i] ? BTN_HELD : BTN_DOWN) : (mprev_[i] ? BTN_UP : BTN_IDLE));
    }
    first_ = false;
}

ButtonState Input::key(int k) const {
    k = fold_key(k);
    if (k < 0 || k >= NKEYS) return BTN_IDLE;
    if (now_[k]) return was_[k] ? BTN_HELD : BTN_DOWN;
    return was_[k] ? BTN_UP : BTN_IDLE;
}

bool Input::key_repeat(int k) const {
    k = fold_key(k);
    if (k < 0 || k >= NKEYS) return false;
    return rep_[k] || key(k) == BTN_DOWN;
}

static int parse_button(const char *s) { return *s == 'r' ? 1 : *s == 'm' ? 2 : 0; }

static int parse_key(const char *s) {
    while (*s == ' ') ++s;
    if (s[0] && !s[1]) return Input::fold_key((unsigned char)s[0]);       // one character
    if (!strcmp(s, "ESC") || !strcmp(s, "ESCAPE")) return 256;
    if (!strcmp(s, "ENTER")) return 257;
    if (!strcmp(s, "TAB")) return 258;
    if (!strcmp(s, "SPACE")) return 32;
    if (s[0] == 'F' && s[1] >= '1' && s[1] <= '9') return 289 + atoi(s + 1);   // F1 = 290
    return atoi(s);
}

void Input::play_script(const char *script) {
    nscript_ = 0; script_next_ = 0; script_t0_ = -1.0; script_on_ = false;
    if (!script || !*script) return;
    char buf[4096]; snprintf(buf, sizeof buf, "%s", script);
    for (char *tok = strtok(buf, ";"); tok && nscript_ < MAXSCRIPT - 3; tok = strtok(nullptr, ";")) {
        char *colon = strchr(tok, ':'); if (!colon) continue;
        *colon = 0;
        double t = atof(tok);
        char *cmd = colon + 1; while (*cmd == ' ') ++cmd;
        int x = 0, y = 0;
        if (!strncmp(cmd, "move ", 5) && sscanf(cmd + 5, "%d,%d", &x, &y) == 2) script_[nscript_++] = { t, 1, x, y };
        else if (!strncmp(cmd, "click ", 6) && sscanf(cmd + 6, "%d,%d", &x, &y) == 2) {
            script_[nscript_++] = { t, 1, x, y };                 // hover first, so the UI sees it
            script_[nscript_++] = { t + 0.10, 2, 0, 0 };
            script_[nscript_++] = { t + 0.20, 3, 0, 0 };
        }
        else if (!strncmp(cmd, "down ", 5)) script_[nscript_++] = { t, 2, parse_button(cmd + 5), 0 };
        else if (!strncmp(cmd, "up ", 3))   script_[nscript_++] = { t, 3, parse_button(cmd + 3), 0 };
        else if (!strncmp(cmd, "key ", 4))  script_[nscript_++] = { t, 4, parse_key(cmd + 4), 0 };
        else if (!strncmp(cmd, "wheel ", 6)) script_[nscript_++] = { t, 5, atoi(cmd + 6), 0 };
    }
    // in time order (the script may list them as written, click expands into three)
    for (int i = 1; i < nscript_; ++i)
        for (int j = i; j > 0 && script_[j].t < script_[j - 1].t; --j) { ScriptCmd tmp = script_[j]; script_[j] = script_[j - 1]; script_[j - 1] = tmp; }
    script_on_ = nscript_ > 0;
}

void Input::apply_script(double t) {
    // at most one command a frame, so a press and its release are always seen as two frames
    if (script_next_ < nscript_ && script_[script_next_].t <= t) {
        const ScriptCmd &c = script_[script_next_++];
        switch (c.kind) {
        case 1: smx_ = c.a; smy_ = c.b; break;
        case 2: sbtn_[c.a] = true; break;
        case 3: sbtn_[c.a] = false; break;
        case 4: skey_ = c.a; break;
        case 5: swheel_ = c.a; break;
        }
    }
}

Input &input() { static Input in; return in; }

}  // namespace mare::platform
