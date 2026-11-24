#include "services.hh"

#include <cstdio>
#include <cstring>

namespace mare::core {
namespace {
bool g_strict = false;
int  g_fallbacks = 0;
const char *g_said[8] = {};
int  g_nsaid = 0;
}  // namespace

void services_set_strict(bool on) { g_strict = on; }
bool services_strict() { return g_strict; }
int  services_fallback_count() { return g_fallbacks; }
void services_reset_counters() { g_fallbacks = 0; g_nsaid = 0; }

void services_note_fallback(const char *what) {
    ++g_fallbacks;
    if (!g_strict || !what) return;
    for (int i = 0; i < g_nsaid; ++i) if (!strcmp(g_said[i], what)) return;
    if (g_nsaid < (int)(sizeof g_said / sizeof g_said[0])) g_said[g_nsaid++] = what;
    // stderr, not the log: the caller may BE the logger asking for itself, and a fallback
    // inside the logger must not recurse into it.
    fprintf(stderr, "mare: %s reached without an EngineContext while one is alive - "
                    "the ownerless default was used (engine/src/core/services.hh)\n", what);
}

}  // namespace mare::core
