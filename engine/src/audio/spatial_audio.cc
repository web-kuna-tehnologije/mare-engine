#include "spatial_audio.hh"
#include <algorithm>
#include <cmath>
#include <stdexcept>
#ifdef MARE_HRTF_ENABLED
#include <phonon.h>
#include <cstdio>
#endif

namespace mare::audio {
namespace {
bool finite(Vec3 v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }
Vec3 normalized(Vec3 v) {
    double length = std::hypot((double)v.x, (double)v.y, (double)v.z);
    if (length < 1e-6) return {0, 0, 0};
    return {(float)(v.x / length), (float)(v.y / length), (float)(v.z / length)};
}
double dot(Vec3 a, Vec3 b) { return (double)a.x*b.x + (double)a.y*b.y + (double)a.z*b.z; }
}

struct Mixer::Hrtf {
#ifdef MARE_HRTF_ENABLED
    static constexpr int block = 256;
    IPLContext context = nullptr;
    IPLHRTF hrtf = nullptr;
    std::array<IPLBinauralEffect, Mixer::max_voices> effects{};
    std::array<float, block * 2> queued{};
    int offset = block;
    ~Hrtf() {
        for (auto &effect : effects) if (effect) iplBinauralEffectRelease(&effect);
        if (hrtf) iplHRTFRelease(&hrtf);
        if (context) iplContextRelease(&context);
    }
#endif
};

Mixer::Mixer(int rate) : sample_rate_(rate) {
    if (rate <= 0) throw std::invalid_argument("audio sample rate must be positive");
    const int left[] = {1116, 1188, 1277, 1356};
    for (int i = 0; i < 4; ++i) {
        reverb_left_[i].buffer.resize(std::max(1, (int)((double)left[i] * rate / 44100)));
        reverb_right_[i].buffer.resize(std::max(1, (int)((double)(left[i] + 23) * rate / 44100)));
    }
}
Mixer::~Mixer() = default;

bool Mixer::enable_hrtf() {
#ifdef MARE_HRTF_ENABLED
    if (hrtf_ || active_voices()) return false;
    auto h = std::make_unique<Hrtf>();
    IPLContextSettings context{};
    context.version = STEAMAUDIO_VERSION;
    context.logCallback = [](IPLLogLevel, const char *message) { std::fprintf(stderr, "Steam Audio: %s\n", message); };
    if (iplContextCreate(&context, &h->context) != IPL_STATUS_SUCCESS) return false;
    IPLAudioSettings settings{sample_rate_, Hrtf::block};
    IPLHRTFSettings hs{};
    hs.type = IPL_HRTFTYPE_DEFAULT;
    hs.volume = 1.f;
    hs.normType = IPL_HRTFNORMTYPE_RMS;
    if (iplHRTFCreate(h->context, &settings, &hs, &h->hrtf) != IPL_STATUS_SUCCESS) return false;
    IPLBinauralEffectSettings effect_settings{h->hrtf};
    for (auto &effect : h->effects)
        if (iplBinauralEffectCreate(h->context, &settings, &effect_settings, &effect) != IPL_STATUS_SUCCESS) return false;
    hrtf_ = std::move(h);
    return true;
#else
    return false;
#endif
}

bool Mixer::listener(Vec3 position, Vec3 right) {
    if (hrtf_) return false;
    if (!finite(position) || !finite(right)) return false;
    double length = std::hypot((double)right.x, (double)right.y, (double)right.z);
    if (length < 1e-6) return false;
    listener_ = position;
    right_ = {(float)(right.x / length), (float)(right.y / length), (float)(right.z / length)};
    return true;
}

bool Mixer::listener(Vec3 position, Vec3 right, Vec3 up, Vec3 forward) {
    if (!finite(position) || !finite(right) || !finite(up) || !finite(forward)) return false;
    Vec3 r = normalized(right), u = normalized(up), f = normalized(forward);
    if (dot(r, r) < 0.9 || dot(u, u) < 0.9 || dot(f, f) < 0.9 ||
        std::abs(dot(r, u)) > 0.01 || std::abs(dot(r, f)) > 0.01 || std::abs(dot(u, f)) > 0.01) return false;
    listener_ = position; right_ = r; up_ = u; forward_ = f;
    return true;
}

bool Mixer::play(const Clip &clip, Vec3 position, float gain, float near_distance, float far_distance, float delay_seconds) {
    PlayParams p; p.gain = gain; p.near_distance = near_distance; p.far_distance = far_distance; p.delay_seconds = delay_seconds;
    return play(clip, position, p).valid();
}

float Mixer::audible_at(Vec3 position, float gain, float near_distance, float far_distance) const {
    double dx = (double)position.x - listener_.x, dy = (double)position.y - listener_.y, dz = (double)position.z - listener_.z;
    double distance = std::hypot(dx, dy, dz);
    float a = (float)std::clamp((far_distance - distance) / ((double)far_distance - near_distance), 0.0, 1.0);
    return a * a * gain;
}

float Mixer::voice_audible(const Voice &v) const {
    return v.clip ? audible_at(v.position, v.gain, v.near_distance, v.far_distance) * bus_gain_[v.bus] : 0.f;
}

void Mixer::release(int slot) {
    voices_[slot].clip = nullptr;
    voices_[slot].tail = false;
#ifdef MARE_HRTF_ENABLED
    if (hrtf_) iplBinauralEffectReset(hrtf_->effects[slot]);
#endif
}

VoiceHandle Mixer::play(const Clip &clip, Vec3 position, const PlayParams &p) {
    if (clip.mono.empty() || !finite(position) || !std::isfinite(p.gain) || p.gain < 0.f || p.gain > 1.f ||
        !std::isfinite(p.near_distance) || !std::isfinite(p.far_distance) ||
        p.near_distance < 0.f || p.far_distance <= p.near_distance || !std::isfinite(p.delay_seconds) ||
        p.delay_seconds < 0.f || p.delay_seconds > 5.f || p.bus < 0 || p.bus >= max_buses) return {};
    int slot = -1;
    for (int i = 0; i < max_voices && slot < 0; ++i) if (!voices_[i].clip) slot = i;
    if (slot < 0) {
        // every voice busy: steal the quietest voice of lower priority, never an equal or higher one
        float quietest = 0.f;
        for (int i = 0; i < max_voices; ++i) {
            const Voice &v = voices_[i];
            if (v.priority >= p.priority) continue;
            float a = voice_audible(v);
            if (slot < 0 || v.priority < voices_[slot].priority || (v.priority == voices_[slot].priority && a < quietest)) { slot = i; quietest = a; }
        }
        if (slot < 0) return {};
        release(slot);
    }
    Voice &v = voices_[slot];
    v.clip = &clip; v.cursor = 0; v.position = position; v.gain = p.gain;
    v.near_distance = p.near_distance; v.far_distance = p.far_distance;
    v.delay_frames = (std::size_t)std::lround((double)p.delay_seconds * sample_rate_);
    v.tail = false; v.priority = p.priority; v.bus = p.bus;
    v.generation = next_generation_++;
    if (!next_generation_) next_generation_ = 1;
    return {slot, v.generation};
}

bool Mixer::playing(VoiceHandle h) const {
    return h.slot >= 0 && h.slot < max_voices && voices_[h.slot].clip && voices_[h.slot].generation == h.generation;
}
bool Mixer::stop(VoiceHandle h) {
    if (!playing(h)) return false;
    release(h.slot);
    return true;
}
bool Mixer::set_gain(VoiceHandle h, float gain) {
    if (!playing(h) || !std::isfinite(gain) || gain < 0.f || gain > 1.f) return false;
    voices_[h.slot].gain = gain;
    return true;
}
float Mixer::audible(VoiceHandle h) const { return playing(h) ? voice_audible(voices_[h.slot]) : 0.f; }
bool Mixer::bus_gain(int bus, float gain) {
    if (bus < 0 || bus >= max_buses || !std::isfinite(gain) || gain < 0.f || gain > 4.f) return false;
    bus_gain_[bus] = gain;
    return true;
}

bool Mixer::reverb(float wet) {
    if (!std::isfinite(wet) || wet < 0.f || wet > 1.f) return false;
    reverb_wet_ = wet;
    if (wet == 0.f) {
        for (auto *bank : {&reverb_left_, &reverb_right_})
            for (auto &delay : *bank) {
                std::fill(delay.buffer.begin(), delay.buffer.end(), 0.f);
                delay.cursor = 0;
                delay.filtered = 0.f;
            }
    }
    return true;
}

void Mixer::clear() {
    for (auto &voice : voices_) { voice.clip = nullptr; voice.tail = false; }
#ifdef MARE_HRTF_ENABLED
    if (hrtf_) {
        for (auto effect : hrtf_->effects) iplBinauralEffectReset(effect);
        hrtf_->offset = Hrtf::block;
    }
#endif
    float wet = reverb_wet_;
    reverb(0.f);
    reverb_wet_ = wet;
}
int Mixer::active_voices() const {
    int count = 0;
    for (const auto &voice : voices_) count += voice.clip != nullptr;
    return count;
}

void Mixer::mix(float *output, int frames) {
    if (!output || frames <= 0) return;
    std::fill(output, output + frames * 2, 0.f);
    if (hrtf_) mix_hrtf(output, frames);
    else for (auto &voice : voices_) {
        if (!voice.clip) continue;
        double dx = (double)voice.position.x - listener_.x, dy = (double)voice.position.y - listener_.y;
        double dz = (double)voice.position.z - listener_.z;
        double distance = std::hypot(dx, dy, dz);
        float pan = distance > 1e-6 ? (float)std::clamp((dx*right_.x + dy*right_.y + dz*right_.z) / distance, -1.0, 1.0) : 0.f;
        float attenuation = (float)std::clamp((voice.far_distance - distance) /
            ((double)voice.far_distance - voice.near_distance), 0.0, 1.0);
        attenuation *= attenuation * voice.gain * bus_gain_[voice.bus];
        float left = std::sqrt((1.f - pan) * 0.5f) * attenuation;
        float right = std::sqrt((1.f + pan) * 0.5f) * attenuation;
        int start = (int)std::min(voice.delay_frames, (std::size_t)frames);
        voice.delay_frames -= (std::size_t)start;
        for (int i = start; i < frames && voice.cursor < voice.clip->mono.size(); ++i, ++voice.cursor) {
            float value = voice.clip->mono[voice.cursor];
            if (!std::isfinite(value)) value = 0.f;
            else value = std::clamp(value, -1.f, 1.f);
            output[i*2] += value * left;
            output[i*2+1] += value * right;
        }
        if (voice.cursor >= voice.clip->mono.size()) voice.clip = nullptr;
    }
    for (int i = 0; i < frames; ++i) {
        float left = output[i * 2], right = output[i * 2 + 1];
        if (reverb_wet_ > 0.f) {
            float input = (left + right) * 0.15f, wet_left = 0.f, wet_right = 0.f;
            for (int j = 0; j < 4; ++j) {
                auto step = [input](Delay &d) {
                    float v = d.buffer[d.cursor];
                    d.filtered += (v - d.filtered) * 0.35f;
                    d.buffer[d.cursor] = input + d.filtered * 0.68f;
                    d.cursor = (d.cursor + 1) % d.buffer.size();
                    return v;
                };
                wet_left += step(reverb_left_[j]);
                wet_right += step(reverb_right_[j]);
            }
            left += wet_left * reverb_wet_ * 0.25f;
            right += wet_right * reverb_wet_ * 0.25f;
        }
        if (soft_limit_) {
            float peak = std::max(std::abs(left), std::abs(right));
            if (peak > 0.75f) {
                float limited = 0.75f + 0.25f * std::tanh((peak - 0.75f) * 4.f);
                left *= limited / peak;
                right *= limited / peak;
            }
        }
        output[i * 2] = std::clamp(left, -1.f, 1.f);
        output[i * 2 + 1] = std::clamp(right, -1.f, 1.f);
    }
}
void Mixer::mix_hrtf(float *output, int frames) {
#ifdef MARE_HRTF_ENABLED
    auto &h = *hrtf_;
    for (int i = 0; i < frames; ++i) {
        if (h.offset == Hrtf::block) {
            std::fill(h.queued.begin(), h.queued.end(), 0.f);
            for (int v = 0; v < max_voices; ++v) {
                auto &voice = voices_[v];
                if (!voice.clip) continue;
                float input[Hrtf::block]{}, l[Hrtf::block]{}, r[Hrtf::block]{};
                float *in_channels[] = {input}, *out_channels[] = {l, r};
                IPLAudioBuffer in{1, Hrtf::block, in_channels}, out{2, Hrtf::block, out_channels};
                IPLAudioEffectState state;
                if (voice.tail) {
                    state = iplBinauralEffectGetTail(h.effects[v], &out);
                } else {
                    double dx = (double)voice.position.x - listener_.x, dy = (double)voice.position.y - listener_.y;
                    double dz = (double)voice.position.z - listener_.z;
                    double distance = std::hypot(dx, dy, dz);
                    float attenuation = (float)std::clamp((voice.far_distance - distance) /
                        ((double)voice.far_distance - voice.near_distance), 0.0, 1.0);
                    attenuation *= attenuation * voice.gain * bus_gain_[voice.bus];
                    int start = (int)std::min(voice.delay_frames, (std::size_t)Hrtf::block);
                    voice.delay_frames -= (std::size_t)start;
                    for (int n = start; n < Hrtf::block && voice.cursor < voice.clip->mono.size(); ++n, ++voice.cursor) {
                        float value = voice.clip->mono[voice.cursor];
                        input[n] = std::isfinite(value) ? std::clamp(value, -1.f, 1.f) * attenuation : 0.f;
                    }
                    double inv = distance > 1e-6 ? 1.0 / distance : 0.0;
                    IPLBinauralEffectParams params{};
                    params.direction = {(float)((dx*right_.x+dy*right_.y+dz*right_.z)*inv),
                                        (float)((dx*up_.x+dy*up_.y+dz*up_.z)*inv),
                                        distance > 1e-6 ? (float)(-(dx*forward_.x+dy*forward_.y+dz*forward_.z)*inv) : -1.f};
                    params.hrtf = h.hrtf;
                    params.interpolation = IPL_HRTFINTERPOLATION_BILINEAR;
                    params.spatialBlend = 1.f;
                    state = iplBinauralEffectApply(h.effects[v], &params, &in, &out);
                    if (voice.cursor >= voice.clip->mono.size()) voice.tail = true;
                }
                for (int n = 0; n < Hrtf::block; ++n) {
                    h.queued[n*2] += l[n];
                    h.queued[n*2+1] += r[n];
                }
                if (voice.tail && state == IPL_AUDIOEFFECTSTATE_TAILCOMPLETE) {
                    voice.clip = nullptr;
                    iplBinauralEffectReset(h.effects[v]);
                }
            }
            h.offset = 0;
        }
        output[i*2] = h.queued[h.offset*2];
        output[i*2+1] = h.queued[h.offset*2+1];
        ++h.offset;
    }
#else
    (void)output; (void)frames;
#endif
}

}
