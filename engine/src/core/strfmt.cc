// mare::core - va(): a formatted string with a lifetime of "the next few calls" (0.23.8).
//
// The game printed with v3's va() in 172 places - labels, log lines, panel text, asset paths.
// It is a two-line idea with one real rule: the result lives in a rotating ring of buffers, so
// several va() results can be alive in one printf argument list, and none of them is yours to
// free. This is the engine's copy, so nothing has to keep the framework for a sprintf.
#include "util.hh"

#include <cstdarg>
#include <cstdio>

namespace mare::core {

#define VA_SLOTS 16
#define VA_SIZE  1024

const char *va_impl(const char *fmt, va_list ap) {
    static thread_local char ring[VA_SLOTS][VA_SIZE];
    static thread_local int slot = 0;
    char *out = ring[slot];
    slot = (slot + 1) % VA_SLOTS;
    int n = vsnprintf(out, VA_SIZE, fmt ? fmt : "", ap);
    if (n < 0) out[0] = 0;
    out[VA_SIZE - 1] = 0;
    return out;
}

}  // namespace mare::core

extern "C" const char *va(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    const char *s = mare::core::va_impl(fmt, ap);
    va_end(ap);
    return s;
}
