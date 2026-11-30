#include "mp3_clip.hh"
#define DR_MP3_IMPLEMENTATION
#define DR_MP3_NO_STDIO
#include "ext/ext-audio/3rd/dr_mp3.h"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <vector>

namespace mare::audio {
bool load_mp3(const std::filesystem::path &path, int rate, Clip &clip, std::string &error) {
    error.clear();
    if (rate < 8000 || rate > 192000) { error = "unsupported mixer sample rate"; return false; }
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) { error = "cannot open MP3"; return false; }
    std::streamoff size = file.tellg();
    if (size <= 0 || size > 10 * 1024 * 1024) { error = "MP3 is empty or exceeds 10 MiB"; return false; }
    std::vector<unsigned char> data((size_t)size);
    file.seekg(0);
    if (!file.read(reinterpret_cast<char *>(data.data()), size)) { error = "cannot read MP3"; return false; }
    drmp3 decoder{};
    if (!drmp3_init_memory(&decoder, data.data(), data.size(), nullptr)) { error = "invalid MP3"; return false; }
    if ((decoder.channels != 1 && decoder.channels != 2) ||
        decoder.sampleRate < 8000 || decoder.sampleRate > 192000) {
        drmp3_uninit(&decoder);
        error = "unsupported MP3 channel count or sample rate";
        return false;
    }
    const unsigned channels = decoder.channels, source_rate = decoder.sampleRate;
    const size_t limit = (size_t)source_rate * 30;
    std::vector<float> mono;
    float block[4096 * 2];
    bool too_long = false;
    for (;;) {
        drmp3_uint64 got = drmp3_read_pcm_frames_f32(&decoder, 4096, block);
        if (!got) break;
        if (got > limit - mono.size()) { too_long = true; break; }
        for (size_t i = 0; i < (size_t)got; ++i) {
            float value = block[i * channels];
            if (channels == 2) value = (value + block[i * channels + 1]) * 0.5f;
            mono.push_back(std::isfinite(value) ? std::clamp(value, -1.f, 1.f) : 0.f);
        }
    }
    drmp3_uninit(&decoder);
    if (too_long || mono.empty()) { error = too_long ? "MP3 exceeds 30 seconds" : "MP3 contains no audio"; return false; }
    size_t frames = (size_t)(((unsigned long long)mono.size() * rate + source_rate - 1) / source_rate);
    Clip result;
    result.mono.resize(frames);
    for (size_t i = 0; i < frames; ++i) {
        double pos = (double)i * source_rate / rate;
        size_t a = std::min((size_t)pos, mono.size() - 1), b = std::min(a + 1, mono.size() - 1);
        float fraction = (float)(pos - a);
        result.mono[i] = mono[a] + (mono[b] - mono[a]) * fraction;
    }
    clip = std::move(result);
    return true;
}
}
