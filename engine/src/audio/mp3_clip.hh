#ifndef MARE_MP3_CLIP_HH
#define MARE_MP3_CLIP_HH
#include "spatial_audio.hh"
#include <filesystem>
#include <string>

namespace mare::audio {
// Decode to mono at the mixer rate. On failure, clip is unchanged and error describes why.
bool load_mp3(const std::filesystem::path &path, int sample_rate, Clip &clip, std::string &error);
}
#endif
