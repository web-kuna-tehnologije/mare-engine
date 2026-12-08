#ifndef MARE_NATIVE_GEOMETRY_REUSE_HH
#define MARE_NATIVE_GEOMETRY_REUSE_HH

#include <cstddef>
#include <unordered_map>
#include <vector>

namespace mare::engine::rhi {

// Only buffers whose frame fence has completed may enter this cache.
template<class Buffer>
class NativeGeometryReuse {
public:
    static constexpr size_t max_bytes = 16 * 1024 * 1024;
    static constexpr size_t max_count = 256;

    bool take(unsigned owner, size_t bytes, Buffer &out) {
        auto found = buffers_.find(owner);
        if (found == buffers_.end()) return false;
        auto &buffers = found->second;
        for (auto it = buffers.begin(); it != buffers.end(); ++it) {
            if (it->bytes != bytes) continue;
            out = *it;
            buffers.erase(it);
            bytes_ -= bytes;
            --count_;
            ++reuses_;
            if (buffers.empty()) buffers_.erase(found);
            return true;
        }
        return false;
    }

    bool put(unsigned owner, const Buffer &buffer) {
        if (!owner || !buffer.bytes || count_ >= max_count || buffer.bytes > max_bytes - bytes_)
            return false;
        auto &buffers = buffers_[owner];
        if (buffers.size() >= 8) return false;
        buffers.push_back(buffer);
        bytes_ += buffer.bytes;
        ++count_;
        return true;
    }

    template<class Free>
    void erase(unsigned owner, Free free) {
        auto found = buffers_.find(owner);
        if (found == buffers_.end()) return;
        for (auto &buffer : found->second) {
            bytes_ -= buffer.bytes;
            --count_;
            free(buffer);
        }
        buffers_.erase(found);
    }

    template<class Free>
    void clear(Free free) {
        for (auto &entry : buffers_)
            for (auto &buffer : entry.second) free(buffer);
        buffers_.clear();
        bytes_ = count_ = 0;
    }

    size_t bytes() const { return bytes_; }
    size_t count() const { return count_; }
    unsigned long long reuses() const { return reuses_; }

private:
    std::unordered_map<unsigned, std::vector<Buffer>> buffers_;
    size_t bytes_ = 0, count_ = 0;
    unsigned long long reuses_ = 0;
};
}
#endif
