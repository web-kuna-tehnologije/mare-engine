#ifndef MARE_SPATIAL_AUDIO_HH
#define MARE_SPATIAL_AUDIO_HH

#include <array>
#include <cstddef>
#include <memory>
#include <vector>

namespace mare::audio {

struct Vec3 { float x, y, z; };
struct Clip { std::vector<float> mono; };

// A playing voice: slot plus generation, so a stale handle never touches a reused slot.
struct VoiceHandle { int slot = -1; unsigned generation = 0; bool valid() const { return slot >= 0; } };

struct PlayParams {
    float gain = 1.f, near_distance = 1.f, far_distance = 100.f, delay_seconds = 0.f;
    int priority = 1;   // when every voice is busy, a voice of lower priority is stolen (the quietest one)
    int bus = 0;        // 0..max_buses-1, each with its own gain
};

class Mixer {
public:
    static constexpr int max_voices = 256;
    static constexpr int max_buses = 8;
    explicit Mixer(int sample_rate);
    ~Mixer();
    Mixer(const Mixer &) = delete;
    Mixer &operator=(const Mixer &) = delete;
    // The two-vector form is stereo-only and returns false after enabling HRTF.
    bool listener(Vec3 position, Vec3 right);
    bool listener(Vec3 position, Vec3 right, Vec3 up, Vec3 forward);
    // Must be called before playing sounds. Returns false if the backend is unavailable.
    bool enable_hrtf();
    // The clip must outlive the voice and must not be modified while playing.
    bool play(const Clip &clip, Vec3 position, float gain, float near_distance, float far_distance,
              float delay_seconds = 0.f);
    VoiceHandle play(const Clip &clip, Vec3 position, const PlayParams &params);
    bool playing(VoiceHandle h) const;
    bool stop(VoiceHandle h);
    bool set_gain(VoiceHandle h, float gain);
    // gain * distance attenuation at the current listener: what the voice contributes now
    float audible(VoiceHandle h) const;
    float audible_at(Vec3 position, float gain, float near_distance, float far_distance) const;
    bool bus_gain(int bus, float gain);
    float bus_gain(int bus) const { return bus >= 0 && bus < max_buses ? bus_gain_[bus] : 0.f; }
    Vec3 listener_position() const { return listener_; }
    void soft_limit(bool enabled) { soft_limit_ = enabled; }
    // Wet level in [0,1]; zero bypasses and clears the reverb.
    bool reverb(float wet);
    void clear();
    void mix(float *stereo, int frames);
    int sample_rate() const { return sample_rate_; }
    int active_voices() const;

private:
    struct Voice {
        const Clip *clip = nullptr;
        std::size_t cursor = 0;
        Vec3 position{};
        float gain = 0, near_distance = 0, far_distance = 0;
        std::size_t delay_frames = 0;
        bool tail = false;
        int priority = 1, bus = 0;
        unsigned generation = 0;
    };
    std::array<Voice, max_voices> voices_{};
    std::array<float, max_buses> bus_gain_{1, 1, 1, 1, 1, 1, 1, 1};
    unsigned next_generation_ = 1;
    float voice_audible(const Voice &v) const;
    void release(int slot);
    Vec3 listener_{0, 0, 0}, right_{1, 0, 0};
    Vec3 up_{0, 1, 0}, forward_{0, 0, -1};
    int sample_rate_;
    struct Hrtf;
    std::unique_ptr<Hrtf> hrtf_;
    void mix_hrtf(float *output, int frames);
    struct Delay {
        std::vector<float> buffer;
        std::size_t cursor = 0;
        float filtered = 0.f;
    };
    std::array<Delay, 4> reverb_left_, reverb_right_;
    float reverb_wet_ = 0.f;
    bool soft_limit_ = false;
};

}
#endif
