// mare::platform::sys - the few things the engine needs from the operating system.
//
// 0.23.3 (cross-platform): the engine's modules used to carry the platform in the middle of
// their own logic - diag.cc alone had seven `#ifdef _WIN32` branches around the clock, the
// console, the log directory and the process's memory. Each one is a place where the POSIX
// build is only as good as the last person who remembered it existed.
//
// Here instead: one declaration of what the engine asks of the OS, and one implementation file
// per platform (sys_win32.cc, sys_posix.cc), chosen by CMake. A module calls sys::monotonic_
// seconds(); nothing above this header knows which OS it is on, and adding a platform means
// adding a file rather than hunting for branches.
//
// Pure string work that happens to differ in convention (path separators) stays inline here:
// it needs no OS call, and accepting both separators everywhere is correct on every platform -
// '\' is not legal in a Windows filename, and a POSIX file with one in its name was already
// lost.

#ifndef MARE_PLATFORM_SYS_HH
#define MARE_PLATFORM_SYS_HH

#include <cstddef>

namespace mare::platform::sys {

// --- clocks -----------------------------------------------------------------
double monotonic_seconds();          // steady, arbitrary origin: for durations
double wall_seconds();               // seconds since the Unix epoch: for timestamps
void   sleep_seconds(double s);      // coarse, OS granularity

// --- files and the console --------------------------------------------------
bool   make_directory(const char *path);   // true if it exists afterwards
bool   stderr_is_tty();
void   enable_ansi_console();        // Windows 10 console needs asking; a no-op elsewhere

// --- environment ------------------------------------------------------------
bool   set_env(const char *name, const char *value);   // value NULL or "" unsets

// --- process ----------------------------------------------------------------
size_t process_ram_bytes();          // resident set, 0 when the platform will not say
int    cpu_count();                  // logical processors, >= 1
const char *platform_name();         // "windows" | "linux" | "macos" | "posix"

// 0.23.7: shared libraries, for what loads its API at run time (the Vulkan loader). NULL on
// failure; the names are tried in order, so a caller lists "vulkan-1.dll" and the .so names
// together and each platform finds its own.
void  *library_open(const char *const *names, int count);
void  *library_symbol(void *lib, const char *name);
void   library_close(void *lib);

// --- paths (no OS call: inline, and the same answer on every platform) -------
inline bool is_path_separator(char c) { return c == '/' || c == '\\'; }

// Cuts `path` at its last separator and returns it: "a/b/c.glb" -> "a/b", "c.glb" -> ".".
// Operates in place on a writable copy the caller owns.
inline char *path_dirname(char *path) {
    if (!path) return path;
    char *last = nullptr;
    for (char *p = path; *p; ++p) if (is_path_separator(*p)) last = p;
    if (last) *last = 0;
    else { path[0] = '.'; path[1] = 0; }
    return path;
}

}  // namespace mare::platform::sys

#endif
