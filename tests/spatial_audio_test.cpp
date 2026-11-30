#include "audio/spatial_audio.hh"
#include "audio/sound_events.hh"
#include <cmath>
#include <cstdio>
#include <limits>

int main() {
    using namespace mare::audio;
    int failures = 0;
    auto check = [&](bool ok) { if (!ok) ++failures; };
    Mixer mix(48000);
    Clip clip{{1.f, 1.f, 1.f, 1.f}};
    float out[8]{};
    check(mix.listener({0,0,0}, {1,0,0}));
    check(mix.play(clip, {1,0,0}, 1.f, 2.f, 10.f));
    mix.mix(out, 1);
    check(std::abs(out[0]) < 0.0001f && out[1] > 0.99f);
    check(mix.listener({0,0,0}, {-1,0,0}));
    mix.mix(out, 1);
    check(out[0] > 0.99f && std::abs(out[1]) < 0.0001f);
    mix.clear();
    check(mix.listener({0,0,0}, {1,0,0}));
    check(mix.play(clip, {0,0,6}, 1.f, 2.f, 10.f));
    mix.mix(out, 1);
    check(out[0] > 0.17f && out[0] < 0.18f && std::abs(out[0] - out[1]) < 0.0001f);
    mix.mix(out, 4);
    check(mix.active_voices() == 0);
    mix.mix(out, 4);
    for (float v : out) check(v == 0.f);
    check(mix.play(clip, {0,0,10}, 1.f, 2.f, 10.f));
    mix.mix(out, 1);
    check(out[0] == 0.f && out[1] == 0.f);
    mix.clear();
    check(mix.play(clip, {0,0,0}, 0.f, 2.f, 10.f));
    mix.mix(out, 1);
    check(out[0] == 0.f && out[1] == 0.f);
    mix.clear();
    check(!mix.listener({0,0,0}, {0,0,0}));
    check(!mix.play(clip, {0,0,0}, -1.f, 2.f, 10.f));
    check(!mix.play(clip, {0,0,0}, 2.f, 2.f, 10.f));
    check(!mix.play(clip, {0,0,0}, 1.f, 10.f, 2.f));
    check(!mix.play(clip, {0,0,0}, 1.f, 2.f, 10.f, -0.1f));
    check(!mix.play(clip, {std::numeric_limits<float>::quiet_NaN(),0,0}, 1.f, 2.f, 10.f));
    float large = std::numeric_limits<float>::max();
    check(mix.listener({-large,0,0}, {large,large,0}));
    check(mix.play(clip, {large,0,0}, 1.f, 2.f, 10.f));
    mix.mix(out, 1);
    check(out[0] == 0.f && out[1] == 0.f);
    mix.clear();
    check(mix.listener({0,0,0}, {1,0,0}));
    for (int i = 0; i < Mixer::max_voices; ++i) check(mix.play(clip, {0,0,0}, 1.f, 2.f, 10.f));
    check(!mix.play(clip, {0,0,0}, 1.f, 2.f, 10.f));
    mix.mix(out, 1);
    check(out[0] <= 1.f && out[1] <= 1.f);
    mix.clear();
    check(mix.active_voices() == 0);
    check(mix.play(clip, {1,0,0}, 1.f, 2.f, 10.f, 3.f / 48000.f));
    mix.mix(out, 4);
    check(out[1] == 0.f && out[3] == 0.f && out[5] == 0.f && out[7] > 0.99f);
    mix.clear();
    mix.soft_limit(true);
    for (int i = 0; i < 16; ++i) check(mix.play(clip, {1,0,0}, 1.f, 2.f, 10.f));
    mix.mix(out, 1);
    check(out[0] == 0.f && out[1] <= 1.f && out[1] > 0.75f);
    mix.clear();
    mix.soft_limit(false);
    check(!mix.reverb(-1.f));
    check(mix.reverb(0.5f));
    Clip impulse{{1.f}};
    check(mix.play(impulse, {0,0,0}, 1.f, 2.f, 10.f));
    float tail[4000]{};
    mix.mix(tail, 2000);
    bool has_tail = false;
    for (int i = 2; i < 4000; ++i) has_tail = has_tail || std::abs(tail[i]) > 1e-6f;
    check(has_tail);
    mix.clear();
    mix.mix(tail, 2000);
    for (float v : tail) check(v == 0.f);

    // voice handles, priorities and stealing
    {
        Mixer m(48000);
        check(m.listener({0,0,0}, {1,0,0}));
        Clip long_clip; long_clip.mono.assign(48000, 0.5f);
        PlayParams low; low.near_distance = 1.f; low.far_distance = 100.f; low.priority = 0;
        for (int i = 0; i < Mixer::max_voices; ++i) check(m.play(long_clip, {(float)i * 0.1f, 0, 0}, low).valid());
        PlayParams same = low;
        check(!m.play(long_clip, {0,0,0}, same).valid());            // equal priority never steals
        PlayParams high = low; high.priority = 2;
        VoiceHandle h = m.play(long_clip, {0,0,0}, high);
        check(h.valid() && m.playing(h) && m.active_voices() == Mixer::max_voices);
        check(m.set_gain(h, 0.25f) && std::abs(m.audible(h) - 0.25f) < 1e-4f);
        check(m.stop(h) && !m.playing(h) && !m.stop(h));
        VoiceHandle h2 = m.play(long_clip, {0,0,0}, high);
        check(h2.valid() && (h2.slot != h.slot || h2.generation != h.generation));
        check(!m.playing(h));                                           // a stale handle stays stale after slot reuse
        check(m.bus_gain(3, 0.5f) && !m.bus_gain(9, 1.f) && m.bus_gain(3) == 0.5f);
    }
    // event pool: a crowd of identical triggers becomes a few voices from different places
    {
        Mixer m(48000);
        check(m.listener({0,0,0}, {1,0,0}));
        Clip shout; shout.mono.assign(24000, 0.3f);
        Clip shout2; shout2.mono.assign(24000, 0.2f);
        EventPool pool(m);
        EventDesc crew; crew.name = "crew"; crew.variants = {&shout, &shout2};
        crew.gain = 0.4f; crew.near_distance = 2.f; crew.far_distance = 400.f;
        crew.max_instances = 4; crew.cluster_radius = 10.f; crew.max_merge_gain = 0.9f;
        EventPool::Id id = pool.add(crew);
        check(id >= 0 && pool.find("crew") == id && pool.add(crew) < 0);
        for (int i = 0; i < 1000; ++i) pool.trigger(id, {(float)(i % 40) * 6.f - 120.f, 0, 50.f + (float)(i % 7)});
        const EventStats &s = pool.stats(id);
        check(pool.live(id) == 4 && m.active_voices() == 4);
        check(s.triggered == 1000 && s.played - s.replaced == 4 && s.merged > 0);
        check(s.played + s.merged + s.dropped == 1000);
        // a louder trigger close to the listener replaces the quietest far one
        EventDesc far = crew; far.name = "far"; far.cluster_radius = 0.f; far.max_instances = 2;
        EventPool::Id fid = pool.add(far);
        check(pool.trigger(fid, {300,0,0}) && pool.trigger(fid, {310,0,0}));
        check(!pool.trigger(fid, {305,0,0}));                          // not louder: dropped
        check(pool.trigger(fid, {3,0,0}) && pool.live(fid) == 2 && pool.stats(fid).replaced == 1);
        // a group cap is shared between events
        EventDesc a = far; a.name = "gun_a"; a.group = "guns"; a.max_instances = 8;
        EventDesc b = a; b.name = "gun_b";
        EventPool::Id ga = pool.add(a), gb = pool.add(b);
        pool.set_group_limit("guns", 3);
        for (int i = 0; i < 6; ++i) pool.trigger(i % 2 ? ga : gb, {(float)i * 50.f + 20.f, 0, 0});
        check(pool.group_live("guns") == 3);
        // rate limit
        EventDesc slow = far; slow.name = "bell"; slow.min_interval = 1.f; slow.max_instances = 8;
        EventPool::Id bid = pool.add(slow);
        check(pool.trigger(bid, {1,0,0}) && !pool.trigger(bid, {1,0,0}));
        pool.update(1.1f);
        check(pool.trigger(bid, {1,0,0}));
        m.clear(); pool.update(0.f);
        check(pool.live(id) == 0 && pool.group_live("guns") == 0);
    }
    std::printf("spatial audio: %d failures\n", failures);
    return failures ? 1 : 0;
}
