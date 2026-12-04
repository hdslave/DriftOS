// TIME STRETCH GRAIN in the track voice (engine/voice/ResynthStage.h over engine/voice/grain/GrainCloud.h): a test tone
// plays as a finite, audible cloud; the knobs change it; the note's play position keeps LOOP, REVERSE, PITCH and the
// region's end; step locks of the GRAIN slots (on both sides of LockSet's 64-slot word) reach the note; modulation
// moves a knob; a retrigger fades the old cloud in a 2 ms tail; stereo channels stay apart. Every voice call runs on a
// real-time-marked thread.
#include "engine/notes/NoteEvent.h"
#include "engine/voice/grain/GrainCloud.h"
#include "unit/engine/VoiceHarness.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <vector>

using namespace voicetest;
using engine::voice::PlaybackParams;
using engine::voice::StretchMode;
using engine::voice::TrackVoice;
namespace grain = engine::voice::grain;

namespace
{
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
    SECTION("REVERSE plays the position the other way: the same length")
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
