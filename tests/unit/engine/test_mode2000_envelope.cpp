// SPDX-License-Identifier: GPL-3.0-only
// 2000 MODE's amp envelope (engine/mod/Mode2000AmpEnvelope.h). The cases named "2000 envelope (VMPC)" port
// VMPC2000XL's own envelope tests (izzyreal/mpc e1cb01f1, src/test/Mpc2000XlAmpEnvelopeTest.cpp; GPL-3.0; Copyright
// Izmar and the VMPC2000XL contributors) to DriftOS's interface: a 0–100 value v is userCurveMs(v) ms, VMPC's
// decayModeStart is a HOLD of 0 ms, its endFrame a note of that many 44.1 kHz frames. The other cases check DriftOS's
// side: the shutdown table, the release, HOLD, the envelope bank and a SAMPLE track playing it.
// Modified for DriftOS, 2026-12-15 to 2026-12-19 (VMPC's cases ported to DriftOS's interface, DriftOS's cases added).
#include "AmpEnvHarness.h"
#include "NoteRig.h"

#include "engine/mod/AmpEnvelopeBank.h"
#include "engine/mod/Mode2000AmpEnvelope.h"
#include "model/EnvTime.h"
#include "model/Mode2000Envelope.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <initializer_list>
#include <random>
#include <utility>
#include <vector>

using engine::mod::AmpEnvelope;
using engine::mod::AmpEnvParams;
using engine::mod::AmpEnvStage;
using engine::mod::AmpEnvTables;
using engine::mod::Mode2000AmpEnvelope;
using engine::mod::Mode2000Note;
using engine::notes::NoteKind;
using engine::notes::NoteSource;
using Stage = Mode2000AmpEnvelope::Stage;
namespace m2k = model::ampenv2000;

namespace
{
constexpr double kRate = ampenv_test::kRate;

// VMPC's capturedParameters(): attack 100, decay 100, a one-shot of 159554 frames at unity pitch, END.
Mode2000AmpEnvelope::Parameters captured()
{
    Mode2000AmpEnvelope::Parameters p;
    p.attackMs = Mode2000AmpEnvelope::userCurveMs(100);
    p.decayMs = Mode2000AmpEnvelope::userCurveMs(100);
    p.note.frames44 = 159554;
    return p;
}

Mode2000AmpEnvelope configured(const Mode2000AmpEnvelope::Parameters& p)
{
    Mode2000AmpEnvelope e;
    e.configure(p, kRate);
    return e;
}

// A reference envelope with its own shutdown table.
struct Ref
{
    Mode2000AmpEnvelope env;
    std::array<float, Mode2000AmpEnvelope::kShutdownCurveFrames> curve {};
    int frames = 0;
    explicit Ref(const Mode2000AmpEnvelope::Parameters& p)
    {
        frames = Mode2000AmpEnvelope::shutdownCurve(kRate, curve);
        env.configure(p, kRate);
    }
    float next() { return env.next(curve.data(), frames); }
};

// The 2000 envelope's parameters for DriftOS's envelope parameters (what AmpEnvelopeLanes::startMode2000 reads: the
// shared law's stageMs, the same the AMP ENVELOPE screen reads).
Mode2000AmpEnvelope::Parameters fromDriftOs(const AmpEnvParams& p, int velocity, Mode2000Note note)
{
    using model::ampenv::EnvStage;
    Mode2000AmpEnvelope::Parameters q;
    q.attackMs = m2k::stageMs(EnvStage::Attack, p.attack);
    q.decayMs = m2k::stageMs(EnvStage::Release, p.release);
    q.holdMs = m2k::stageMs(EnvStage::Hold, p.hold);
    q.velocity = velocity;
    q.velocityToLevel = p.velocitySensitive ? p.velocityToLevel : 0;
    q.velocityToAttack = p.velocitySensitive ? p.velocityToAttack : 0;
    q.note = note;
    return q;
}

AmpEnvelope envelope(const AmpEnvParams& p, bool mode2000)
{
    AmpEnvelope e;
    e.prepare(kRate);
    e.setParams(p, 120.0);
    e.setMode2000(mode2000);
    return e;
}

std::vector<float> gains(AmpEnvelope& e, int blocks)
{
    std::vector<float> out;
    ampenv_test::render(e, out, blocks);
    return out;
}
} // namespace

TEST_CASE("2000 envelope (VMPC): the user curve covers every value", "[mode2000][ampenv]")
{
    for (int value = 0; value <= 100; ++value)
        CHECK(Mode2000AmpEnvelope::userCurveMs(value) == (value * value + 1) / 2);
}

TEST_CASE("2000 envelope (VMPC): the attack's length in frames for each ATTACK value", "[mode2000][ampenv]")
{
    constexpr std::array<std::pair<int, int>, 23> expected = {{
        {0, 8},       {1, 44},       {2, 88},      {3, 220},    {4, 352},   {5, 570},    {10, 2185},  {20, 8738},
        {24, 13107},  {25, 13107},   {31, 21844},  {32, 21844}, {33, 26213}, {36, 26213}, {37, 32766}, {41, 32766},
        {42, 43688},  {48, 43688},   {49, 65532},  {63, 65532}, {64, 131064}, {100, 131064}, {99, 131064},
    }};
    for (const auto& [attack, frames] : expected)
    {
        auto p = captured();
        p.attackMs = Mode2000AmpEnvelope::userCurveMs(attack);
        p.note.frames44 = -1; // looping
        const auto e = configured(p);
        CAPTURE(attack);
        CHECK(Mode2000AmpEnvelope::rampFrames(e.target(), e.attackRate()) == frames);
    }
}

TEST_CASE("2000 envelope (VMPC): attack and decay fitted into a short sample", "[mode2000][ampenv]")
{
    auto p = captured();
    p.holdMs = 0; // START
    auto e = configured(p);
    CHECK(e.target() == 0x3fff);
    CHECK(e.attackRate() == 1);
    CHECK(e.decayRate() == 5);
    CHECK(e.attackMs() == 610);
    CHECK(e.decayMs() == 2978);
    CHECK(e.playableMs() == 3588);
    CHECK(e.transitionTicks() == 61);
    CHECK(e.forcedStopTicks() == 359);

    p.attackMs = 0;
    e = configured(p);
    CHECK(e.attackRate() == 0x3fff);
    CHECK(e.decayRate() == 1);
    CHECK(e.attackMs() == 0);
    CHECK(e.decayMs() == 2978);
    CHECK(e.transitionTicks() == 2);
    CHECK(e.forcedStopTicks() == 298);

    p.decayMs = 0;
    e = configured(p);
    CHECK(e.decayRate() == 0x7fff);
    CHECK(e.transitionTicks() == 2);
    CHECK(e.forcedStopTicks() == 1);
}

TEST_CASE("2000 envelope (VMPC): END starts the decay so that it ends with the playable sample", "[mode2000][ampenv]")
{
    auto p = captured();
    p.attackMs = 0;
    const auto e = configured(p);
    CHECK(e.transitionTicks() == 61);
    CHECK(e.forcedStopTicks() == 359);
}

TEST_CASE("2000 envelope (VMPC): START's decay begins on a 10 ms tick", "[mode2000][ampenv]")
{
    auto p = captured();
    p.attackMs = 0;
    p.holdMs = 0;
    p.note.frames44 = -1;
    Ref r(p);
    for (int frame = 0; frame < 2 * 441; ++frame)
        r.next();
    CHECK(r.env.stage() == Stage::Attack);
    r.next();
    CHECK(r.env.stage() == Stage::Decay);
}

TEST_CASE("2000 envelope (VMPC): ATTACK 0 reaches full level in eight frames", "[mode2000][ampenv]")
{
    auto p = captured();
    p.attackMs = 0;
    p.note.frames44 = -1;
    Ref r(p);
    std::array<float, 8> v {};
    for (auto& x : v)
        x = r.next();
    CHECK(v[6] < 1.0f);
    CHECK(v[7] == Catch::Approx(1.0f));
}

TEST_CASE("2000 envelope (VMPC): a note tuned up an octave has half the playable time", "[mode2000][ampenv]")
{
    auto p = captured();
    p.note.pitchStep = 0x2000;
    CHECK(configured(p).playableMs() == 1794);
}

TEST_CASE("2000 envelope (VMPC): a silent level or too short a sample plays nothing", "[mode2000][ampenv]")
{
    auto p = captured();
    p.soundLevel = 0;
    CHECK(configured(p).complete());
    p.soundLevel = 100;
    p.note.frames44 = 100;
    CHECK(configured(p).complete());
}

TEST_CASE("2000 envelope: the 30 ms rule (tooShort) is where plan() and the engine fall silent", "[mode2000][ampenv]")
{
    // 30 ms or less of sample to play: 1367 hardware frames are 30 ms (whole ms, rounded down), 1368 are 31. At the
    // highest pitch step a ms of play needs 16 ms of sample: 2028 frames (45 ms, 15 left) are silent, 2029 (46) not.
    const auto shortNote = [](std::int32_t frames44, std::int32_t pitchStep)
    { return m2k::Note {frames44, pitchStep}; };
    CHECK(m2k::tooShort(shortNote(0, m2k::kUnityPitch)));
    CHECK(m2k::tooShort(shortNote(1367, m2k::kUnityPitch)));
    CHECK_FALSE(m2k::tooShort(shortNote(1368, m2k::kUnityPitch)));
    CHECK(m2k::tooShort(shortNote(2028, 0xffff)));
    CHECK_FALSE(m2k::tooShort(shortNote(2029, 0xffff)));
    CHECK_FALSE(m2k::tooShort(shortNote(-1, m2k::kUnityPitch))); // a loop has no end
    CHECK_FALSE(m2k::tooShort(shortNote(1368, 0x1000 - 1)));     // tuned down: more time, never less
    for (const auto& [frames, pitch] : {std::pair {1367, 0x1000}, {1368, 0x1000}, {2028, 0xffff}, {2029, 0xffff},
                                        {1500, 0x2000}, {2735, 0x2000}, {2736, 0x2000}, {100, 0x800}})
    {
        INFO(frames << " frames at pitch step " << pitch);
        auto p = captured();
        p.note = {frames, pitch};
        m2k::Setup s;
        s.note = p.note;
        CHECK(m2k::plan(s).silent() == m2k::tooShort(p.note));
        CHECK(configured(p).complete() == m2k::tooShort(p.note)); // the engine plays nothing of exactly those
    }
}

TEST_CASE("2000 envelope (VMPC): every ATTACK and DECAY fits a one-second sample", "[mode2000][ampenv]")
{
    Mode2000AmpEnvelope::Parameters p;
    p.note.frames44 = 44100;
    int failures = 0;
    for (int attack = 0; attack <= 100; ++attack)
        for (int decay = 0; decay <= 100; ++decay)
            for (const bool start : {false, true})
            {
                p.attackMs = Mode2000AmpEnvelope::userCurveMs(attack);
                p.decayMs = Mode2000AmpEnvelope::userCurveMs(decay);
                p.holdMs = start ? 0 : -1;
                const auto e = configured(p);
                const int transition = start ? std::max(2, (e.attackMs() + 5) / 10)
                                             : std::max(2, (e.playableMs() - e.decayMs() + 5) / 10);
                const int stop = start ? std::max(1, (e.attackMs() + e.decayMs() + 5) / 10)
                                       : std::max(1, (e.playableMs() + 5) / 10);
                const bool ok = ! e.complete() && e.attackMs() + e.decayMs() <= e.playableMs() &&
                                e.transitionTicks() == transition && e.forcedStopTicks() == stop;
                if (! ok)
                {
                    ++failures;
                    UNSCOPED_INFO("attack " << attack << " decay " << decay << " start " << start);
                }
            }
    CHECK(failures == 0);
}

TEST_CASE("2000 envelope: the shutdown drops to 16 % in 3 frames, then fades to nothing in 1059", "[mode2000][ampenv]")
{
    std::array<float, Mode2000AmpEnvelope::kShutdownCurveFrames> c {};
    const int n = Mode2000AmpEnvelope::shutdownCurve(kRate, c);
    REQUIRE(n == 1063);
    CHECK(c[0] == 1.0f);
    CHECK(c[1] == Catch::Approx(0.72f));
    CHECK(c[2] == Catch::Approx(0.44f));
    CHECK(c[3] == Catch::Approx(0.16f));
    CHECK(c[4] == Catch::Approx(0.16 * std::pow(1e-5, 1.0 / 1059.0)));
    CHECK(c[1061] > 0.0f);
    CHECK(c[1062] == 0.0f);
    for (int k = 1; k < n; ++k)
        CHECK(c[static_cast<std::size_t>(k)] <= c[static_cast<std::size_t>(k - 1)]);
}

TEST_CASE("2000 envelope: a one-shot's release shuts down; a looping END note decays 10 ms later", "[mode2000][ampenv]")
{
    Mode2000AmpEnvelope::Parameters p;
    p.decayMs = 200;
    p.note.frames44 = 44100;
    Ref oneShot(p);
    for (int i = 0; i < 1000; ++i)
        oneShot.next();
    const double level = oneShot.env.level();
    oneShot.env.startRelease();
    CHECK(oneShot.env.stage() == Stage::Shutdown);
    for (int k = 0; k < oneShot.frames; ++k)
    {
        const float v = oneShot.next();
        CHECK(v == static_cast<float>(static_cast<int>(level * 0x3fff * 8)) / (0x3fff * 8) * oneShot.curve[k]);
    }
    CHECK(oneShot.env.complete());

    p.note.frames44 = -1;
    Ref looping(p);
    int held = 0;
    for (int i = 0; i < 1000; ++i)
        held += looping.next() == 1.0f ? 1 : 0; // full level from the 8th frame until released
    CHECK(held == 1000 - 7);
    looping.env.startRelease();
    for (int i = 0; i < 441; ++i)
        CHECK(looping.next() == 1.0f);
    CHECK(looping.env.stage() == Stage::Attack);
    looping.next();
    CHECK(looping.env.stage() == Stage::Decay);
    CHECK(looping.env.forcedStopTicks() == std::max(2, (looping.env.decayMs() + 5) / 10));
}

TEST_CASE("2000 envelope: a finite HOLD is START with the decay from the later of the attack and HOLD",
          "[mode2000][ampenv]")
{
    Mode2000AmpEnvelope::Parameters p;
    p.decayMs = 300;
    p.holdMs = 500;
    p.note.frames44 = -1;
    auto e = configured(p);
    CHECK(e.transitionTicks() == 50);
    CHECK(e.forcedStopTicks() == (500 + e.decayMs() + 5) / 10);
    p.attackMs = 900;
    p.holdMs = 100;
    e = configured(p);
    CHECK(e.transitionTicks() == (e.attackMs() + 5) / 10);
}

TEST_CASE("2000 envelope: render() is next() frame for frame, in any block size and at any rate", "[mode2000][ampenv]")
{
    std::mt19937 rng(20261216);
    const auto pick = [&rng](int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); };
    std::array<int, 4> reached {}; // cases that reached Attack-at-target, Decay, Shutdown, Complete
    int mismatches = 0, skipped = 0, held = 0;
    for (int c = 0; c < 400; ++c)
    {
        const double rate = c % 4 == 3 ? 48000.0 : kRate; // the engine's rate, and the frame-by-frame fallback
        Mode2000AmpEnvelope::Parameters p;
        p.attackMs = pick(0, 9) == 0 ? pick(0, 5000) : pick(0, 200);
        p.decayMs = pick(0, 9) == 0 ? pick(0, 5000) : pick(0, 400);
        p.holdMs = pick(0, 2) == 0 ? pick(0, 300) : -1;
        p.velocity = pick(1, 127);
        p.velocityToLevel = pick(0, 1) * 100;
        p.soundLevel = pick(0, 9) == 0 ? pick(0, 200) : 100;
        p.note.frames44 = pick(0, 3) == 0 ? -1 : pick(0, 30000);
        p.note.pitchStep = pick(0, 2) == 0 ? 0x1000 : pick(0x400, 0x4000);
        p.startEighths = pick(0, 3) == 0 ? pick(0, 0x3fff * 8) : 0;
        const float by = pick(0, 2) == 0 ? 1.0f : static_cast<float>(pick(0, 100)) / 100.0f; // the note's own level
        Mode2000AmpEnvelope a, b;
        std::array<float, Mode2000AmpEnvelope::kShutdownCurveFrames> curve {};
        const int curveFrames = Mode2000AmpEnvelope::shutdownCurve(rate, curve);
        a.configure(p, rate);
        b.configure(p, rate);
        const int frames = pick(1000, 40000);
        const int release = pick(0, 1) == 0 ? pick(0, frames) : -1;
        std::array<float, 64> block {};
        for (int f = 0; f < frames && mismatches < 5;)
        {
            const int n = std::min({pick(1, 64), frames - f, release > f ? release - f : 64});
            // skip() (nothing written: the frames after it check its state) and, where holdsFor() says so, holdFor()
            // with heldGain() stand for render() on some blocks.
            const int way = pick(0, 3);
            const bool skip = way == 0;
            if (skip)
            {
                b.skip(n, curve.data(), curveFrames);
                ++skipped;
            }
            else if (way == 1 && b.holdsFor(n))
            {
                std::fill(block.begin(), block.begin() + n, b.heldGain() * by);
                b.holdFor(n);
                ++held;
            }
            else
                b.render(block.data(), n, curve.data(), curveFrames, by);
            for (int k = 0; k < n; ++k, ++f)
            {
                const float want = a.next(curve.data(), curveFrames) * by;
                if (! skip && block[static_cast<std::size_t>(k)] != want && ++mismatches <= 5)
                    UNSCOPED_INFO("case " << c << " frame " << f << ": " << block[static_cast<std::size_t>(k)]
                                          << " != " << want);
                reached[0] += a.atTarget() ? 1 : 0;
                reached[1] += a.stage() == Stage::Decay ? 1 : 0;
                reached[2] += a.stage() == Stage::Shutdown ? 1 : 0;
            }
            if (f == release)
            {
                a.startRelease();
                b.startRelease();
            }
            if (a.stage() != b.stage() && ++mismatches <= 5)
                UNSCOPED_INFO("case " << c << " frame " << f << ": the stages differ");
        }
        reached[3] += a.complete() ? 1 : 0;
    }
    CHECK(mismatches == 0);
    for (const int count : reached)
        CHECK(count > 100); // every stage was rendered
    CHECK(skipped > 1000);
    CHECK(held > 1000);
}

TEST_CASE("2000 envelope: a ramp's gain is its level over the full scale, at every level", "[mode2000][ampenv][simd]")
{
    // LEVEL 200 and ATTACK 100 climb one eighth a frame: every level a note can reach, in blocks of every size.
    Mode2000AmpEnvelope::Parameters p;
    p.attackMs = Mode2000AmpEnvelope::userCurveMs(100);
    p.holdMs = -1;
    p.soundLevel = 200;
    Ref ref(p);
    constexpr int kFull = 0x7fff * 8;
    std::array<float, 64> g {};
    int level = 0, wrong = 0, first = -1;
    for (int n = 1; level < kFull; n = n % 64 + 1)
    {
        ref.env.render(g.data(), n, ref.curve.data(), ref.frames);
        for (int i = 0; i < n; ++i)
        {
            level = std::min(level + 1, kFull);
            if (g[static_cast<std::size_t>(i)] != static_cast<float>(level) / static_cast<float>(0x3fff * 8) && wrong++ == 0)
                first = level;
        }
    }
    INFO("first wrong level " << first);
    CHECK(wrong == 0);
    CHECK(ref.env.stage() == Stage::Attack);
}

TEST_CASE("2000 envelope: a note played again plays as on a new envelope", "[mode2000][ampenv]")
{
    // A track keeps the plan of its last note for the next one with the same setup. Whatever the last note went
    // through (its end, a release, a HALF restart's level), the next has to start as on an envelope never used.
    std::vector<Mode2000AmpEnvelope::Parameters> setups(1, captured());
    const auto also = [&](auto change) { change(setups.emplace_back(captured())); };
    also([](auto& p) { p.attackMs = 1; });
    also([](auto& p) { p.decayMs = 1; });
    also([](auto& p) { p.holdMs = 0; });
    also([](auto& p) { p.holdMs = 200; });
    also([](auto& p) { p.velocity = 60; });
    also([](auto& p) { p.velocity = 60, p.velocityToAttack = 50; });
    also([](auto& p) { p.velocity = 60, p.velocityToLevel = 50; });
    also([](auto& p) { p.soundLevel = 40; });
    also([](auto& p) { p.note.frames44 = 20000; });
    also([](auto& p) { p.note.pitchStep = 0x2000; });
    std::array<float, Mode2000AmpEnvelope::kShutdownCurveFrames> curve {};
    const int shutdown = Mode2000AmpEnvelope::shutdownCurve(kRate, curve);
    std::mt19937 random(41);
    const auto below = [&](std::size_t n) { return std::uniform_int_distribution<std::size_t>(0, n - 1)(random); };
    Mode2000AmpEnvelope kept;
    std::array<float, 64> g {}, want {};
    std::size_t last = 0;
    int repeats = 0;
    for (int note = 0; note < 1500; ++note)
    {
        const auto pick = below(2) != 0 ? last : below(setups.size());
        repeats += note > 0 && pick == last;
        last = pick;
        auto p = setups[pick];
        p.startEighths = below(3) == 0 ? static_cast<int>(below(0x3fff * 8)) : 0;
        const double rate = below(8) == 0 ? 48000.0 : kRate;
        CAPTURE(note, pick, p.startEighths, rate);
        Mode2000AmpEnvelope fresh;
        kept.configure(p, rate);
        fresh.configure(p, rate);
        CHECK(kept.stage() == fresh.stage());
        CHECK(kept.transitionTicks() == fresh.transitionTicks());
        CHECK(kept.forcedStopTicks() == fresh.forcedStopTicks());
        const auto release = below(3) == 0 ? below(120) : 1000; // some notes end by a release, some on their own
        const auto blocks = below(2) != 0 ? 3 + below(20) : 150 + below(200);
        bool same = true;
        for (std::size_t b = 0; b < blocks && same; ++b)
        {
            if (b == release)
            {
                kept.startRelease();
                fresh.startRelease();
            }
            const int n = 1 + static_cast<int>(below(64));
            kept.render(g.data(), n, curve.data(), shutdown);
            fresh.render(want.data(), n, curve.data(), shutdown);
            same = std::equal(g.begin(), g.begin() + n, want.begin()) && kept.stage() == fresh.stage();
        }
        CHECK(same);
    }
    CHECK(repeats > 500);
}

TEST_CASE("2000 envelope: a block's gains do not depend on where its events cut it", "[mode2000][ampenv][simd]")
{
    // The releases are of notes that are not playing: they only cut the block, so most frames come from the four-frame
    // loops on one lane and from the tail of a cut on the other.
    std::mt19937 random(77);
    const auto below = [&](int n) { return std::uniform_int_distribution<int>(0, n - 1)(random); };
    for (const bool mode2000 : {true, false})
    {
        AmpEnvParams p;
        p.release = 60;
        p.retrigger = true;
        auto whole = envelope(p, mode2000), cut = envelope(p, mode2000);
        const Mode2000Note note {30000, 0x1234};
        std::vector<float> a, b;
        for (int block = 0; block < 3000; ++block)
        {
            if (block % 9 == 0) // FULL and HALF restarts at every level: fades from the old one, the velocity's gain
            {
                auto hit = ampenv_test::hit(below(60), 1 + below(127), below(2) != 0 ? NoteKind::On : NoteKind::Half,
                                            NoteSource::Sequencer);
                whole.trigger(hit, false, mode2000 ? &note : nullptr);
                cut.trigger(hit, false, mode2000 ? &note : nullptr);
            }
            std::array<int, 5> at {};
            for (int& frame : at)
                frame = below(64);
            std::sort(at.begin(), at.end());
            for (const int frame : at)
            {
                engine::notes::NoteEvent off {};
                off.kind = NoteKind::Off;
                off.noteId = 1000000;
                off.frame = static_cast<std::uint8_t>(frame);
                cut.trigger(off, false);
            }
            ampenv_test::render(whole, a, 1);
            ampenv_test::render(cut, b, 1);
        }
        CAPTURE(mode2000);
        REQUIRE(a.size() == b.size());
        const auto wrong = std::mismatch(a.begin(), a.end(), b.begin());
        CHECK(wrong.first == a.end());
        CHECK(*std::max_element(a.begin(), a.end()) > 0.5f);
        CHECK(*std::min_element(a.begin(), a.end()) < 0.1f);
    }
}

TEST_CASE("2000 envelope: a note's times and rates divide as 64-bit integers do", "[mode2000][ampenv]")
{
    const auto rate = [](std::int64_t target, std::int64_t step, std::int64_t ms)
    {
        const std::int64_t under = 0x57db * ms;
        return (target * step + under / 2) / under;
    };
    const auto playable = [](std::int64_t frames, std::int64_t step)
    { return std::min<std::int64_t>((frames * 10 / 441 - 30) * 4096 / step, INT_MAX); };
    std::mt19937 random(2000);
    const auto pick = [&](std::initializer_list<int> edges, int lo, int hi)
    {
        const auto i = std::uniform_int_distribution<std::size_t>(0, 2 * edges.size() - 1)(random);
        return i < edges.size() ? edges.begin()[i] : std::uniform_int_distribution<int>(lo, hi)(random);
    };
    for (int i = 0; i < 200000; ++i)
    {
        const int target = pick({1, 0x3fff, 0x7ffe, 0x7fff}, 1, 0x7fff), step = pick({1, 0x1000, 0xffff}, 1, 0xffff);
        const int ms = pick({1, 5000, 59999, 60000, 60001, INT_MAX}, 1, 200000);
        if (m2k::rateForMs(target, step, ms) != rate(target, step, ms))
            FAIL("rateForMs(" << target << ", " << step << ", " << ms << ")");
        m2k::Setup setup;
        setup.note = {pick({0, 1322, 1323, 1324, 21167999, 21168000, 21168001, INT_MAX}, 0, 60000000), step};
        const auto want = playable(setup.note.frames44, step);
        if (m2k::plan(setup).playableMs != want)
            FAIL("playableMs of " << setup.note.frames44 << " frames at " << step << ": " << want);
    }
}

TEST_CASE("2000 envelope: the bank plays a SAMPLE note's 2000 envelope times LEVEL, frame for frame",
          "[mode2000][ampenv]")
{
    AmpEnvParams p;
    p.attack = 40;
    p.release = 60;
    p.velocity = 100;
    const Mode2000Note note {30000, 0x1000};
    auto env = envelope(p, true);
    env.trigger(ampenv_test::hit(5, 100, NoteKind::On, NoteSource::Sequencer), false, &note);
    const auto g = gains(env, 700); // ≈ 1 s: past the note's end
    Ref ref(fromDriftOs(p, 100, note));
    const float knob = 0.79f;
    int mismatches = 0;
    for (std::size_t i = 0; i < g.size(); ++i)
    {
        const float want = i < 5 ? 0.0f : knob * ref.next();
        if (g[i] != want && ++mismatches < 5)
            UNSCOPED_INFO("frame " << i << ": " << g[i] << " != " << want);
    }
    CHECK(mismatches == 0);
    CHECK(ref.env.complete());
    CHECK(env.finished());
    CHECK(env.stage() == AmpEnvStage::Idle);
}

TEST_CASE("2000 envelope: other notes, and every note with 2000 MODE OFF, play DriftOS's envelope unchanged",
          "[mode2000][ampenv]")
{
    AmpEnvParams p = ampenv_test::envParams(30, 50, 70);
    const Mode2000Note note {20000, 0x1000};
    auto plain = envelope(p, false), noNote = envelope(p, true), off = envelope(p, false);
    plain.trigger(ampenv_test::hit(3), false);
    noNote.trigger(ampenv_test::hit(3), false);
    off.trigger(ampenv_test::hit(3), false, &note);
    const auto a = gains(plain, 400), b = gains(noNote, 400), c = gains(off, 400);
    CHECK(a == b);
    CHECK(a == c);
}

TEST_CASE("2000 envelope: the velocity scales the level by the 2000's linear law", "[mode2000][ampenv]")
{
    AmpEnvParams p;
    const Mode2000Note note {-1, 0x1000};
    auto sensitive = envelope(p, true);
    sensitive.trigger(ampenv_test::hit(0, 64), false, &note);
    CHECK(gains(sensitive, 2).back() == static_cast<float>(8256 * 8) / (0x3fff * 8)); // target 8256 at velocity 64
    p.velocitySensitive = false;
    auto flat = envelope(p, true);
    flat.trigger(ampenv_test::hit(0, 64), false, &note);
    CHECK(gains(flat, 2).back() == 1.0f);
}

TEST_CASE("2000 envelope: a GATE release decays a looping note, shuts down a one-shot; kill still kills",
          "[mode2000][ampenv]")
{
    AmpEnvParams p;
    p.release = 70;
    const Mode2000Note loop {-1, 0x1000}, oneShot {88200, 0x1000};

    auto looping = envelope(p, true);
    looping.trigger(ampenv_test::hit(0), true, &loop);
    gains(looping, 10);
    looping.release(0);
    gains(looping, 8); // 10 ms after the release: the decay
    CHECK(looping.stage() == AmpEnvStage::Release);
    CHECK(looping.currentGain() < 1.0f);
    CHECK(looping.currentGain() > 0.5f);

    auto shot = envelope(p, true);
    shot.trigger(ampenv_test::hit(0), true, &oneShot);
    gains(shot, 10);
    shot.release(0);
    const auto tail = gains(shot, 17); // the 1063-frame shutdown
    CHECK(tail[3] == Catch::Approx(0.16f));
    CHECK(shot.finished());

    auto killed = envelope(p, true);
    killed.trigger(ampenv_test::hit(0), false, &oneShot);
    gains(killed, 10);
    killed.kill(0);
    const auto k = gains(killed, 2);
    CHECK(k[63] == 0.0f);
    CHECK(killed.finished());
}

TEST_CASE("2000 envelope: a SAMPLE track plays it, its end and pitch taken from the region", "[mode2000][notes]")
{
    using notetest::Rig;
    voicetest::TestBuffer buf(notetest::dc(44100));
    const auto play = [&](float cents, bool loop, bool mode2000, int blocks)
    {
        auto r = notetest::makeRig();
        r->sources.setMode2000(mode2000);
        r->src(0).setSample(buf.get());
        engine::voice::PlaybackParams pp;
        pp.pitchCents = cents;
        pp.region.loop = loop;
        r->src(0).setPlayback(pp);
        REQUIRE(r->router.push(Rig::event(0, NoteKind::On, 0)));
        r->blocks(blocks);
        return r->history[0];
    };
    const auto compare = [](const std::vector<float>& out, Mode2000Note note, std::size_t frames)
    {
        Mode2000AmpEnvelope::Parameters q;
        q.note = note;
        Ref ref(q); // ATTACK 0, RELEASE 0, HOLD INFINITY: END with no decay
        int mismatches = 0;
        for (std::size_t i = 0; i < frames; ++i)
            if (out[i] != 0.5f * ref.next() && ++mismatches < 5)
                UNSCOPED_INFO("frame " << i << ": " << out[i]);
        CHECK(mismatches == 0);
    };

    const auto unity = play(0.0f, false, true, 700);
    compare(unity, {44100, 0x1000}, unity.size()); // the shutdown starts 30 ms before the end: 97 ticks
    CHECK(unity[42776] == 0.5f);
    CHECK(unity[42778] < 0.5f);
    CHECK(unity[43900] == 0.0f);

    const auto octave = play(1200.0f, false, true, 345);
    compare(octave, {44100, 0x2000}, 22000); // the voice reaches the end at 22050
    CHECK(octave[21608] == 0.5f);
    CHECK(octave[21610] < 0.5f);

    CHECK(play(1204.0f, false, true, 345) == octave); // the track TUNE control stops at +120
    CHECK(play(714.0f, false, true, 450) == play(710.0f, false, true, 450));
    // A DC signal can hide an adjacent TUNE setting when both stop on the same 10 ms tick.
    // Measure a pitched waveform separately, including an off-grid value in Drift.
    voicetest::TestBuffer tone(voicetest::sine(44100, 440.0));
    const auto heard = [&](float cents, bool mode2000)
    {
        auto r = notetest::makeRig();
        r->sources.setMode2000(mode2000);
        r->src(0).setSample(tone.get());
        engine::voice::PlaybackParams pp;
        pp.pitchCents = cents;
        r->src(0).setPlayback(pp);
        REQUIRE(r->router.push(Rig::event(0, NoteKind::On, 0)));
        r->blocks(350);
        return voicetest::frequency(r->history[0], 64, r->history[0].size());
    };
    CHECK(heard(714.0f, true) == Catch::Approx(440.0 * std::exp2(710.0 / 1200.0)).margin(0.1));
    CHECK(heard(716.0f, true) == Catch::Approx(440.0 * std::exp2(720.0 / 1200.0)).margin(0.1));
    CHECK(heard(716.0f, false) == Catch::Approx(440.0 * std::exp2(716.0 / 1200.0)).margin(0.1));

    const auto looped = play(0.0f, true, true, 1000);
    CHECK(looped[60000] == 0.5f); // no end: it plays on

    const auto off = play(0.0f, false, false, 700);
    CHECK(off[43900] == 0.5f); // 2000 MODE OFF: the whole sample
}

// The screens draw the 2000 envelope from the shared law (model/Mode2000Envelope.h: levelAfter, stages, corners). A
// held note from many random setups, frame by frame against the engine: the same levels, the stages met where the
// engine meets them, and straight lines between the corners (but for the shutdown's tail).
TEST_CASE("2000 envelope: the screens' law is the engine's level, stage for stage and frame for frame",
          "[mode2000][ampenv]")
{
    std::mt19937 rng(20261217u);
    const auto pick = [&](int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); };
    std::array<float, Mode2000AmpEnvelope::kShutdownCurveFrames> curve {};
    const int curveFrames = Mode2000AmpEnvelope::shutdownCurve(kRate, curve);
    constexpr double kScale = m2k::kFullScaleTarget * 8.0;
    constexpr std::int64_t kMaxFrames = 120000;
    int mismatches = 0, kinds[4] = {}, checkedBends = 0;
    for (int c = 0; c < 300; ++c)
    {
        m2k::Setup s;
        s.attackMs = pick(0, 3) == 0 ? 0 : pick(1, 1500);
        s.decayMs = pick(0, 3) == 0 ? 0 : pick(1, 1500);
        s.holdMs = pick(0, 1) == 0 ? -1 : pick(0, 800);
        s.velocity = pick(1, 127);
        s.velocityToLevel = pick(0, 100);
        s.velocityToAttack = pick(0, 100);
        const int length = pick(0, 4); // a loop, a sample too short to play (most of 0–1500 frames), a one-shot
        s.note.frames44 = length == 0 ? -1 : length == 1 ? pick(0, 1500) : pick(0, 90000);
        s.note.pitchStep = pick(0, 1) == 0 ? m2k::kUnityPitch : pick(0x800, 0x2000);
        const auto plan = m2k::plan(s);
        ++kinds[plan.silent() ? 3 : s.holdMs >= 0 ? 0 : s.note.frames44 >= 0 ? 1 : 2];

        Mode2000AmpEnvelope::Parameters q;
        q.attackMs = s.attackMs;
        q.decayMs = s.decayMs;
        q.holdMs = s.holdMs;
        q.velocity = s.velocity;
        q.velocityToLevel = s.velocityToLevel;
        q.velocityToAttack = s.velocityToAttack;
        q.note = s.note;
        Mode2000AmpEnvelope e;
        e.configure(q, kRate);
        CHECK(e.target() == plan.target);
        CHECK(e.attackRate() == plan.attackRate);
        CHECK(e.decayRate() == plan.decayRate);
        CHECK(e.transitionTicks() == plan.transitionTicks);
        CHECK(e.forcedStopTicks() == plan.forcedStopTicks);

        std::int64_t bends[m2k::kMaxCorners];
        const int n = m2k::corners(plan, bends);
        const auto st = m2k::stages(plan);
        const std::int64_t frames = std::min(kMaxFrames, (n > 0 ? bends[n - 1] : 0) + 2000);
        std::int64_t attackEnd = -1, decayStart = -1, decayEnd = -1;
        for (std::int64_t f = 0; f < frames; ++f)
        {
            const bool wasAttack = e.stage() == Stage::Attack && ! e.atTarget();
            const float got = e.next(curve.data(), curveFrames);
            const double want = m2k::levelAfter(plan, f + 1);
            if (std::abs(static_cast<double>(got) - want) > 1e-6 && ++mismatches <= 5)
                UNSCOPED_INFO("case " << c << " frame " << f << ": " << got << " != " << want);
            // The engine's stages, in levelAfter's frame counts.
            if (attackEnd < 0 && wasAttack && (e.atTarget() || e.stage() != Stage::Attack))
                attackEnd = e.atTarget() ? f + 1 : f;
            if (decayStart < 0 && e.stage() != Stage::Attack && e.stage() != Stage::Complete)
                decayStart = f;
            if (decayEnd < 0 && decayStart >= 0 && (e.stage() == Stage::Shutdown || e.level() == 0.0))
                decayEnd = e.stage() == Stage::Shutdown ? f : f + 1;
        }
        if (frames < kMaxFrames && ! plan.silent())
        {
            CHECK(st.attackEnd == attackEnd);
            CHECK(st.decayStart == decayStart);
            CHECK(st.decayEnd == decayEnd);
        }
        // Straight lines between the corners (from 0), to within one rate step; the shutdown's tail is the last span.
        const bool stops = plan.forcedStopTicks != m2k::kNoTick;
        std::int64_t from = 0;
        const double step = (std::max(plan.attackRate, plan.decayRate) + 1) / kScale;
        for (int i = 0; i < n - (stops ? 1 : 0); ++i)
        {
            const std::int64_t to = bends[i], mid = (from + to) / 2;
            const double a = m2k::levelAfter(plan, from), b = m2k::levelAfter(plan, to);
            const double line = to > from ? a + (b - a) * static_cast<double>(mid - from) / (to - from) : a;
            if (std::abs(m2k::levelAfter(plan, mid) - line) > step + 1e-9 && ++mismatches <= 5)
                UNSCOPED_INFO("case " << c << " bends between " << from << " and " << to);
            ++checkedBends;
            from = to;
        }
        if (stops && n > 0)
            CHECK(m2k::levelAfter(plan, bends[n - 1]) == 0.0);
    }
    CHECK(mismatches == 0);
    CHECK(checkedBends > 300);
    for (const int count : kinds)
        CHECK(count > 20); // START, END on a one-shot, END on a loop, silent notes
}

// The knobs as the 2000's own parameters (the owner's choice, 2026-12-16): ATTACK and RELEASE are its 0–100 ATTACK and
// DECAY over the knob's travel, through its curve (v² + 1) / 2 ms; HOLD is its DECAY MODE, INFINITY END, else START.
TEST_CASE("2000 envelope: the knobs are the 2000's ATTACK, DECAY 0-100 and DECAY MODE (knobValue, stageMs)",
          "[mode2000][ampenv]")
{
    using model::ampenv::EnvStage;
    constexpr auto inf = model::ampenv::kInfinityIndex;
    int last = -1, reached = 0;
    for (int i = 0; i <= 127; ++i) // every 0–100 value, in order, none skipped
    {
        const auto index = static_cast<std::uint8_t>(i);
        const int v = m2k::knobValue(EnvStage::Attack, index);
        CHECK(v == m2k::knobValue(EnvStage::Release, index));
        CHECK(v == static_cast<int>(std::lround(i * 100.0 / 127.0)));
        CHECK((v == last || v == last + 1));
        reached += v != last;
        last = v;
        CHECK(m2k::stageMs(EnvStage::Attack, index) == (v * v + 1) / 2);
        CHECK(m2k::stageMs(EnvStage::Release, index) == (v * v + 1) / 2);
        CHECK(m2k::stageMs(EnvStage::Hold, index) == 0); // START
        CHECK(m2k::knobValue(EnvStage::Hold, index) == 0);
    }
    CHECK(reached == 101);
    // Hand values: the knob's ends, the docs' example and INFINITY.
    CHECK(m2k::knobValue(EnvStage::Attack, 0) == 0);
    CHECK(m2k::knobValue(EnvStage::Attack, 1) == 1);
    CHECK(m2k::knobValue(EnvStage::Attack, 57) == 45);
    CHECK(m2k::knobValue(EnvStage::Attack, 64) == 50);
    CHECK(m2k::knobValue(EnvStage::Attack, 127) == 100);
    CHECK(m2k::knobValue(EnvStage::Attack, inf) == 100); // ATTACK has no INFINITY: its top
    CHECK(m2k::knobValue(EnvStage::Release, inf) == 100);
    CHECK(m2k::stageMs(EnvStage::Attack, 0) == 0);
    CHECK(m2k::stageMs(EnvStage::Release, 0) == 0); // the 2000's DECAY 0, not a declick
    CHECK(m2k::stageMs(EnvStage::Attack, 57) == 1013);
    CHECK(m2k::stageMs(EnvStage::Release, 127) == 5000);
    CHECK(m2k::stageMs(EnvStage::Release, inf) == 5000);
    CHECK(m2k::stageMs(EnvStage::Hold, inf) == -1); // END
    // What the ramps take at full velocity and unity pitch (the captions): the 2000's rates are whole steps, so from
    // 64 up every value takes the slowest ramp, 2.98 s.
    const auto rampMs = [](int value)
    {
        m2k::Setup s;
        s.attackMs = m2k::userCurveMs(value);
        return m2k::plan(s).attackMs;
    };
    CHECK(rampMs(45) == 992);
    CHECK(rampMs(50) == 1489);
    CHECK(rampMs(63) == 1489);
    CHECK(rampMs(64) == 2978);
    CHECK(rampMs(100) == 2978);
}

// SYNC and a stock project's timing are DriftOS's time laws: in 2000 MODE the knobs are the 2000's values, so a note
// plays the same with either.
TEST_CASE("2000 envelope: SYNC and stock timing do not change a 2000 note", "[mode2000][ampenv]")
{
    const Mode2000Note note {30000, 0x1000};
    const auto play = [&](bool sync, bool stockTiming, std::uint8_t hold)
    {
        AmpEnvParams p;
        p.attack = 20;
        p.release = 40;
        p.hold = hold;
        p.sync = sync;
        p.stockTiming = stockTiming;
        auto env = envelope(p, true);
        env.trigger(ampenv_test::hit(0, 127, NoteKind::On, NoteSource::Sequencer), false, &note);
        return gains(env, 300);
    };
    for (const std::uint8_t hold : {std::uint8_t {0}, std::uint8_t {77}, model::ampenv::kInfinityIndex})
    {
        const auto plain = play(false, false, hold);
        CHECK(play(true, false, hold) == plain);
        CHECK(play(false, true, hold) == plain);
        CHECK(play(true, true, hold) == plain);
    }
    CHECK(play(false, false, 0) == play(false, false, 77)); // every finite HOLD is START
    CHECK(play(false, false, 0) != play(false, false, model::ampenv::kInfinityIndex));
}

// BYPASS (review, 2026-12-16): under BYPASS a 2000 note's envelope keeps time, and BYPASS off fades back into it where
// it now is, over the bypass ramp (2 ms), as DriftOS's own notes resume by their age. Before, BYPASS off held the
// peak for the rest of the note.
TEST_CASE("2000 envelope: BYPASS keeps the envelope's time; BYPASS off fades back into it where it now is",
          "[mode2000][ampenv]")
{
    AmpEnvParams p;
    p.release = 28; // DECAY 22, 242 ms: END decays from tick 72 (31752 frames) to 42674, the shutdown at 42777
    p.velocity = 100;
    const Mode2000Note note {44100, 0x1000};
    const float knob = 0.79f;
    constexpr int kBlocks = 720; // past the shutdown's end (43840)
    std::vector<float> want;
    Ref ref(fromDriftOs(p, 127, note));
    for (int i = 0; i < kBlocks * 64; ++i)
        want.push_back(knob * ref.next());
    const auto afterOff = [&](std::vector<float>& g, int offBlock)
    {
        int mismatches = 0;
        float steepest = 0.0f;
        for (std::size_t i = static_cast<std::size_t>(offBlock) * 64; i < g.size(); ++i)
        {
            steepest = std::max(steepest, std::fabs(g[i] - g[i - 1]));
            if (i >= static_cast<std::size_t>(offBlock + 2) * 64 && g[i] != want[i] && ++mismatches < 4)
                UNSCOPED_INFO("frame " << i << ": " << g[i] << " != " << want[i]);
        }
        CHECK(mismatches == 0);
        return steepest;
    };
    for (const int onBlock : {100, 0}) // a flip mid-note, and a note started bypassed
    {
        CAPTURE(onBlock);
        auto q = p;
        q.bypass = onBlock == 0;
        auto env = envelope(q, true);
        env.trigger(ampenv_test::hit(0), false, &note);
        std::vector<float> g;
        ampenv_test::render(env, g, std::max(onBlock, 1));
        q.bypass = true;
        env.setParams(q, 120.0);
        ampenv_test::render(env, g, 400 - std::max(onBlock, 1)); // bypassed to frame 25600
        CHECK(env.stage() == AmpEnvStage::Bypass);
        CHECK(g.back() == 1.0f);
        q.bypass = false;
        env.setParams(q, 120.0);
        ampenv_test::render(env, g, kBlocks - 400);
        CHECK(afterOff(g, 400) <= (1.0f - knob) / 80.0f); // the 2 ms fade from unity, no step
        CHECK(g[32700] < g[32600]);                          // and the decay at the note's own time
        CHECK(env.finished());
    }
    // BYPASS off after the envelope has ended under it: out over the ramp.
    auto q = p;
    q.bypass = true;
    auto env = envelope(q, true);
    env.trigger(ampenv_test::hit(0), false, &note);
    std::vector<float> g;
    ampenv_test::render(env, g, kBlocks);
    q.bypass = false;
    env.setParams(q, 120.0);
    ampenv_test::render(env, g, 3);
    CHECK(g[static_cast<std::size_t>(kBlocks) * 64] > 0.9f);
    CHECK(g.back() == 0.0f);
    CHECK(env.finished());
}

// Restarts (review, 2026-12-16): a FULL restart of a sounding note and a HALF restart to a lower level fade from the
// current level into the new envelope over DriftOS's 32-frame declick; before, they stepped down in one frame. A HALF
// restart below its new target continues from its level, exactly as VMPC's.
TEST_CASE("2000 envelope: a restart never steps down; a HALF restart upward continues exactly", "[mode2000][ampenv]")
{
    AmpEnvParams p;
    p.release = 70;
    p.retrigger = true; // HALF restarts the envelope only with RETRIGGER (ENV-007)
    const Mode2000Note note {44100, 0x1000};
    const float knob = 1.0f;
    const auto from = [&](int velocity, NoteKind kind, int second)
    {
        auto env = envelope(p, true);
        env.trigger(ampenv_test::hit(0, velocity), false, &note);
        std::vector<float> g;
        ampenv_test::render(env, g, 10); // at its target
        env.trigger(ampenv_test::hit(0, second, kind, NoteSource::Sequencer), false, &note);
        std::vector<float> after;
        ampenv_test::render(env, after, 4);
        return std::pair {g.back(), after};
    };
    const auto steepest = [](float level, const std::vector<float>& g, int frames)
    {
        float s = std::fabs(g[0] - level);
        for (int i = 1; i < frames; ++i)
            s = std::max(s, std::fabs(g[static_cast<std::size_t>(i)] - g[static_cast<std::size_t>(i - 1)]));
        return s;
    };

    // FULL: the new note's attack starts from 0 (8 frames at ATTACK 0); the output stays near the old level.
    {
        const auto [level, g] = from(127, NoteKind::On, 127);
        CHECK(level == knob);
        CHECK(*std::min_element(g.begin(), g.begin() + 32) > 0.85f * knob);
        Ref fresh(fromDriftOs(p, 127, note));
        for (std::size_t i = 0; i < g.size(); ++i)
        {
            const float w = knob * fresh.next();
            if (i >= 32)
                CHECK(g[i] == w);
        }
    }
    // HALF to velocity 40: target ((12700 − 87 · 100) / 100 · 100 << 16) / 50801 = 5160 of 0x3fff, reached in a
    // 32-frame fade, not one frame.
    {
        const auto [level, g] = from(127, NoteKind::Half, 40);
        const float target = knob * static_cast<float>(5160 * 8) / (0x3fff * 8);
        CHECK(steepest(level, g, 40) <= (level - target) / 32.0f * 1.01f);
        CHECK(g[31] == target);
        CHECK(g.back() == target);
    }
    // HALF from velocity 40 to 127: the attack from its level, as VMPC's (no fade).
    {
        const auto [level, g] = from(40, NoteKind::Half, 127);
        CHECK(level == knob * static_cast<float>(5160 * 8) / (0x3fff * 8));
        auto q = fromDriftOs(p, 127, note);
        q.startEighths = 5160 * 8;
        Ref up(q);
        for (std::size_t i = 0; i < 64; ++i)
            CHECK(g[i] == knob * up.next());
    }
}

TEST_CASE("2000 envelope: with RETRIGGER off a ratchet's repeat goes on from its level; so does a live loop's pass",
          "[mode2000][ampenv]")
{
    // A ratchet's repeat starts the sample again. With RETRIGGER off the 2000 envelope starts over from the level it
    // has reached, without a new attack, and its END timers follow the repeat: the repeat plays to its own end. A live
    // loop's pass (NoteEvent::loopRestart) does the same; an ordinary FULL restart starts a new attack from 0.
    AmpEnvParams p;
    p.attack = 18; // ATTACK 14, 98 ms: a 99 ms ramp
    p.retrigger = false;
    const Mode2000Note note {13230, 0x1000}; // a 300 ms one-shot, END, RELEASE 0: its stop on tick 27 (11907 frames)
    const float knob = 1.0f;
    const auto play = [&](engine::notes::NoteEvent second)
    {
        auto env = envelope(p, true);
        env.trigger(ampenv_test::hit(0, 127, NoteKind::On, NoteSource::Sequencer), false, &note);
        std::vector<float> g;
        ampenv_test::render(env, g, 150); // 9600 frames: past the attack, at the target
        env.trigger(second, false, &note);
        std::vector<float> after;
        ampenv_test::render(env, after, 300);
        return std::pair {g.back(), after};
    };
    auto q = fromDriftOs(p, 127, note);
    q.startEighths = 0x3fff * 8; // the level it had: its target
    const auto continues = [&](const std::vector<float>& g)
    {
        Ref ref(q);
        int mismatches = 0;
        for (std::size_t i = 0; i < g.size(); ++i)
            if (g[i] != knob * ref.next() && ++mismatches < 5)
                UNSCOPED_INFO("frame " << i << ": " << g[i]);
        CHECK(mismatches == 0);
        CHECK(g[11907 - 9600 + 100] == knob); // past the first hit's stop: still at its level
        CHECK(ref.env.complete());
    };

    const auto [level, repeat] = play(ampenv_test::hit(0, 127, NoteKind::On, NoteSource::Retrigger));
    CHECK(level == knob);
    continues(repeat);

    auto pass = ampenv_test::hit(0, 127, NoteKind::On, NoteSource::Sequencer);
    pass.loopRestart = true;
    continues(play(pass).second);

    const auto full = play(ampenv_test::hit(0, 127, NoteKind::On, NoteSource::Sequencer)).second;
    CHECK(*std::min_element(full.begin(), full.begin() + 64) < 0.05f * knob); // a new attack from 0

    p.retrigger = true; // with RETRIGGER the repeat is a new note, as a FULL restart
    const auto retriggered = play(ampenv_test::hit(0, 127, NoteKind::On, NoteSource::Retrigger)).second;
    CHECK(*std::min_element(retriggered.begin(), retriggered.begin() + 64) < 0.05f * knob);
}

TEST_CASE("2000 envelope: a SAMPLE track's HALF restart runs at the note's pitch", "[mode2000][notes]")
{
    // START (HOLD 0) on a loop, RELEASE 90: after the HALF step (at its target: the decay starts 20 ms after the
    // note) the note stops where a 2000 note at its pitch stops, which an octave up is sooner.
    using notetest::Rig;
    voicetest::TestBuffer buf(notetest::dc(44100));
    AmpEnvParams p;
    p.hold = 0;
    p.release = 90;
    p.retrigger = true; // HALF restarts the envelope only with RETRIGGER (ENV-007)
    const auto law = [&](std::int32_t step) // the first silent frame of a 2000 note at that pitch
    {
        auto q = fromDriftOs(p, 127, {-1, step});
        q.startEighths = 0x3fff * 8;
        Ref ref(q);
        int f = 0;
        while (ref.next() != 0.0f && f < 1000000)
            ++f;
        return f;
    };
    const auto silentAfterHalf = [&](float cents, int frames)
    {
        auto r = notetest::makeRig();
        r->sources.setMode2000(true);
        r->src(0).setSample(buf.get());
        r->env(0, p);
        engine::voice::PlaybackParams pp;
        pp.pitchCents = cents;
        pp.region.loop = true;
        r->src(0).setPlayback(pp);
        REQUIRE(r->router.push(Rig::event(0, NoteKind::On, 0)));
        r->blocks(1); // at its target
        REQUIRE(r->router.push(Rig::event(0, NoteKind::Half, 0)));
        r->blocks(frames / 64 + 40);
        const auto& h = r->history[0];
        const auto from = h.begin() + 64;
        const auto at = std::find(from, h.end(), 0.0f);
        REQUIRE(at != h.end());
        return static_cast<int>(at - from);
    };
    const int unity = law(0x1000), octave = law(0x2000);
    CAPTURE(unity, octave);
    REQUIRE(unity < 1000000);
    CHECK(octave < unity * 7 / 10);
    CHECK(silentAfterHalf(0.0f, unity) == unity);
    CHECK(silentAfterHalf(1200.0f, unity) == octave);
}

TEST_CASE("2000 envelope: each SAMPLE note runs at its own pitch, whatever pitch came before", "[mode2000][notes]")
{
    // START (HOLD 0) on a loop: the note decays from its start and stops sooner the higher it plays. A track keeps the
    // last note's pitch step for the next note at that pitch.
    using notetest::Rig;
    voicetest::TestBuffer buf(notetest::dc(44100));
    AmpEnvParams p;
    p.hold = 0;
    p.release = 60;
    const auto make = [&]
    {
        auto r = notetest::makeRig();
        r->sources.setMode2000(true);
        r->src(0).setSample(buf.get());
        r->env(0, p);
        return r;
    };
    const auto lasts = [](Rig& r, float cents) // from the note's first frame to its first silent one
    {
        engine::voice::PlaybackParams pp;
        pp.pitchCents = cents;
        pp.region.loop = true;
        r.src(0).setPlayback(pp);
        const auto from = static_cast<std::ptrdiff_t>(r.history[0].size());
        REQUIRE(r.router.push(Rig::event(0, NoteKind::On, 0)));
        r.blocks(1500);
        const auto& h = r.history[0];
        const auto at = std::find(h.begin() + from, h.end(), 0.0f);
        REQUIRE(at != h.end());
        return static_cast<int>(at - h.begin() - from);
    };
    auto track = make();
    const int unity = lasts(*make(), 0.0f);
    for (const float cents : {0.0f, 1200.0f, 1200.0f, -700.0f, 0.0f, 300.0f})
    {
        CAPTURE(cents);
        const int fresh = lasts(*make(), cents);
        CHECK(lasts(*track, cents) == fresh);
        if (cents == 1200.0f)
            CHECK(fresh < unity * 7 / 10); // the pitch does change how long a note lasts
    }
}

TEST_CASE("2000 envelope: a SAMPLE note's pitch is bounded as the voice bounds it, ±48 semitones", "[mode2000][notes]")
{
    // TUNE −120 (clamped from −24 st) and a MIDI note 48 semitones down: the voice plays at −48 (16 times slower), so a 0.1 s one-shot lasts
    // 1.6 s and its END stops on tick 112 (49392 frames), not where −60 semitones would put it, past the sample's end.
    using notetest::Rig;
    voicetest::TestBuffer buf(notetest::dc(4410));
    auto r = notetest::makeRig();
    r->sources.setMode2000(true);
    r->src(0).setSample(buf.get());
    engine::voice::PlaybackParams pp;
    pp.pitchCents = -2400.0f;
    r->src(0).setPlayback(pp);
    auto e = Rig::event(0, NoteKind::On, 0);
    e.semitones = -48;
    REQUIRE(r->router.push(e));
    r->blocks(1000);
    const auto& h = r->history[0];
    CHECK(h[40000] == 0.5f);
    CHECK(h[49300] == 0.5f);
    CHECK(h[51000] == 0.0f);
}

TEST_CASE("2000 envelope: a timer too far to reach never fires", "[mode2000][ampenv]")
{
    // pitch step 1 (the law's lowest): the playable time and its ticks are at their largest. The forced stop must not
    // wrap round to frame 0: the note plays its attack and holds.
    Mode2000AmpEnvelope::Parameters q;
    q.note = {44100 * 60, 1};
    auto e = configured(q);
    REQUIRE(e.forcedStopTicks() > 2434789);
    std::array<float, Mode2000AmpEnvelope::kShutdownCurveFrames> curve {};
    const int curveFrames = Mode2000AmpEnvelope::shutdownCurve(kRate, curve);
    std::vector<float> g(4096);
    e.render(g.data(), static_cast<int>(g.size()), curve.data(), curveFrames);
    CHECK(e.stage() == Stage::Attack);
    CHECK(g.back() == 1.0f);
    auto f = configured(q); // next(), frame by frame, checks the timers on every frame
    for (auto& x : g)
        x = f.next(curve.data(), curveFrames);
    CHECK(f.stage() == Stage::Attack);
    CHECK(g.back() == 1.0f);

    // A one-shot of 655.38 s: its stop on tick 65535 would read as "no timer" (kNoTick); it fires a tick later.
    q.note = {28902258, 0x1000};
    e = configured(q);
    CHECK(e.playableMs() == 655350);
    CHECK(e.forcedStopTicks() == 65536);
    CHECK(e.transitionTicks() == 65536);
}

TEST_CASE("2000 envelope: velocity depths, level and a single decay on a SAMPLE hit", "[mode2000][ampenv]")
{
    AmpEnvParams p;
    using engine::mod::AmpEnvField;
    CHECK(engine::mod::applyParam(p, AmpEnvField::VelocityToAttack, 50));
    CHECK(engine::mod::applyParam(p, AmpEnvField::VelocityToLevel, 0));
    p.velocity = 64; // LEVEL 50
    p.decay = 1;     // Drift's extra decay must not cut the 2000 envelope short
    const Mode2000Note note {-1, 0x1000};
    const auto play = [&](int velocity)
    {
        auto env = envelope(p, true);
        env.trigger(ampenv_test::hit(0, velocity), false, &note);
        return gains(env, 400);
    };
    const auto soft = play(64);
    const auto hard = play(127);
    // At velocity 64 the added attack is curve(64 * 50 / 127) = curve(25) = 313 ms.
    Mode2000AmpEnvelope::Parameters q;
    q.attackMs = 313;
    Ref ref(q);
    int mismatches = 0;
    for (const float sample : soft)
        mismatches += sample != 0.5f * ref.next();
    CHECK(mismatches == 0);
    CHECK(soft[7] < 0.01f);
    CHECK(hard[7] == 0.5f);
    CHECK(soft.back() == hard.back());
    CHECK(soft.back() == 0.5f);
    p.velocityToLevel = 50;
    const auto scaled = play(64);
    CHECK(scaled.back() > 0.37f);
    CHECK(scaled.back() < 0.38f);
    p.velocitySensitive = false;
    CHECK(play(64) == hard);
}

TEST_CASE("2000 TUNE: off-grid roots still light the played SCALE pad on full and half hits", "[mode2000][notes]")
{
    auto r = notetest::makeRig();
    voicetest::TestBuffer buf(notetest::dc(44100));
    r->sources.setMode2000(true);
    r->src(0).setSample(buf.get());
    engine::voice::PlaybackParams pp;
    pp.pitchCents = 714.0f;
    r->src(0).setPlayback(pp);
    constexpr std::array<std::int8_t, 3> pads {0, 2, 4};
    for (auto kind : {NoteKind::On, NoteKind::Half})
    {
        auto e = notetest::Rig::event(0, kind, 0);
        e.semitones = 2;
        r->src(0).beginScalePadHits(pads);
        REQUIRE(r->router.push(e));
        r->block();
        CHECK(r->src(0).endScalePadHits() == 2);
    }
}

TEST_CASE("2000 envelope: the trigger uses the playback block's tempo and pitch override", "[mode2000][notes]")
{
    using engine::voice::StretchMode;
    const voicetest::TestBuffer buf(notetest::dc(44100));
    const auto play = [&](StretchMode stretch, float cents, double tempo, bool motion = false)
    {
        auto r = notetest::makeRig();
        r->sources.setMode2000(true);
        auto& src = r->src(0);
        src.setSample(buf.get());
        engine::voice::PlaybackParams pp;
        pp.pitchCents = cents;
        pp.region.loop = true;
        pp.stretch = stretch;
        pp.sourceBpm = 120.0f;
        src.setPlayback(pp);
        AmpEnvParams env;
        env.attack = 28;
        r->env(0, env);
        src.push(notetest::Rig::event(0, NoteKind::On, 0));
        // The engine installs these after routing events, before rendering the same block.
        src.voice().setTempo(tempo, 120.0f);
        if (motion)
            src.voice().setPitchModulation({.override01 = 0.75f, .hasOverride = true});
        r->blocks(32);
        return r->history[0];
    };
    const auto slow = play(StretchMode::Off, -1200, 120);
    const auto fast = play(StretchMode::Off, 1200, 120);
    REQUIRE(slow != fast);
    CHECK(play(StretchMode::Resample, 1200, 60) == slow);
    CHECK(play(StretchMode::Resample, -1200, 240) == fast);
    CHECK(play(StretchMode::Off, 0, 120, true) == fast);
}
