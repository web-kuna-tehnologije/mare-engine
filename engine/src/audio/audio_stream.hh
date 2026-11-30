#ifndef MARE_AUDIO_STREAM_HH
#define MARE_AUDIO_STREAM_HH
// Stereo sound that is not positioned in the world: music streamed from a compressed MP3 held
// in memory, and ambience beds decoded once into a seamless loop. Both add into an
// interleaved stereo float buffer at the output rate, with a gain ramped across the block so
// a fade never steps.
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace mare::audio {

bool read_file(const std::filesystem::path &path, std::vector<unsigned char> &bytes, std::string &error);

// A bed: 16-bit interleaved stereo at the output rate whose last `crossfade` seconds have been
// folded into its head, so playing it end to end and wrapping is seamless.
struct Loop {
    std::vector<int16_t> lr;
    std::size_t frames() const { return lr.size() / 2; }
};
// `trim_head`/`trim_tail` cut a fade-in or fade-out off the recording before the loop is made.
bool decode_loop(const std::vector<unsigned char> &mp3, int rate, float trim_head, float trim_tail,
                 float crossfade, Loop &loop, std::string &error);

class LoopVoice {
public:
    void start(std::shared_ptr<const Loop> loop, std::size_t offset);
    void stop() { loop_.reset(); }
    bool playing() const { return loop_ != nullptr; }
    // add `frames` frames, the gain moving linearly from `from` to `to`
    void mix(float *stereo, int frames, float from, float to);
private:
    std::shared_ptr<const Loop> loop_;
    std::size_t cursor_ = 0;
};

// A music track: the compressed bytes stay in memory and are decoded a block at a time,
// resampled linearly to the output rate. Plays once; finished() turns true at the end.
class Mp3Stream {
public:
    Mp3Stream();
    ~Mp3Stream();
    Mp3Stream(const Mp3Stream &) = delete;
    Mp3Stream &operator=(const Mp3Stream &) = delete;
    bool open(std::shared_ptr<const std::vector<unsigned char>> mp3, int rate, std::string &error);
    void close();
    bool open_now() const { return open_; }
    bool finished() const { return finished_; }
    double seconds_played() const { return (double)played_ / rate_; }
    void mix(float *stereo, int frames, float from, float to);
private:
    struct Decoder;
    std::unique_ptr<Decoder> dec_;
    std::shared_ptr<const std::vector<unsigned char>> bytes_;
    std::vector<float> src_;          // decoded source frames (stereo), a sliding window
    double phase_ = 0.0;                 // fractional read position inside src_, in source frames
    double step_ = 1.0;
    int rate_ = 48000;
    unsigned long long played_ = 0;
    bool open_ = false, finished_ = false, eof_ = false;
    bool refill();
};

}
#endif
