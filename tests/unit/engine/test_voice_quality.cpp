// Audio quality of the voices: pitch accuracy (a 440 Hz sine at +1200 cents measures 880 Hz ± 0.5 Hz, PLY-020), the
// loop seam (PLY-011: a periodic loop stays below −60 dBFS of discontinuity energy; a misaligned loop's jump is spread
// over the 64-frame crossfade instead of a step), and the BROWSE preview voice (LIB-011).
#include "VoiceHarness.h"

#include "engine/voice/InterpKernels.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <memory>

using namespace voicetest;
using engine::voice::TrackVoice;
using Catch::Matchers::WithinAbs;

namespace
{
// A naive sawtooth of `period` frames, −1 … +1.
std::vector<float> saw(int frames, double period, double phase = 0.0)
{
    std::vector<float> v(static_cast<std::size_t>(frames));
    for (int i = 0; i < frames; ++i)
    {
        const double t = std::fmod(i / period + phase, 1.0);
        v[static_cast<std::size_t>(i)] = static_cast<float>(2.0 * t - 1.0);
    }
    return v;
}

double db(double energyRatio) { return 10.0 * std::log10(energyRatio > 1e-30 ? energyRatio : 1e-30); }
} // namespace

TEST_CASE("voice.pitch: a 440 Hz sine at +1200 cents measures 880 Hz ± 0.5 Hz", "[voice][pitch]")
{
    TestBuffer b(sine(3 * 44100, 440.0));
    for (const auto quality : {engine::voice::InterpolatorKind::Hermite4, engine::voice::InterpolatorKind::Sinc16,
                               engine::voice::InterpolatorKind::Linear})
    {
        TrackVoice v;
        v.prepare(kRate, 64);
        v.setSample(b.get());
        v.setQuality(quality);
        const int blocks = 44100 / 64; // 1 s of output = 2 s of the sample
        const auto out = run(v, blocks, [&](int block) {
            if (block == 0)
                v.start(playback(0, engine::voice::kWholeSample, false, 0, false, 1200.0f), 0.0f, 0, 1.0f);
        });
        const double hz = frequency(out.mainL, 0, out.size());
        INFO(engine::voice::interpolatorName(quality) << ": " << hz << " Hz");
        CHECK_THAT(static_cast<double>(hz), WithinAbs(880.0, 0.5));
    }
    // A semitone up and an octave down, too.
    for (const float cents : {100.0f, -1200.0f})
    {
        TrackVoice v;
        v.prepare(kRate, 64);
        v.setSample(b.get());
        const auto out = run(v, 44100 / 64, [&](int block) {
            if (block == 0)
                v.start(playback(), cents, 0, 1.0f);
        });
        const double want = 440.0 * std::exp2(static_cast<double>(cents) / 1200.0);
        CHECK_THAT(static_cast<double>(frequency(out.mainL, 0, out.size())), WithinAbs(want, 0.5));
    }
}

TEST_CASE("voice.2000: a repitched note reads x0 + f·(x1 − x0), an unpitched one the sample itself", "[voice][mode2000]")
{
    using engine::voice::InterpolatorKind;
    namespace k = engine::voice::kernels;
    TestBuffer b(sine(8192, 3011.0)); // high enough that Hermite and linear readers differ audibly
    const auto render = [&](InterpolatorKind quality, float cents) {
        TrackVoice v;
        v.prepare(kRate, 64);
        v.setSample(b.get());
        v.setQuality(quality);
        return run(v, 16, [&](int block) {
            if (block == 0)
                v.start(playback(), cents, 0, 1.0f);
        });
    };
    constexpr float kCents = 700.0f; // a fifth up: every fraction occurs
    const k::Fixed step = k::toFixed(static_cast<double>(std::exp2(kCents * (1.0f / 1200.0f))));
    const auto linear = render(InterpolatorKind::Linear, kCents);
    const auto hermite = render(InterpolatorKind::Hermite4, kCents);
    double linearErr = 0.0, hermiteErr = 0.0;
    for (std::size_t i = 0; i < linear.size(); ++i)
    {
        const k::Fixed p = static_cast<k::Fixed>(i) * step;
        const auto idx = k::indexOf(p);
        const double f = static_cast<double>(static_cast<std::uint32_t>(p)) / 4294967296.0;
        const auto x0 = static_cast<double>(b.at(0, idx)), x1 = static_cast<double>(b.at(0, idx + 1));
        const double want = x0 + f * (x1 - x0);
        linearErr = std::max(linearErr, std::abs(static_cast<double>(linear.mainL[i]) - want));
        hermiteErr = std::max(hermiteErr, std::abs(static_cast<double>(hermite.mainL[i]) - want));
    }
    INFO("linear " << linearErr << ", hermite " << hermiteErr);
    CHECK(linearErr < 1e-6);
    CHECK(hermiteErr > 1e-3); // the default reader is measurably different, so this check can fail

    const auto flat = render(InterpolatorKind::Linear, 0.0f); // the drum case: the sample frame for frame
    for (std::size_t i = 0; i < flat.size(); ++i)
        CHECK(flat.mainL[i] == b.at(0, static_cast<std::int64_t>(i)));
}

TEST_CASE("voice.pitch: a buffer at another rate plays at its own pitch", "[voice][pitch]")
{
    TestBuffer b(sine(2 * 48000, 1000.0, 48000.0), {}, 48000.0);
    TrackVoice v;
    v.prepare(kRate, 64);
    v.setSample(b.get());
    const auto out = run(v, 44100 / 64, [&](int block) {
        if (block == 0)
            v.start(playback(), 0.0f, 0, 1.0f);
    });
    CHECK_THAT(static_cast<double>(frequency(out.mainL, 0, out.size())), WithinAbs(1000.0, 0.5));
}

TEST_CASE("voice.pitch: a note's rate is its own, whatever played before it", "[voice][pitch]")
{
    // A voice keeps the last rate it worked out for the next note at that pitch, on a sample of that rate.
    const TestBuffer at44(sine(30000, 700.0)), at48(sine(30000, 700.0, 48000.0), {}, 48000.0);
    const auto note = [](TrackVoice& v, const TestBuffer& b, float cents) {
        v.setSample(b.get());
        return run(v, 10, [&](int block) {
            if (block == 0)
                v.start(playback(0, engine::voice::kWholeSample, false, 0, false, cents), 0.0f, 0, 1.0f);
        }).mainL;
    };
    TrackVoice v;
    double engineRate = 0.0;
    const struct
    {
        double engineRate;
        const TestBuffer& buffer;
        float cents;
    } notes[] = {{kRate, at44, 300.0f}, {kRate, at44, 300.0f}, {kRate, at48, 300.0f},   {kRate, at48, -500.0f},
                 {kRate, at44, 0.0f},   {48000.0, at44, 0.0f}, {48000.0, at48, 0.0f}, {kRate, at48, 0.0f}};
    for (const auto& n : notes)
    {
        CAPTURE(n.engineRate, n.buffer.get()->sampleRate, n.cents);
        if (n.engineRate != engineRate)
            v.prepare(engineRate = n.engineRate, 64);
        TrackVoice fresh;
        fresh.prepare(n.engineRate, 64);
        CHECK(note(v, n.buffer, n.cents) == note(fresh, n.buffer, n.cents));
    }
}

TEST_CASE("voice.loop: a periodic loop seam on a sawtooth stays below -60 dBFS of discontinuity energy",
          "[voice][loop]")
{
    // A 100-frame sawtooth; the loop [1037, 1837) holds exactly 8 periods and starts mid-ramp, so a correct seam
    // continues the waveform exactly and any misalignment of the crossfade shows up as error energy.
    const auto data = saw(4000, 100.0);
    TestBuffer b(data);
    for (const double rate : {1.0, 1.0594630943592953, 0.75})
        for (const bool reverse : {false, true})
        {
            TrackVoice v;
            v.prepare(kRate, 64);
            v.setSample(b.get());
            const float cents = static_cast<float>(1200.0 * std::log2(rate));
            const auto out = run(v, 120, [&](int block) {
                if (block == 0)
                    v.start(playback(1037, 800, true, 1037, reverse), cents, 0, 1.0f);
            });
            // Ideal: the endless sawtooth at the played positions (the loop is periodic, so it is continuous).
            // Compare a window over several seams, away from the interpolator's own error at the saw's resets:
            // the error is measured as energy relative to full scale.
            double err = 0;
            int counted = 0;
            const double actual = std::exp2(static_cast<double>(cents) / 1200.0);
            for (std::size_t i = 0; i < out.size(); ++i)
            {
                const double travelled = actual * static_cast<double>(i);
                const double pos = reverse ? 1836.0 - travelled : 1037.0 + travelled;
                const double phase = std::fmod(std::fmod(pos / 100.0, 1.0) + 1.0, 1.0);
                if (phase < 0.04 || phase > 0.96)
                    continue; // near the saw's own reset the interpolated value is not the ideal ramp
                const double ideal = 2.0 * phase - 1.0;
                const double e = static_cast<double>(out.mainL[i]) - ideal;
                err += e * e;
                ++counted;
            }
            const double energy = db(err / counted);
            INFO("rate " << rate << " reverse " << reverse << ": " << energy << " dBFS");
            CHECK(energy < -60.0);
        }
}

TEST_CASE("voice.loop: a misaligned loop's jump is spread over the crossfade", "[voice][loop]")
{
    // The loop [1045, 1770) holds 7.25 periods of a 100-frame sawtooth (resets at 75 mod 100, none inside either
    // seam zone): a hard jump would step by 0.5.
    const auto data = saw(4000, 100.0, 0.25);
    TestBuffer b(data);
    TrackVoice v;
    v.prepare(kRate, 64);
    v.setSample(b.get());
    const auto out = run(v, 60, [&](int block) {
        if (block == 0)
            v.start(playback(1045, 725, true, 1045), 0.0f, 0, 1.0f);
    });
    // Away from the sawtooth's own resets (every 100 frames), steps stay near its slope 0.02 plus the crossfade's
    // spread of the 0.5 offset over 64 frames.
    float worst = 0;
    for (std::size_t i = 1; i < out.size(); ++i)
    {
        const float step = std::fabs(out.mainL[i] - out.mainL[i - 1]);
        if (step < 1.0f) // the saw's own resets are steps of ≈ 2
            worst = std::max(worst, step);
    }
    INFO("largest non-reset step " << worst);
    CHECK(worst <= 0.02f + 0.5f / 64.0f + 1e-4f);
}

TEST_CASE("voice.preview: plays once into aux, mono to both sides, with its gain", "[voice][preview]")
{
    TestBuffer b(std::vector<float>(1000, 0.8f));
    engine::voice::PreviewVoice pv;
    pv.prepare(kRate);
    pv.setGain(0.5f);
    std::vector<float> l(64 * 20, 0.25f), r(64 * 20, 0.25f);
    for (int block = 0; block < 20; ++block)
    {
        base::rt::ScopedRealtimeThread realtime;
        if (block == 0)
            pv.install(b.get()); // one request, as the bridge posts it
        pv.render(&l[static_cast<std::size_t>(block * 64)], &r[static_cast<std::size_t>(block * 64)]);
    }
    // Block 0 ramps the gain from 1 to 0.5, then 0.8 × 0.5 is added to the 0.25 already there.
    CHECK_THAT(static_cast<double>(l[100]), WithinAbs(0.25 + 0.4, 1e-6));
    CHECK_THAT(static_cast<double>(r[999]), WithinAbs(0.25 + 0.4, 1e-6));
    CHECK(l[1000] == 0.25f); // played once
    CHECK_FALSE(pv.active());
    CHECK(b.refs() == 0);
}

TEST_CASE("voice.preview: a new preview fades the old one out over 2 ms", "[voice][preview]")
{
    TestBuffer a(std::vector<float>(10000, 1.0f));
    TestBuffer c(std::vector<float>(10000, -1.0f));
    engine::voice::PreviewVoice pv;
    pv.prepare(kRate);
    std::vector<float> l(64 * 6, 0.0f), r(64 * 6, 0.0f);
    for (int block = 0; block < 6; ++block)
    {
        base::rt::ScopedRealtimeThread realtime;
        if (block % 2 == 0) // a, then c, then none: one request each
            pv.install(block == 0 ? a.get() : (block == 2 ? c.get() : nullptr));
        pv.render(&l[static_cast<std::size_t>(block * 64)], &r[static_cast<std::size_t>(block * 64)]);
    }
    CHECK(l[127] == 1.0f);
    CHECK_THAT(static_cast<double>(l[128]), WithinAbs(87.0 / 88.0 - 1.0, 1e-6)); // old fading + new at full level
    CHECK(l[128 + 88] == -1.0f);
    CHECK(l[256 + 88] == 0.0f); // install(nullptr): faded out
    CHECK(a.refs() == 0);
    CHECK(c.refs() == 0);
}

TEST_CASE("voice.2000: a frozen print reads as without 2000 MODE", "[voice][mode2000]")
{
    using engine::voice::InterpolatorKind;
    TestBuffer b(sine(8192, 3011.0));
    const auto render = [&](InterpolatorKind quality, bool printed) {
        TrackVoice v;
        v.prepare(kRate, 64);
        v.setSample(b.get());
        v.setQuality(quality);
        auto pp = playback();
        pp.printed = printed;
        return run(v, 16, [&](int block) {
            if (block == 0)
                v.start(pp, 700.0f, 0, 1.0f);
        }).mainL;
    };
    CHECK(render(InterpolatorKind::Linear, true) == render(InterpolatorKind::Hermite4, true));
    CHECK(render(InterpolatorKind::Linear, false) != render(InterpolatorKind::Hermite4, false)); // a SAMPLE note's
}

TEST_CASE("voice.stock: whole-frame octave-up OFF and RESAMPLE reads decimate the input", "[voice][stock-playback]")
{
    using engine::voice::StretchMode;
    const TestBuffer b(ramp(1024, 0.0f, 1.0f / 1024.0f), ramp(1024, 0.5f, -1.0f / 2048.0f));
    for (const auto mode : {StretchMode::Off, StretchMode::Resample})
        for (const int stride : {2, 4})
        {
            TrackVoice v;
            v.prepare(kRate, kBlockFrames);
            v.setStockPlayback(true);
            v.setSample(b.get());
            v.setTempo(240.0, stride == 2 ? 120.0f : 60.0f);
            auto p = playback();
            p.stretch = mode;
            p.pitchCents = mode == StretchMode::Off ? (stride == 2 ? 1200.0f : 2400.0f) : -700.0f;
            const auto out = run(v, 1, [&](int) { v.start(p, 0.0f, 0, 1.0f); });
            for (int i = 0; i < kBlockFrames; ++i)
            {
                CHECK(out.mainL[i] == b.at(0, (i + 1) * stride));
                CHECK(out.mainR[i] == b.at(1, (i + 1) * stride));
            }
        }
}

TEST_CASE("voice.stock: a finished RESAMPLE hit carries half a frame into octave-up OFF", "[voice][stock-playback]")
{
    using engine::voice::StretchMode;
    const TestBuffer b(ramp(1024, 0.0f, 1.0f / 1024.0f));
    TrackVoice v;
    v.prepare(kRate, kBlockFrames);
    v.setStockPlayback(true);
    v.setSample(b.get());
    v.setTempo(180.0, 120.0f);
    auto first = playback(24, 2);
    first.stretch = StretchMode::Resample;
    const auto shortHit = run(v, 1, [&](int) { v.start(first, 0.0f, 0, 1.0f); });
    CHECK_THAT(shortHit.mainL[0], WithinAbs(25.5 / 1024.0, 1e-6));
    CHECK_FALSE(v.mainActive());

    const auto octave = playback(24, 128, false, 0, false, 1200.0f);
    const auto carried = run(v, 1, [&](int) { v.start(octave, 0.0f, 0, 1.0f); });
    CHECK_THAT(carried.mainL[0], WithinAbs(26.5 / 1024.0, 1e-6));

    v.prepare(kRate, kBlockFrames);
    const auto fresh = run(v, 1, [&](int) { v.start(octave, 0.0f, 0, 1.0f); });
    CHECK(fresh.mainL[0] == b.at(0, 26));
}

TEST_CASE("voice.stock: half-speed OFF and RESAMPLE share loss and roll-off, with gain carried into the next hit",
          "[voice][stock-playback]")
{
    using engine::voice::StretchMode;
    const TestBuffer b(std::vector<float>(4096, 0.5f), sine(4096, 16000.0, kRate, 0.5f));
    const auto render = [&](StretchMode mode, bool stock, engine::voice::InterpolatorKind kind) {
        TrackVoice v;
        v.prepare(kRate, kBlockFrames);
        v.setStockPlayback(stock);
        v.setQuality(kind);
        v.setSample(b.get());
        v.setTempo(60.0, 120.0f);
        auto p = playback(24, 4096, false, 0, false, -1200.0f);
        p.stretch = mode;
        return run(v, 20, [&](int block) {
            if (block == 0)
                v.start(p, 0.0f, 0, 1.0f);
            if (block == 16)
                v.start(playback(24, 4096, false, 0, false, 1200.0f), 0.0f, 0, 1.0f);
        });
    };
    using engine::voice::InterpolatorKind;
    const auto off = render(StretchMode::Off, true, InterpolatorKind::Hermite4);
    const auto resample = render(StretchMode::Resample, true, InterpolatorKind::Hermite4);
    CHECK(off.mainL == resample.mainL);
    CHECK(off.mainR == resample.mainR);
    const auto drift = render(StretchMode::Off, false, InterpolatorKind::Hermite4);
    CHECK_THAT(off.mainL[1000], WithinAbs(0.5 * 0.867, 1e-5));
    CHECK(drift.mainL[1000] == 0.5f);
    double stockEnergy = 0.0, driftEnergy = 0.0;
    for (int i = 512; i < 1024; ++i)
    {
        const double stock = static_cast<double>(off.mainR[i]), normal = static_cast<double>(drift.mainR[i]);
        stockEnergy += stock * stock;
        driftEnergy += normal * normal;
    }
    CHECK(stockEnergy < driftEnergy * 0.65);
    CHECK_THAT(off.mainL[1024], WithinAbs(0.5 * (0.867 + (1.0 - 0.867) / 16.0), 1e-5));
    const auto mode2000 = render(StretchMode::Off, true, InterpolatorKind::Linear);
    const auto linear = render(StretchMode::Off, false, InterpolatorKind::Linear);
    CHECK(mode2000.mainL == linear.mainL);
    CHECK(mode2000.mainR == linear.mainR);
}

TEST_CASE("voice.stock: RESAMPLE clamps both tempo extremes and estimates untagged loops", "[voice][stock-playback]")
{
    using engine::voice::StretchMode;
    const TestBuffer b(ramp(88200, 0.0f, 1.0f / 131072.0f));
    auto p = playback(24);
    p.stretch = StretchMode::Resample;
    const auto render = [&](double tempo, float sourceBpm) {
        TrackVoice v;
        v.prepare(kRate, kBlockFrames);
        v.setStockPlayback(true);
        v.setSample(b.get());
        v.setTempo(tempo, sourceBpm);
        return run(v, 1, [&](int) { v.start(p, 0.0f, 0, 1.0f); });
    };
    const auto fast = render(220.0, 40.0f);
    CHECK(fast.mainL[0] == b.at(0, 28));
    CHECK(fast.mainL[1] == b.at(0, 32));
    CHECK(render(60.0, 300.0f).mainL == render(75.0, 300.0f).mainL);
    // An untagged two-second loop has four beats at 120 BPM, even when the project starts at 180.
    CHECK(render(180.0, 0.0f).mainL == render(180.0, 120.0f).mainL);
}

TEST_CASE("voice.stock: a held hit hands its phase to a retrigger, and forward unity settles it",
          "[voice][stock-playback]")
{
    using engine::voice::StretchMode;
    const TestBuffer b(ramp(1024, 0.0f, 1.0f / 1024.0f));
    TrackVoice v;
    v.prepare(kRate, kBlockFrames);
    v.setStockPlayback(true);
    v.setSample(b.get());
    v.setTempo(180.0, 120.0f);
    auto first = playback(24);
    first.stretch = StretchMode::Resample;
    const auto out = run(v, 4, [&](int block) {
        if (block == 0)
            v.start(first, 0.0f, 0, 1.0f);
        if (block == 1)
            v.start(playback(24), 0.0f, 1, 1.0f);
    });
    // 65 frames at 3/2 end on a half frame. The first unity read still uses that half frame.
    CHECK_THAT(out.mainL[65], WithinAbs(25.5 / 1024.0, 1e-6));
    CHECK(out.mainL[240] == b.at(0, 200));
}

TEST_CASE("voice.stock: a note that is cut off fades out as it was playing", "[voice][stock-playback]")
{
    // Its phase and tone filters go with it to the tail: the tail is the note that plays on, times the 2 ms fade.
    const TestBuffer b(sine(20000, 3000.0), sine(20000, 5000.0));
    for (const float cents : {0.0f, 700.0f, -900.0f})
    {
        const auto render = [&](bool again) {
            TrackVoice v;
            v.prepare(kRate, kBlockFrames);
            v.setStockPlayback(true);
            v.setSample(b.get());
            return run(v, 6, [&](int block) {
                if (block == 0 || (block == 2 && again))
                    v.start(playback(0, engine::voice::kWholeSample, false, 0, false, cents), 0.0f, 0, 1.0f);
            });
        };
        const auto on = render(false), cut = render(true);
        constexpr int kFade = 88; // 2 ms
        float most = 0.0f, loudest = 0.0f;
        for (std::size_t i = 0; i < static_cast<std::size_t>(kFade); ++i)
        {
            const auto at = 2 * static_cast<std::size_t>(kBlockFrames) + i;
            const float gain = static_cast<float>(kFade - 1 - static_cast<int>(i)) / static_cast<float>(kFade);
            most = std::max({most, std::abs(cut.tailL[at] - on.mainL[at] * gain), std::abs(cut.tailR[at] - on.mainR[at] * gain)});
            loudest = std::max(loudest, std::abs(cut.tailL[at]));
        }
        CAPTURE(cents);
        CHECK(most < 1.0e-6f);
        CHECK(loudest > 0.5f);
    }
}

TEST_CASE("voice.stock: MASTER TEMPO starts directly and leaves 2000 on its own backend", "[voice][stock-playback]")
{
    const TestBuffer b(ramp(1024, 0.0f, 1.0f / 1024.0f));
    const auto render = [&](bool stock, engine::voice::InterpolatorKind kind) {
        TrackVoice v;
        v.prepare(kRate, kBlockFrames);
        v.setQuality(kind);
        v.setStockPlayback(stock);
        v.setSample(b.get());
        v.setTempo(180.0, 120.0f);
        auto p = playback();
        p.stretch = engine::voice::StretchMode::MasterTempo;
        return run(v, 2, [&](int block) {
            if (block == 0)
                v.start(p, 0.0f, 0, 1.0f);
        });
    };
    using engine::voice::InterpolatorKind;
    const auto stock = render(true, InterpolatorKind::Hermite4);
    CHECK(stock.mainL[11] == b.at(0, 11)); // native pitch before the first splice, with no bank attached
    CHECK(render(false, InterpolatorKind::Hermite4).mainL[11] != stock.mainL[11]);
    CHECK(render(false, InterpolatorKind::Linear).mainL == render(true, InterpolatorKind::Linear).mainL);
}

TEST_CASE("voice.stock: MASTER TEMPO separates pitch, duration and the stereo splice", "[voice][stock-playback]")
{
    auto left = sine(16384, 1200.0, kRate, 0.5f);
    auto right = left;
    for (float& x : right)
        x *= -0.5f;
    const TestBuffer b(left, right);
    for (bool slow : {false, true})
    {
        CAPTURE(slow);
        TrackVoice v;
        v.prepare(kRate, kBlockFrames);
        v.setStockPlayback(true);
        v.setSample(b.get());
        v.setTempo(slow ? 30.0 : 300.0, 120.0f); // clamp to half and double speed
        auto p = playback(0, 16384, false, 0, false, -1200.0f);
        p.stretch = engine::voice::StretchMode::MasterTempo;
        const int duration = slow ? 32768 : 8192;
        const auto out = run(v, duration / kBlockFrames + 1, [&](int block) {
            if (block == 0)
                v.start(p, 0.0f, 0, 1.0f);
        });
        CHECK_THAT(frequency(out.mainL, 0, 300), WithinAbs(600.0, 0.5));
        CHECK(*std::max_element(out.mainL.begin() + duration - 1024, out.mainL.begin() + duration - 64) > 0.25f);
        CHECK(out.mainL[duration] == 0.0f);
        CHECK_FALSE(v.mainActive());
        for (int i : {300, 850, 1850, 4790, duration - 80})
            CHECK_THAT(out.mainR[i], WithinAbs(-0.5 * static_cast<double>(out.mainL[i]), 1.0e-6));
    }
}

TEST_CASE("voice.stock: OFF loops wrap without a seam and short loop regions end", "[voice][stock-playback]")
{
    const TestBuffer b(ramp(640, 0.0f, 1.0f / 1024.0f));
    TrackVoice v;
    v.prepare(kRate, kBlockFrames);
    v.setStockPlayback(true);
    v.setSample(b.get());
    const auto p = playback(0, 384, true, 192);
    const auto out = run(v, 8, [&](int block) {
        if (block == 0)
            v.start(p, 0.0f, 0, 1.0f);
    });
    CHECK(out.mainL[382] == b.at(0, 383));
    CHECK(out.mainL[383] == b.at(0, 192));
    v.prepare(kRate, kBlockFrames);
    const auto shortLoop = playback(0, 384, true, 320);
    run(v, 8, [&](int block) {
        if (block == 0)
            v.start(shortLoop, 0.0f, 0, 1.0f);
    });
    CHECK_FALSE(v.mainActive());
}

TEST_CASE("voice.stock: switching out of MASTER TEMPO restores OFF looping or RESAMPLE tone",
          "[voice][stock-playback]")
{
    using engine::voice::StretchMode;
    for (const auto next : {StretchMode::Off, StretchMode::Resample})
    {
        const bool off = next == StretchMode::Off;
        const TestBuffer b(off ? ramp(4096, 0.0f, 1.0f / 4096.0f) : std::vector<float>(4096, 0.5f));
        TrackVoice v;
        v.prepare(kRate, kBlockFrames);
        v.setStockPlayback(true);
        v.setSample(b.get());
        v.setTempo(off ? 120.0 : 60.0, 120.0f);
        auto p = playback(0, off ? 384 : 4096, true, 192);
        p.sourceBpm = 120.0f;
        p.stretch = StretchMode::MasterTempo;
        const auto out = run(v, 12, [&](int block) {
            if (block == 0)
                v.start(p, 0.0f, 0, 1.0f);
            if (block == 2)
            {
                p.stretch = next;
                v.update(p);
            }
        });
        if (off)
        {
            CHECK(out.mainL[383] == b.at(0, 383));
            CHECK(out.mainL[384] == b.at(0, 192));
        }
        else
            CHECK_THAT(out.mainL[700], WithinAbs(0.5 * 0.867, 1e-5));
    }
}

TEST_CASE("voice.stock: contiguous pitch-down reads match the bounded reader", "[voice][stock-playback]")
{
    using namespace engine::voice::kernels;
    const TestBuffer b(sine(256, 7101), sine(256, 19003));
    for (const auto rate : {0.25, 0.5, 0.59460356, 0.99999})
        for (const auto start : {0.0, 0.75, 30.0, 31.25, 192.75})
        {
            CAPTURE(rate, start);
            const auto pos = toFixed(start), step = toFixed(rate);
            const auto last = pos + step * (kBlockFrames - 1);
            float a[2][kBlockFrames], r[2][kBlockFrames];
            float* forward[] = {a[0], a[1]};
            float* reverse[] = {r[0], r[1]};
            CHECK(engine::voice::readStockFrames(*b.get(), pos, step, forward, kBlockFrames) == last + step);
            CHECK(engine::voice::readStockFrames(*b.get(), last, -step, reverse, kBlockFrames) == pos - step);
            for (int c = 0; c < 2; ++c)
                CHECK(std::equal(a[c], a[c] + kBlockFrames, std::rbegin(r[c])));
        }
}

namespace
{
// The SP16 reader's law, one frame at a time: a source frame, a midpoint of the windowed sinc's six pairs, or the
// four points around the place on that double-rate grid.
float stockFrame(const dsp::SampleBuffer& b, int c, engine::voice::kernels::Fixed pos)
{
    constexpr float kHalf[] = {0.6187816370f,  -0.1641083815f, 0.0611150669f,
                               -0.0201215610f, 0.0046988549f,  -0.0003656163f};
    const auto frame = [&](std::int64_t i) { return i >= 0 && i < b.frames ? dsp::sampleAt(b, c, i) : 0.0f; };
    const auto midpoint = [&](std::int64_t i) {
        float sum = 0.0f;
        for (int k = 0; k < 6; ++k)
            sum += kHalf[k] * (frame(i - k) + frame(i + 1 + k));
        return sum;
    };
    const auto place = [&](std::int64_t h) { return (h & 1) != 0 ? midpoint(h >> 1) : frame(h >> 1); };
    const auto h = pos >> 31;
    const auto rest = static_cast<std::uint32_t>(pos) & 0x7fffffffu;
    if (rest == 0)
        return place(h);
    const float x = static_cast<float>(rest) * (1.0f / 2147483648.0f);
    const float w[] = {-x * (x - 1.0f) * (x - 2.0f) / 6.0f, (x + 1.0f) * (x - 1.0f) * (x - 2.0f) * 0.5f,
                       -(x + 1.0f) * x * (x - 2.0f) * 0.5f, (x + 1.0f) * x * (x - 1.0f) / 6.0f};
    return w[0] * place(h - 1) + w[1] * place(h) + w[2] * place(h + 1) + w[3] * place(h + 2);
}
} // namespace

TEST_CASE("voice.stock: every place, rate, direction and format reads what one frame at a time does",
          "[voice][stock-playback]")
{
    using namespace engine::voice::kernels;
    std::uint64_t random = 0x9e3779b97f4a7c15u;
    const auto draw = [&](std::int64_t below) {
        random ^= random << 13;
        random ^= random >> 7;
        random ^= random << 17;
        return static_cast<std::int64_t>(random % static_cast<std::uint64_t>(below));
    };
    int wrong = 0, reads = 0;
    for (const auto format : {dsp::SampleFormat::Float32, dsp::SampleFormat::Int16, dsp::SampleFormat::Int24})
        for (const int channels : {1, 2})
            for (const std::int64_t length : {5, 300})
            {
                const std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> b(
                    dsp::allocateSampleBuffer(length, channels, kRate, format));
                REQUIRE(b != nullptr);
                for (int c = 0; c < channels; ++c)
                    for (std::int64_t i = 0; i < length; ++i)
                    {
                        const auto v = static_cast<std::int32_t>(draw(1 << 24)) - (1 << 23);
                        if (format == dsp::SampleFormat::Float32)
                            dsp::writableChannel(b.get(), c)[i] =
                                (v & 7) == 0 ? -0.0f : static_cast<float>(v) * (1.0f / 8388608.0f);
                        else if (format == dsp::SampleFormat::Int16)
                            dsp::writableInt16(b.get(), c)[i] = static_cast<std::int16_t>(v >> 8);
                        else
                            dsp::writableInt24(b.get(), c)[i] = {{static_cast<std::uint8_t>(v),
                                                                  static_cast<std::uint8_t>(v >> 8),
                                                                  static_cast<std::uint8_t>(v >> 16)}};
                    }
                // Down, unity, up to an octave and past it (several passes), far past it, and standing still.
                for (const Fixed rate : {kOne / 4, kOne / 2, kOne - 1, kOne, kOne + 1, 3 * kOne / 2, 2 * kOne,
                                         2 * kOne + 1, 5 * kOne + 12345, 400 * kOne, Fixed {0}})
                    for (const Fixed step : {rate, -rate})
                        for (const int frames : {kBlockFrames, 1, 7, kBlockFrames + 9})
                            for (const Fixed phase : {Fixed {0}, kOne / 2, kOne / 2 - 1, Fixed {1}, draw(kOne)})
                            {
                                Fixed pos = (draw(length + 40) - 20) * kOne + phase;
                                float out[2][kBlockFrames + 10];
                                for (auto& channel : out)
                                    std::fill(std::begin(channel), std::end(channel), 9.0f);
                                float* to[] = {out[0], channels == 2 ? out[1] : nullptr};
                                const auto next = engine::voice::readStockFrames(*b, pos, step, to, frames);
                                for (int i = 0; i < frames; ++i, pos += step)
                                {
                                    for (int c = 0; c < channels; ++c)
                                        wrong += std::bit_cast<std::uint32_t>(out[c][i]) !=
                                                         std::bit_cast<std::uint32_t>(stockFrame(*b, c, pos))
                                                     ? 1
                                                     : 0;
                                    // A forward return to unity settles onto whole frames.
                                    const auto rest = static_cast<std::uint32_t>(pos);
                                    if (step == kOne)
                                        pos -= rest < static_cast<std::uint32_t>(kOne / 10000) ? rest : rest / 16u;
                                }
                                wrong += next != pos || out[0][frames] != 9.0f || out[1][frames] != 9.0f ? 1 : 0;
                                ++reads;
                            }
            }
    CHECK(wrong == 0);
    CHECK(reads == 3 * 2 * 2 * 11 * 2 * 4 * 5);
}

TEST_CASE("voice.stock: a settled gain carries its exact value through pitch changes", "[voice][stock-playback]")
{
    engine::voice::StockPlayback state;
    float gain = 1.0f;
    // Constant input is exact after two frames at half speed. The next rate
    // keeps the two sections at DC, so only the gain recurrence is audible.
    for (const float rate : {0.5f, 0.75f, 0.5f})
    {
        const float target = rate == 0.5f ? 0.867f : 1.0f - (1.0f - 0.867f) * 0.125f;
        for (int b = 0; b < 12; ++b)
        {
            float l[kBlockFrames], r[kBlockFrames];
            std::fill_n(l, kBlockFrames, 1.0f);
            std::fill_n(r, kBlockFrames, -0.5f);
            float* out[] = {l, r};
            state.tone(out, kBlockFrames, 2, engine::voice::kernels::toFixed(static_cast<double>(rate)));
            for (int i = 0; i < kBlockFrames; ++i)
            {
                gain += (target - gain) * (1.0f / 16.0f);
                if (b != 0 || i >= 2)
                {
                    CHECK(l[i] == gain);
                    CHECK(r[i] == -0.5f * gain);
                }
            }
        }
        CHECK(gain != target);
    }
}

TEST_CASE("voice.stock: returning to unity finishes the gain ramp exactly", "[voice][stock-playback]")
{
    engine::voice::StockPlayback state;
    float samples[kBlockFrames];
    float* mono[] = {samples, nullptr};
    for (int block = 0; block < 24; ++block)
    {
        std::fill_n(samples, kBlockFrames, 0.5f);
        state.tone(mono, kBlockFrames, 1, engine::voice::kernels::toFixed(block < 12 ? 0.5 : 1.0));
        if (block == 11)
            CHECK_THAT(samples[63], WithinAbs(0.5 * 0.867, 1e-5));
    }
    CHECK(std::all_of(std::begin(samples), std::end(samples), [](float x) { return x == 0.5f; }));
}

TEST_CASE("voice.stock: a MASTER TEMPO one-shot keeps playing to its clock end at higher pitch",
          "[voice][stock-playback]")
{
    const TestBuffer b(std::vector<float>(4096, 0.5f));
    for (bool reverse : {false, true})
        for (float cents : {0.0f, 1200.0f})
        {
            CAPTURE(reverse, cents);
            TrackVoice v;
            v.prepare(kRate, kBlockFrames);
            v.setStockPlayback(true);
            v.setSample(b.get());
            v.setTempo(60.0, 120.0f);
            auto p = playback(0, 4096, false, 0, reverse, cents);
            p.stretch = engine::voice::StretchMode::MasterTempo;
            const auto out = run(v, 129, [&](int block) {
                if (block == 0)
                    v.start(p, 0.0f, 0, 1.0f);
            });
            CHECK(*std::min_element(out.mainL.begin() + 8, out.mainL.begin() + 8191) > 0.4f);
            CHECK(out.mainL[8192] == 0.0f);
            CHECK_FALSE(v.mainActive());
        }
}

TEST_CASE("voice.stock: MASTER TEMPO preserves bass notes across splices", "[voice][stock-playback]")
{
    for (double hz : {55.0, 110.0})
        for (double bpm : {60.0, 90.0, 180.0, 240.0})
        {
            CAPTURE(hz, bpm);
            const TestBuffer b(sine(100000, hz));
            TrackVoice v;
            v.prepare(kRate, kBlockFrames);
            v.setStockPlayback(true);
            v.setSample(b.get());
            v.setTempo(bpm, 120.0f);
            auto p = playback();
            p.stretch = engine::voice::StretchMode::MasterTempo;
            const auto out = run(v, 690, [&](int block) {
                if (block == 0)
                    v.start(p, 0.0f, 0, 1.0f);
            });
            CHECK_THAT(frequency(out.mainL, 0, 44100), WithinAbs(hz, 0.5));
        }
}
