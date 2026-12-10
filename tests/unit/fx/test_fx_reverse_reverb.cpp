#include "unit/fx/FxTestUtil.h"

#include "base/os/Fpu.h"
#include "base/rt/RealtimeContract.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <numbers>

namespace
{
constexpr int kBlock = base::kBlockFrames;

struct Response
{
    double early = 0.0, late = 0.0, right = 0.0;
    float peak = 0.0f, residual = 0.0f;
    int peakFrame = 0;
    bool mono = true;
};

Response impulse(fx::EffectBase& effect, double fs, double time, bool excite = true)
{
    const auto ctx = fxtest::context(fs);
    const int length = static_cast<int>(time * fs), stop = static_cast<int>((time + 0.15) * fs);
    const int frames = stop + static_cast<int>(0.04 * fs);
    Response result;
    alignas(16) float l[kBlock], r[kBlock];
    base::rt::ScopedRealtimeThread realtime;
    for (int start = 0; start < frames; start += kBlock)
    {
        std::fill_n(l, kBlock, 0.0f);
        std::fill_n(r, kBlock, 0.0f);
        if (start == 0 && excite)
            l[0] = 1.0f; // a panned transient still produces a stereo swell
        effect.process(l, r, ctx);
        for (int i = 0; i < kBlock; ++i)
        {
            const int frame = start + i;
            const auto power = static_cast<double>(l[i]) * static_cast<double>(l[i]) +
                               static_cast<double>(r[i]) * static_cast<double>(r[i]);
            if (frame < length / 4)
                result.early += power;
            if (frame >= length * 3 / 4 && frame < stop)
                result.late += power;
            const float peak = std::max(std::abs(l[i]), std::abs(r[i]));
            if (peak > result.peak)
            {
                result.peak = peak;
                result.peakFrame = frame;
            }
            if (frame >= stop)
                result.residual = std::max(result.residual, peak);
            result.mono = result.mono && l[i] == r[i];
            result.right += static_cast<double>(r[i]) * static_cast<double>(r[i]);
        }
    }
    return result;
}
} // namespace

TEST_CASE("Reverse Reverb blooms toward the set time then drops away", "[fx][reversereverb]")
{
    const auto* descriptor = fx::EffectRegistry::builtin().find("reversereverb");
    REQUIRE(descriptor != nullptr);
    for (double fs : {44100.0, 96000.0})
    {
        auto effect = descriptor->create();
        effect->prepare(fs, kBlock);
        effect->setParam(1, 0.65f);
        effect->setParam(4, 1.0f);

        for (float time : {0.0f, 0.375f, 1.0f})
        {
            CAPTURE(fs, time);
            effect->setParam(0, time);
            effect->reset();
            const double seconds = 0.08 + 1.12 * static_cast<double>(time);
            const auto response = impulse(*effect, fs, seconds);
            CHECK(response.late > 10 * response.early);
            CHECK(response.peakFrame / fs >= 0.8 * seconds);
            CHECK(response.peakFrame / fs < seconds + 0.04);
            CHECK(response.residual < 1.e-5f);
            CHECK(response.right > 1.e-3);
            CHECK_FALSE(response.mono);
        }

        effect->setParam(4, 0.0f);
        effect->reset();
        CHECK(impulse(*effect, fs, 1.2).mono);
    }
}

TEST_CASE("Reverse Reverb discards pending reflections on reset during a time morph", "[fx][reversereverb]")
{
    const auto* descriptor = fx::EffectRegistry::builtin().find("reversereverb");
    REQUIRE(descriptor != nullptr);
    auto effect = descriptor->create();
    effect->prepare(44100.0, kBlock);
    effect->setParam(0, 1.0f);
    effect->reset();
    const auto ctx = fxtest::context();

    alignas(16) float l[kBlock], r[kBlock];
    for (int block = 0; block < 700; ++block)
    {
        std::fill_n(l, kBlock, 0.25f);
        std::fill_n(r, kBlock, -0.15f);
        effect->process(l, r, ctx);
    }
    effect->setParam(0, 0.0f);
    effect->process(l, r, ctx);
    effect->setParam(0, 1.0f);
    effect->reset();
    const auto response = impulse(*effect, 44100.0, 1.2, false);
    CHECK(response.peak == 0.0f);
}

TEST_CASE("Reverse Reverb rejects alias and image tones in the wet path", "[fx][reversereverb]")
{
    const auto* descriptor = fx::EffectRegistry::builtin().find("reversereverb");
    REQUIRE(descriptor != nullptr);
    constexpr auto rate = 44100.0;
    constexpr int kPeriod = 32;
    // At half rate, bin 11 (15.16 kHz) folds onto bin 5 (6.89 kHz).
    constexpr int kWetBin = 5, kImageBin = kPeriod / 2 - kWetBin;
    const auto ctx = fxtest::context(rate);
    const auto power = [&](int inputBin, int outputBin)
    {
        float tone[kPeriod], cosines[kPeriod], sines[kPeriod];
        constexpr double turn = 2.0 * std::numbers::pi / kPeriod;
        for (int i = 0; i < kPeriod; ++i)
        {
            tone[i] = static_cast<float>(0.5 * std::sin(turn * inputBin * i));
            cosines[i] = static_cast<float>(std::cos(turn * outputBin * i));
            sines[i] = static_cast<float>(std::sin(turn * outputBin * i));
        }

        auto effect = descriptor->create();
        effect->prepare(rate, kBlock);
        effect->setParam(0, 0.0f);
        effect->setParam(2, 1.0f);
        effect->setParam(4, 1.0f);
        effect->reset();

        double lCos = 0.0, lSin = 0.0, rCos = 0.0, rSin = 0.0;
        alignas(16) float l[kBlock], r[kBlock];
        base::rt::ScopedRealtimeThread realtime;
        constexpr int kWarm = 150, kMeasure = 32;
        for (int block = 0; block < kWarm + kMeasure; ++block)
        {
            for (int i = 0; i < kBlock; ++i)
                l[i] = r[i] = tone[i % kPeriod];
            effect->process(l, r, ctx);
            if (block < kWarm)
                continue;
            for (int i = 0; i < kBlock; ++i)
            {
                const auto cosine = cosines[i % kPeriod], sine = sines[i % kPeriod];
                lCos += static_cast<double>(l[i] * cosine);
                lSin += static_cast<double>(l[i] * sine);
                rCos += static_cast<double>(r[i] * cosine);
                rSin += static_cast<double>(r[i] * sine);
            }
        }
        return lCos * lCos + lSin * lSin + rCos * rCos + rSin * rSin;
    };

    const auto signal = power(kWetBin, kWetBin);
    REQUIRE(signal > 1.0);
    CHECK(power(kImageBin, kWetBin) < signal * 0.001);
    CHECK(power(kWetBin, kImageBin) < signal * 0.001);
}

TEST_CASE("Reverse Reverb starts a SHAPE lock without a wet-signal jump", "[fx][reversereverb]")
{
    const auto* descriptor = fx::EffectRegistry::builtin().find("reversereverb");
    REQUIRE(descriptor != nullptr);
    const auto ctx = fxtest::context();
    auto reference = descriptor->create();
    auto automated = descriptor->create();
    for (auto* effect : {reference.get(), automated.get()})
    {
        effect->prepare(ctx.sampleRate, kBlock);
        effect->setParam(0, 0.0f);
        effect->setParam(1, 0.0f);
        effect->reset();
    }

    alignas(16) float l[kBlock], r[kBlock], modL[kBlock], modR[kBlock];
    for (int block = 0; block <= 120; ++block)
    {
        for (int i = 0; i < kBlock; ++i)
        {
            const float t = static_cast<float>(block * kBlock + i);
            l[i] = modL[i] = 0.5f * std::sin(t * 0.073f);
            r[i] = modR[i] = 0.5f * std::cos(t * 0.12f);
        }
        if (block == 120)
            automated->setParam(1, 1.0f);
        reference->process(l, r, ctx);
        automated->process(modL, modR, ctx);
    }
    CHECK(modL[0] == l[0]);
    CHECK(modR[0] == r[0]);
    CHECK_FALSE(std::equal(modL, modL + kBlock, l));
}

TEST_CASE("Reverse Reverb avoids excessive resonant gain on sustained notes", "[fx][reversereverb]")
{
    const auto* descriptor = fx::EffectRegistry::builtin().find("reversereverb");
    REQUIRE(descriptor != nullptr);
    const auto ctx = fxtest::context();
    auto effect = descriptor->create();
    effect->prepare(ctx.sampleRate, kBlock);
    effect->setParam(0, 40.0f / 1120.0f); // 120 ms
    effect->setParam(1, 0.0f);
    effect->setParam(2, 1.0f);
    effect->setParam(4, 1.0f);

    // A sustained input close to a peak of the original shared stereo mode.
    const float radians = static_cast<float>(2.0 * std::numbers::pi * 1126.5 / ctx.sampleRate);
    alignas(16) float l[kBlock], r[kBlock];
    for (float polarity : {-1.0f, 1.0f})
    {
        effect->reset();
        float peak = 0.0f;
        for (int block = 0; block < 200; ++block)
        {
            for (int i = 0; i < kBlock; ++i)
            {
                const float phase = radians * static_cast<float>(block * kBlock + i);
                l[i] = 0.25f * std::sin(phase);
                r[i] = 0.25f * polarity * std::cos(phase);
            }
            effect->process(l, r, ctx);
            if (block >= 170)
                for (int i = 0; i < kBlock; ++i)
                    peak = std::max(peak, std::max(std::abs(l[i]), std::abs(r[i])));
        }
        CHECK(peak < 0.8f);
    }
}

TEST_CASE("Reverse Reverb renders the same impulse after the delay cursors wrap", "[fx][reversereverb]")
{
    const auto* descriptor = fx::EffectRegistry::builtin().find("reversereverb");
    REQUIRE(descriptor != nullptr);
    const auto ctx = fxtest::context();
    auto fresh = descriptor->create();
    auto running = descriptor->create();
    for (float time : {0.0f, 1.0f})
    {
        CAPTURE(time);
        for (auto* effect : {fresh.get(), running.get()})
        {
            effect->prepare(ctx.sampleRate, kBlock);
            effect->setParam(0, time);
            effect->reset();
        }
        alignas(16) float l[kBlock], r[kBlock], runningL[kBlock], runningR[kBlock];
        for (int i = 0; i < 1051; ++i)
        {
            std::fill_n(l, kBlock, 0.0f);
            std::fill_n(r, kBlock, 0.0f);
            running->process(l, r, ctx);
        }

        float delta = 0.0f;
        for (int block = 0; block < 975; ++block)
        {
            std::fill_n(l, kBlock, 0.0f);
            std::fill_n(r, kBlock, 0.0f);
            if (block == 0)
            {
                l[1] = 1.0f;
                r[6] = -0.75f;
            }
            std::copy_n(l, kBlock, runningL);
            std::copy_n(r, kBlock, runningR);
            fresh->process(l, r, ctx);
            running->process(runningL, runningR, ctx);
            for (int i = 0; i < kBlock; ++i)
            {
                delta = std::max(delta, std::abs(l[i] - runningL[i]));
                delta = std::max(delta, std::abs(r[i] - runningR[i]));
            }
        }
        CHECK(delta <= 1.e-7f);
    }
}

TEST_CASE("Reverse Reverb gives the same bits with denormals flushed as without", "[fx][reversereverb]")
{
    // On the unit, steady blocks run the paired NEON loops and the fused reflections only while FPSCR.FZ is set, as on
    // every DSP thread, and the per-frame loops and stage-by-stage reflections otherwise. Normal-level noise makes no
    // subnormals, so the two must agree bit for bit, including across ring wraps and the TONE and WIDTH transition.
    // Elsewhere this checks that the flush mode changes nothing.
    const auto* descriptor = fx::EffectRegistry::builtin().find("reversereverb");
    REQUIRE(descriptor != nullptr);
    for (double fs : {44100.0, 48000.0})
        for (float time : {0.0f, 0.37f, 1.0f})
        {
            CAPTURE(fs, time);
            const auto ctx = fxtest::context(fs);
            auto plain = descriptor->create();
            auto flushed = descriptor->create();
            for (auto* effect : {plain.get(), flushed.get()})
            {
                effect->prepare(fs, kBlock);
                effect->setParam(0, time);
                effect->reset();
            }
            std::uint32_t seed = 0x2545f491u;
            auto noise = [&seed]() noexcept
            {
                seed = seed * 1664525u + 1013904223u;
                return static_cast<float>(seed >> 8) / 16777216.0f - 0.5f;
            };
            alignas(16) float l[kBlock], r[kBlock], flushedL[kBlock], flushedR[kBlock];
            int differing = 0;
            for (int block = 0; block < 1600; ++block)
            {
                if (block == 1100)
                    for (auto* effect : {plain.get(), flushed.get()})
                    {
                        effect->setParam(2, 0.3f);
                        effect->setParam(4, 0.5f);
                    }
                for (int i = 0; i < kBlock; ++i)
                {
                    l[i] = noise();
                    r[i] = noise();
                }
                std::copy_n(l, kBlock, flushedL);
                std::copy_n(r, kBlock, flushedR);
                {
                    const base::os::KeepDenormalMode keep;
                    base::os::setDenormalsFlushToZero(false);
                    plain->process(l, r, ctx);
                }
                {
                    const base::os::ScopedDenormalsOff flush;
                    flushed->process(flushedL, flushedR, ctx);
                }
                if (std::memcmp(l, flushedL, sizeof l) != 0 || std::memcmp(r, flushedR, sizeof r) != 0)
                    ++differing;
            }
            CHECK(differing == 0);
        }
}
