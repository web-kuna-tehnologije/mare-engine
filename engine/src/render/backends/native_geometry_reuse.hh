#ifndef MARE_NATIVE_GEOMETRY_REUSE_HH
#define MARE_NATIVE_GEOMETRY_REUSE_HH

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace mare::engine::rhi {

// Allocation size for a dynamic buffer of `bytes`: the next step of 2^k or 1.5 * 2^k (at least
// 4 KiB), so the reuse cache below matches buffers whose contents change size a little.
inline size_t native_dynamic_bytes(size_t bytes) {
    size_t step = 4096;
    while (step < bytes) {
        const size_t mid = step + step / 2;
        if (mid >= bytes) return mid;
        if (step > (size_t)-1 / 2) return bytes;
        step *= 2;
    }
    return step;
}

// Only buffers whose frame fence has completed may enter this cache.
// The limits hold two frames of replaced dynamic buffers: the scene replaces ~70 instance
// buffers a frame (several MiB), and a buffer the cache refused was released and created again
// the next frame - 80 us apiece on DX12, most of its per-frame retirement time (PROPOSALS.md 6).
template<class Buffer>
class NativeGeometryReuse {
public:
    static constexpr size_t max_bytes = 128 * 1024 * 1024;
    static constexpr size_t max_count = 4096;
    static constexpr size_t max_per_owner = 8;

    bool take(unsigned owner, size_t bytes, Buffer &out) {
        auto found = buffers_.find(owner);
        if (found == buffers_.end()) return false;
        auto &buffers = found->second;
        for (auto it = buffers.begin(); it != buffers.end(); ++it) {
            if (it->buffer.bytes != bytes) continue;
            out = it->buffer;
            buffers.erase(it);
            bytes_ -= bytes;
            --count_;
            ++reuses_;
            if (buffers.empty()) buffers_.erase(found);
            return true;
        }
        return false;
    }

    // Refuses a buffer that does not fit: the caller releases it.
    bool put(unsigned owner, const Buffer &buffer) {
        if (!owner || !buffer.bytes || count_ >= max_count || buffer.bytes > max_bytes - bytes_)
            return false;
        auto &buffers = buffers_[owner];
        if (buffers.size() >= max_per_owner) return false;
        buffers.push_back({buffer, ++sequence_});
        bytes_ += buffer.bytes;
        ++count_;
        return true;
    }

    // Keeps the newest buffers: when the cache is full the least recently cached ones are
    // released (`free`) to make room. A plain put kept the oldest instead, so a cache filled by
    // buffers nobody asks for again (their owner changed size or went away) refused every new
    // one for good, and each replaced instance buffer was released and created again - on the
    // terrain-morph route that was 4 ms of VK/DX12 retirement a frame.
    template<class Free>
    bool put_evicting(unsigned owner, const Buffer &buffer, Free free) {
        if (!owner || !buffer.bytes || buffer.bytes > max_bytes) return false;
        auto mine = buffers_.find(owner);
        if (mine != buffers_.end() && mine->second.size() >= max_per_owner) {
            auto &list = mine->second;
            auto oldest = list.begin();
            for (auto it = list.begin(); it != list.end(); ++it) if (it->sequence < oldest->sequence) oldest = it;
            bytes_ -= oldest->buffer.bytes; --count_; ++evictions_;
            free(oldest->buffer);
            list.erase(oldest);
        }
        while (count_ >= max_count || buffer.bytes > max_bytes - bytes_) {
            auto owner_it = buffers_.end();
            size_t index = 0;
            unsigned long long best = ~0ull;
            for (auto it = buffers_.begin(); it != buffers_.end(); ++it)
                for (size_t i = 0; i < it->second.size(); ++i)
                    if (it->second[i].sequence < best) { best = it->second[i].sequence; owner_it = it; index = i; }
            if (owner_it == buffers_.end()) return false;
            bytes_ -= owner_it->second[index].buffer.bytes; --count_; ++evictions_;
            free(owner_it->second[index].buffer);
            owner_it->second.erase(owner_it->second.begin() + (std::ptrdiff_t)index);
            if (owner_it->second.empty()) buffers_.erase(owner_it);
        }
        buffers_[owner].push_back({buffer, ++sequence_});
        bytes_ += buffer.bytes;
        ++count_;
        return true;
    }

    template<class Free>
    void erase(unsigned owner, Free free) {
        auto found = buffers_.find(owner);
        if (found == buffers_.end()) return;
        for (auto &entry : found->second) {
            bytes_ -= entry.buffer.bytes;
            --count_;
            free(entry.buffer);
        }
        buffers_.erase(found);
    }

    template<class Free>
    void clear(Free free) {
        for (auto &entry : buffers_)
            for (auto &cached : entry.second) free(cached.buffer);
        buffers_.clear();
        bytes_ = count_ = 0;
    }

    size_t bytes() const { return bytes_; }
    size_t count() const { return count_; }
    unsigned long long reuses() const { return reuses_; }
    unsigned long long evictions() const { return evictions_; }

private:
    struct Cached { Buffer buffer; unsigned long long sequence; };
    std::unordered_map<unsigned, std::vector<Cached>> buffers_;
    size_t bytes_ = 0, count_ = 0;
    unsigned long long reuses_ = 0, evictions_ = 0, sequence_ = 0;
};
}
#endif
