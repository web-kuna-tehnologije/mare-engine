#include "audio_stream.hh"
#include "ext/ext-audio/3rd/dr_mp3.h"
#include <algorithm>
#include <cmath>
#include <fstream>

namespace mare::audio {

bool read_file(const std::filesystem::path &path, std::vector<unsigned char> &bytes, std::string &error) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) { error = "cannot open " + path.string(); return false; }
    std::streamoff size = file.tellg();
    if (size <= 0 || size > 64 * 1024 * 1024) { error = "file is empty or exceeds 64 MiB"; return false; }
    bytes.resize((size_t)size);
    file.seekg(0);
    if (!file.read(reinterpret_cast<char *>(bytes.data()), size)) { error = "cannot read file"; return false; }
    return true;
}

static float clean(float v) { return std::isfinite(v) ? std::clamp(v, -1.f, 1.f) : 0.f; }

bool decode_loop(const std::vector<unsigned char> &mp3, int rate, float trim_head, float trim_tail,
                 float crossfade, Loop &loop, std::string &error) {
    error.clear();
    if (rate < 8000 || rate > 192000) { error = "unsupported output rate"; return false; }
    drmp3 dec{};
    if (mp3.empty() || !drmp3_init_memory(&dec, mp3.data(), mp3.size(), nullptr)) { error = "invalid MP3"; return false; }
    if ((dec.channels != 1 && dec.channels != 2) || dec.sampleRate < 8000 || dec.sampleRate > 192000) {
        drmp3_uninit(&dec);
        error = "unsupported MP3 format";
        return false;
    }
    const unsigned ch = dec.channels, src_rate = dec.sampleRate;
    const size_t limit = (size_t)src_rate * 120;
    std::vector<float> src;
    float block[4096 * 2];
    for (;;) {
        drmp3_uint64 got = drmp3_read_pcm_frames_f32(&dec, 4096, block);
        if (!got) break;
        for (size_t i = 0; i < (size_t)got; ++i) {
            float l = block[i * ch], r = ch == 2 ? block[i * ch + 1] : l;
            src.push_back(clean(l));
            src.push_back(clean(r));
        }
        if (src.size() / 2 > limit) break;
    }
    drmp3_uninit(&dec);
    size_t n = src.size() / 2;
    size_t head = (size_t)std::max(0.f, trim_head * src_rate), tail = (size_t)std::max(0.f, trim_tail * src_rate);
    if (n < head + tail + src_rate / 2) { error = "loop too short after trimming"; return false; }
    size_t first = head, count = n - head - tail;
    // resample the trimmed span to the output rate
    size_t frames = (size_t)((unsigned long long)count * rate / src_rate);
    std::vector<float> out(frames * 2);
    for (size_t i = 0; i < frames; ++i) {
        double pos = (double)i * src_rate / rate;
        size_t a = std::min((size_t)pos, count - 1), b = std::min(a + 1, count - 1);
        float f = (float)(pos - a);
        for (int c = 0; c < 2; ++c) {
            float va = src[(first + a) * 2 + c], vb = src[(first + b) * 2 + c];
            out[i * 2 + c] = va + (vb - va) * f;
        }
    }
    // fold the tail over the head with an equal-power crossfade; the result wraps seamlessly
    size_t xf = (size_t)std::max(0.f, crossfade * rate);
    xf = std::min(xf, frames / 4);
    size_t len = frames - xf;
    loop.lr.assign(len * 2, 0);
    for (size_t i = 0; i < len; ++i) {
        for (int c = 0; c < 2; ++c) {
            float v = out[i * 2 + c];
            if (i < xf) {
                float t = (i + 0.5f) / xf;
                float fin = std::sin(t * 1.5707963f), fout = std::cos(t * 1.5707963f);
                v = v * fin + out[(len + i) * 2 + c] * fout;
            }
            loop.lr[i * 2 + c] = (int16_t)std::lrint(std::clamp(v, -1.f, 1.f) * 32767.f);
        }
    }
    return true;
}

void LoopVoice::start(std::shared_ptr<const Loop> loop, std::size_t offset) {
    loop_ = std::move(loop);
    cursor_ = loop_ && loop_->frames() ? offset % loop_->frames() : 0;
    if (loop_ && !loop_->frames()) loop_.reset();
}

void LoopVoice::mix(float *stereo, int frames, float from, float to) {
    if (!loop_ || frames <= 0) return;
    if (from <= 0.f && to <= 0.f) {
        cursor_ = (cursor_ + frames) % loop_->frames();
        return;
    }
    const int16_t *s = loop_->lr.data();
    const size_t n = loop_->frames();
    const float k = 1.f / 32768.f, step = (to - from) / frames;
    float g = from;
    for (int i = 0; i < frames; ++i, g += step) {
        stereo[i * 2] += s[cursor_ * 2] * k * g;
        stereo[i * 2 + 1] += s[cursor_ * 2 + 1] * k * g;
        if (++cursor_ == n) cursor_ = 0;
    }
}

struct Mp3Stream::Decoder { drmp3 mp3{}; };

Mp3Stream::Mp3Stream() = default;
Mp3Stream::~Mp3Stream() { close(); }

void Mp3Stream::close() {
    if (open_) drmp3_uninit(&dec_->mp3);
    dec_.reset();
    bytes_.reset();
    src_.clear();
    phase_ = 0;
    played_ = 0;
    open_ = false;
    finished_ = false;
    eof_ = false;
}

bool Mp3Stream::open(std::shared_ptr<const std::vector<unsigned char>> mp3, int rate, std::string &error) {
    close();
    if (!mp3 || mp3->empty()) { error = "no MP3 data"; return false; }
    dec_ = std::make_unique<Decoder>();
    if (!drmp3_init_memory(&dec_->mp3, mp3->data(), mp3->size(), nullptr)) {
        dec_.reset();
        error = "invalid MP3";
        return false;
    }
    if ((dec_->mp3.channels != 1 && dec_->mp3.channels != 2) || dec_->mp3.sampleRate < 8000) {
        drmp3_uninit(&dec_->mp3);
        dec_.reset();
        error = "unsupported MP3 format";
        return false;
    }
    bytes_ = std::move(mp3);
    rate_ = rate;
    step_ = (double)dec_->mp3.sampleRate / rate;
    open_ = true;
    return true;
}

bool Mp3Stream::refill() {
    if (eof_) return false;
    float block[2048 * 2];
    const unsigned ch = dec_->mp3.channels;
    drmp3_uint64 got = drmp3_read_pcm_frames_f32(&dec_->mp3, 2048, block);
    if (!got) { eof_ = true; return false; }
    for (size_t i = 0; i < (size_t)got; ++i) {
        float l = block[i * ch], r = ch == 2 ? block[i * ch + 1] : l;
        src_.push_back(clean(l));
        src_.push_back(clean(r));
    }
    return true;
}

void Mp3Stream::mix(float *stereo, int frames, float from, float to) {
    if (!open_ || finished_ || frames <= 0) return;
    const float step = (to - from) / frames;
    float g = from;
    for (int i = 0; i < frames; ++i, g += step) {
        size_t a = (size_t)phase_;
        while (a + 1 >= src_.size() / 2) {
            if (!refill()) break;
            a = (size_t)phase_;
        }
        size_t n = src_.size() / 2;
        if (a >= n) { finished_ = true; return; }
        size_t b = std::min(a + 1, n - 1);
        float f = (float)(phase_ - a);
        stereo[i * 2] += (src_[a * 2] + (src_[b * 2] - src_[a * 2]) * f) * g;
        stereo[i * 2 + 1] += (src_[a * 2 + 1] + (src_[b * 2 + 1] - src_[a * 2 + 1]) * f) * g;
        phase_ += step_;
        ++played_;
        size_t drop = (size_t)phase_;
        if (drop > 4096) {
            // compact the window so it stays small
            src_.erase(src_.begin(), src_.begin() + drop * 2);
            phase_ -= drop;
        }
    }
}

}
