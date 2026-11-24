// mare::platform::sys on Windows. Compiled by CMake when the target is Windows; sys_posix.cc
// is its opposite number. See sys.hh for why these live apart.
#include "sys.hh"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#if defined(_MSC_VER)
#pragma comment(lib, "psapi")        // GetProcessMemoryInfo
#endif
#include <direct.h>
#include <io.h>
#include <cstdio>
#include <thread>
#include <chrono>

namespace mare::platform::sys {

double monotonic_seconds() {
    static LARGE_INTEGER freq;
    LARGE_INTEGER t;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / (double)freq.QuadPart;
}

double wall_seconds() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    unsigned long long t = ((unsigned long long)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    return t / 1e7 - 11644473600.0;   // 100 ns ticks since 1601 -> seconds since 1970
}

void sleep_seconds(double s) {
    if (s > 0) std::this_thread::sleep_for(std::chrono::duration<double>(s));
}

bool make_directory(const char *path) {
    if (!path || !*path) return false;
    if (_mkdir(path) == 0) return true;
    DWORD a = GetFileAttributesA(path);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

bool set_env(const char *name, const char *value) {
    if (!name || !*name) return false;
    return _putenv_s(name, value ? value : "") == 0;   // "" unsets, as the CRT defines it
}

bool stderr_is_tty() { return _isatty(_fileno(stderr)) != 0; }

void enable_ansi_console() {
    HANDLE h = GetStdHandle(STD_ERROR_HANDLE);
    DWORD mode = 0;
    if (h != INVALID_HANDLE_VALUE && GetConsoleMode(h, &mode))
        SetConsoleMode(h, mode | 0x0004 /*ENABLE_VIRTUAL_TERMINAL_PROCESSING*/);
}

size_t process_ram_bytes() {
    PROCESS_MEMORY_COUNTERS pmc;
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof pmc)) return (size_t)pmc.WorkingSetSize;
    return 0;
}

int cpu_count() {
    unsigned n = std::thread::hardware_concurrency();
    return n ? (int)n : 1;
}

const char *platform_name() { return "windows"; }

void *library_open(const char *const *names, int count) {
    for (int i = 0; i < count; ++i) if (names[i]) { HMODULE h = LoadLibraryA(names[i]); if (h) return (void *)h; }
    return nullptr;
}
void *library_symbol(void *lib, const char *name) { return lib ? (void *)GetProcAddress((HMODULE)lib, name) : nullptr; }
void  library_close(void *lib) { if (lib) FreeLibrary((HMODULE)lib); }

}  // namespace mare::platform::sys
