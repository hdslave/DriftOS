// engine::mix::Mixer (ported from v1 tests/unit/mixer) (spec audio-engine.md "Track strip", "Buses"; mixer-and-routing.md MIX-001…MIX-060).
// The research-model parity of the strip and bus chain is the golden `mixer` (tests/golden/mixer); these tests pin the
// acceptance criteria directly: laws, ramp lengths, bit transparency, the solo rule, the send tap and return, the
// limiter, the trim, hard mute, locks, meters, silent tracks and the real-time contract.
#include "unit/engine/MixerTestUtil.h"
#include "engine/mix/Xfader.h"

#include "dsp/GainLaw.h"
#include "base/os/Fpu.h"
#include "base/rt/RealtimeContract.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <vector>

using engine::mix::GlobalParam;
using mixertest::kN;
using mixertest::strip;

namespace
{
struct Scale final : engine::mix::BusInsert
{
    int calls = 0;
    float g = 1.0f;
    explicit Scale(float gain) : g(gain) {}
    void process(float* l, float* r) noexcept override
    {
        ++calls;
        for (int i = 0; i < kN; ++i)
        {
            l[i] *= g;
            r[i] *= g;
        }
    }
};
} // namespace

TEST_CASE("mixer.laws: linear balance pan, fader and send gain law", "[mixer]")
{
    struct Case
    {
        int pan;
        float l, r;
    };
    for (const Case c : {Case {-64, 1.0f, 0.0f}, Case {-32, 1.0f, 0.5f}, Case {0, 1.0f, 1.0f}, Case {32, 0.5f, 1.0f},
                         Case {64, 0.0f, 1.0f}, Case {-1, 1.0f, 63.0f / 64.0f}})
    {
        INFO("pan " << c.pan);
        mixertest::Rig rig;
        rig.m().setStrip(0, 0, strip(100, c.pan), 0);
        rig.m().prepare(44100.0, kN); // settled: no start-up ramp
        rig.dc(1u);
        CHECK(rig.b->mainBus.l[0] == c.l);
        CHECK(rig.b->mainBus.r[kN - 1] == c.r);
    }
    for (int v : {0, 1, 9, 10, 50, 100, 127})
    {
        INFO("volume / send " << v);
        mixertest::Rig rig;
        rig.m().setStrip(0, 0, strip(v, 0, v), 0);
        rig.m().prepare(44100.0, kN);
        rig.dc(1u);
        CHECK(rig.b->mainBus.l[5] == dsp::GainLaw::gain(v));
        CHECK(rig.b->sendBus.l[5] == dsp::GainLaw::gain(v) * 0.5f); // send: the fader law × 0.5
    }
    CHECK(dsp::GainLaw::gain(127) * 0.5f == Catch::Approx(1.0f).margin(1e-6)); // send 127 = unity
}

TEST_CASE("mixer: post-fader sends follow the strip and the return can feed master FX", "[mixer]")
{
    mixertest::Rig rig;
    Scale send(0.5f), master(0.25f);
    rig.hooks.sendFx = &send;
    rig.hooks.masterFx = &master;
    rig.m().setStrip(0, 0, strip(0, 0, 100), 0);
    rig.m().prepare(44100.0, kN);
    rig.dc(1u);
    CHECK(rig.b->master.l[0] == Catch::Approx(0.25f));
    constexpr int fade = static_cast<int>(base::kEngineRate / 100);
    rig.m().setGlobal(GlobalParam::SendIntoMaster, 1, 9);
    for (int block = 0; block < 8; ++block)
    {
        const int calls = master.calls;
        rig.dc(1u);
        CHECK(master.calls == calls + 1);
        for (int i = 0; i < kN; ++i)
        {
            const float pre = std::clamp(static_cast<float>(block * kN + i - 9) / fade, 0.0f, 1.0f);
            CHECK(rig.b->master.l[i] == Catch::Approx(0.25f - 0.1875f * pre).margin(2e-6));
            CHECK(rig.b->master.r[i] == rig.b->master.l[i]);
        }
    }
    CHECK(rig.b->master.l[9 + fade - 7 * kN] == 0.0625f); // first frame at the target
    auto post = strip(0, 0, 100);
    post.sendPostFader = true;
    rig.m().setStrip(0, 0, post, 0);
    rig.dc(1u);
    CHECK(rig.b->master.l[0] == 0.0f);
}

TEST_CASE("mixer: the scene master level ramps from the switch frame", "[mixer][scene-master-level]")
{
    mixertest::Rig rig;
    rig.m().setStrip(0, 0, strip(100), 0);
    rig.m().setStrip(1, 0, strip(100), 0);
    rig.m().prepare(base::kEngineRate, kN);
    rig.m().setSceneMasterVolume(1, 0);
    rig.m().setMasterVolumePerScene(true);
    rig.dc(1u);

    constexpr int switchFrame = 9;
    rig.m().setScene(1, switchFrame);
    for (int block = 0; block < 3; ++block)
    {
        rig.dc(1u);
        for (int frame = 0; frame < kN; ++frame)
        {
            const float progress = static_cast<float>(block * kN + frame - switchFrame) /
                                   engine::mix::GainRamp::kLength;
            CHECK(rig.b->master.l[frame] == Catch::Approx(1.0f - std::clamp(progress, 0.0f, 1.0f)).margin(2e-6));
        }
    }

    rig.m().setScene(0, 0);
    for (int block = 0; block < 3; ++block)
        rig.dc(1u);
    CHECK(rig.b->master.l[kN - 1] == 1.0f);
}

TEST_CASE("mixer: reversing the return routing fade continues from the current gain", "[mixer]")
{
    mixertest::Rig rig;
    Scale send(0.5f), master(0.25f);
    rig.hooks.sendFx = &send;
    rig.hooks.masterFx = &master;
    rig.m().setStrip(0, 0, strip(0, 0, 100), 0);
    rig.m().setGlobal(GlobalParam::SendIntoMaster, 1);
    rig.m().prepare(base::kEngineRate, kN);
    rig.dc(1u);
    REQUIRE(rig.b->master.l[0] == 0.0625f);
    rig.m().setGlobal(GlobalParam::SendIntoMaster, 0);
    rig.dc(1u);
    const float before = rig.b->master.l[kN - 1];
    rig.m().setGlobal(GlobalParam::SendIntoMaster, 1);
    rig.dc(1u);
    CHECK(std::abs(rig.b->master.l[0] - before) < 0.0005f);
    CHECK(rig.b->master.l[kN - 1] < rig.b->master.l[0]);
    for (int i = 0; i < 7; ++i)
        rig.dc(1u);
    CHECK(rig.b->master.l[0] == 0.0625f);
    CHECK(master.calls == 10);
}

TEST_CASE("mixer: invalid source and insert samples are isolated before strip outputs", "[mixer]")
{
    struct Fault final : engine::mix::BusInsert
    {
        bool cleanInput = false;
        void process(float* l, float* r) noexcept override
        {
            cleanInput = l[1] == 0 && r[1] == 0;
            l[2] = std::numeric_limits<float>::infinity();
            r[3] = -std::numeric_limits<float>::infinity();
            l[kN - 1] = std::numeric_limits<float>::quiet_NaN();
        }
    } fx;
    mixertest::Rig rig;
    rig.hooks.insert[0] = &fx;
    rig.m().setStrip(0, 0, strip(100, 0, 127), 0);
    rig.m().prepare(base::kEngineRate, kN);
    rig.block(3,
              [](int t, int i) { return t == 1   ? 0.25f
                                        : i == 1 ? std::numeric_limits<float>::quiet_NaN()
                                                 : 0.125f; });
    CHECK(fx.cleanInput);
    for (int i = 0; i < kN; ++i)
    {
        const float left = i == 1 || i == 2 || i == kN - 1 ? 0.0f : 0.125f;
        const float right = i == 1 || i == 3 ? 0.0f : 0.125f;
        CHECK(rig.b->track[0].l[i] == left);
        CHECK(rig.b->track[0].r[i] == right);
        CHECK(rig.b->sendBus.l[i] == left);
        CHECK(rig.b->sendBus.r[i] == right);
        CHECK(rig.b->master.l[i] == left + 0.25f);
        CHECK(rig.b->master.r[i] == right + 0.25f);
    }
    CHECK(rig.m().invalidSamples()[0] == 5);
    CHECK(rig.m().invalidSamples()[1] == 0);
    rig.hooks.insert[0] = nullptr;
    rig.dc(3, 0.125f);
    CHECK(rig.b->master.l[1] == 0.25f);
    CHECK(rig.m().invalidSamples()[0] == 5);
}

TEST_CASE("mixer: invalid SEND and MASTER FX samples cannot poison the parallel signal", "[mixer]")
{
    struct Fault final : engine::mix::BusInsert
    {
        int frame = 0;
        void process(float* l, float*) noexcept override { l[frame] = std::numeric_limits<float>::quiet_NaN(); }
    } send, master;
    send.frame = 4;
    master.frame = 5;
    mixertest::Rig rig;
    rig.m().setStrip(0, 0, strip(100, 0, 127), 0);
    rig.m().prepare(base::kEngineRate, kN);
    rig.hooks.sendFx = &send;
    rig.hooks.masterFx = &master;
    rig.dc(1, 0.25f);
    CHECK(rig.b->master.l[4] == 0.25f); // intact dry path
    CHECK(rig.b->master.l[5] == 0.25f); // intact parallel return
    CHECK(rig.b->master.r[4] == 0.5f);
    CHECK(rig.m().invalidSendSamples() == 1);
    CHECK(rig.m().invalidMasterSamples() == 1);
    rig.m().setGlobal(engine::mix::GlobalParam::SendIntoMaster, 1);
    for (int i = 0; i < 8; ++i)
    {
        rig.dc(1, 0.25f);
        CHECK(rig.b->master.l[4] == 0.25f);
        CHECK(std::isfinite(rig.b->master.l[5]));
    }
    CHECK(rig.b->master.l[5] == 0.0f); // settled serial path
    CHECK(rig.m().invalidSendSamples() == 9);
    CHECK(rig.m().invalidMasterSamples() == 9);
}

TEST_CASE("mixer.transparency: volume 100, pan 0, no FX, default master is bit-transparent (NFR-030)", "[mixer]")
{
    mixertest::Rig rig;
    mixertest::Noise noise;
    for (int blk = 0; blk < 8; ++blk)
    {
        std::vector<float> in(kN);
        for (auto& x : in)
            x = noise.next(0.99f);
        rig.block(1u, [&](int, int i) { return in[static_cast<std::size_t>(i)]; });
        CHECK(std::memcmp(rig.b->master.l, in.data(), sizeof(float) * kN) == 0);
        CHECK(std::memcmp(rig.b->master.r, in.data(), sizeof(float) * kN) == 0);
    }
    CHECK_FALSE(rig.m().sendReturnActive());
}

TEST_CASE("the send return mixes with the dry signal before or after master FX", "[mixer][device-rack]")
{
    const bool useSend = GENERATE(false, true);
    mixertest::Rig rig;
    auto p = strip(100, 0, 127);
    rig.m().setStrip(0, 0, p, 0);
    rig.m().prepare(44100.0, kN);
    Scale send(0.5f), master(0.5f);
    rig.hooks.sendFx = useSend ? &send : nullptr;
    rig.hooks.masterFx = &master;
    rig.dc(1u, 0.25f);
    rig.dc(1u, 0.25f);
    CHECK(rig.b->track[0].l[0] == 0.25f); // also the separate output's signal
    const float wet = useSend ? 0.125f : 0.0f;
    CHECK(rig.b->master.l[0] == Catch::Approx(0.125f + wet));
    constexpr int fadeFrames = static_cast<int>(base::kEngineRate / 100);
    rig.m().setGlobal(GlobalParam::SendIntoMaster, 1, 7);
    for (int block = 0; block < 8; ++block)
    {
        rig.dc(1u, 0.25f);
        CHECK(master.calls == block + 3);
        for (int i = 0; i < kN; ++i)
        {
            const float serial = std::clamp(static_cast<float>(block * kN + i - 7) / fadeFrames, 0.0f, 1.0f);
            CHECK(rig.b->master.l[i] == Catch::Approx(0.125f + wet * (1.0f - 0.5f * serial)).margin(2e-6));
        }
    }
}

TEST_CASE("a fault on the send preserves the dry mix and the healthy return samples", "[mixer][device-rack]")
{
    struct Fault final : engine::mix::BusInsert
    {
        int frame = 0;
        void process(float* left, float*) noexcept override { left[frame] = std::numeric_limits<float>::infinity(); }
    } send;
    send.frame = 4;
    mixertest::Rig rig;
    auto p = strip(100, 0, 127);
    rig.m().setStrip(0, 0, p, 0);
    rig.m().prepare(base::kEngineRate, kN);
    rig.hooks.sendFx = &send;
    rig.dc(1u, 0.25f);
    rig.dc(1u, 0.25f);
    CHECK(rig.b->master.l[4] == Catch::Approx(0.25f)); // dry signal survives the faulty sample
    CHECK(rig.b->master.l[5] == Catch::Approx(0.5f));
    CHECK(rig.b->master.r[4] == Catch::Approx(0.5f));
    CHECK(rig.m().invalidSendSamples() == 2);
    CHECK(rig.m().invalidMasterSamples() == 0);
}

TEST_CASE("mixer.ramps: fader, pan and send ramp exactly 100 samples from their frame; mute exactly 128", "[mixer]")
{
    SECTION("fader 100 -> 0 at frame 10 crosses the block boundary and lands at frame 110")
    {
        mixertest::Rig rig;
        std::vector<float> l;
        rig.m().setStrip(0, 0, strip(0), 10);
        for (int blk = 0; blk < 3; ++blk)
        {
            rig.dc(1u);
            l.insert(l.end(), rig.b->mainBus.l, rig.b->mainBus.l + kN);
        }
        for (int i = 0; i <= 10; ++i)
            CHECK(l[static_cast<std::size_t>(i)] == 1.0f); // held until the change's frame (the value before its step)
        CHECK(l[11] < 1.0f);
        CHECK(l[109] > 0.0f);
        CHECK(l[109] < 0.011f);
        CHECK(l[110] == 0.0f); // exactly 100 samples
    }
    SECTION("pan 0 -> 64 and send 0 -> 127 at frame 0")
    {
        mixertest::Rig rig;
        std::vector<float> l, s;
        rig.m().setStrip(0, 0, strip(100, 64, 127), 0);
        for (int blk = 0; blk < 2; ++blk)
        {
            rig.dc(1u);
            l.insert(l.end(), rig.b->mainBus.l, rig.b->mainBus.l + kN);
            s.insert(s.end(), rig.b->sendBus.r, rig.b->sendBus.r + kN);
        }
        CHECK(l[99] > 0.0f);
        CHECK(l[100] == 0.0f);
        CHECK(s[99] < dsp::GainLaw::gain(127) * 0.5f);
        CHECK(s[100] == dsp::GainLaw::gain(127) * 0.5f);
    }
    SECTION("mute at frame 30: 128-sample fade from frame 30; unmute turns round mid-fade")
    {
        mixertest::Rig rig;
        std::vector<float> l;
        rig.m().setStrip(0, 0, strip(100, 0, 0, true), 30);
        for (int blk = 0; blk < 4; ++blk)
        {
            rig.dc(1u);
            l.insert(l.end(), rig.b->mainBus.l, rig.b->mainBus.l + kN);
        }
        CHECK(l[29] == 1.0f);
        CHECK(l[30] == 1.0f);
        CHECK(l[31] < 1.0f);
        CHECK(l[30 + 127] > 0.0f);
        CHECK(l[30 + 128] == 0.0f); // exactly 128 samples
        CHECK(l[255] == 0.0f);

        rig.m().setStrip(0, 0, strip(100, 0, 0, true), 0);
        rig.m().setStrip(0, 0, strip(100, 0, 0, false), 0);
        rig.dc(1u);
        CHECK(rig.b->mainBus.l[0] == 0.0f);
        CHECK(rig.b->mainBus.l[63] == Catch::Approx(63.0 / 128.0).margin(1e-5));
        rig.m().setStrip(0, 0, strip(100, 0, 0, true), 0); // turn round: back down from 0.5 over the 64 samples done
        rig.dc(1u);
        CHECK(rig.b->mainBus.l[0] == Catch::Approx(64.0 / 128.0).margin(1e-5));
        CHECK(rig.b->mainBus.l[63] > 0.0f);
        rig.dc(1u);
        CHECK(rig.b->mainBus.l[0] == 0.0f);
    }
}

TEST_CASE("mixer.solo: truth table of the MIX-003 / SCN-012 rule (OQ-11: either level solos, mute wins)", "[mixer]")
{
    // Track 0's own track/pattern mute and solo, and whether another track (1) is soloed at track or pattern level.
    for (int bits = 0; bits < 64; ++bits)
    {
        const bool tMute = bits & 1, pMute = bits & 2, tSolo = bits & 4, pSolo = bits & 8, oTSolo = bits & 16,
                   oPSolo = bits & 32;
        mixertest::Rig rig;
        rig.m().setStrip(0, 0, strip(100, 0, 0, tMute, tSolo), 0);
        rig.m().setStrip(0, 1, strip(100, 0, 0, false, oTSolo), 0);
        rig.m().setPatternMuteSolo(static_cast<std::uint16_t>(pMute ? 1u : 0u),
                                   static_cast<std::uint16_t>((pSolo ? 1u : 0u) | (oPSolo ? 2u : 0u)));
        const bool anySolo = tSolo || pSolo || oTSolo || oPSolo;
        const bool expected = ! tMute && ! pMute && (! anySolo || tSolo || pSolo);
        INFO("mute t/p " << tMute << pMute << " solo t/p " << tSolo << pSolo << " other solo t/p " << oTSolo << oPSolo);
        CHECK(((rig.m().audibleMask() & 1u) != 0) == expected);
        // the audio follows through the mute ramp
        rig.m().prepare(44100.0, kN);
        rig.block(1u, [](int, int) { return 1.0f; });
        CHECK((rig.b->mainBus.l[10] == 1.0f) == expected);
        CHECK((rig.b->mainBus.l[10] == 0.0f) == ! expected);
    }
}

TEST_CASE("mixer.gates: mute locks survive strip edits and release at the pattern boundary", "[mixer]")
{
    using namespace engine::mix;
    constexpr int t = engine::kTracks - 1;
    constexpr std::uint16_t bit = 1u << t;
    for (int bits = 0; bits < 128; ++bits)
    {
        const bool stored = bits & 1, patternMute = bits & 2, solo = bits & 4, patternSolo = bits & 8;
        const bool otherSolo = bits & 16, steps = bits & 32, locked = bits & 64;
        CAPTURE(bits);
        mixertest::Rig rig;
        auto& m = rig.m();
        auto p = strip(100, 0, 0, stored, solo);
        p.stopSteps = steps;
        m.setStrip(0, t, p, 0);
        m.setPatternMuteSolo(patternMute ? bit : 0, (patternSolo ? bit : 0) | (otherSolo ? 1u : 0u));
        m.prepare(44100.0, kN);
        float values[kLockMute + 1] {};
        std::uint8_t change[kLockMute + 1] {};
        values[kLockMute] = locked ? 1.0f : 0.0f;
        change[kLockMute] = 1;
        const mixertest::FakeLockSet latch {1u << kLockMute, values, change};
        m.applyLocks(t, &latch, 0);
        m.setModulation(t, Mixer::StripMod::Pan, 12.0f, true, -8.0f);
        m.releaseHoldsAt(37);
        p.volume = 53;
        p.send = 77;
        m.setStrip(0, t, p, 23);
        const bool excluded = otherSolo && ! solo && ! patternSolo;
        const bool skipSteps = steps && (stored || patternMute || excluded);
        CHECK(m.stepsMuted(t) == skipSteps);
        CHECK(((m.audibleMask() & bit) != 0) ==
              (steps ? ! (locked && ! stored) : ! (locked || patternMute || excluded)));
        m.flushRelease();
        CHECK(m.stepsMuted(t) == skipSteps);
        CHECK(((m.audibleMask() & bit) != 0) == (steps || ! (stored || patternMute || excluded)));
    }
}

TEST_CASE("mixer.strip: mixed edits keep the original ramp offsets and update both gate masks", "[mixer]")
{
    mixertest::Rig rig;
    auto& m = rig.m();
    auto p = strip(0, 64, 100, false, true);
    m.setStrip(0, 0, p, 9);
    CHECK(m.audibleMask() == 1u);
    m.setStrip(0, 0, p, 27); // repeating the edit must not move the start of any ramp
    p.sendPostFader = true;
    m.setStrip(0, 0, p, 43);
    rig.dc(1u);
    CHECK(rig.b->mainBus.l[9] == 1.0f);
    CHECK(rig.b->mainBus.l[10] < rig.b->mainBus.r[10]);
    CHECK(rig.b->mainBus.r[10] < 1.0f);
    CHECK(rig.b->sendBus.r[9] == 0.0f);
    CHECK(rig.b->sendBus.r[10] > 0.0f);
    rig.dc(1u);
    CHECK(rig.b->sendBus.r[63] == 0.0f); // the send follows the settled zero fader

    auto other = strip();
    other.stopSteps = true;
    m.setStrip(0, 1, other, 0);
    CHECK(m.stepsMuted(1));
    CHECK(m.audibleMask() == 3u);
    p.solo = false;
    m.setStrip(0, 0, p, 0);
    CHECK_FALSE(m.stepsMuted(1));
    CHECK(m.audibleMask() == 0xffffu);
    other.mute = true;
    m.setStrip(1, 1, other, 0);
    CHECK_FALSE(m.stepsMuted(1));
    m.setScene(1, 0);
    CHECK(m.stepsMuted(1));
    CHECK(m.audibleMask() == 0xffffu);
}

TEST_CASE("mixer.send: pre-fader, post-mute tap; Send FX Off returns silence; the return is added after the master FX",
          "[mixer]")
{
    mixertest::Rig rig;
    rig.m().setStrip(0, 0, strip(0, -32, 127), 0);
    rig.m().prepare(44100.0, kN);
    rig.dc(1u);
    CHECK(rig.b->mainBus.l[3] == 0.0f);                                  // fader 0
    CHECK(rig.b->sendBus.l[3] == dsp::GainLaw::gain(127) * 0.5f);       // pre-fader
    CHECK(rig.b->sendBus.r[3] == 0.5f * (dsp::GainLaw::gain(127) * 0.5f)); // post-pan
    CHECK(rig.b->master.l[3] == 0.0f);                                   // Send FX Off: no return
    CHECK_FALSE(rig.m().sendReturnActive());

    Scale sendFx {0.5f}, masterFx {0.0f};
    rig.hooks.sendFx = &sendFx;
    rig.hooks.masterFx = &masterFx; // kills the main bus: what is left on the master is the return alone
    rig.m().setStrip(0, 0, strip(100, 0, 127), 0);
    rig.m().prepare(44100.0, kN);
    rig.dc(1u);
    const float ret = dsp::GainLaw::gain(127) * 0.5f * 0.5f;
    CHECK(rig.b->master.l[7] == ret);
    CHECK(rig.m().meters().peak[engine::mix::kMeterSend][0] == ret);

    rig.m().setStrip(0, 0, strip(100, 0, 127, true), 0); // muted: feeds neither bus
    rig.m().prepare(44100.0, kN);
    rig.dc(1u);
    CHECK(rig.b->sendBus.l[7] == 0.0f);
    CHECK(rig.b->master.l[7] == 0.0f);
}

TEST_CASE("mixer.master: master fader, return level, aux after the master fader, output trim", "[mixer]")
{
    mixertest::Rig rig;
    rig.m().setGlobal(GlobalParam::MasterVolume, 50.0f);
    rig.m().setGlobal(GlobalParam::OutputTrim, 512.0f);
    rig.m().prepare(44100.0, kN);
    rig.b->auxActive = true;
    for (int i = 0; i < kN; ++i)
        rig.b->aux.l[i] = rig.b->aux.r[i] = 0.25f;
    rig.dc(1u);
    const float master = dsp::GainLaw::gain(50) + 0.25f; // aux is not scaled by the master fader
    CHECK(rig.m().meters().peak[engine::mix::kMeterMaster][0] == master); // metered before the trim
    CHECK(rig.b->master.l[9] == master * engine::mix::outputTrimGain(512));
    CHECK(rig.m().global(GlobalParam::MasterVolume) == 50);
    rig.m().setGlobal(GlobalParam::SendReturnVolume, 300.0f);
    CHECK(rig.m().global(GlobalParam::SendReturnVolume) == 127); // clamped
}

TEST_CASE("mixer.limiter: transparent at -3.1 dBFS, never above -0.3 dBFS, monotonic, block path == shape()", "[mixer]")
{
    engine::mix::SoftLimiter lim;
    const double ceiling = std::pow(10.0, -0.3 / 20.0);
    CHECK(static_cast<double>(lim.ceiling()) <= ceiling);
    CHECK(lim.threshold() == Catch::Approx(std::pow(10.0, -3.0 / 20.0)).epsilon(1e-6));

    // a -3.1 dBFS sine is untouched bit for bit
    alignas(16) float l[kN], r[kN], ref[kN];
    const float a31 = static_cast<float>(std::pow(10.0, -3.1 / 20.0));
    for (int i = 0; i < kN; ++i)
        l[i] = r[i] = ref[i] = a31 * static_cast<float>(std::sin(0.3 * i));
    lim.process(l, r, kN);
    CHECK(std::memcmp(l, ref, sizeof l) == 0);

    // a ramp from 0 to +20 dBFS (±): never above the ceiling, monotonic, the block path equals shape()
    float prev = 0.0f;
    double maxOut = 0.0;
    for (int blk = 0; blk < 200; ++blk)
    {
        for (int i = 0; i < kN; ++i)
        {
            const float x = 10.0f * static_cast<float>(blk * kN + i) / (200.0f * kN);
            l[i] = x;
            r[i] = -x;
        }
        std::memcpy(ref, l, sizeof ref);
        lim.process(l, r, kN);
        for (int i = 0; i < kN; ++i)
        {
            CHECK(l[i] == lim.shape(ref[i]));
            CHECK(r[i] == -l[i]);
            CHECK(l[i] >= prev);
            prev = l[i];
            maxOut = std::max(maxOut, static_cast<double>(std::fabs(l[i])));
        }
    }
    CHECK(maxOut <= ceiling);
    CHECK(maxOut > 0.96); // it approaches the ceiling
    CHECK(lim.shape(lim.threshold()) == lim.threshold());
    CHECK(lim.shape(1e9f) <= lim.ceiling());

    // in the mixer: off by default, on with mixer.masterLimiter
    mixertest::Rig rig;
    rig.dc(1u, 2.0f);
    CHECK(rig.b->master.l[0] == 2.0f);
    CHECK((rig.m().meters().clip >> engine::mix::kMeterMaster & 1u) == 1u);
    rig.m().setGlobal(GlobalParam::MasterLimiter, 1.0f);
    rig.dc(1u, 2.0f);
    CHECK(static_cast<double>(rig.b->master.l[0]) <= ceiling);
    CHECK((rig.m().meters().clip >> engine::mix::kMeterMaster & 1u) == 0u); // track 1 itself still clips (pre-limiter)
}

TEST_CASE("mixer.trim: MIX-060 output trim is stock 1.60's measured curve, 0 = mute, linear in dB between the points",
          "[mixer]")
{
    using engine::mix::outputTrimGain;
    const auto db = [](int i) { return 20.0 * std::log10(static_cast<double>(outputTrimGain(i))); };
    CHECK(outputTrimGain(0) == 0.0f);
    CHECK(db(1) == Catch::Approx(-44.0).margin(1e-4));
    CHECK(db(20) == Catch::Approx(-40.7).margin(1e-4));
    CHECK(db(256) == Catch::Approx(-24.5).margin(1e-4));
    CHECK(db(512) == Catch::Approx(-14.2).margin(1e-4));
    CHECK(db(768) == Catch::Approx(-6.7).margin(1e-4));
    CHECK(outputTrimGain(1023) == 1.0f);
    CHECK(db(138) == Catch::Approx(-40.7 + 16.2 * 118.0 / 236.0).margin(1e-4)); // between 20 and 256
    CHECK(db(640) == Catch::Approx(-14.2 + 7.5 * 128.0 / 256.0).margin(1e-4)); // between 512 and 768
    for (int i = 2; i < 1024; ++i)
        CHECK(outputTrimGain(i) > outputTrimGain(i - 1));
    CHECK(outputTrimGain(5000) == 1.0f);
    CHECK(outputTrimGain(-3) == 0.0f);
}

TEST_CASE("mixer.hardMute: cuts at once (no ramp, tails included), fades back in from the next block", "[mixer]")
{
    mixertest::Rig rig;
    rig.dc(1u);
    rig.m().hardMute(0);
    rig.dc(1u);
    CHECK(rig.b->mainBus.l[0] == 0.0f);
    CHECK(rig.b->mainBus.l[63] == 0.0f);
    CHECK(rig.m().meters().peak[0][0] == 0.0f);
    rig.dc(1u);
    CHECK(rig.b->mainBus.l[0] == 0.0f);
    CHECK(rig.b->mainBus.l[63] == Catch::Approx(63.0 / 128.0).margin(1e-5));
    rig.dc(1u);
    rig.dc(1u);
    CHECK(rig.b->mainBus.l[0] == 1.0f);
    // a muted track stays closed after a hard mute
    rig.m().setStrip(0, 0, strip(100, 0, 0, true), 0);
    rig.m().hardMute(0);
    for (int i = 0; i < 4; ++i)
        rig.dc(1u);
    CHECK(rig.b->mainBus.l[30] == 0.0f);
}

TEST_CASE("mixer.locks: volume/pan/send/mute locks apply from their frame, revert, or hold", "[mixer]")
{
    mixertest::Rig rig;
    float values[35] {};
    std::uint8_t change[35] {};
    mixertest::FakeLockSet locks;
    locks.values = values;
    locks.change = change;
    locks.mask = 1u << engine::mix::kLockVolume | 1u << engine::mix::kLockPan;
    values[engine::mix::kLockVolume] = 0.0f;
    values[engine::mix::kLockPan] = 64.0f;
    change[engine::mix::kLockPan] = 1; // Hold
    rig.m().applyLocks(0, &locks, 20);
    for (int i = 0; i < 3; ++i)
        rig.dc(1u);
    CHECK(rig.b->mainBus.l[0] == 0.0f);
    CHECK(rig.m().strip(0, 0).volume == 100); // the strip's own value is unchanged
    // next trigger without locks: volume reverts, the held pan stays
    rig.m().applyLocks(0, static_cast<const mixertest::FakeLockSet*>(nullptr), 0);
    for (int i = 0; i < 3; ++i)
        rig.dc(1u);
    CHECK(rig.b->mainBus.r[0] == 1.0f);
    CHECK(rig.b->mainBus.l[0] == 0.0f); // pan 64: L silent
    // a mute lock goes through the mute ramp; send lock
    locks.mask = 1u << engine::mix::kLockMute | 1u << engine::mix::kLockSend | 1u << engine::mix::kLockPan;
    values[engine::mix::kLockMute] = 1.0f;
    values[engine::mix::kLockSend] = 127.0f;
    values[engine::mix::kLockPan] = 0.0f;
    change[engine::mix::kLockPan] = 0;
    rig.m().applyLocks(0, &locks, 0);
    CHECK((rig.m().audibleMask() & 1u) == 0u);
    for (int i = 0; i < 3; ++i)
        rig.dc(1u);
    CHECK(rig.b->mainBus.l[0] == 0.0f);
    CHECK(rig.b->sendBus.l[0] == 0.0f); // muted: no send either
    rig.m().applyLocks(0, static_cast<const mixertest::FakeLockSet*>(nullptr), 0);
    CHECK((rig.m().audibleMask() & 1u) == 1u);
}

TEST_CASE("mixer.meters: post-fader track peaks and sums, send return, master and clip bits", "[mixer]")
{
    mixertest::Rig rig;
    rig.m().setStrip(0, 3, strip(50, 64), 0);
    rig.m().prepare(44100.0, kN);
    rig.block(1u << 3 | 1u, [](int t, int i) { return t == 0 ? (i == 7 ? -1.5f : 0.1f) : 0.5f; });
    const auto& m = rig.m().meters();
    CHECK(m.peak[0][0] == 1.5f);
    CHECK(m.sumSq[0][0] == Catch::Approx(1.5 * 1.5 + 63 * 0.01).epsilon(1e-5));
    CHECK(m.peak[3][0] == 0.0f); // pan 64: L silent
    CHECK(m.peak[3][1] == 0.5f * dsp::GainLaw::gain(50));
    CHECK(m.peak[5][0] == 0.0f); // silent track
    CHECK(m.peak[engine::mix::kMeterMaster][0] == 1.5f);
    CHECK(m.clip == (1u | 1u << engine::mix::kMeterMaster));
}

TEST_CASE("mixer.meters: engine peaks match full metering through ramps and repairs", "[mixer]")
{
    using namespace engine::mix;
    mixertest::Rig full, peaks;
    Xfader xf[2];
    full.hooks.xfader = &xf[0];
    peaks.hooks.xfader = &xf[1];
    peaks.m().prepare(44100.0, kN, MeterDetail::Peaks);
    for (auto& x : xf)
        x.prepare(44100.0);
    for (int block = 0; block < 9; ++block)
    {
        CAPTURE(block);
        for (auto& x : xf)
        {
            if (block == 2)
            {
                x.onField(XfField::Enable, 1.0f);
                x.onField(XfField::Pos, 0.87f);
            }
            if (block == 4)
                x.onField(XfField::Enable, 0.0f);
            x.beginBlock(0, 0, {}, 4.0);
        }
        for (auto* rig : {&full, &peaks})
        {
            if (block == 1)
                rig->m().setStrip(0, 1, strip(74, -23, 89), 19);
            if (block == 5)
                rig->m().setMainExcluded(1u);
            if (block == 6)
                rig->m().setStrip(0, 1, strip(100, 0, 0, true), 7);
            rig->block(3u, [block](int t, int i) {
                if (block == 0 && i == 8)
                    return std::numeric_limits<float>::infinity();
                return i == 0 ? -1.2f : 0.03f * static_cast<float>(t + i % 7);
            });
        }
        const auto& a = full.m().meters();
        const auto& b = peaks.m().meters();
        CHECK(std::memcmp(a.peak, b.peak, sizeof(a.peak)) == 0);
        CHECK(a.clip == b.clip);
        for (const auto& pair : b.sumSq)
            CHECK((pair[0] == 0.0f && pair[1] == 0.0f));
        CHECK(full.m().invalidSamples() == peaks.m().invalidSamples());
        CHECK(std::memcmp(&full.b->mainBus, &peaks.b->mainBus, sizeof(engine::StereoBlock)) == 0);
        CHECK(std::memcmp(&full.b->master, &peaks.b->master, sizeof(engine::StereoBlock)) == 0);
    }
    CHECK(peaks.m().invalidSamples()[0] == 2);
}

TEST_CASE("mixer.silent: a silent track skips the strip but keeps its ramps exact", "[mixer]")
{
    mixertest::Rig a, b;
    for (auto* r : {&a, &b})
        r->m().setStrip(0, 0, strip(30, -20, 90), 17);
    a.dc(1u);
    b.dc(0u); // track 0 silent for one block: the ramps still advance
    CHECK(b.m().meters().peak[0][0] == 0.0f);
    a.dc(1u);
    b.dc(1u);
    CHECK(std::memcmp(a.b->mainBus.l, b.b->mainBus.l, sizeof(float) * kN) == 0);
    CHECK(std::memcmp(a.b->sendBus.r, b.b->sendBus.r, sizeof(float) * kN) == 0);
}

TEST_CASE("mixer.realtime: 16 strips with ramps, hooks, limiter and meters never allocate", "[mixer][realtime]")
{
    mixertest::Rig rig;
    Scale fx {0.7f};
    rig.hooks.sendFx = &fx;
    rig.hooks.masterFx = &fx;
    rig.m().setGlobal(GlobalParam::MasterLimiter, 1.0f);
    mixertest::Noise noise;
    const auto before = base::rt::violationCount(); // not zero when a test before this one counted some on purpose
    {
        base::rt::ScopedRealtimeThread rt;
        for (int blk = 0; blk < 64; ++blk)
        {
            for (int t = 0; t < engine::kTracks; ++t)
                rig.m().setStrip(0, t, strip((blk * 7 + t) % 128, (blk % 3) * 30 - 30, blk % 2 ? 127 : 0, blk % 4 == 0),
                                 blk % 64);
            rig.m().hardMute(blk % 16);
            rig.block(0xFFFFu, [&](int, int) { return noise.next(); });
        }
    }
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == before);
#else
    (void) before;
#endif
    for (int i = 0; i < kN; ++i)
        CHECK(std::isfinite(rig.b->master.l[i]));
}

TEST_CASE("mixer: groups of unity strips add in track order across gaps and sends", "[engine][mixer]")
{
    mixertest::Rig rig;
    rig.m().setStrip(0, 6, strip(100, 0, 127), 0);
    rig.m().prepare(44100.0, kN);
    mixertest::Noise noise;
    for (const unsigned mask : {0xffffu, 0x7ff6u, 0xbfffu, 0xffffu})
    {
        float expected[kN] {};
        rig.block(mask, [&](int t, int i) {
            const float x = noise.next(0.5f);
            if ((mask >> t) & 1u)
                expected[i] += x;
            return x;
        });
        CHECK(std::memcmp(expected, rig.b->mainBus.l, sizeof(expected)) == 0);
        CHECK(std::memcmp(expected, rig.b->mainBus.r, sizeof(expected)) == 0);
        CHECK(rig.m().stripOutputMask() == mask);
        CHECK(rig.m().sendBusUsed());
    }
}

TEST_CASE("mixer: send taps sum in track order across silent gaps and direct outputs", "[engine][mixer]")
{
    mixertest::Rig rig;
    mixertest::Noise noise;
    for (int t = 0; t < engine::kTracks; ++t)
    {
        auto p = strip(60, 0, 100);
        p.sendPostFader = (t & 1) != 0;
        rig.m().setStrip(0, t, p, 0);
    }
    rig.m().prepare(44100.0, kN);
    rig.m().setMainExcluded(0x00ffu);
    for (const unsigned mask : {0xffffu, 0x5555u, 0xff1eu, 0x8000u, 0u, 0x8001u, 0xffffu})
    {
        CAPTURE(mask);
        rig.b->activeTracks = mask;
        engine::StereoBlock expected {};
        for (std::size_t t = 0; t < rig.b->track.size(); ++t)
        {
            auto& dry = rig.b->track[t];
            const float gain = (t & 1u) != 0 ? dsp::GainLaw::gain(60) : 1.0f;
            for (int i = 0; i < kN; ++i)
            {
                dry.l[i] = noise.next();
                dry.r[i] = noise.next();
                if ((mask >> t & 1u) != 0)
                {
                    expected.l[i] += dry.l[i] * gain * 0.5f;
                    expected.r[i] += dry.r[i] * gain * 0.5f;
                }
            }
        }
        rig.m().processTracks(*rig.b, rig.hooks);
        REQUIRE(rig.m().sendBusUsed() == (mask != 0));
        if (mask != 0)
        {
            CHECK(std::memcmp(expected.l, rig.b->sendBus.l, sizeof expected.l) == 0);
            CHECK(std::memcmp(expected.r, rig.b->sendBus.r, sizeof expected.r) == 0);
        }
    }
}

TEST_CASE("mixer: the last strip drops stale sends and peaks across a silent ramp", "[engine][mixer]")
{
    constexpr int last = engine::kTracks - 1;
    constexpr unsigned active = 1u << last;
    mixertest::Rig rig;
    auto& mixer = rig.m();
    mixer.setStrip(0, last, strip(100, 0, 100), 0);
    mixer.prepare(44100.0, kN, engine::mix::MeterDetail::Peaks);
    rig.dc(active, 1.5f);
    REQUIRE(mixer.sendBusUsed());
    REQUIRE(mixer.meters().peak[last][0] == 1.5f);

    // Both blocks of the send fade run while the source is silent.
    mixer.setStrip(0, last, strip(), 0);
    for (int block = 0; block < 2; ++block)
    {
        rig.dc(0u);
        CHECK_FALSE(mixer.sendBusUsed());
        CHECK(mixer.meters().peak[last][0] == 0.0f);
    }
    rig.dc(active, -0.25f);
    CHECK_FALSE(mixer.sendBusUsed());
    CHECK(mixer.meters().peak[last][0] == 0.25f);
    CHECK(mixer.meters().peak[last][1] == 0.25f);
    CHECK(mixer.meters().clip == 0);
    CHECK(rig.b->mainBus.l[0] == -0.25f);
    CHECK(rig.b->mainBus.r[kN - 1] == -0.25f);
}

TEST_CASE("mixer: each bus adds its strips in track order, whatever run of neighbours shares it", "[engine][mixer]")
{
    struct Capture final : engine::mix::BusInsert
    {
        engine::StereoBlock in {};
        void process(float* l, float* r) noexcept override
        {
            std::copy_n(l, kN, in.l);
            std::copy_n(r, kN, in.r);
            std::fill_n(l, kN, 0.0f); // leaves the main bus as its own strips made it
            std::fill_n(r, kN, 0.0f);
        }
    } xy;
    struct Routing
    {
        std::uint32_t active, direct;
        std::uint16_t xy;
    };
    mixertest::Rig rig;
    rig.hooks.xyFx = &xy;
    rig.m().prepare(44100.0, kN);
    mixertest::Noise noise;
    std::array<engine::StereoBlock, engine::kTracks> dry {};
    for (const Routing& route : {Routing {0xffff, 0, 0}, Routing {0xffff, 0, 0x00f0}, Routing {0xffff, 0x0400, 0x8001},
                                 Routing {0xefff, 0x0100, 0x5555}, Routing {0x7ffe, 0x4002, 0xfe00},
                                 Routing {0x8001, 0, 0x8000}, Routing {0xffff, 0, 0xffff}, Routing {0xffff, 0xffff, 0}})
    {
        CAPTURE(route.active, route.direct, route.xy);
        rig.m().setMainExcluded(route.direct);
        rig.m().setXyTracks(route.xy);
        for (int block = 0; block < 6; ++block) // the fades to and from a direct output end first
        {
            for (std::size_t t = 0; t < dry.size(); ++t)
                for (int i = 0; i < kN; ++i)
                {
                    dry[t].l[i] = noise.next(0.5f);
                    dry[t].r[i] = noise.next(0.5f);
                }
            rig.b->track = dry;
            rig.b->activeTracks = route.active;
            rig.m().process(*rig.b, rig.hooks);
        }
        engine::StereoBlock main {}, assigned {};
        for (std::size_t t = 0; t < dry.size(); ++t)
        {
            if (((route.active & ~route.direct) >> t & 1u) == 0)
                continue;
            auto& bus = (route.xy >> t & 1u) != 0 ? assigned : main;
            for (int i = 0; i < kN; ++i)
            {
                bus.l[i] += dry[t].l[i];
                bus.r[i] += dry[t].r[i];
            }
        }
        CHECK(std::memcmp(main.l, rig.b->mainBus.l, sizeof main.l) == 0);
        CHECK(std::memcmp(main.r, rig.b->mainBus.r, sizeof main.r) == 0);
        if (route.xy != 0)
        {
            CHECK(std::memcmp(assigned.l, xy.in.l, sizeof assigned.l) == 0);
            CHECK(std::memcmp(assigned.r, xy.in.r, sizeof assigned.r) == 0);
        }
    }
}

TEST_CASE("mixer: settled sends use post-insert samples and keep the track feed dry of send gain", "[engine][mixer]")
{
    using engine::mix::MeterDetail;
    for (const auto detail : {MeterDetail::Peaks, MeterDetail::Full})
        for (bool post : {false, true})
        {
            CAPTURE(post);
            mixertest::Rig rig;
            Scale effect(2.0f);
            rig.hooks.insert[0] = &effect;
            auto p = strip(100, 0, 100);
            p.sendPostFader = post;
            rig.m().setStrip(0, 0, p, 0);
            rig.m().prepare(44100.0, kN, detail);
            auto& feed = rig.b->trackFeed;
            feed.want(0);
            feed.beginBlock();
            auto& in = rig.b->track[0];
            for (int i = 0; i < kN; ++i)
            {
                in.l[i] = static_cast<float>(i + 1) / 128.0f;
                in.r[i] = -0.25f;
            }
            in.r[7] = std::numeric_limits<float>::infinity();
            rig.b->activeTracks = 1u;
            rig.m().process(*rig.b, rig.hooks);
            REQUIRE(effect.calls == 1);
            REQUIRE(rig.m().sendBusUsed());
            REQUIRE(rig.m().meters().peak[0][0] == 1.0f);
            REQUIRE(rig.m().meters().peak[0][1] == 0.5f);
            REQUIRE((rig.m().meters().clip & 1u) != 0);
            REQUIRE(rig.m().meters().sumSq[0][1] == (detail == MeterDetail::Full ? 15.75f : 0.0f));
            feed.beginBlock();
            const auto* captured = feed.sound(0);
            REQUIRE(captured != nullptr);
            for (int i = 0; i < kN; ++i)
            {
                const float l = static_cast<float>(i + 1) / 64.0f;
                const float r = i == 7 ? 0.0f : -0.5f;
                CHECK(captured->l[i] == l);
                CHECK(captured->r[i] == r);
                CHECK(rig.b->sendBus.l[i] == l * 0.5f);
                CHECK(rig.b->sendBus.r[i] == r * 0.5f);
                CHECK(rig.b->mainBus.l[i] == l);
                CHECK(rig.b->mainBus.r[i] == r);
            }
        }
}

TEST_CASE("mixer: settled sends flush subnormal strip samples in audio mode", "[engine][mixer]")
{
    base::os::ScopedDenormalsOff flush;
    for (const auto detail : {engine::mix::MeterDetail::Peaks, engine::mix::MeterDetail::Full})
    {
        mixertest::Rig rig;
        rig.m().setStrip(0, 0, strip(100, 0, 100), 0);
        rig.m().prepare(44100.0, kN, detail);
        auto& in = rig.b->track[0];
        in.clear();
        in.l[13] = std::numeric_limits<float>::denorm_min();
        in.r[29] = -std::numeric_limits<float>::denorm_min();
        in.l[33] = 0.25f;
        rig.b->activeTracks = 1u;
        rig.m().process(*rig.b, rig.hooks);
        CHECK(std::bit_cast<std::uint32_t>(in.l[13]) == 0u);
        CHECK(std::bit_cast<std::uint32_t>(in.r[29]) == 0x80000000u);
        CHECK(rig.b->sendBus.l[33] == 0.125f);
    }
}
