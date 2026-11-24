// mare::platform::sys on POSIX (Linux, macOS, BSD). Compiled by CMake when the target is not
// Windows; sys_win32.cc is its opposite number. See sys.hh for why these live apart.
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L   // clock_gettime, fileno, isatty in strict builds
#endif

#include "sys.hh"

#include <cstdio>
#include <ctime>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>
#include <dlfcn.h>
#include <cstdlib>
#if defined(__APPLE__)
#include <mach/mach.h>
#endif
#include <thread>
#include <chrono>

namespace mare::platform::sys {

double monotonic_seconds() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

double wall_seconds() {
    struct timeval tv;
    gettimeofday(&tv, nullptr);
    return (double)tv.tv_sec + (double)tv.tv_usec * 1e-6;
}

void sleep_seconds(double s) {
    if (s > 0) std::this_thread::sleep_for(std::chrono::duration<double>(s));
}

bool make_directory(const char *path) {
    if (!path || !*path) return false;
    if (mkdir(path, 0777) == 0) return true;
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

bool set_env(const char *name, const char *value) {
    if (!name || !*name) return false;
    if (!value || !*value) return unsetenv(name) == 0;
    return setenv(name, value, 1) == 0;
}

bool stderr_is_tty() { return isatty(fileno(stderr)) != 0; }

void enable_ansi_console() {}        // a POSIX terminal needs no permission

size_t process_ram_bytes() {
#if defined(__APPLE__)
    mach_task_basic_info info;
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, (task_info_t)&info, &count) == KERN_SUCCESS)
        return (size_t)info.resident_size;
    return 0;
#else
    FILE *f = fopen("/proc/self/statm", "r");       // pages: size resident shared ...
    if (!f) return 0;
    long total = 0, resident = 0;
    int got = fscanf(f, "%ld %ld", &total, &resident);
    fclose(f);
    if (got != 2) return 0;
    long page = sysconf(_SC_PAGESIZE);
    return (size_t)resident * (size_t)(page > 0 ? page : 4096);
#endif
}

int cpu_count() {
    unsigned n = std::thread::hardware_concurrency();
    return n ? (int)n : 1;
}

const char *platform_name() {
#if defined(__APPLE__)
    return "macos";
#elif defined(__linux__)
    return "linux";
#else
    return "posix";
#endif
}

void *library_open(const char *const *names, int count) {
    for (int i = 0; i < count; ++i) if (names[i]) { void *h = dlopen(names[i], RTLD_NOW); if (h) return h; }
    return nullptr;
}
void *library_symbol(void *lib, const char *name) { return lib ? dlsym(lib, name) : nullptr; }
void  library_close(void *lib) { if (lib) dlclose(lib); }

}  // namespace mare::platform::sys
