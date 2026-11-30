#include "sound_events.hh"
#include <algorithm>
#include <cmath>

namespace mare::audio {

float EventPool::random01() {
    rng_ ^= rng_ << 13; rng_ ^= rng_ >> 17; rng_ ^= rng_ << 5;
    return (float)(rng_ & 0xffffffu) / 16777216.f;
}

int EventPool::group_index(const std::string &name, bool create) {
    if (name.empty()) return -1;
    for (size_t i = 0; i < groups_.size(); ++i) if (groups_[i].name == name) return (int)i;
    if (!create) return -1;
    groups_.push_back({name, 0});
    return (int)groups_.size() - 1;
}

EventPool::Id EventPool::add(const EventDesc &desc) {
    if (desc.name.empty() || desc.variants.empty() || find(desc.name) >= 0) return -1;
    for (const Clip *c : desc.variants) if (!c || c->mono.empty()) return -1;
    if (!(desc.far_distance > desc.near_distance) || desc.near_distance < 0.f || desc.max_instances < 1 ||
        desc.bus < 0 || desc.bus >= Mixer::max_buses || !(desc.gain >= 0.f)) return -1;
    Event e; e.desc = desc;
    e.desc.gain = std::min(desc.gain, 1.f);
    e.group = group_index(desc.group, true);
    events_.push_back(std::move(e));
    return (Id)events_.size() - 1;
}

EventPool::Id EventPool::find(const std::string &name) const {
    for (size_t i = 0; i < events_.size(); ++i) if (events_[i].desc.name == name) return (Id)i;
    return -1;
}

void EventPool::set_group_limit(const std::string &group, int max_instances) {
    int g = group_index(group, true);
    if (g >= 0) groups_[(size_t)g].limit = std::max(0, max_instances);
}

void EventPool::prune(Event &e) {
    e.live.erase(std::remove_if(e.live.begin(), e.live.end(),
        [&](const Instance &i) { return !mixer_.playing(i.voice); }), e.live.end());
}

int EventPool::count_group(int g) const {
    int n = 0;
    for (const Event &e : events_) if (e.group == g) n += (int)e.live.size();
    return n;
}

// The event (or its group) is full: the quietest live instance gives way to a clearly louder one.
bool EventPool::make_room(Event &e, float audible) {
    const bool event_full = (int)e.live.size() >= e.desc.max_instances;
    const bool group_full = e.group >= 0 && groups_[(size_t)e.group].limit > 0 && count_group(e.group) >= groups_[(size_t)e.group].limit;
    if (!event_full && !group_full) return true;
    Event *owner = nullptr; size_t which = 0; float quietest = 0.f;
    for (Event &o : events_) {
        if (&o != &e && !(group_full && !event_full && o.group == e.group)) continue;
        for (size_t i = 0; i < o.live.size(); ++i) {
            float a = mixer_.audible(o.live[i].voice);
            if (!owner || a < quietest) { owner = &o; which = i; quietest = a; }
        }
    }
    if (!owner || audible <= quietest * 1.5f) return false;
    mixer_.stop(owner->live[which].voice);
    owner->live.erase(owner->live.begin() + (long)which);
    e.stats.replaced++;
    // the other cap may still be full (the event had room, the group did not, or both)
    return make_room(e, audible);
}

bool EventPool::trigger(Id id, Vec3 position, float gain, float delay_seconds) {
    if (id < 0 || id >= (Id)events_.size() || !std::isfinite(gain) || gain < 0.f) return false;
    Event &e = events_[(size_t)id];
    const EventDesc &d = e.desc;
    e.stats.triggered++;
    prune(e);
    float g = gain * d.gain;
    if (d.gain_jitter > 0.f) g *= 1.f + d.gain_jitter * (2.f * random01() - 1.f);
    g = std::clamp(g, 0.f, 1.f);
    const float audible = mixer_.audible_at(position, g, d.near_distance, d.far_distance) * mixer_.bus_gain(d.bus);
    const double start = now_ + delay_seconds;
    if (d.cluster_radius > 0.f) {
        const float r2 = d.cluster_radius * d.cluster_radius;
        for (Instance &i : e.live) {
            float dx = i.position.x - position.x, dy = i.position.y - position.y, dz = i.position.z - position.z;
            if (dx * dx + dy * dy + dz * dz > r2 || std::fabs(start - i.started) > d.merge_window) continue;
            float merged = std::min(d.max_merge_gain, std::sqrt(i.gain * i.gain + g * g));
            if (merged > i.gain && mixer_.set_gain(i.voice, std::min(merged, 1.f))) i.gain = merged;
            e.stats.merged++;
            return true;
        }
    }
    if (audible <= 0.f || (d.min_interval > 0.f && start - e.last_start < d.min_interval) || !make_room(e, audible)) {
        e.stats.dropped++;
        return false;
    }
    int n = (int)d.variants.size(), v = 0;
    if (n > 1) {
        v = (int)(random01() * (float)n) % n;
        if (v == e.last_variant) v = (v + 1 + (int)(e.sequence++ % (unsigned)(n - 1))) % n;
    }
    PlayParams p; p.gain = g; p.near_distance = d.near_distance; p.far_distance = d.far_distance;
    p.delay_seconds = std::clamp(delay_seconds, 0.f, 5.f); p.priority = d.priority; p.bus = d.bus;
    VoiceHandle h = mixer_.play(*d.variants[(size_t)v], position, p);
    if (!h.valid()) { e.stats.dropped++; return false; }
    e.live.push_back({h, position, g, start});
    e.last_variant = v;
    e.last_start = start;
    e.stats.played++;
    return true;
}

void EventPool::update(float dt) {
    if (std::isfinite(dt) && dt > 0.f) now_ += dt;
    for (Event &e : events_) prune(e);
}

void EventPool::clear() {
    for (Event &e : events_) { e.live.clear(); e.last_start = -1e9; }
}

int EventPool::live(Id id) const {
    if (id < 0 || id >= (Id)events_.size()) return 0;
    int n = 0;
    for (const Instance &i : events_[(size_t)id].live) n += mixer_.playing(i.voice);
    return n;
}

int EventPool::group_live(const std::string &group) const {
    int g = -1;
    for (size_t i = 0; i < groups_.size(); ++i) if (groups_[i].name == group) g = (int)i;
    if (g < 0) return 0;
    int n = 0;
    for (const Event &e : events_) if (e.group == g) for (const Instance &i : e.live) n += mixer_.playing(i.voice);
    return n;
}

const EventStats &EventPool::stats(Id id) const {
    static const EventStats none{};
    return id >= 0 && id < (Id)events_.size() ? events_[(size_t)id].stats : none;
}

}
