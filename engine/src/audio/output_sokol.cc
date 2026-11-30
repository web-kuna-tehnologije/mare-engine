#define SOKOL_AUDIO_IMPL
#include "ext/ext-3rd/ext-sokolaudio/3rd/sokol_audio.h"
#include "output.hh"
#include <cstdio>

namespace mare::audio {
namespace {
void log_audio(const char *tag, uint32_t level, uint32_t item, const char *message,
               uint32_t line, const char *file, void *) {
    std::fprintf(stderr, "%s level %u item %u: %s (%s:%u)\n", tag, level, item,
                 message ? message : "see Sokol audio log item", file ? file : "unknown", line);
}
}
bool output_open(int &sample_rate) {
    saudio_desc desc{};
    desc.sample_rate = 48000;
    desc.num_channels = 2;
    desc.logger.func = log_audio;
    saudio_setup(&desc);
    if (!saudio_isvalid()) { saudio_shutdown(); return false; }
    if (saudio_channels() != 2 || saudio_sample_rate() <= 0) {
        std::fprintf(stderr, "audio: output did not provide a valid stereo format\n");
        saudio_shutdown();
        return false;
    }
    sample_rate = saudio_sample_rate();
    return true;
}
void output_close() { saudio_shutdown(); }
int output_available() { return saudio_expect(); }
int output_push(const float *stereo, int frames) { return saudio_push(stereo, frames); }
}
