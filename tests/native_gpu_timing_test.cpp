#include "render/backends/native_gpu_timing.hh"
#include <cmath>
#include <cstdio>
#include <limits>

int main() {
    mare::engine::rhi::NativeGpuTiming timing;
    int failures = 0;
    auto check = [&](bool passed, const char *message) {
        if (!passed) { std::fprintf(stderr, "%s\n", message); ++failures; }
    };
    check(timing.scope(nullptr) == -1 && timing.scope("") == -1, "invalid scope accepted");
    char name[] = "sea";
    check(timing.scope(name) == 0, "first scope id");
    name[0] = 'x';
    check(timing.scope("sea") == 0 && timing.name(0)[0] == 's', "scope name must be owned");
    for (int i = 1; i < RHI_GPU_SCOPES; ++i) {
        char buffer[32];
        std::snprintf(buffer, sizeof buffer, "scope-%d", i);
        check(timing.scope(buffer) == i, "scope id not stable");
    }
    check(timing.scope("overflow") == -1 && timing.count() == RHI_GPU_SCOPES, "scope capacity");
    check(!*timing.name(-1) && timing.ms(RHI_GPU_SCOPES) == 0, "invalid scope access");
    timing.prepare(0);
    check(timing.begin(-1) == -1 && timing.end() == -1, "unpaired timer");
    check(timing.begin(0) == 0 && timing.begin(1) == -1, "nested timer");
    check(timing.end() == 1 && timing.issued(0, 0), "timer pair not issued");
    check(timing.begin(0) == -1, "same-frame duplicate scope");
    timing.prepare(1);
    check(timing.begin(0) == 24 && timing.end() == 25, "frame slot isolation");
    check(timing.issued(0, 0) && timing.issued(1, 0), "in-flight issued state lost");
    check(timing.complete(0, 250, 4, 8, 0.1) && std::fabs(timing.ms(0) - 1.f) < 0.00001f,
          "timestamp valid-bit wrap");
    check(timing.complete(0, UINT64_MAX - 4, 5, 64, 0.1) &&
          std::fabs(timing.ms(0) - 1.f) < 0.00001f, "64-bit timestamp wrap");
    for (unsigned bits : {0u, 65u})
        check(!timing.complete(0, 1, 2, bits, 1), "invalid timestamp width");
    for (double period : {0., -1., std::numeric_limits<double>::infinity(),
                          std::numeric_limits<double>::quiet_NaN()})
        check(!timing.complete(0, 1, 2, 64, period), "invalid timestamp period");
    check(!timing.complete(-1, 1, 2, 64, 1), "invalid result scope");
    timing.prepare(0);
    check(!timing.issued(0, 0) && timing.issued(1, 0) && timing.ms(0) > 0,
          "slot reset lost completed timing or another frame");
    return failures ? 1 : 0;
}
