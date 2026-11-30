#ifndef MARE_SOUND_EVENTS_HH
#define MARE_SOUND_EVENTS_HH
// Sound events: named, positioned one-shots on top of the Mixer, with the bookkeeping a crowded
// scene needs so a hundred identical sounds do not become a hundred voices.
//
//  * an event has clip variants (picked without immediate repeats), gain, distances, priority, bus
//  * max_instances caps live voices of one event; a group caps several events together
//    (every cannon calibre shares "cannons")
//  * a trigger within cluster_radius of a live instance that started under merge_window seconds
//    ago does not start a voice: the live one gets louder (power sum, capped) - a crowd of a
//    thousand men is a few voices from different places, each standing for its neighbours
//  * at the cap the quietest live instance (at the listener) gives way to a clearly louder one;
//    otherwise the new trigger is dropped
//  * min_interval rate-limits an event globally (seconds between voice starts)
#include "spatial_audio.hh"
#include <string>
#include <vector>

namespace mare::audio {

struct EventDesc {
    std::string name;
    std::vector<const Clip *> variants;   // must outlive the pool
    float gain = 1.f, near_distance = 1.f, far_distance = 100.f;
    int priority = 1, bus = 0;
    int max_instances = 8;
    std::string group;                    // optional shared cap, see set_group_limit
    float cluster_radius = 0.f;           // 0: never merge
    float merge_window = 0.08f;
    float max_merge_gain = 1.f;           // ceiling of a merged voice's gain
    float min_interval = 0.f;
    float gain_jitter = 0.f;              // +- fraction applied per trigger
};

struct EventStats { int triggered = 0, played = 0, merged = 0, replaced = 0, dropped = 0; };

class EventPool {
public:
    using Id = int;
    explicit EventPool(Mixer &mixer) : mixer_(mixer) {}
    Id add(const EventDesc &desc);                 // -1 when the description is unusable
    Id find(const std::string &name) const;
    void set_group_limit(const std::string &group, int max_instances);
    // gain multiplies the event's own; returns true when a voice started or a live one absorbed it
    bool trigger(Id id, Vec3 position, float gain = 1.f, float delay_seconds = 0.f);
    // advance the pool's clock and forget finished voices; call once a frame
    void update(float dt);
    void clear();                                  // after Mixer::clear
    int live(Id id) const;
    int group_live(const std::string &group) const;
    const EventStats &stats(Id id) const;
    const EventDesc &desc(Id id) const { return events_[(size_t)id].desc; }
    int size() const { return (int)events_.size(); }

private:
    struct Instance { VoiceHandle voice; Vec3 position; float gain; double started; };
    struct Event {
        EventDesc desc;
        int group = -1;
        std::vector<Instance> live;
        double last_start = -1e9;
        unsigned sequence = 0;
        int last_variant = -1;
        EventStats stats;
    };
    struct Group { std::string name; int limit = 0; };
    Mixer &mixer_;
    std::vector<Event> events_;
    std::vector<Group> groups_;
    double now_ = 0.0;
    unsigned rng_ = 0x2545F491u;
    float random01();
    int group_index(const std::string &name, bool create);
    void prune(Event &e);
    int count_group(int g) const;
    bool make_room(Event &e, float audible);
};

}
#endif
