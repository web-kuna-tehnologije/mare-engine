#ifndef MARE_WAV_CLIP_HH
#define MARE_WAV_CLIP_HH
#include "spatial_audio.hh"
#include <filesystem>
#include <string>

namespace mare::audio {
// Decode to mono at the mixer rate. On failure, clip is unchanged.
bool load_wav(const std::filesystem::path &path, int sample_rate, Clip &clip, std::string &error);
}
#endif
