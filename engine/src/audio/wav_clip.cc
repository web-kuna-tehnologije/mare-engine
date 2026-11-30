#include "wav_clip.hh"
#define DR_WAV_IMPLEMENTATION
#define DR_WAV_NO_STDIO
#include "ext/ext-audio/3rd/dr_wav.h"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <vector>

namespace mare::audio {
bool load_wav(const std::filesystem::path &path, int rate, Clip &clip, std::string &error) {
    error.clear();
    if (rate < 8000 || rate > 192000) { error = "unsupported mixer sample rate"; return false; }
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) { error = "cannot open WAV"; return false; }
    std::streamoff size = file.tellg();
    if (size <= 0 || size > 10 * 1024 * 1024) { error = "WAV is empty or exceeds 10 MiB"; return false; }
    std::vector<unsigned char> data(static_cast<size_t>(size));
    file.seekg(0);
    if (!file.read(reinterpret_cast<char *>(data.data()), size)) { error = "cannot read WAV"; return false; }
    drwav decoder{};
    if (!drwav_init_memory(&decoder, data.data(), data.size(), nullptr)) { error = "invalid WAV"; return false; }
    const unsigned channels = decoder.channels, source_rate = decoder.sampleRate;
    if ((channels != 1 && channels != 2) || source_rate < 8000 || source_rate > 192000 ||
        !decoder.totalPCMFrameCount || decoder.totalPCMFrameCount > static_cast<size_t>(source_rate) * 30) {
        drwav_uninit(&decoder);
        error = "unsupported WAV channels, sample rate or duration (maximum 30 seconds)";
        return false;
    }
    std::vector<float> mono;
    mono.reserve(static_cast<size_t>(decoder.totalPCMFrameCount));
    float block[4096 * 2];
    bool invalid = false;
    for (;;) {
        drwav_uint64 got = drwav_read_pcm_frames_f32(&decoder, 4096, block);
        if (!got) break;
        for (size_t i = 0; i < static_cast<size_t>(got); ++i) {
            float value = block[i * channels];
            if (channels == 2) value = (value + block[i * channels + 1]) * 0.5f;
            if (!std::isfinite(value)) { invalid = true; break; }
            mono.push_back(std::clamp(value, -1.f, 1.f));
        }
        if (invalid) break;
    }
    const auto expected = decoder.totalPCMFrameCount;
    drwav_uninit(&decoder);
    if (invalid || mono.size() != expected) { error = "WAV contains invalid or truncated audio"; return false; }
    const size_t frames = static_cast<size_t>((static_cast<unsigned long long>(mono.size()) * rate + source_rate - 1) / source_rate);
    Clip result;
    result.mono.resize(frames);
    for (size_t i = 0; i < frames; ++i) {
        double pos = static_cast<double>(i) * source_rate / rate;
        size_t a = std::min(static_cast<size_t>(pos), mono.size() - 1), b = std::min(a + 1, mono.size() - 1);
        float fraction = static_cast<float>(pos - a);
        result.mono[i] = mono[a] + (mono[b] - mono[a]) * fraction;
    }
    clip = std::move(result);
    return true;
}
}
