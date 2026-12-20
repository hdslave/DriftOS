// 16- and 24-bit sample memory in the voices (dsp/SampleBuffer.h, engine/voice/VoiceHead.cpp): a sample held as
// int16 or packed 24-bit plays bit for bit what the same sample held as float plays — every interpolator, pitch (to
// the 16× limit, several window passes a block), reverse, loops with their seam, region edges, retriggers into the
// tail, the BROWSE preview voice. Each case runs once per packed format.
#include "VoiceHarness.h"

#include "engine/voice/VoiceHead.h"
#include "engine/voice/stretch/StretcherBank.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <random>
#include <vector>

using namespace voicetest;
using engine::voice::InterpolatorKind;
using engine::voice::TrackVoice;

namespace
{
using Ptr = std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter>;

// The same 16- or 24-bit audio twice: packed (what the loader now keeps) and as float (what it kept before).
struct Pair
{
    Ptr packed, float32;
    Pair(int frames, int channels, std::uint32_t seed, dsp::SampleFormat format)
        : packed(dsp::allocateSampleBuffer(frames, channels, kRate, format)),
          float32(dsp::allocateSampleBuffer(frames, channels, kRate, dsp::SampleFormat::Float32))
    {
        REQUIRE(packed);
        REQUIRE(float32);
        const bool wide = format == dsp::SampleFormat::Int24;
        const int top = wide ? 8388607 : 32767;
        std::mt19937 rng(seed);
        std::uniform_int_distribution<int> v(-top - 1, top);
        for (int c = 0; c < channels; ++c)
        {
            float* f = dsp::writableChannel(float32.get(), c);
            for (int i = 0; i < frames; ++i)
            {
                // full-scale noise with a slow sine under it, so every interpolator has something to round
                const int x = (v(rng) / 4) + static_cast<int>(0.6 * top * std::sin(0.013 * i + c));
                const int y = std::clamp(x, -top - 1, top);
                if (wide)
                {
                    const auto u = static_cast<std::uint32_t>(y);
                    dsp::writableInt24(packed.get(), c)[i] = dsp::Int24 {
                        {static_cast<std::uint8_t>(u), static_cast<std::uint8_t>(u >> 8),
                         static_cast<std::uint8_t>(u >> 16)}};
                    // the decoder's 24-bit conversion: the value at the top of an int32, times 2^-31
                    f[i] = static_cast<float>(static_cast<std::int32_t>(u << 8)) * (1.0f / 2147483648.0f);
                }
                else
                {
                    dsp::writableInt16(packed.get(), c)[i] = static_cast<std::int16_t>(y);
                    f[i] = static_cast<float>(y) / 32768.0f; // the decoder's 16-bit conversion
                }
            }
        }
    }
};

bool sameBits(const std::vector<float>& a, const std::vector<float>& b)
{
    return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0;
}

struct Scenario
{
    InterpolatorKind quality;
    float cents;
    bool reverse, loop;
    std::int64_t start, length, loopStart;
    bool stock = false;
};

Rendered play(const dsp::SampleBuffer* b, const Scenario& s, int blocks)
{
    TrackVoice v;
    v.prepare(kRate, kBlockFrames);
    v.setSample(b);
    v.setQuality(s.quality);
    v.setStockPlayback(s.stock);
    auto out = run(v, blocks, [&](int block) {
        const auto p = playback(s.start, s.length, s.loop, s.loopStart, s.reverse, s.cents);
        if (block == 0 || block == blocks / 2) // the retrigger hands the first note to the tail
            v.start(p, 0.0f, block == 0 ? 0 : 17, 1.0f);
        if (block == blocks / 2 + 3)
            v.setModCents(static_cast<int>(engine::voice::ModSource::Transpose), 350.0f); // a pitch change while playing
    });
    v.setSample(nullptr);
    return out;
}
} // namespace

TEST_CASE("voice.int16: a 16- or 24-bit sample plays bit for bit as its float copy", "[voice][int16][int24]")
{
    const std::vector<Scenario> scenarios {
        {InterpolatorKind::Hermite4, 0.0f, false, false, 0, engine::voice::kWholeSample, 0},     // the copy path
        {InterpolatorKind::Hermite4, 0.0f, true, false, 0, engine::voice::kWholeSample, 0},      // reverse copy
        {InterpolatorKind::Hermite4, 300.0f, false, false, 1234, 20000, 0},                       // pitched
        {InterpolatorKind::Hermite4, -1900.0f, true, true, 500, 9000, 3000},                      // reverse loop
        {InterpolatorKind::Hermite4, 4800.0f, false, true, 0, engine::voice::kWholeSample, 7000}, // 16×: passes
        {InterpolatorKind::Hermite4, 4800.0f, true, false, 0, engine::voice::kWholeSample, 0},
        {InterpolatorKind::Hermite4, 37.0f, false, true, 3, 4001, 2999},                          // short loop seam
        {InterpolatorKind::Sinc16, 0.0f, false, false, 0, engine::voice::kWholeSample, 0},
        {InterpolatorKind::Sinc16, 700.0f, false, true, 100, 30000, 5000},
        {InterpolatorKind::Sinc16, -700.0f, true, true, 100, 30000, 5000},
        {InterpolatorKind::Sinc16, 3600.0f, true, false, 0, engine::voice::kWholeSample, 0},
        {InterpolatorKind::Linear, 450.0f, false, true, 0, 12000, 6000},
        {InterpolatorKind::Linear, -450.0f, true, false, 2, 12000, 0},
        {InterpolatorKind::Hermite4, -900.0f, false, true, 0, 40000, 0, true},
        {InterpolatorKind::Hermite4, -1200.0f, false, true, 39000, 1000, 39000, true},
        {InterpolatorKind::Hermite4, -900.0f, true, true, 0, 40000, 0, true},
    };
    for (const auto format : {dsp::SampleFormat::Int16, dsp::SampleFormat::Int24})
        for (const int channels : {1, 2})
        {
            const Pair pair(40000, channels, static_cast<std::uint32_t>(channels), format);
            for (std::size_t k = 0; k < scenarios.size(); ++k)
            {
                INFO("format " << static_cast<int>(format) << ", " << channels << " channel(s), scenario " << k);
                const auto a = play(pair.packed.get(), scenarios[k], 300);
                const auto b = play(pair.float32.get(), scenarios[k], 300);
                float peak = 0.0f;
                for (const float x : b.mainL)
                    peak = std::max(peak, std::abs(x));
                CHECK(peak > 0.1f); // it played
                CHECK(sameBits(a.mainL, b.mainL));
                CHECK(sameBits(a.mainR, b.mainR));
                CHECK(sameBits(a.tailL, b.tailL));
                CHECK(sameBits(a.tailR, b.tailR));
            }
            CHECK(pair.packed->refs.load() == 0); // every head released its reference
        }
}

TEST_CASE("stretch voice: float and packed pulls match the block reader through loops and retriggers",
          "[stretch][voice][int16][int24]")
{
    using engine::voice::StretchMode;
    const auto format = GENERATE(dsp::SampleFormat::Int16, dsp::SampleFormat::Int24);
    const auto mode = GENERATE(StretchMode::MasterTempo, StretchMode::TwoBand);
    const bool printed = GENERATE(false, true);
    for (int channels : {1, 2})
    {
        CAPTURE(format, mode, channels, printed);
        const Pair pair(5000, channels, 715u, format);
        auto render = [&](const SampleBuffer* sample, InterpolatorKind kind)
        {
            engine::voice::stretch::StretcherBank bank;
            bank.prepare(kRate, kBlockFrames);
            TrackVoice v;
            v.prepare(kRate, kBlockFrames);
            v.attachStretch(&bank, 0);
            v.setSample(sample);
            v.setQuality(kind);
            auto params = playback(3, 4611, true, 137, false, 300.0f);
            if (printed)
            {
                params.region.printedPhrase = true;
                params.region.loopStart = params.region.start;
                params.region.initialOffset = 413;
            }
            params.stretch = mode;
            auto audio = run(v, 224, [&](int block) {
                bank.beginBlock({});
                v.setTempo(block < 64 ? 96.0 : 240.0, 120.0f);
                if (block == 0 || block == 117)
                    v.start(params, 0.0f, block == 0 ? 0 : 17, 1.0f);
            });
            CHECK(v.stretching());
            return audio;
        };
        // At unity input step the linear reader returns the exact sample and always takes the block path.
        const auto reference = render(pair.float32.get(), InterpolatorKind::Linear);
        CHECK(std::any_of(reference.mainL.begin(), reference.mainL.end(), [](float x) { return std::abs(x) > 0.1f; }));
        CHECK(std::any_of(reference.tailL.begin(), reference.tailL.end(), [](float x) { return x != 0.0f; }));
        for (auto* sample : {pair.float32.get(), pair.packed.get()})
        {
            const auto out = render(sample, InterpolatorKind::Hermite4);
            CHECK(sameBits(reference.mainL, out.mainL));
            CHECK(sameBits(reference.mainR, out.mainR));
            CHECK(sameBits(reference.tailL, out.tailL));
            CHECK(sameBits(reference.tailR, out.tailR));
            CHECK(sample->refs.load() == 0);
        }
    }
}

TEST_CASE("voice.int16: the read head at any step reads the window it needs", "[voice][int16][int24]")
{
    const auto format = GENERATE(dsp::SampleFormat::Int16, dsp::SampleFormat::Int24);
    // Direct Head use (the shared core of TrackVoice and PreviewVoice) with steps past the voices' limit: one output
    // frame per pass and more, both directions, every interpolator.
    const Pair pair(6000, 2, 99, format);
    for (const auto kind : {InterpolatorKind::Hermite4, InterpolatorKind::Sinc16, InterpolatorKind::Linear})
        for (const double rate : {1.0, 0.25, 7.5, 31.0, 700.0})
            for (const bool reverse : {false, true})
            {
                INFO("format " << static_cast<int>(format) << " kind " << static_cast<int>(kind) << " rate " << rate
                               << " reverse " << reverse);
                engine::voice::Head h[2];
                const engine::voice::Region region {0, 0, 6000, false, reverse};
                std::vector<float> out[2][2];
                for (int which = 0; which < 2; ++which)
                {
                    const auto* b = which == 0 ? pair.packed.get() : pair.float32.get();
                    engine::voice::beginHead(h[which], b, region, engine::voice::kernels::toFixed(rate), kind);
                    alignas(16) float l[kBlockFrames], r[kBlockFrames], sl[kBlockFrames], sr[kBlockFrames];
                    float* o[2] = {l, r};
                    float* scratch[2] = {sl, sr};
                    for (int block = 0; block < 40 && h[which].active && ! h[which].finished; ++block)
                    {
                        engine::voice::renderHead(h[which], o, kBlockFrames, scratch);
                        out[which][0].insert(out[which][0].end(), l, l + kBlockFrames);
                        out[which][1].insert(out[which][1].end(), r, r + kBlockFrames);
                    }
                    engine::voice::endHead(h[which]);
                }
                REQUIRE_FALSE(out[0][0].empty());
                CHECK(sameBits(out[0][0], out[1][0]));
                CHECK(sameBits(out[0][1], out[1][1]));
            }
}

TEST_CASE("voice.int16: the voices' one sample reader (GRAIN, WAVE tables) reads int16 or 24-bit as its float copy",
          "[voice][int16][int24][grain]")
{
    const auto format = GENERATE(dsp::SampleFormat::Int16, dsp::SampleFormat::Int24);
    // readFrames is what the GRAIN cloud and the WAVE table builder read through: signed steps from any position,
    // whole frames at rate ±1 (the copy) included, every interpolator, mono and stereo.
    namespace k = engine::voice::kernels;
    for (const int channels : {1, 2})
    {
        const Pair pair(8000, channels, 7u + static_cast<std::uint32_t>(channels), format);
        std::mt19937 rng(42);
        std::uniform_real_distribution<double> at(800.0, 7000.0); // every tap inside the sample at these rates
        for (const auto kind : {InterpolatorKind::Hermite4, InterpolatorKind::Sinc16, InterpolatorKind::Linear})
            for (const double rate : {1.0, -1.0, 0.5, -0.75, 2.25, -3.0, 11.0})
                for (int trial = 0; trial < 8; ++trial)
                {
                    // half the trials on a whole frame (the unpitched copy at rate ±1)
                    const double pos = (trial & 1) != 0 ? std::floor(at(rng)) : at(rng);
                    INFO("format " << static_cast<int>(format) << " channels " << channels << " kind "
                                   << static_cast<int>(kind) << " rate " << rate << " pos " << pos);
                    constexpr int m = 64; // lint-ok: the reader's block
                    std::vector<float> out[2][2];
                    for (int which = 0; which < 2; ++which)
                    {
                        alignas(16) float l[m] = {}, r[m] = {};
                        float* o[2] = {l, r};
                        engine::voice::readFrames(which == 0 ? pair.packed.get() : pair.float32.get(),
                                                  k::toFixed(pos), k::toFixed(rate), kind, o, m);
                        out[which][0].assign(l, l + m);
                        out[which][1].assign(r, r + m);
                    }
                    CHECK(sameBits(out[0][0], out[1][0]));
                    if (channels == 2)
                        CHECK(sameBits(out[0][1], out[1][1]));
                }
    }
}

TEST_CASE("voice.int16: the BROWSE preview voice plays an int16 or 24-bit buffer as its float copy",
          "[voice][int16][int24]")
{
    const auto format = GENERATE(dsp::SampleFormat::Int16, dsp::SampleFormat::Int24);
    INFO("format " << static_cast<int>(format));
    const Pair pair(9000, 2, 5, format);
    std::vector<float> got[2][2];
    for (int which = 0; which < 2; ++which)
    {
        engine::voice::PreviewVoice v;
        v.prepare(kRate);
        v.install(which == 0 ? pair.packed.get() : pair.float32.get());
        for (int block = 0; block < 160; ++block)
        {
            alignas(16) float l[kBlockFrames] {}, r[kBlockFrames] {};
            {
                base::rt::ScopedRealtimeThread realtime;
                v.render(l, r);
            }
            got[which][0].insert(got[which][0].end(), l, l + kBlockFrames);
            got[which][1].insert(got[which][1].end(), r, r + kBlockFrames);
        }
        v.install(nullptr);
        alignas(16) float l[kBlockFrames] {}, r[kBlockFrames] {};
        for (int block = 0; block < 4; ++block)
            v.render(l, r); // the fade-out ends the head and drops its reference
    }
    CHECK(sameBits(got[0][0], got[1][0]));
    CHECK(sameBits(got[0][1], got[1][1]));
}

TEST_CASE("voice: touch strip scratches packed PCM bit for bit, then resumes sample playback", "[voice][scratch]")
{
    const auto format = GENERATE(dsp::SampleFormat::Int16, dsp::SampleFormat::Int24);
    const bool direct = GENERATE(false, true);
    const Pair b(10000, 2, 5, format);
    const auto playScratch = [direct](const dsp::SampleBuffer* sample) {
        TrackVoice voice;
        voice.prepare(kRate, kBlockFrames);
        voice.setSample(sample);
        std::int64_t high = 0, low = 0;
        const auto rendered = run(voice, 96, [&](int block) {
            const float position = block < 40 ? 0.7f + 0.007f * static_cast<float>(block)
                                              : 0.97f - 0.022f * static_cast<float>(block - 40);
            voice.setScratch(block < 82, position, block < 76, block >= 76 && block < 82, direct);
            if (block == 0)
                voice.start(playback(2000, 6000, false), 0, 17, 0);
        }, [&](int block) {
            if (block == 40)
                high = voice.position();
            if (block == 82)
                low = voice.position();
        });
        CHECK(high > 2100);
        CHECK(low >= 2000);
        CHECK(low < high);
        CHECK(voice.position() > low);
        CHECK(std::any_of(rendered.mainL.begin(), rendered.mainL.end(), [](float x) { return x != 0; }));
        return rendered;
    };
    const auto reference = playScratch(b.float32.get());
    const auto packed = playScratch(b.packed.get());
    CHECK(sameBits(reference.mainL, packed.mainL));
    CHECK(sameBits(reference.mainR, packed.mainR));
}

TEST_CASE("voice: scratch HOLD settles in place and silences a stationary sample", "[voice][scratch]")
{
    const TestBuffer b(std::vector<float>(4000, 0.25f));
    dsp::stretch::ScratchScrubber scrubber;
    scrubber.prepare(kRate);
    scrubber.reset(1000, 200, 3200, false);
    std::array<float, kBlockFrames> left {}, right {};
    const auto block = [&](bool contact) {
        base::rt::ScopedRealtimeThread realtime;
        scrubber.updateStrip(0.9f, contact, true, dsp::stretch::ScrubLaw::Direct);
        scrubber.render(*b.get(), left.data(), right.data(), kBlockFrames);
    };
    for (int i = 0; i < 16; ++i)
        block(true);
    CHECK(scrubber.positionFrames() > 1000);
    for (int i = 0; i < 200; ++i)
        block(false);
    const double held = scrubber.positionFrames();
    block(false);
    CHECK(std::abs(scrubber.currentRate()) < 0.01f);
    CHECK(std::abs(scrubber.positionFrames() - held) < 0.5);
    CHECK(std::all_of(left.begin(), left.end(), [](float x) { return x == 0; }));
}

TEST_CASE("voice: a stationary scratch fades into and out of the sample", "[voice][scratch-review]")
{
    const TestBuffer sample(std::vector<float>(8192, 0.5f));
    TrackVoice voice;
    voice.prepare(kRate, kBlockFrames);
    voice.setSample(sample.get());
    const auto signal = run(voice, 4, [&](int block) {
        if (block == 0)
            voice.start(playback(), 0, 0, 0);
        voice.setScratch(block == 1 || block == 2, 0.5f, true, false, false);
    });
    CHECK(signal.mainL[kBlockFrames - 1] == 0.5f);
    CHECK(signal.mainL[kBlockFrames] == Catch::Approx(signal.mainL[kBlockFrames - 1]).margin(0.02f));
    CHECK(signal.mainL[3 * kBlockFrames - 1] == 0.0f);
    CHECK(signal.mainL[3 * kBlockFrames] == Catch::Approx(0.0f).margin(0.02f));
    CHECK(signal.mainL.back() == 0.5f);
}

TEST_CASE("voice: scratching past the end of a slice does not hold a DC level", "[voice][scratch-review]")
{
    const TestBuffer sample(std::vector<float>(4000, 0.5f));
    dsp::stretch::ScratchScrubber scrubber;
    scrubber.prepare(kRate);
    scrubber.reset(2999, 1000, 3000, false);
    std::array<float, kBlockFrames> left {}, right {};
    {
        base::rt::ScopedRealtimeThread realtime;
        scrubber.updateStrip(0.25f, true, false, dsp::stretch::ScrubLaw::Velocity);
        scrubber.render(*sample.get(), left.data(), right.data(), kBlockFrames);
        scrubber.updateStrip(0.75f, true, false, dsp::stretch::ScrubLaw::Velocity);
        scrubber.render(*sample.get(), left.data(), right.data(), kBlockFrames);
    }
    CHECK(scrubber.currentRate() > 0.1f);
    CHECK(scrubber.positionFrames() == 2999);
    CHECK(std::all_of(left.begin(), left.end(), [](float x) { return x == 0; }));
}

TEST_CASE("voice: retriggering a stationary scratch keeps both outgoing tails silent", "[voice][scratch-retrigger]")
{
    const TestBuffer sample(std::vector<float>(8192, 0.5f), std::vector<float>(8192, -0.25f));
    TrackVoice voice;
    voice.prepare(kRate, kBlockFrames);
    voice.setSample(sample.get());
    const auto signal = run(voice, 6, [&](int block) {
        voice.setScratch(block > 0, 0.5f, true, true, false);
        if (block == 0 || block == 3 || block == 4)
            voice.start(playback(), 0.0f, block == 3 ? 17 : 0, 1.0f);
    });
    REQUIRE(signal.mainL[kBlockFrames - 1] == 0.5f);
    CHECK(signal.mainL[3 * kBlockFrames + 16] == 0.0f);
    const auto silent = [](float x) { return x == 0.0f; };
    CHECK(std::all_of(signal.tailL.begin(), signal.tailL.end(), silent));
    CHECK(std::all_of(signal.tailR.begin(), signal.tailR.end(), silent));
}

TEST_CASE("voice.int16: every packed stereo Hermite window length matches float storage", "[voice][int16][interp]")
{
    namespace k = engine::voice::kernels;
    const Pair pair(257, 2, 173u, dsp::SampleFormat::Int16);
    for (int span = 0; span <= 2 * (kBlockFrames - 1); ++span)
    {
        // Move the last of 64 cursors across exactly span source frames. The
        // four taps make the shortest window four samples and the longest 130.
        const auto step = std::min(2 * k::kOne, span * k::kOne / (kBlockFrames - 1) + 1);
        engine::voice::Head h;
        engine::voice::beginHead(h, pair.packed.get(), {}, step, InterpolatorKind::Hermite4);
        for (const auto pos : {k::Fixed {0}, h.stopD - kBlockFrames * step - 1})
        {
            CAPTURE(span, pos);
            h.d = pos;
            engine::StereoBlock actual, expected;
            float* dst[] {actual.l, actual.r};
            float* ref[] {expected.l, expected.r};
            engine::voice::readFrames(pair.float32.get(), pos, step, h.interp, ref, kBlockFrames);
            REQUIRE(engine::voice::readHermiteBlock(h, dst));
            CHECK(h.d == pos + kBlockFrames * step);
            CHECK(std::memcmp(actual.l, expected.l, sizeof(actual.l)) == 0);
            CHECK(std::memcmp(actual.r, expected.r, sizeof(actual.r)) == 0);
        }
        engine::voice::endHead(h);
    }
}

TEST_CASE("voice.int16: stereo Hermite blocks agree with the general reader up to the last tap",
          "[voice][int16][interp]")
{
    namespace k = engine::voice::kernels;
    const Pair pair(511, 2, 129u, dsp::SampleFormat::Int16);
    for (const auto* b : {pair.packed.get(), pair.float32.get()})
        for (const double rate : {0.001, 0.25, 0.819921, 1.00001, 1.5321, 2.0})
        {
            CAPTURE(rate, b->format);
            engine::voice::Head h;
            engine::voice::beginHead(h, b, {}, k::toFixed(rate), InterpolatorKind::Hermite4);
            const auto advance = kBlockFrames * h.step;
            for (auto pos : {k::Fixed {0}, k::toFixed(2.759), h.stopD - advance - 1})
            {
                h.d = pos;
                engine::StereoBlock actual, expected;
                float* out[2] = {actual.l, actual.r};
                float* ref[2] = {expected.l, expected.r};
                engine::voice::readFrames(b, pos, h.step, h.interp, ref, kBlockFrames);
                REQUIRE(engine::voice::readHermiteBlock(h, out));
                CHECK(h.d == pos + advance);
                CHECK(std::memcmp(actual.l, expected.l, sizeof(actual.l)) == 0);
                CHECK(std::memcmp(actual.r, expected.r, sizeof(actual.r)) == 0);
            }
            engine::StereoBlock untouched {};
            float* out[2] = {untouched.l, untouched.r};
            for (bool loop : {false, true})
            {
                h.loop = loop;
                const auto boundary = loop ? h.loopEndD - h.xfade : h.stopD;
                h.d = boundary - advance;
                CHECK_FALSE(engine::voice::readHermiteBlock(h, out));
                CHECK(h.d == boundary - advance);
                CHECK(untouched.l[0] == 0.0f);
                CHECK(untouched.r[0] == 0.0f);
            }
            engine::voice::endHead(h);
        }
}

TEST_CASE("voice.pitch: held OFF steps follow note, modulation and tuning edits", "[voice][pitch][int16]")
{
    Pair pair(8192, 2, 751, dsp::SampleFormat::Int16);
    auto render = [&](bool refresh) {
        TrackVoice v;
        v.prepare(kRate, kBlockFrames);
        v.setSample(pair.packed.get());
        auto p = playback(0, 8192, false, 0, false, -105.0f);
        return run(v, 28, [&](int block) {
            if (block == 0)
                v.start(p, 47.0f, 0, 1.0f);
            if (block == 4)
                v.setModCents(static_cast<int>(engine::voice::ModSource::Transpose), 301.0f);
            if (block == 8)
            {
                p.pitchCents = -431.0f;
                v.update(p);
            }
            if (block == 12)
                v.setPitchModulation({0.0f, 0.4513f, true});
            if (block == 16)
                v.setQuality(InterpolatorKind::Linear);
            if (block == 20)
                v.setPitchModulation({});
            if (block == 24)
                v.start(p, -321.0f, 17, 1.0f);
            if (refresh)
                v.update(p);
        });
    };
    const auto held = render(false);
    const auto refreshed = render(true);
    CHECK(sameBits(held.mainL, refreshed.mainL));
    CHECK(sameBits(held.mainR, refreshed.mainR));
    CHECK(sameBits(held.tailL, refreshed.tailL));
    CHECK(sameBits(held.tailR, refreshed.tailR));
}

TEST_CASE("voice.pitch: held stereo chords keep every harmony head through pitch edits", "[voice][pitch][chord-mode]")
{
    Pair pair(8192, 2, 407, dsp::SampleFormat::Int16);
    TrackVoice chord, reference;
    auto p = playback(0, 8192, false, 0, false, -373.0f);
    p.chord.count = 2;
    p.chord.intervals = {4, 7};
    for (auto* voice : {&chord, &reference})
    {
        voice->prepare(kRate, kBlockFrames);
        voice->setSample(pair.packed.get());
        voice->start(p, 0.0f, 0, 1.0f);
    }
    for (int block = 0; block < 24; ++block)
    {
        if (block == 10)
            for (auto* voice : {&chord, &reference})
                voice->setModCents(static_cast<int>(engine::voice::ModSource::Transpose), 228.0f);
        // Passing a layer forces the general reader. A single-head shortcut would drop the other two voices.
        engine::voice::LayerRead layer;
        float l[kBlockFrames] {}, r[kBlockFrames] {}, expectedL[kBlockFrames] {}, expectedR[kBlockFrames] {};
        float tailL[kBlockFrames] {}, tailR[kBlockFrames] {};
        {
            base::rt::ScopedRealtimeThread realtime;
            chord.render(l, r, tailL, tailR);
            reference.render(expectedL, expectedR, tailL, tailR, &layer);
        }
        CAPTURE(block);
        REQUIRE(std::memcmp(l, expectedL, sizeof(l)) == 0);
        REQUIRE(std::memcmp(r, expectedR, sizeof(r)) == 0);
    }
}

TEST_CASE("voice.int16: a one-shot can replay a shifted block only at its exact Q32 position",
          "[voice][int16][interp]")
{
    namespace k = engine::voice::kernels;
    const Pair a(32000, 2, 75u, dsp::SampleFormat::Int16);
    const Pair b(32000, 2, 76u, dsp::SampleFormat::Int16);
    // Exercise the packed and prepared readers with the same window. A change
    // of buffer must invalidate the old data even if the cursor still matches.
    dsp::prepareStereoView(*b.packed);
    REQUIRE(b.packed->stereoView.load() != nullptr);
    auto window = std::make_unique<engine::voice::HermiteWindow>();
    engine::voice::Head h;
    engine::StereoBlock actual, expected;
    float* out[2] = {actual.l, actual.r};
    float* ref[2] = {expected.l, expected.r};
    const auto check = [&](k::Fixed pos) {
        h.d = pos;
        engine::voice::readFrames(h.buf, pos, h.step, h.interp, ref, kBlockFrames);
        REQUIRE(engine::voice::readHermiteBlock(h, out, nullptr, window.get()));
        CHECK(h.d == pos + kBlockFrames * h.step);
        CHECK(std::memcmp(actual.l, expected.l, sizeof(actual.l)) == 0);
        CHECK(std::memcmp(actual.r, expected.r, sizeof(actual.r)) == 0);
    };
    for (const auto* sample : {a.packed.get(), b.packed.get()})
    {
        const auto step = k::toFixed(1.1739);
        engine::voice::beginHead(h, sample, {}, step, InterpolatorKind::Hermite4);
        const auto first = k::toFixed(153.375);
        check(first - kBlockFrames * step);
        REQUIRE(window->size == 0);
        for (int i = 0; i < window->kFrames; i += kBlockFrames)
            check(first + i * step);
        REQUIRE(window->size == window->kFrames);
        check(first + 19 * step);
        REQUIRE(window->next == 19 + kBlockFrames);
        check(h.d);
        CHECK(window->next == 19 + 2 * kBlockFrames);
        const auto aligned = first + 73 * step;
        h.d = aligned - 1;
        CHECK_FALSE(window->read(h, out));
        check(aligned - 1);
        check(aligned + 1);
        check(first - step);
        check(first + (window->kFrames - kBlockFrames) * step);
        check(first + (window->kFrames - kBlockFrames + 1) * step);
        for (int i = 0; i < 8; ++i)
        {
            ++h.step;
            check(first + i * kBlockFrames * h.step);
            CHECK(window->size == 0);
        }
        h.step = step;
        check(first - kBlockFrames * step);
        check(first);
        CHECK(window->size == kBlockFrames);
        engine::voice::endHead(h);
    }
}

TEST_CASE("voice.int16: repeated one-shots keep their own tails, pitch changes and sample after exchange",
          "[voice][int16][interp][exchange]")
{
    const Pair a(26000, 2, 191u, dsp::SampleFormat::Int16);
    const Pair b(26000, 2, 251u, dsp::SampleFormat::Int16);
    const auto render = [&](bool packed) {
        TrackVoice voice, other;
        for (auto* v : {&voice, &other})
            v->prepare(kRate, kBlockFrames);
        const auto* first = packed ? a.packed.get() : a.float32.get();
        const auto* second = packed ? b.packed.get() : b.float32.get();
        voice.setSample(first);
        other.setSample(second);
        const auto p = playback(13, 24000, false, 0, false, -417.0f);
        auto play = [&](int block) {
            if (block == 0 || block == 100 || block == 164 || block == 210 || block == 272)
                voice.start(p, 0.0f, block % kBlockFrames, 0.75f);
            if (block == 147)
                voice.setSample(second, true); // the old note still reads the first sample
            if (block == 196)
                voice.exchange(other);
            if (block == 245)
                voice.exchange(other);
            if (block == 296)
                voice.setModCents(static_cast<int>(engine::voice::ModSource::Transpose), 175.0f);
        };
        return run(voice, 360, play);
    };
    const auto packed = render(true);
    const auto reference = render(false);
    CHECK(sameBits(packed.mainL, reference.mainL));
    CHECK(sameBits(packed.mainR, reference.mainR));
    CHECK(sameBits(packed.tailL, reference.tailL));
    CHECK(sameBits(packed.tailR, reference.tailR));
    CHECK(a.packed->refs.load() == 0);
    CHECK(b.packed->refs.load() == 0);
}

TEST_CASE("voice.int16: a retrigger at a different offset reuses the exact pre-gain attack",
          "[voice][int16][interp]")
{
    namespace k = engine::voice::kernels;
    const Pair pair(8192, 2, 291u, dsp::SampleFormat::Int16);
    auto cache = std::make_unique<engine::voice::HermiteWindow>();
    engine::voice::Head h;
    const auto step = k::kOne / 2 + 768;
    engine::voice::beginHead(h, pair.packed.get(), {}, step, InterpolatorKind::Hermite4);
    const auto start = h.startD;
    const auto check = [&](int count) {
        CAPTURE(h.d, h.step, count);
        const auto pos = h.d;
        engine::StereoBlock actual {}, expected {};
        float* dst[] {actual.l, actual.r};
        float* ref[] {expected.l, expected.r};
        engine::voice::readFrames(pair.float32.get(), pos, h.step, h.interp, ref, count);
        const bool ok = count == kBlockFrames ? engine::voice::readHermiteBlock(h, dst, nullptr, cache.get())
                                              : engine::voice::readHermiteRange(h, dst, count, *cache);
        REQUIRE(ok);
        CHECK(h.d == pos + count * h.step);
        CHECK(std::memcmp(actual.l, expected.l, sizeof(actual.l)) == 0);
        CHECK(std::memcmp(actual.r, expected.r, sizeof(actual.r)) == 0);
    };

    // Fill with a partial first read, then change the split without changing pitch.
    check(19);
    check(kBlockFrames);
    check(54);
    REQUIRE(cache->size == 137);
    h.d = start;
    check(53);
    CHECK(cache->next == 53);
    check(kBlockFrames);
    check(20);
    CHECK(cache->next == 137);

    // Read through a prepared pair. One tick away from the cached grid must miss.
    dsp::prepareStereoView(*pair.packed);
    REQUIRE(pair.packed->stereoView.load() != nullptr);
    for (int count = 1; count <= kBlockFrames; ++count)
    {
        h.d = start + count * step + 1;
        check(count);
        CHECK(cache->next == 137);
    }
    h.d = start;
    h.step += 256;
    check(41);
    CHECK(cache->size == 41);
    CHECK(cache->next == 0);

    engine::StereoBlock output {};
    float* dst[] {output.l, output.r};
    h.d = h.stopD - h.step * 17;
    const auto before = h.d;
    CHECK_FALSE(engine::voice::readHermiteRange(h, dst, 17, *cache));
    CHECK(h.d == before);
    h.d = start;
    h.loop = true;
    CHECK_FALSE(engine::voice::readHermiteRange(h, dst, 12, *cache));
    CHECK(h.d == start);
    engine::voice::endHead(h);
}

TEST_CASE("voice.int16: partial stereo reads through a prepared view preserve padded edge taps",
          "[voice][int16][interp]")
{
    namespace k = engine::voice::kernels;
    const Pair pair(257, 2, 249u, dsp::SampleFormat::Int16);
    dsp::prepareStereoView(*pair.packed);
    REQUIRE(pair.packed->stereoView.load() != nullptr);
    for (const auto step : {k::kOne, -k::kOne, k::kOne + 257, -k::kOne / 2 - 1})
        for (const int count : {1, 3, 4, 17, 63, 64})
        {
            const auto pos = step > 0 ? 0 : 256 * k::kOne;
            CAPTURE(step, count);
            engine::StereoBlock actual {}, expected {};
            float* dst[] {actual.l, actual.r};
            float* ref[] {expected.l, expected.r};
            const auto kind = InterpolatorKind::Hermite4;
            engine::voice::readFrames(pair.float32.get(), pos, step, kind, ref, count);
            engine::voice::readFrames(pair.packed.get(), pos, step, kind, dst, count);
            CHECK(std::memcmp(actual.l, expected.l, sizeof(actual.l)) == 0);
            CHECK(std::memcmp(actual.r, expected.r, sizeof(actual.r)) == 0);
        }
}

TEST_CASE("voice.int16: stereo Hermite keeps the loop fade and the wrap at every block offset",
          "[voice][int16][interp][loop]")
{
    namespace k = engine::voice::kernels;
    const Pair pair(1024, 2, 903u, dsp::SampleFormat::Int16);
    dsp::prepareStereoView(*pair.packed);
    REQUIRE(pair.packed->stereoView.load() != nullptr);
    engine::voice::Head h;
    for (const auto step : {k::kOne / 2, k::kOne - 256, k::kOne + 1, k::kOne + 1234567, 2 * k::kOne})
    {
        engine::voice::Region region;
        region.loop = true;
        region.loopStart = 11;
        region.length = 977; // nonzero taps outside the region expose a premature wrap
        engine::voice::beginHead(h, pair.packed.get(), region, step, InterpolatorKind::Hermite4);
        REQUIRE(h.xfadeSilent);
        for (const auto boundary : {h.loopEndD - h.xfade, h.loopEndD})
            for (int count = 1; count <= kBlockFrames; ++count)
                for (const auto low : {k::Fixed {0}, step - 1})
                {
                    CAPTURE(step, boundary, count, low);
                    h.d = boundary - count * step + low;
                    auto refHead = h;
                    refHead.buf = pair.float32.get();
                    engine::StereoBlock actual {}, expected {}, scratch {};
                    float* dst[] {actual.l, actual.r};
                    float* ref[] {expected.l, expected.r};
                    float* tmp[] {scratch.l, scratch.r};
                    engine::voice::renderHead(refHead, ref, kBlockFrames, tmp);
                    REQUIRE(engine::voice::readHermiteBlock(h, dst));
                    CHECK(h.d == refHead.d);
                    CHECK(std::memcmp(actual.l, expected.l, sizeof(actual.l)) == 0);
                    CHECK(std::memcmp(actual.r, expected.r, sizeof(actual.r)) == 0);
                }
        engine::voice::endHead(h);
    }
}

TEST_CASE("voice.int16: a second seam or audible preroll stays with the general loop reader",
          "[voice][int16][interp][loop]")
{
    namespace k = engine::voice::kernels;
    const Pair pair(1024, 2, 610u, dsp::SampleFormat::Int16);
    dsp::prepareStereoView(*pair.packed);
    REQUIRE(pair.packed->stereoView.load() != nullptr);
    for (const int length : {80, 200})
    {
        engine::voice::Region region;
        region.loop = true;
        region.loopStart = length == 80 ? 0 : 64;
        region.length = length;
        engine::voice::Head h;
        engine::voice::beginHead(h, pair.packed.get(), region, 2 * k::kOne, InterpolatorKind::Hermite4);
        h.d = h.loopEndD - h.step;
        const auto before = h.d;
        engine::StereoBlock output {};
        float* dst[] {output.l, output.r};
        CHECK_FALSE(engine::voice::readHermiteBlock(h, dst));
        CHECK(h.d == before);
        CHECK(output.l[0] == 0.0f);
        CHECK(output.r[0] == 0.0f);
        engine::voice::endHead(h);
    }
}
