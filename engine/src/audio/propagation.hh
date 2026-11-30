#ifndef MARE_BATTLE_CANNON_ECHO_HH
#define MARE_BATTLE_CANNON_ECHO_HH
#include "audio/spatial_audio.hh"
#include <array>
#include <cmath>

namespace mare::audio {
inline mare::audio::Clip cannon_echo(const mare::audio::Clip &source, int rate) {
    mare::audio::Clip result = source;
    float coefficient = 1.f - std::exp(-6.2831853f * 1800.f / rate);
    float filtered = 0.f;
    for (size_t i = 0; i < source.mono.size(); ++i) {
        filtered += (source.mono[i] - filtered) * coefficient;
        result.mono[i] = filtered;
    }
    return result;
}

inline float cannon_travel_delay(mare::audio::Vec3 source, mare::audio::Vec3 listener) {
    // Tactical units are 0.045 * 16 units/metre, not strategic map degrees.
    return std::hypot(std::hypot(source.x - listener.x, source.z - listener.z),
                      source.y - listener.y) / (343.f * .045f * 16.f);
}
struct CannonReflection { mare::audio::Vec3 position; float gain, delay; };
inline std::array<CannonReflection, 2> cannon_reflections(mare::audio::Vec3 source,
                                                         mare::audio::Vec3 listener) {
    // Diffuse open-water reflections, not fabricated coastline geometry.
    mare::audio::Vec3 a{source.x - 24.f, -source.y - 8.f, source.z + 32.f};
    mare::audio::Vec3 b{source.x + 48.f, source.y + 24.f, source.z - 44.f};
    return {{{a, .28f, .14f + cannon_travel_delay(source, a) + cannon_travel_delay(a, listener)},
             {b, .14f, .31f + cannon_travel_delay(source, b) + cannon_travel_delay(b, listener)}}};
}
}
#endif
