// TIME STRETCH GRAIN in the track voice (engine/voice/ResynthStage.h over engine/voice/grain/GrainCloud.h): a test tone
// plays as a finite, audible cloud; the knobs change it; the note's play position keeps LOOP, REVERSE, PITCH and the
// region's end; REVERSE reads the region backwards, from the note's start or from the frame it is turned on; step locks
// of the GRAIN slots (on both sides of LockSet's 64-slot word) reach the note; modulation moves a knob; a retrigger
// fades the old cloud in a 2 ms tail; stereo channels stay apart. Every voice call runs on a real-time-marked thread.
#include "engine/notes/NoteEvent.h"
#include "engine/voice/grain/GrainCloud.h"
#include "unit/engine/VoiceHarness.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <functional>
#include <vector>

using namespace voicetest;
using engine::voice::PlaybackParams;
using engine::voice::StretchMode;
using engine::voice::TrackVoice;
namespace grain = engine::voice::grain;

namespace
{
constexpr float kSizeMax = 127.0f; // grains of 1 s

PlaybackParams grainParams(bool loop = false, bool reverse = false, float cents = 0.0f)
{
    auto p = playback(0, engine::voice::kWholeSample, loop, 0, reverse, cents);
    p.stretch = StretchMode::Grain;
    return p;
}

double rms(const std::vector<float>& x, std::size_t from, std::size_t to)
{
    double s = 0.0;
    for (std::size_t i = from; i < to; ++i)
    {
        const auto v = static_cast<double>(x[i]);
        s += v * v;
    }
    return to > from ? std::sqrt(s / static_cast<double>(to - from)) : 0.0;
}

bool finite(const std::vector<float>& x)
{
    return std::all_of(x.begin(), x.end(), [](float v) { return std::isfinite(v); });
}

long lastAbove(const std::vector<float>& x, float level)
{
    for (std::size_t i = x.size(); i-- > 0;)
        if (std::fabs(x[i]) > level)
            return static_cast<long>(i);
    return -1;
}

float peak(const std::vector<float>& x, std::size_t from, std::size_t to)
{
    float p = 0.0f;
    for (std::size_t i = from; i < to && i < x.size(); ++i)
        p = std::max(p, std::fabs(x[i]));
    return p;
}

// Every frame another value: only a read of the same frames in the same order correlates.
std::vector<float> noise(int frames, std::uint32_t seed)
{
    std::vector<float> x(static_cast<std::size_t>(frames));
    for (auto& v : x)
    {
        seed = seed * 1664525u + 1013904223u;
        v = static_cast<float>(seed >> 8) / 16777216.0f - 0.5f;
    }
    return x;
}

double correlation(const std::vector<float>& a, const std::vector<float>& b, std::size_t from, std::size_t to)
{
    double ab = 0.0, aa = 1e-12, bb = 1e-12;
    for (std::size_t i = from; i < to; ++i)
    {
        const auto x = static_cast<double>(a[i]), y = static_cast<double>(b[i]);
        ab += x * y;
        aa += x * x;
        bb += y * y;
    }
    return ab / std::sqrt(aa * bb);
}

float maxStep(const std::vector<float>& x)
{
    float m = 0.0f;
    for (std::size_t i = 1; i < x.size(); ++i)
        m = std::max(m, std::fabs(x[i] - x[i - 1]));
    return m;
}

// A note of `blocks` blocks whose REVERSE is turned before each of the blocks `turns`.
Rendered turnedNote(const TestBuffer& buf, PlaybackParams p, int blocks, const std::vector<int>& turns,
                    const std::function<void(int, const TrackVoice&)>& watch = {})
{
    TrackVoice v;
    v.prepare(kRate, kBlockFrames);
    return run(v, blocks, [&](int b) {
        if (watch)
            watch(b, v);
        if (b == 0)
        {
            v.setSample(buf.get());
            v.start(p, 0.0f, 0, 1.0f);
        }
        if (std::find(turns.begin(), turns.end(), b) != turns.end())
        {
            p.region.reverse = ! p.region.reverse;
            v.update(p, true);
        }
    });
}

// One GRAIN note from frame 0 for `blocks` blocks.
Rendered note(const TestBuffer& buf, const PlaybackParams& p, int blocks)
{
    TrackVoice v;
    v.prepare(kRate, kBlockFrames);
    return run(v, blocks, [&](int b) {
        if (b == 0)
        {
            v.setSample(buf.get());
            v.start(p, 0.0f, 0, 1.0f);
        }
    });
}
} // namespace

TEST_CASE("grain voice: a test tone plays as a finite, audible cloud", "[grain][voice]")
{
    const TestBuffer buf(sine(88200, 440.0, kRate, 0.5f)); // 2 s
    TrackVoice v;
    v.prepare(kRate, kBlockFrames);
    const auto out = run(v, 200, [&](int b) {
        if (b == 0)
        {
            v.setSample(buf.get());
            v.start(grainParams(true), 0.0f, 0, 1.0f);
        }
    });
    CHECK(v.playMode() == StretchMode::Grain);
    CHECK(v.mainActive());
    CHECK(finite(out.mainL));
    CHECK(finite(out.mainR));
    CHECK(rms(out.mainL, 64 * 20, out.size()) > 0.05);
    CHECK(peak(out.mainL, 0, out.size()) < 2.0f);
    // The cloud's marks: it sits inside the sample and has grains.
    const auto& r = v.resynth();
    CHECK(r.markHead() >= 0.0);
    CHECK(r.markHead() < 88200.0);
    float pos[grain::kGrains], alpha[grain::kGrains];
    const int n = r.markGrains(pos, alpha, grain::kGrains);
    CHECK(n > 0);
    for (int i = 0; i < n; ++i)
    {
        CHECK(pos[i] >= 0.0f);
        CHECK(pos[i] < 88200.0f);
        CHECK(alpha[i] >= 0.0f);
        CHECK(alpha[i] <= 1.0f);
    }
}

TEST_CASE("grain voice: the same note renders the same; SIZE, DENSITY and SPEED change it", "[grain][voice]")
{
    const TestBuffer buf(sine(88200, 330.0, kRate, 0.5f));
    const auto base = note(buf, grainParams(true), 120);
    const auto again = note(buf, grainParams(true), 120);
    CHECK(base.mainL == again.mainL); // the random stream is seeded per note: deterministic

    const auto differs = [&](int knob, float value) {
        auto p = grainParams(true);
        p.grain[static_cast<std::size_t>(knob)] = value;
        const auto other = note(buf, p, 120);
        double d = 0.0;
        for (std::size_t i = 0; i < other.size(); ++i)
            d += std::fabs(static_cast<double>(other.mainL[i]) - static_cast<double>(base.mainL[i]));
        return d / static_cast<double>(other.size());
    };
    CHECK(differs(grain::Size, 127.0f) > 1e-3);
    CHECK(differs(grain::Density, 10.0f) > 1e-3);
    CHECK(differs(grain::Speed, 0.0f) > 1e-3);
    CHECK(differs(grain::Spread, 127.0f) > 1e-3);
}

TEST_CASE("grain voice: the play position ends a one-shot note at the region's end, faded; LOOP keeps it",
          "[grain][voice]")
{
    const TestBuffer buf(sine(11025, 440.0, kRate, 0.5f)); // 0.25 s
    SECTION("one shot: ends after the region's frames, quiet in its last 64 frames")
    {
        TrackVoice v;
        v.prepare(kRate, kBlockFrames);
        const auto out = run(v, 300, [&](int b) {
            if (b == 0)
            {
                v.setSample(buf.get());
                v.start(grainParams(false), 0.0f, 0, 1.0f);
            }
        });
        CHECK_FALSE(v.mainActive());
        CHECK(v.ended());
        const long end = lastAbove(out.mainL, 1e-6f);
        CHECK(end <= 11025);
        CHECK(end > 11025 - 512);
        CHECK(peak(out.mainL, 11025 - 64, 11025) < 0.5f * peak(out.mainL, 2000, 9000));
    }
    SECTION("REVERSE has the same length")
    {
        TrackVoice v;
        v.prepare(kRate, kBlockFrames);
        const auto out = run(v, 300, [&](int b) {
            if (b == 0)
            {
                v.setSample(buf.get());
                v.start(grainParams(false, true), 0.0f, 0, 1.0f);
            }
        });
        CHECK(v.ended());
        CHECK(lastAbove(out.mainL, 1e-6f) <= 11025);
        CHECK(lastAbove(out.mainL, 1e-6f) > 11025 - 512);
    }
    SECTION("PITCH +12 moves the position twice as fast: half the length")
    {
        TrackVoice v;
        v.prepare(kRate, kBlockFrames);
        const auto out = run(v, 300, [&](int b) {
            if (b == 0)
            {
                v.setSample(buf.get());
                v.start(grainParams(false, false, 1200.0f), 0.0f, 0, 1.0f);
            }
        });
        CHECK(v.ended());
        const long end = lastAbove(out.mainL, 1e-6f);
        CHECK(end <= 5513);
        CHECK(end > 5513 - 512);
    }
    SECTION("LOOP: the note keeps sounding")
    {
        TrackVoice v;
        v.prepare(kRate, kBlockFrames);
        const auto out = run(v, 300, [&](int b) {
            if (b == 0)
            {
                v.setSample(buf.get());
                v.start(grainParams(true), 0.0f, 0, 1.0f);
            }
        });
        CHECK(v.mainActive());
        CHECK_FALSE(v.ended());
        CHECK(rms(out.mainL, out.size() - 4096, out.size()) > 0.02);
    }
}

TEST_CASE("grain cloud: REVERSE plays the region as if it was reversed in the sample", "[grain][cloud][reverse]")
{
    constexpr std::int64_t kStart = 5000, kEnd = 21000;
    auto left = noise(30000, 1), right = noise(30000, 2);
    const TestBuffer sample(left, right);
    for (auto* side : {&left, &right})
        std::reverse(side->begin() + kStart, side->begin() + kEnd);
    const TestBuffer reversed(left, right);

    struct Cloud
    {
        std::vector<float> left, right, level;
        std::vector<double> head;
    };
    const auto play = [&](const TestBuffer& buf, bool reverse, const grain::Knobs& knobs, float ratio) {
        grain::GrainCloud cloud;
        cloud.reset(7);
        grain::GrainCloud::Block b;
        b.buf = buf.get();
        b.start = kStart;
        b.end = kEnd;
        b.ratio = ratio;
        b.sampleRate = static_cast<float>(kRate);
        b.loop = true;
        b.reverse = reverse;
        Cloud out;
        alignas(16) float l[kBlockFrames], r[kBlockFrames];
        float* const to[2] = {l, r};
        float g0 = 0.0f, g1 = 0.0f, pos[grain::kGrains], alpha[grain::kGrains];
        for (int i = 0; i < 600; ++i)
        {
            cloud.render(knobs, b, to, kBlockFrames, g0, g1);
            out.left.insert(out.left.end(), l, l + kBlockFrames);
            out.right.insert(out.right.end(), r, r + kBlockFrames);
            out.level.insert(out.level.end(), {g0, g1});
            out.head.push_back(cloud.head());
            for (int g = cloud.grains(pos, alpha, grain::kGrains); g-- > 0;)
            {
                CHECK(pos[g] >= static_cast<float>(kStart - 1));
                CHECK(pos[g] <= static_cast<float>(kEnd));
            }
        }
        return out;
    };
    const auto same = [&](const grain::Knobs& knobs, float ratio, float tolerance) {
        const auto want = play(reversed, false, knobs, ratio), got = play(sample, true, knobs, ratio);
        REQUIRE(peak(want.left, 0, want.left.size()) > 0.1f);
        float off = 0.0f;
        double heads = 0.0;
        for (std::size_t i = 0; i < want.left.size(); ++i)
            off = std::max({off, std::fabs(want.left[i] - got.left[i]), std::fabs(want.right[i] - got.right[i])});
        for (std::size_t i = 0; i < want.head.size(); ++i) // the waveform's mark, the same place seen from the other end
            heads = std::max(heads, std::fabs(static_cast<double>(kStart + kEnd - 1) - want.head[i] - got.head[i]));
        CHECK(off <= tolerance);
        CHECK(heads < 1e-6);
        CHECK(want.level == got.level);
    };
    //            JITTER SPEED SIZE DENSITY SPRAY SPREAD
    same(grain::kDefault, 1.0f, 0.0f); // whole frames: the same samples
    same({0, 0, 40, 80, 0, 0}, 1.0f, 0.0f); // frozen on the region's last frames
    same({60, -48, 127, 100, 90, 0}, 1.0f, 0.0f);
    same({20, 32, 60, 127, 30, 127}, 1.5f, 1e-4f); // between frames
}

TEST_CASE("grain voice: a REVERSE note reads its region from the end, frame for frame with TIME STRETCH OFF",
          "[grain][voice][reverse]")
{
    const TestBuffer buf(noise(44100, 3));
    auto p = playback(9000, 11025, false, 9000, true);
    const auto off = note(buf, p, 170);
    p.stretch = StretchMode::Grain;
    const auto got = note(buf, p, 170);
    p.region.reverse = false;
    const auto forward = note(buf, p, 170);
    // Up to where the cloud's next grain would pass the region's edge: that one is held back to fit.
    for (const std::size_t from : {200u, 2000u, 4000u})
    {
        CHECK(correlation(got.mainL, off.mainL, from, from + 2000) > 0.9);
        CHECK(std::fabs(correlation(forward.mainL, off.mainL, from, from + 2000)) < 0.2);
    }
}

TEST_CASE("grain voice: REVERSE turned under a sounding note goes back from the same frame, without a step",
          "[grain][voice][reverse]")
{
    SECTION("the cloud and its grains turn on the frame TIME STRETCH OFF turns on")
    {
        const TestBuffer buf(noise(3 * 44100, 4));
        const float size = GENERATE(40.0f, kSizeMax);
        auto p = playback(0, engine::voice::kWholeSample, true);
        const auto off = turnedNote(buf, p, 1300, {1000, 1200});
        p.stretch = StretchMode::Grain;
        p.grain[grain::Size] = size;
        std::vector<double> head;
        head.reserve(1300);
        const auto got = turnedNote(buf, p, 1300, {1000, 1200},
                                    [&](int, const TrackVoice& v) { head.push_back(v.resynth().markHead()); });
        for (const std::size_t block : {900u, 1000u, 1100u, 1200u}) // before, back, still back, on again
            CHECK(correlation(got.mainL, off.mainL, block * kBlockFrames, (block + 40) * kBlockFrames) > 0.9);
        CHECK(head[1000] == Catch::Approx(1000 * kBlockFrames));
        CHECK(head[1001] == Catch::Approx(999 * kBlockFrames));
        CHECK(head[1200] == Catch::Approx(800 * kBlockFrames));
        CHECK(head[1201] == Catch::Approx(801 * kBlockFrames));
    }
    SECTION("a constant sample shows the cloud's level: no step, wherever REVERSE is turned")
    {
        const TestBuffer buf(std::vector<float>(11025, 0.5f));
        const float size = GENERATE(0.0f, 40.0f, kSizeMax);
        const bool loop = GENERATE(false, true);
        auto p = grainParams(loop);
        p.grain[grain::Size] = size;
        const float untouched = maxStep(turnedNote(buf, p, 200, {}).mainL);
        // After the first blocks, half-way, and in the last 256 frames, where a one-shot already fades out.
        const std::vector<std::vector<int>> cases {{3}, {5, 7}, {86}, {170}, {170, 171}};
        for (const auto& turns : cases)
        {
            const auto out = turnedNote(buf, p, 400, turns);
            REQUIRE(peak(out.mainL, 0, out.size()) > 0.01f);
            INFO("size " << size << " loop " << loop << " first turn " << turns.front());
            CHECK(maxStep(out.mainL) < std::max(1.5f * untouched, 0.01f));
        }
    }
    SECTION("a grain without room in the region to go back plays on, and later turns are not its own")
    {
        // The two grains that fill these blocks begin too near the region's start to go back at the first turn. By the
        // second, to forward again, the older one would have the room.
        const TestBuffer buf(noise(44100, 5));
        const auto plain = turnedNote(buf, grainParams(true), 56, {});
        CHECK(turnedNote(buf, grainParams(true), 56, {30, 50}).mainL == plain.mainL);
    }
}

TEST_CASE("grain voice: step locks of the GRAIN slots reach the note, on both sides of the 64-slot word",
          "[grain][voice][locks]")
{
    using model::LockSlot;
    constexpr int kSize = static_cast<int>(LockSlot::GrainSize), kDensity = static_cast<int>(LockSlot::GrainDensity);
    STATIC_REQUIRE(kSize < engine::notes::LockSet::kWordSlots);     // GRAIN SIZE: slot 63, the first word
    STATIC_REQUIRE(kDensity >= engine::notes::LockSet::kWordSlots); // GRAIN DENSITY: slot 64, the second word
    std::vector<float> values(model::kLockSlotCount, 0.0f);
    std::vector<std::uint8_t> change(model::kLockSlotCount, 0);
    engine::notes::LockSet set {0, values.data(), change.data(), 0};
    set.set(kSize);
    set.set(kDensity);
    values[kSize] = 127.0f;
    values[kDensity] = 10.0f;
    change[kDensity] = 1; // HOLD
    CHECK(set.has(kSize));
    CHECK(set.has(kDensity));
    CHECK(set.maskHi == 1u);

    engine::voice::PlaybackLocks locks;
    const auto base = grainParams();
    const auto p = locks.resolve(base, set.mask, set.values, set.change, set.maskHi);
    CHECK(p.grain[grain::Size] == 127.0f);
    CHECK(p.grain[grain::Density] == 10.0f);
    CHECK(p.grain[grain::Jitter] == base.grain[grain::Jitter]);
    // The next note without locks: SIZE (REVERT) is back, DENSITY (HOLD) stays.
    const auto q = locks.resolve(base, 0, nullptr, nullptr, 0);
    CHECK(q.grain[grain::Size] == base.grain[grain::Size]);
    CHECK(q.grain[grain::Density] == 10.0f);
    // A lock value beyond the knob's range is clamped (SPEED −64 … 63).
    values[static_cast<int>(LockSlot::GrainSpeed)] = 200.0f;
    set.set(static_cast<int>(LockSlot::GrainSpeed));
    CHECK(locks.resolve(base, set.mask, set.values, set.change, set.maskHi).grain[grain::Speed] == 63.0f);
}

TEST_CASE("grain voice: modulation moves a knob where the note reads it", "[grain][voice][mod]")
{
    engine::voice::ResynthStage stage;
    stage.prepare(kRate);
    const auto p = grainParams();
    CHECK(stage.grainKnobs(p) == grain::kDefault);
    engine::mod::ModValue up;
    up.offset01 = 0.25f;
    stage.setModulation(grain::Size, up);
    CHECK(stage.grainKnobs(p)[grain::Size] == 72); // 40 + 0.25 · 127 = 71.75, rounded
    engine::mod::ModValue to;
    to.hasOverride = true;
    to.override01 = 0.0f;
    stage.setModulation(grain::Speed, to);
    CHECK(stage.grainKnobs(p)[grain::Speed] == -64);
    stage.setModulation(grain::Size, {});
    stage.setModulation(grain::Speed, {});
    CHECK(stage.grainKnobs(p) == grain::kDefault);
}

TEST_CASE("grain voice: a retrigger fades the old cloud out in a 2 ms tail", "[grain][voice]")
{
    const TestBuffer buf(sine(88200, 440.0, kRate, 0.5f));
    TrackVoice v;
    v.prepare(kRate, kBlockFrames);
    const int fade = v.fadeFrames();
    const auto out = run(v, 44, [&](int b) {
        if (b == 0)
            v.setSample(buf.get());
        if (b == 0 || b == 40)
            v.start(grainParams(true), 0.0f, b == 0 ? 0 : 8, 1.0f);
    });
    const std::size_t at = 40 * kBlockFrames + 8, f = static_cast<std::size_t>(fade);
    REQUIRE(fade > kBlockFrames); // the tail crosses a block boundary
    CHECK(peak(out.tailL, at, at + f / 2) > 0.01f);
    CHECK(peak(out.tailL, at + f * 3 / 4, at + f) < peak(out.tailL, at, at + f / 2)); // a fade, not a cut
    CHECK(peak(out.tailL, at + f, out.size()) == 0.0f);
    CHECK(peak(out.tailL, 0, at) == 0.0f);
    CHECK(finite(out.tailL));
    CHECK(v.mainActive());
    CHECK(v.playMode() == StretchMode::Grain);
}

TEST_CASE("grain voice: a stereo sample's channels stay apart (SPREAD 0: no pan)", "[grain][voice]")
{
    const TestBuffer buf(sine(44100, 440.0, kRate, 0.5f), std::vector<float>(44100, 0.0f));
    const auto out = note(buf, grainParams(true), 100);
    CHECK(rms(out.mainL, 64 * 10, out.size()) > 0.05);
    CHECK(peak(out.mainR, 0, out.size()) == 0.0f);
}

TEST_CASE("grain cloud: SPEED moves the cloud's position at 1/32 of real time per step, 0 freezes it",
          "[grain][cloud]")
{
    const TestBuffer buf(sine(44100, 440.0, kRate, 0.5f));
    const auto headAfter = [&](int speed, int blocks) {
        grain::GrainCloud cloud;
        cloud.reset(1);
        auto knobs = grain::kDefault;
        knobs[grain::Speed] = speed;
        grain::GrainCloud::Block b;
        b.buf = buf.get();
        b.start = 1000;
        b.end = 41000;
        b.sampleRate = static_cast<float>(kRate);
        b.loop = true;
        alignas(16) float l[kBlockFrames], r[kBlockFrames];
        float* out[2] = {l, r};
        float g0 = 0.0f, g1 = 0.0f;
        for (int i = 0; i < blocks; ++i)
            cloud.render(knobs, b, out, kBlockFrames, g0, g1);
        return cloud.head();
    };
    CHECK(headAfter(0, 50) == 1000.0);
    CHECK(headAfter(32, 50) == Catch::Approx(1000.0 + 50 * kBlockFrames));
    CHECK(headAfter(64 - 128, 50) == Catch::Approx(41000.0 - 2 * 50 * kBlockFrames)); // −64: twice, backwards, wrapped
}
