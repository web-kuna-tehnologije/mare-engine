// CPU-side bookkeeping for native occlusion queries (rhi_query_* on Vulkan and DX12).
//
// The game holds long-lived query handles (one per tracked instance, occquery.cc) while the GPU
// side is a per-frame range of a VkQueryPool / ID3D12QueryHeap: each frame slot owns
// queries_per_frame consecutive indices, handed out in issue order and reset with the slot.
// A handle remembers which slot and generation its newest issue went to, so an answer is only
// ever taken from the frame that recorded it and only once that frame has retired (the backend
// calls complete() after its frame fence). Answers are never waited for: result() reports "not
// ready" until then. Whenever an issue cannot be honoured on the GPU (no open frame, the
// slot's range is full, the frame was never submitted, the answer is unavailable) the handle
// answers "visible" - an unknown answer must never hide geometry.
#ifndef MARE_NATIVE_OCCLUSION_QUERIES_HH
#define MARE_NATIVE_OCCLUSION_QUERIES_HH

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace mare::engine::rhi {

// MARE_NATIVE_OCCLUSION=0 turns native occlusion queries off (rhi_occlusion_supported() = 0).
static inline bool native_occlusion_env_enabled() {
    const char *option = std::getenv("MARE_NATIVE_OCCLUSION");
    return !option || std::strcmp(option, "0") != 0;
}

class NativeOcclusionQueries {
public:
    static constexpr unsigned queries_per_frame = 1024;
    static constexpr unsigned frame_slots = 2;
    static constexpr size_t max_handles = 65536;

    enum class Begin { recorded, conservative, invalid_handle, nested };

    unsigned make() {
        if (handles_.size() >= max_handles) return 0;
        unsigned id;
        do { id = next_++; } while (!id || handles_.count(id));
        handles_[id] = Handle{};
        return id;
    }
    bool destroy(unsigned handle) {
        if (open_ >= 0 && frames_[slot_].entries[(size_t)open_].handle == handle) open_ = -1;
        return handles_.erase(handle) != 0;
    }
    bool known(unsigned handle) const { return handles_.count(handle) != 0; }
    size_t live() const { return handles_.size(); }
    bool recording() const { return recording_; }
    bool open() const { return open_ >= 0; }
    unsigned slot() const { return slot_; }
    unsigned used(unsigned slot) const { return slot < frame_slots ? (unsigned)frames_[slot].entries.size() : 0; }
    bool pending(unsigned slot) const { return slot < frame_slots && !frames_[slot].entries.empty(); }
    bool submitted(unsigned slot) const { return slot < frame_slots && frames_[slot].submitted; }

    // A new frame records into slot: whatever the slot still held (never collected) answers visible.
    bool prepare(unsigned slot) {
        if (slot >= frame_slots) return false;
        discard(slot);
        slot_ = slot;
        open_ = -1;
        recording_ = true;
        return true;
    }
    // The frame's recording ended; submitted says whether its commands reached the queue.
    void finish(bool was_submitted) {
        if (!recording_) return;
        open_ = -1;
        recording_ = false;
        frames_[slot_].submitted = was_submitted;
        if (!was_submitted) discard(slot_);
    }

    // query_begin: *index is the global pool/heap index to begin when recorded is returned.
    Begin begin(unsigned handle, unsigned *index) {
        auto it = handles_.find(handle);
        if (it == handles_.end()) return Begin::invalid_handle;
        if (open_ >= 0) return Begin::nested;
        Handle &h = it->second;
        ++h.generation;
        Frame &frame = frames_[slot_];
        if (!recording_ || frame.entries.size() >= queries_per_frame) {
            h.state = State::ready;
            h.passed = 1;
            return Begin::conservative;
        }
        h.state = State::pending;
        open_ = (int)frame.entries.size();
        frame.entries.push_back({handle, h.generation, 0});
        if (index) *index = global(slot_, (unsigned)open_);
        return Begin::recorded;
    }
    // query_end: true and *index (the query begun) when a recorded query was open.
    bool end(unsigned *index) {
        if (open_ < 0) return false;
        if (index) *index = global(slot_, (unsigned)open_);
        open_ = -1;
        return true;
    }
    // Backends that wrap each draw in its own GPU query (Vulkan: a query may not span render
    // passes): the index to wrap this draw with, or -1. A second draw inside one query cannot
    // be counted on the GPU, so that query answers visible.
    int draw() {
        if (open_ < 0) return -1;
        Entry &entry = frames_[slot_].entries[(size_t)open_];
        if (++entry.draws > 1) return -1;
        return (int)global(slot_, (unsigned)open_);
    }

    // After the slot's frame retired. read(index, &samples) returns false when the GPU answer is
    // unavailable. wrapped_draws: the queries were recorded per draw (see draw()), so a query
    // without draws answers "nothing passed" without a GPU answer.
    template <class Read>
    unsigned complete(unsigned slot, bool wrapped_draws, Read read) {
        if (slot >= frame_slots) return 0;
        Frame &frame = frames_[slot];
        unsigned answered = 0;
        if (recording_ && slot == slot_) return 0;   // still being recorded: nothing retired
        if (!frame.submitted) {
            discard(slot);
            return 0;
        }
        for (size_t i = 0; i < frame.entries.size(); ++i) {
            const Entry &entry = frame.entries[i];
            auto it = handles_.find(entry.handle);
            if (it == handles_.end() || it->second.generation != entry.generation) continue;
            int passed = 1;
            if (wrapped_draws && entry.draws == 0) passed = 0;
            else if (!wrapped_draws || entry.draws == 1) {
                uint64_t samples = 0;
                passed = read(global(slot, (unsigned)i), &samples) ? samples != 0 : 1;
            }
            it->second.state = State::ready;
            it->second.passed = passed;
            ++answered;
        }
        frame = Frame{};
        return answered;
    }
    // query_result: 1 with *passed once the answer is in; 0 while its frame is in flight.
    int result(unsigned handle, int *passed) const {
        auto it = handles_.find(handle);
        int value = 1, ready = 1;
        if (it != handles_.end()) {
            if (it->second.state == State::pending) ready = 0;
            else if (it->second.state == State::ready) value = it->second.passed;
        }
        if (ready && passed) *passed = value;
        return ready;
    }
    // Device shutdown/recovery: every pool index and every handle is gone.
    void reset() { *this = NativeOcclusionQueries{}; }

    static unsigned global(unsigned slot, unsigned local) { return slot * queries_per_frame + local; }

private:
    enum class State { idle, pending, ready };
    struct Handle {
        State state = State::idle;
        int passed = 1;
        unsigned generation = 0;
    };
    struct Entry {
        unsigned handle, generation, draws;
    };
    struct Frame {
        std::vector<Entry> entries;
        bool submitted = false;
    };

    void discard(unsigned slot) {
        Frame &frame = frames_[slot];
        for (const Entry &entry : frame.entries) {
            auto it = handles_.find(entry.handle);
            if (it == handles_.end() || it->second.generation != entry.generation) continue;
            it->second.state = State::ready;
            it->second.passed = 1;
        }
        frame = Frame{};
    }

    std::unordered_map<unsigned, Handle> handles_;
    Frame frames_[frame_slots];
    unsigned next_ = 1, slot_ = 0;
    int open_ = -1;
    bool recording_ = false;
};

}
#endif
