// TIME STRETCH WAVE (engine/voice/wave/WaveTable.h, played by engine/voice/ResynthStage.h): the table's frames, its
// band-limited levels and DC; the oscillator's pitch (a 256-frame cycle at the sample's rate / 256 Hz), POSITION,
// MORPH, SCAN, DETUNE and TONE; the voice plays a WAVE note from its track's table, silent without one, through LOOP,
// REVERSE and the region's end; step locks and modulation reach the knobs. Every voice call runs on a
// real-time-marked thread. The oscillator's vector loops (wavek::vector, NEON on the unit) give the bits of their
// scalar references for every block length, table size, phase step and ramp.
#include "engine/notes/NoteEvent.h"
#include "engine/voice/wave/WaveTable.h"
#include "unit/engine/VoiceHarness.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <random>
#include <vector>

using namespace voicetest;
using engine::voice::PlaybackParams;
using engine::voice::StretchMode;
using engine::voice::TrackVoice;
namespace wave = engine::voice::wave;

namespace
{
// `cycles` frames of `len` frames each: frame f is a sine of harmonic f + 1 (so every frame sounds different).
std::vector<float> cycles(int frames, int len, float dc = 0.0f)
{
    std::vector<float> v(static_cast<std::size_t>(frames * len));
    for (int f = 0; f < frames; ++f)
        for (int i = 0; i < len; ++i)
            v[static_cast<std::size_t>(f * len + i)] =
                dc + 0.5f * static_cast<float>(std::sin(2.0 * std::numbers::pi * (f + 1) * i / len));
    return v;
}

std::vector<float> saw(int len)
{
    std::vector<float> v(static_cast<std::size_t>(len));
    for (int i = 0; i < len; ++i)
        v[static_cast<std::size_t>(i)] = 2.0f * static_cast<float>(i) / static_cast<float>(len) - 1.0f;
    return v;
}

double rms(const std::vector<float>& x, std::size_t from, std::size_t to)
{
    double s = 0.0;
    for (std::size_t i = from; i < to && i < x.size(); ++i)
    {
        const auto v = static_cast<double>(x[i]);
        s += v * v;
    }
    return to > from ? std::sqrt(s / static_cast<double>(to - from)) : 0.0;
}

double diff(const std::vector<float>& a, const std::vector<float>& b, std::size_t from)
{
    double d = 0.0;
    for (std::size_t i = from; i < a.size() && i < b.size(); ++i)
        d += std::fabs(static_cast<double>(a[i]) - static_cast<double>(b[i]));
    return d / static_cast<double>(a.size() - from);
}

bool finite(const std::vector<float>& x)
{
    return std::all_of(x.begin(), x.end(), [](float v) { return std::isfinite(v); });
}

// The oscillator alone: `blocks` blocks of one note into L / R.
struct Osc
{
    std::vector<float> l, r;
};
Osc play(const wave::WaveTable& t, wave::Knobs k, int blocks, float cps = 1.0f)
{
    wave::WaveOsc osc;
    osc.reset();
    Osc o;
    o.l.assign(static_cast<std::size_t>(blocks * kBlockFrames), 0.0f);
    o.r = o.l;
    for (int b = 0; b < blocks; ++b)
        osc.render(t, k, cps, static_cast<float>(kRate), &o.l[static_cast<std::size_t>(b * kBlockFrames)],
                   &o.r[static_cast<std::size_t>(b * kBlockFrames)], kBlockFrames);
    return o;
}

PlaybackParams waveParams(bool loop = false, bool reverse = false, float cents = 0.0f)
{
    auto p = playback(0, engine::voice::kWholeSample, loop, 0, reverse, cents);
    p.stretch = StretchMode::Wave;
    return p;
}
} // namespace

TEST_CASE("wave table: FRAME SIZE sets the frames; more than 128 are picked evenly", "[wave][table]")
{
    CHECK(wave::frameLength(0, 600) == 600);   // AUTO: a single cycle up to 4096 frames
    CHECK(wave::frameLength(0, 4096) == 4096);
    CHECK(wave::frameLength(0, 50000) == 2048); // AUTO: else 2048
    CHECK(wave::frameLength(1, 50000) == 256);
    CHECK(wave::frameLength(5, 50000) == 4096);
    CHECK(wave::frameLength(3, 700) == 700);    // a region shorter than one frame: one frame of its length
    const TestBuffer eight(cycles(8, 256));
    auto t = wave::build(eight.get(), 0, 8 * 256, 1);
    REQUIRE(t != nullptr);
    CHECK(t->frames == 8);
    CHECK(t->frameLength == 256);
    CHECK(t->frameStart(3) == 3 * 256);
    CHECK(t->data.size() == static_cast<std::size_t>(8 * wave::kStride));
    const TestBuffer many(cycles(300, 256));
    auto m = wave::build(many.get(), 256, 299 * 256, 1);
    REQUIRE(m != nullptr);
    CHECK(m->frames == wave::kMaxFrames);
    CHECK(m->available == 299);
    CHECK(m->frameStart(0) == 256);
    CHECK(m->frameStart(127) == 256 + (299 * 127 / 128) * 256);
    CHECK(wave::build(nullptr, 0, 100, 0) == nullptr);
    const TestBuffer one(std::vector<float>(1, 0.5f));
    CHECK(wave::build(one.get(), 0, 1, 0) == nullptr);
}

TEST_CASE("wave table: a frame's levels hold its cycle without DC, band-limited per octave", "[wave][table]")
{
    const TestBuffer buf(cycles(2, 256, 0.25f)); // DC 0.25 on both frames
    auto t = wave::build(buf.get(), 0, 512, 1);
    REQUIRE(t != nullptr);
    for (int f = 0; f < 2; ++f)
    {
        const float* l0 = t->level(f, 0);
        double mean = 0.0, peak = 0.0;
        for (int i = 0; i < wave::levelSize(0); ++i)
        {
            mean += static_cast<double>(l0[i]);
            peak = std::max(peak, std::fabs(static_cast<double>(l0[i])));
        }
        CHECK(std::fabs(mean / wave::levelSize(0)) < 1e-4); // no DC
        CHECK(peak == Catch::Approx(0.5).margin(0.01));      // the cycle, resized to the level
        CHECK(l0[-1] == l0[wave::levelSize(0) - 1]);          // the guards wrap the cycle
        CHECK(l0[wave::levelSize(0)] == l0[0]);
    }
    // Frame 1 is harmonic 2: the level that keeps harmonics 1 … 1 (level 9) holds nothing of it.
    const float* top = t->level(1, wave::kLevels - 1);
    double e = 0.0;
    for (int i = 0; i < wave::levelSize(wave::kLevels - 1); ++i)
        e += std::fabs(static_cast<double>(top[i]));
    CHECK(e < 1e-3);
}

TEST_CASE("wave osc: PITCH 0 plays a 256-frame cycle at the sample's rate / 256", "[wave][osc]")
{
    const TestBuffer buf(saw(256));
    auto t = wave::build(buf.get(), 0, 256, 0);
    REQUIRE(t != nullptr);
    const auto o = play(*t, wave::kDefault, 200, static_cast<float>(1.0 / wave::kRefCycle));
    CHECK(finite(o.l));
    CHECK(rms(o.l, 0, o.l.size()) > 0.3);
    CHECK(frequency(o.l, 1000, o.l.size()) == Catch::Approx(kRate / 256.0).epsilon(0.002));
    CHECK(o.l == o.r); // DETUNE 0: one oscillator in both channels
    // An octave up: twice the frequency (a higher level: still no aliasing images above the band).
    const auto up = play(*t, wave::kDefault, 200, static_cast<float>(2.0 / wave::kRefCycle));
    CHECK(frequency(up.l, 1000, up.l.size()) == Catch::Approx(2.0 * kRate / 256.0).epsilon(0.002));
}

TEST_CASE("wave osc: POSITION picks the frame, MORPH blends neighbours, SCAN moves through them", "[wave][osc]")
{
    const TestBuffer buf(cycles(4, 256));
    auto t = wave::build(buf.get(), 0, 1024, 1);
    REQUIRE(t != nullptr);
    const float cps = static_cast<float>(1.0 / wave::kRefCycle);
    auto k = wave::kDefault;
    k[wave::Position] = 0;
    const auto first = play(*t, k, 100, cps);
    k[wave::Position] = 127;
    const auto last = play(*t, k, 100, cps);
    CHECK(frequency(first.l, 500, first.l.size()) == Catch::Approx(kRate / 256.0).epsilon(0.005));
    CHECK(frequency(last.l, 500, last.l.size()) == Catch::Approx(4.0 * kRate / 256.0).epsilon(0.005));
    // Between frames 1 and 2: MORPH 127 blends them, MORPH 0 plays the nearest alone.
    k[wave::Position] = 64; // 64 / 127 · 3 = 1.51 frames
    k[wave::Morph] = 0;
    const auto stepped = play(*t, k, 100, cps);
    CHECK(frequency(stepped.l, 500, stepped.l.size()) == Catch::Approx(3.0 * kRate / 256.0).epsilon(0.005));
    k[wave::Morph] = 127;
    const auto blended = play(*t, k, 100, cps);
    CHECK(diff(stepped.l, blended.l, 500) > 0.05);
    // SCAN: the position moves by itself, so the sound changes over time; SCAN 0 holds it.
    k = wave::kDefault;
    k[wave::Scan] = 63;
    const auto scan = play(*t, k, 400, cps);
    const auto still = play(*t, wave::kDefault, 400, cps);
    CHECK(diff(scan.l, still.l, 6000) > 0.05);
    wave::WaveOsc osc;
    osc.reset();
    std::vector<float> l(kBlockFrames), r(kBlockFrames);
    for (int b = 0; b < 100; ++b)
        osc.render(*t, k, cps, static_cast<float>(kRate), l.data(), r.data(), kBlockFrames);
    CHECK(osc.position() > 0.0f);
    CHECK(osc.position() < 4.0f);
}

TEST_CASE("wave osc: DETUNE spreads two oscillators left and right; TONE closes a low-pass", "[wave][osc]")
{
    const TestBuffer buf(saw(256));
    auto t = wave::build(buf.get(), 0, 256, 0);
    REQUIRE(t != nullptr);
    const float cps = static_cast<float>(1.0 / wave::kRefCycle);
    auto k = wave::kDefault;
    k[wave::Detune] = 127;
    const auto wide = play(*t, k, 200, cps);
    CHECK(diff(wide.l, wide.r, 1000) > 0.01);
    CHECK(finite(wide.l));
    // TONE: the first difference (the high frequencies) falls as TONE closes.
    const auto hf = [](const std::vector<float>& x) {
        double s = 0.0;
        for (std::size_t i = 1001; i < x.size(); ++i)
            s += std::fabs(static_cast<double>(x[i]) - static_cast<double>(x[i - 1]));
        return s;
    };
    const auto open = play(*t, wave::kDefault, 200, cps);
    k = wave::kDefault;
    k[wave::Tone] = 40;
    const auto dark = play(*t, k, 200, cps);
    CHECK(hf(dark.l) < 0.5 * hf(open.l));
    CHECK(rms(dark.l, 1000, dark.l.size()) > 0.01);
}

TEST_CASE("wave osc: the vector tap gives the scalar reference's bits", "[wave][osc][simd]")
{
    namespace wavek = wave::wavek;
    std::mt19937 rng(11);
    std::uniform_real_distribution<float> sample(-1.0f, 1.0f), unit(0.0f, 1.0f);
    const auto same = [](const float* a, const float* b, int n) {
        for (int i = 0; i < n; ++i)
            if (std::bit_cast<std::uint32_t>(a[i]) != std::bit_cast<std::uint32_t>(b[i]))
                return false;
        return true;
    };
    // Two level tables of each size, each with its guard samples (one before, three after) as build() lays them out.
    for (int level = 0; level < wave::kLevels; ++level)
    {
        const int size = wave::levelSize(level);
        int sh = 32;
        for (int q = size; q > 1; q >>= 1)
            --sh;
        std::vector<float> ta(static_cast<std::size_t>(size + wave::kGuards)), tb(ta.size());
        for (auto* t : {&ta, &tb})
            for (auto& v : *t)
                v = sample(rng);
        const float* a = ta.data() + wave::kGuardsBefore;
        const float* b = tb.data() + wave::kGuardsBefore;
        for (int trial = 0; trial < 400; ++trial)
        {
            // Every length up to a block, random ones after, and now and then more than a block: no caller asks
            // for that, and the two forms must still agree on it.
            const int n = trial < kBlockFrames + 1 ? trial
                                                   : (trial % 23 == 7 ? kBlockFrames + 1 + static_cast<int>(rng() % 150u)
                                                                      : static_cast<int>(rng() % (kBlockFrames + 1)));
            const std::uint32_t ph = trial % 5 == 0 ? 0xffffff00u + rng() % 256u : rng();
            // The step: slow, a few table samples, up to past half the table per frame; 0 holds one sample.
            const std::uint32_t inc = trial % 7 == 0 ? 0u : rng() >> (rng() % 24u);
            const float inv = n > 0 ? 1.0f / static_cast<float>(n) : 0.0f;
            // The ramps render() asks for: steady, a crossfade either way, a moving blend, and odd values.
            float blend = 0.0f, dBlend = 0.0f, w = 1.0f, dw = 0.0f;
            switch (trial % 6)
            {
                case 0: break;
                case 1: blend = unit(rng); break;
                case 2: blend = unit(rng); dBlend = (unit(rng) - blend) * inv; break;
                case 3: w = 1.0f; dw = -inv; blend = unit(rng); break;
                case 4: w = 0.0f; dw = inv; blend = unit(rng); dBlend = 1e-3f; break;
                default: w = -0.0f; dw = trial % 12 == 5 ? 0.0f : -0.0f; blend = 1.0f; dBlend = -inv; break;
            }
            const float* second = trial % 11 == 3 ? a : b; // a == b: the single-table path whatever the blend
            std::vector<float> got(static_cast<std::size_t>(std::max(n, kBlockFrames) + 8)), want(got.size());
            for (std::size_t i = 0; i < got.size(); ++i) // the tap adds to what is there; −0 shows a zero's sign
                got[i] = want[i] = trial % 4 == 0 ? 0.0f : (trial % 4 == 1 ? -0.0f : sample(rng));
            wavek::vector::tap(a, second, sh, ph, inc, blend, dBlend, w, dw, got.data(), n);
            wavek::scalar::tap(a, second, sh, ph, inc, blend, dBlend, w, dw, want.data(), n);
            INFO("level " << level << " trial " << trial << " n " << n << " inc " << inc);
            REQUIRE(same(got.data(), want.data(), static_cast<int>(got.size()))); // and nothing past n
        }
    }
}

TEST_CASE("wave osc: the vector spread gives the scalar reference's bits", "[wave][osc][simd]")
{
    namespace wavek = wave::wavek;
    std::mt19937 rng(12);
    std::uniform_real_distribution<float> sample(-1.5f, 1.5f), unit(0.0f, 1.0f);
    for (int trial = 0; trial < 600; ++trial)
    {
        const int n = trial <= kBlockFrames ? trial : static_cast<int>(rng() % (kBlockFrames + 1));
        std::vector<float> oscA(kBlockFrames), oscB(kBlockFrames);
        for (int i = 0; i < kBlockFrames; ++i)
        {
            oscA[static_cast<std::size_t>(i)] = sample(rng);
            oscB[static_cast<std::size_t>(i)] = trial % 4 == 0 ? -0.0f : sample(rng);
        }
        const float near = unit(rng), far = trial % 5 == 0 ? 0.0f : unit(rng);
        std::vector<float> gl(kBlockFrames + 4, 7.0f), gr(gl), wl(gl), wr(gl);
        wavek::vector::spread(oscA.data(), oscB.data(), near, far, gl.data(), gr.data(), n);
        wavek::scalar::spread(oscA.data(), oscB.data(), near, far, wl.data(), wr.data(), n);
        INFO("trial " << trial << " n " << n);
        for (std::size_t i = 0; i < gl.size(); ++i)
        {
            REQUIRE(std::bit_cast<std::uint32_t>(gl[i]) == std::bit_cast<std::uint32_t>(wl[i]));
            REQUIRE(std::bit_cast<std::uint32_t>(gr[i]) == std::bit_cast<std::uint32_t>(wr[i]));
        }
    }
}

TEST_CASE("wave voice: a WAVE note plays its track's table, without one it is silent", "[wave][voice]")
{
    const TestBuffer buf(cycles(4, 256));
    auto t = wave::build(buf.get(), 0, 1024, 1);
    REQUIRE(t != nullptr);
    SECTION("a table: finite and audible, past the region's end, LOOP and REVERSE alike")
    {
        for (const bool loop : {false, true})
            for (const bool reverse : {false, true})
            {
                TrackVoice v;
                v.prepare(kRate, kBlockFrames);
                v.setWaveTable(t.get());
                const auto out = run(v, 100, [&](int b) { // 6400 frames: past the 1024-frame region
                    if (b == 0)
                    {
                        v.setSample(buf.get());
                        v.start(waveParams(loop, reverse), 0.0f, 0, 1.0f);
                    }
                });
                CHECK(v.playMode() == StretchMode::Wave);
                CHECK(v.mainActive());
                CHECK_FALSE(v.ended());
                CHECK(finite(out.mainL));
                CHECK(rms(out.mainL, out.size() - 1024, out.size()) > 0.1);
                CHECK(frequency(out.mainL, 1000, out.size()) == Catch::Approx(kRate / 256.0).epsilon(0.005));
            }
    }
    SECTION("PITCH +12: an octave up")
    {
        TrackVoice v;
        v.prepare(kRate, kBlockFrames);
        v.setWaveTable(t.get());
        const auto out = run(v, 100, [&](int b) {
            if (b == 0)
            {
                v.setSample(buf.get());
                v.start(waveParams(false, false, 1200.0f), 0.0f, 0, 1.0f);
            }
        });
        CHECK(frequency(out.mainL, 1000, out.size()) == Catch::Approx(2.0 * kRate / 256.0).epsilon(0.005));
    }
    SECTION("no table yet: silent while the note runs")
    {
        TrackVoice v;
        v.prepare(kRate, kBlockFrames);
        const auto out = run(v, 20, [&](int b) {
            if (b == 0)
            {
                v.setSample(buf.get());
                v.start(waveParams(), 0.0f, 0, 1.0f);
            }
        });
        CHECK(v.mainActive());
        CHECK(rms(out.mainL, 0, out.size()) == 0.0);
    }
}

TEST_CASE("wave voice: step locks and modulation reach the WAVE knobs; FRAME SIZE has no lock slot", "[wave][locks]")
{
    using model::LockSlot;
    std::vector<float> values(model::kLockSlotCount, 0.0f);
    std::vector<std::uint8_t> change(model::kLockSlotCount, 0);
    engine::notes::LockSet set {0, values.data(), change.data(), 0};
    const int position = static_cast<int>(LockSlot::WavePosition), tone = static_cast<int>(LockSlot::WaveTone),
              scan = static_cast<int>(LockSlot::WaveScan);
    set.set(position);
    set.set(tone);
    set.set(scan);
    values[position] = 100.0f;
    values[tone] = 20.0f;
    values[scan] = -99.0f;
    engine::voice::PlaybackLocks locks;
    const auto base = waveParams();
    const auto p = locks.resolve(base, set.mask, set.values, set.change, set.maskHi);
    CHECK(p.wave[wave::Position] == 100.0f);
    CHECK(p.wave[wave::Tone] == 20.0f);
    CHECK(p.wave[wave::Scan] == -64.0f); // clamped to the knob
    CHECK(p.wave[wave::Morph] == base.wave[wave::Morph]);
    CHECK(locks.resolve(base, 0, nullptr, nullptr, 0).wave[wave::Position] == 0.0f); // REVERT

    engine::voice::ResynthStage stage;
    stage.prepare(kRate);
    CHECK(stage.waveKnobs(base) == wave::kDefault);
    engine::mod::ModValue down;
    down.offset01 = -0.25f;
    stage.setWaveModulation(wave::Tone, down);
    CHECK(stage.waveKnobs(base)[wave::Tone] == 95); // 127 − 0.25 · 127 = 95.25
    stage.setWaveModulation(wave::FrameSize, down); // never modulated: it rebuilds the table
    CHECK(stage.waveKnobs(base)[wave::FrameSize] == 0);
    stage.setWaveModulation(wave::Tone, {});
    CHECK(stage.waveKnobs(base) == wave::kDefault);
}

TEST_CASE("wave voice: a retrigger fades the old oscillator out in a 2 ms tail", "[wave][voice]")
{
    const TestBuffer buf(saw(256));
    auto t = wave::build(buf.get(), 0, 256, 0);
    REQUIRE(t != nullptr);
    TrackVoice v;
    v.prepare(kRate, kBlockFrames);
    v.setWaveTable(t.get());
    const int fade = v.fadeFrames();
    const auto out = run(v, 44, [&](int b) {
        if (b == 0)
            v.setSample(buf.get());
        if (b == 0 || b == 40)
            v.start(waveParams(), 0.0f, b == 0 ? 0 : 8, 1.0f);
    });
    const std::size_t at = 40 * kBlockFrames + 8, f = static_cast<std::size_t>(fade);
    double head = 0.0, rest = 0.0;
    for (std::size_t i = at; i < at + f / 2; ++i)
        head = std::max(head, std::fabs(static_cast<double>(out.tailL[i])));
    for (std::size_t i = at + f; i < out.size(); ++i)
        rest = std::max(rest, std::fabs(static_cast<double>(out.tailL[i])));
    CHECK(head > 0.01);
    CHECK(rest == 0.0);
    CHECK(v.playMode() == StretchMode::Wave);
}
