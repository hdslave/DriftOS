#include "fx/effects/DynamicEq.h"

#include "fx/FxProcessor.h"
#include "fx/Knobs.h"
#include "fx/effects/Effects.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <numbers>

namespace
{
namespace d = base::deq;

struct Tone
{
    fx::DynamicEq eq;
    fx::ProcessContext ctx{44100, 120, true, 0, {}, 0};
    static constexpr int n = base::kBlockFrames;
    alignas(16) std::array<float, n> left{}, right{};
    double phase = 0;
    explicit Tone(double rate = 44100)
    {
        ctx.sampleRate = rate;
        eq.prepare(rate, n);
        set(d::Frequency, std::log10(50.0f) / 3); // 1 kHz
        eq.reset();
    }
    void set(d::Control control, float value) { eq.setParam(d::index(0, control), value); }

    // Anti-phase stereo, with one channel 18 dB down. Report the settled gain of the quieter channel.
    double run(int blocks, float amplitude, double hz = 1000)
    {
        double input = 0, output = 0;
        float linkError = 0;
        for (int b = 0; b < blocks; ++b)
        {
            for (int j = 0; j < n; ++j)
            {
                left[j] = amplitude * static_cast<float>(std::sin(phase));
                right[j] = -0.125f * left[j];
                phase += 2 * std::numbers::pi * hz / ctx.sampleRate;
                if (b >= blocks * 3 / 4)
                    input += static_cast<double>(right[j] * right[j]);
            }
            eq.process(left.data(), right.data(), ctx);
            for (int j = 0; j < n; ++j)
            {
                linkError = std::max(linkError, std::abs(0.125f * left[j] + right[j]));
                if (b >= blocks * 3 / 4)
                    output += static_cast<double>(right[j] * right[j]);
            }
        }
        CHECK(linkError < 1e-6f);
        return amplitude == 0 ? 0 : 10 * std::log10(output / input);
    }
};
} // namespace

TEST_CASE("dynamic EQ: neutral is bit-transparent and static EQ needs no detector gain", "[fx][dynamiceq]")
{
    for (double fs : {44100., 48000., 96000.})
    {
        CAPTURE(fs);
        Tone t(fs);
        CHECK(t.eq.latencySamples() == 0);
        CHECK(t.run(100, 0.4f) == 0);
        t.set(d::Gain, 0.7f);
        CHECK(t.run(120, 0.4f) == Catch::Approx(6).margin(0.02));
        CHECK(t.eq.telemetry(0) == 0);
        t.set(d::Mode, 0);
        CHECK(t.run(60, 0.4f) == 0);
    }
}

TEST_CASE("dynamic EQ: detector is frequency selective, stereo linked, and independent of earlier bands", "[fx][dynamiceq]")
{
    Tone t;
    t.eq.setParam(0, 0.25f); // -9 dB max, -24 dB threshold and 3:1
    t.set(d::Q, 0.4f);
    t.eq.setParam(d::index(1, d::Frequency), std::log10(50.0f) / 3);
    t.eq.reset();
    CHECK(t.run(220, 0.5f, 100) == Catch::Approx(0).margin(0.02));
    CHECK(t.run(220, 0.5f) == Catch::Approx(-9).margin(0.04));
    CHECK(t.eq.telemetry(0) == Catch::Approx(-9).margin(0.01));
    CHECK(t.eq.telemetry(4) == Catch::Approx(-6.02).margin(0.1));
    CHECK(t.eq.telemetry(5) == Catch::Approx(-6.02).margin(0.1));
    t.eq.setParam(0, 0.75f);
    t.eq.reset();
    CHECK(t.run(220, 0.5f) == Catch::Approx(9).margin(0.04));
    t.set(d::Threshold, 0.75f); // -18 dB, 12 dB over
    t.set(d::Ratio, 1.0f / 19); // 2:1
    t.eq.reset();
    CHECK(t.run(220, 0.5f) == Catch::Approx(6).margin(0.1));
    t.set(d::Ratio, 0);
    t.eq.reset();
    CHECK(t.run(60, 0.5f) == 0);
}

TEST_CASE("dynamic EQ: attack and release track exact times across rate changes and between knob steps", "[fx][dynamiceq]")
{
    Tone t;
    for (double fs : {44100., 48000., 96000., 44100.})
    {
        for (float value : {0.0f, 0.00311f, 0.031f, 0.05981f, 0.1471f, 0.3567f, 0.5f, 0.504f, 0.93f, 1.0f})
        {
            CAPTURE(fs, value);
            t.ctx.sampleRate = fs;
            t.eq.prepare(fs, Tone::n);
            t.set(d::Frequency, std::log10(50.0f) / 3);
            t.set(d::Attack, value);
            t.set(d::Release, value);
            t.eq.reset();
            t.run(32, 0.5f); // settle the key with zero range
            t.eq.setParam(0, 0.25f);
            t.set(d::Threshold, 0);
            t.run(1, 0.5f);
            const double ms = 1000.0 * Tone::n / fs;
            const double attack = -9 * (1 - std::exp(-ms / static_cast<double>(d::attack(value))));
            CHECK(t.eq.telemetry(0) == Catch::Approx(attack).margin(1e-5));
            t.set(d::Threshold, 1);
            t.run(1, 0.5f);
            const double release = attack * std::exp(-ms / static_cast<double>(d::release(value)));
            CHECK(t.eq.telemetry(0) == Catch::Approx(release).margin(1e-5));
        }
    }
}

TEST_CASE("dynamic EQ: below threshold lift and shelf directions", "[fx][dynamiceq]")
{
    Tone t;
    t.eq.setParam(0, 0.75f);
    t.set(d::Mode, 1);
    t.eq.reset();
    CHECK(t.run(200, 0.01f) == Catch::Approx(9).margin(0.05));
    CHECK(t.run(840, 0.5f) == Catch::Approx(0).margin(0.05));
    for (const float shape : {0.0f, 1.0f})
    {
        t.set(d::Mode, 0.5f);
        t.set(d::Shape, shape);
        t.eq.reset();
        CHECK(t.run(240, 0.5f, shape == 0 ? 50 : 12000) == Catch::Approx(9).margin(0.1));
        t.eq.reset();
        CHECK(t.run(240, 0.5f, shape == 0 ? 12000 : 50) == Catch::Approx(0).margin(0.1));
    }
}

TEST_CASE("dynamic EQ: attack and release respond to time controls and settle to idle", "[fx][dynamiceq]")
{
    Tone quick, slow;
    for (Tone* t : {&quick, &slow})
    {
        t->eq.setParam(0, 0.25f);
        t->set(d::Attack, t == &quick ? 0 : 1);
        t->set(d::Release, t == &quick ? 0 : 1);
        t->run(10, 0.5f);
        CHECK(t->eq.needsSilentInput(t->ctx));
    }
    CHECK(quick.eq.telemetry(0) < -8);
    CHECK(slow.eq.telemetry(0) > -1);
    for (Tone* t : {&quick, &slow})
    {
        t->run(600, 0.5f);
        t->run(140, 0);
    }
    CHECK_FALSE(quick.eq.needsSilentInput(quick.ctx));
    CHECK(slow.eq.telemetry(0) < -7);
    slow.eq.reset();
    CHECK_FALSE(slow.eq.needsSilentInput(slow.ctx));
    CHECK(slow.eq.telemetry(0) == 0);
}

TEST_CASE("dynamic EQ: changing shape as the signal stops clears the old key level", "[fx][dynamiceq]")
{
    Tone t;
    t.run(20, 0.5f);
    REQUIRE(t.eq.telemetry(4) > -10);
    t.set(d::Shape, 0);
    t.run(80, 0);
    CHECK(t.eq.telemetry(4) == -120);
    t.eq.setParam(0, 0.25f);
    t.run(80, 0);
    CHECK(t.eq.telemetry(0) == 0);
}

TEST_CASE("dynamic EQ: retuning one key preserves adjacent stereo detectors and audio", "[fx][dynamiceq]")
{
    for (int band = 0; band < d::kBands; ++band)
    {
        CAPTURE(band);
        const int other = band ^ 1;
        Tone reference, edited;
        for (Tone* t : {&reference, &edited})
        {
            t->eq.setParam(other, 0.25f);
            t->eq.setParam(d::index(other, d::Frequency), 0.0f);
            t->eq.setParam(d::index(other, d::Q), 1.0f);
            t->eq.reset();
            t->run(400, 0.35f, 20);
        }
        // The retuned key is metering only. Compare a resonant neighbour with an
        // untouched instance while switching between steady and moving key paths.
        REQUIRE(reference.eq.telemetry(other) < -8);
        for (float shape : {1.0f, 0.0f, 0.5f})
        {
            edited.eq.setParam(d::index(band, d::Shape), shape);
            edited.eq.setParam(d::index(band, d::Q), shape);
            edited.eq.setParam(d::index(band, d::Frequency), 1 - shape);
            for (int i = 0; i < 16; ++i)
            {
                reference.run(1, 0.1f, 20);
                edited.run(1, 0.1f, 20);
                REQUIRE(edited.eq.telemetry(d::kBands + other) == reference.eq.telemetry(d::kBands + other));
                REQUIRE(edited.left == reference.left);
                REQUIRE(edited.right == reference.right);
            }
        }
    }
}

TEST_CASE("dynamic EQ: regrouping shelf keys preserves each channel across blocks", "[fx][dynamiceq]")
{
    // Compare a fixed high shelf against one whose three neighbours change
    // shape. Only the selected band alters the audio. Exercise every lane.
    for (int band = 0; band < d::kBands; ++band)
    {
        Tone reference, edited;
        for (auto* t : {&reference, &edited})
        {
            t->eq.setParam(band, 0.2f);
            t->eq.setParam(d::index(band, d::Shape), 1);
            t->eq.setParam(d::index(band, d::Frequency), 0.65f);
            t->eq.setParam(d::index(band, d::Threshold), 0.7f);
            t->eq.reset();
        }
        // Visit both pairings, the four-high-pass path and a mixed bank.
        int frame = 0;
        for (int high : {15, 5, 15, 9, 0, 15})
        {
            CAPTURE(band, high);
            for (int k = 0; k < d::kBands; ++k)
                if (k != band)
                    edited.eq.setParam(d::index(k, d::Shape), (high & (1 << k)) ? 1.0f : 0.0f);
            for (int block = 0; block < 6; ++block)
            {
                for (int j = 0; j < Tone::n; ++j, ++frame)
                {
                    reference.left[j] = edited.left[j] = frame % 31 == 0 ? 0.5f : -0.03f;
                    reference.right[j] = edited.right[j] = frame % 43 == 0 ? -0.7f : 0.1f;
                }
                for (auto* t : {&reference, &edited})
                    t->eq.process(t->left.data(), t->right.data(), t->ctx);
                REQUIRE(edited.eq.telemetry(d::kBands + band) == reference.eq.telemetry(d::kBands + band));
                REQUIRE(edited.eq.telemetry(band) == reference.eq.telemetry(band));
                REQUIRE(edited.left == reference.left);
                REQUIRE(edited.right == reference.right);
            }
        }
    }
}

TEST_CASE("dynamic EQ: four bell keys match mixed pairs through independent stereo retunes",
          "[fx][dynamiceq][automation]")
{
    for (int band = 0; band < d::kBands; ++band)
    {
        Tone bells, mixed;
        // Only the selected band changes audio. A silent shelf in the other
        // pair keeps the reference on the two-key detector throughout.
        mixed.eq.setParam(d::index(band ^ 2, d::Shape), 0);
        for (auto* t : {&bells, &mixed})
        {
            t->eq.setParam(band, 0.2f);
            t->eq.setParam(d::index(band, d::Threshold), 0.7f);
            t->eq.reset();
        }
        int frame = 0;
        for (int block = 0; block < 80; ++block)
        {
            if (block == 8 || block == 45)
                for (auto* t : {&bells, &mixed})
                {
                    t->eq.setParam(d::index(band, d::Frequency), block == 8 ? 0.85f : 0.14f);
                    t->eq.setParam(d::index(band, d::Q), block == 8 ? 0.1f : 0.94f);
                }
            for (int j = 0; j < Tone::n; ++j, ++frame)
            {
                bells.left[j] = mixed.left[j] = frame % 31 == 0 ? 0.5f : -0.03f;
                bells.right[j] = mixed.right[j] = frame % 43 == 0 ? -0.7f : 0.1f;
            }
            for (auto* t : {&bells, &mixed})
                t->eq.process(t->left.data(), t->right.data(), t->ctx);
            CAPTURE(band, block);
            REQUIRE(bells.eq.telemetry(d::kBands + band) == mixed.eq.telemetry(d::kBands + band));
            REQUIRE(bells.eq.telemetry(band) == mixed.eq.telemetry(band));
            REQUIRE(bells.left == mixed.left);
            REQUIRE(bells.right == mixed.right);
        }
    }
}

TEST_CASE("dynamic EQ: extreme retunes stay finite and reset is repeatable", "[fx][dynamiceq]")
{
    Tone t;
    for (int block = 0; block < 300; ++block)
    {
        for (int k = 0; k < base::kEffectKnobs; ++k)
            t.eq.setParam(k, ((k * 13 + block) % 5) < 2 ? 1.0f : 0.0f);
        t.run(1, 0.04f);
        for (const auto v : t.left)
            REQUIRE(std::isfinite(v));
    }
    t.eq.reset();
    t.phase = 0;
    t.run(30, 0.1f);
    const auto first = t.left;
    t.eq.reset();
    t.phase = 0;
    t.run(30, 0.1f);
    CHECK(t.left == first);
}

TEST_CASE("dynamic EQ: the narrowest bell and its key reach 20 kHz", "[fx][dynamiceq]")
{
    for (double fs : {44100., 48000., 96000.})
    {
        CAPTURE(fs);
        Tone t(fs);
        t.set(d::Frequency, 1);
        t.set(d::Q, 1);
        t.set(d::Gain, 1);
        t.eq.reset();
        CHECK(t.run(400, 0.125f, 20000) == Catch::Approx(15).margin(0.01));
        CHECK(t.eq.telemetry(4) == Catch::Approx(-18.0618).margin(0.15));
        t.set(d::Gain, 0.5f);
        t.set(d::Threshold, 0.25f);
        t.eq.setParam(0, 0.25f);
        t.eq.reset();
        CHECK(t.run(400, 0.125f, 20000) == Catch::Approx(-9).margin(0.01));
    }
}

TEST_CASE("dynamic EQ: a faster key leaves the old bass peak behind", "[fx][dynamiceq]")
{
    Tone t;
    t.set(d::Frequency, 0);
    t.eq.reset();
    t.run(522, 0.5f, 20);
    REQUIRE(t.eq.telemetry(4) > -7);
    t.set(d::Frequency, 0.9f);
    t.run(1, 0);
    CHECK(t.eq.telemetry(4) < -40);
}

TEST_CASE("dynamic EQ: a small release at high gain does not jump to the target", "[fx][dynamiceq]")
{
    Tone t;
    t.set(d::Threshold, 0);
    t.set(d::Attack, 0);
    t.set(d::Release, 1);
    t.eq.setParam(0, 0.25f);
    t.eq.reset();
    t.run(40, 0.5f);
    REQUIRE(t.eq.telemetry(0) == -9);
    constexpr float value = 0.25005f;
    const double target = static_cast<double>(d::range(value));
    t.eq.setParam(0, value);
    for (int i = 1; i <= 5; ++i)
    {
        t.run(128, 0.5f);
        const double seconds = i * 128 * Tone::n / t.ctx.sampleRate;
        const double expected = target + (-9 - target) * std::exp(-seconds / 2.0);
        CHECK(t.eq.telemetry(0) == Catch::Approx(expected).margin(1e-6).epsilon(0));
    }
}

TEST_CASE("dynamic EQ: unprefetched activation meters stereo peaks across the insert fade", "[fx][dynamiceq]")
{
    fx::FxProcessor slot;
    const fx::EffectDescriptor* types[] = {&fx::effects::kDynamicEqEffect};
    slot.build(fx::SlotKind::Insert, types, fx::Instances::OnDemand);
    REQUIRE(slot.prepare(44100, Tone::n));
    for (const auto& p : fx::kDynamicEqParamSet.params)
        slot.setParam(0, p.k, p.defInsert);
    slot.setParam(0, d::kMix, 0.5f);
    slot.setParam(0, d::kOutput, 0.7f);
    slot.requestType(0);
    slot.setMetered(true);
    auto instance = slot.makeInstance(0);
    REQUIRE(instance);
    REQUIRE(slot.adopt(0, instance.release()) == nullptr);

    fx::ProcessContext ctx{44100, 120, true, 0, {}, 0};
    for (int lane = 0; lane < 4; ++lane)
    {
        // Each channel peaks in a different block. Move both peaks through all four SIMD lanes.
        float expectedLeft = 0, expectedRight = 0;
        for (int block = 0; block < 2; ++block)
        {
            float l[Tone::n]{}, r[Tone::n]{};
            l[lane + 4] = block == 0 ? -0.75f : 0.125f;
            r[Tone::n - 1 - lane] = block == 0 ? 0.0625f : -0.5f;
            REQUIRE(slot.process(l, r, ctx));
            for (int i = 0; i < Tone::n; ++i)
            {
                expectedLeft = std::max(expectedLeft, std::abs(l[i]));
                expectedRight = std::max(expectedRight, std::abs(r[i]));
            }
        }
        const auto peaks = slot.takeMeters();
        CHECK(peaks.in[0] == 0.75f);
        CHECK(peaks.in[1] == 0.5f);
        CHECK(peaks.out[0] == expectedLeft);
        CHECK(peaks.out[1] == expectedRight);
        const auto cleared = slot.takeMeters();
        for (int ch : {0, 1})
        {
            CHECK(cleared.in[ch] == 0);
            CHECK(cleared.out[ch] == 0);
        }
    }
}

TEST_CASE("dynamic EQ: every mixed key follows the same dry input as a uniform bank", "[fx][dynamiceq]")
{
    // Each band gets a different frequency, Q and direction. Its neighbour's
    // shape must never affect the selected tap or the measured peak.
    const auto setup = [](Tone& t, int code) {
        for (int b = 0; b < d::kBands; ++b, code /= 3)
        {
            t.eq.setParam(b, b % 2 ? 0.75f : 0.25f);
            t.eq.setParam(d::index(b, d::Frequency), 0.12f + 0.26f * b);
            t.eq.setParam(d::index(b, d::Q), 0.09f + 0.25f * b);
            t.eq.setParam(d::index(b, d::Shape), 0.5f * (code % 3));
            t.eq.setParam(d::index(b, d::Gain), 0.4f + 0.07f * b);
        }
        t.eq.reset();
        for (int i = 0; i < Tone::n; ++i)
        {
            t.left[i] = i % 5 == 0 ? -0.125f : 0.0625f;
            t.right[i] = i == 13 ? 0.75f : -0.03125f;
        }
        t.eq.process(t.left.data(), t.right.data(), t.ctx);
    };
    Tone refs[3];
    for (int s = 0; s < 3; ++s)
        setup(refs[s], s * (1 + 3 + 9 + 27));
    for (int code = 0; code < 81; ++code)
    {
        Tone mixed;
        setup(mixed, code);
        int keys = code;
        for (int b = 0; b < d::kBands; ++b, keys /= 3)
        {
            CAPTURE(code, b);
            const auto& ref = refs[keys % 3].eq;
            CHECK(mixed.eq.telemetry(b) == ref.telemetry(b));
            CHECK(mixed.eq.telemetry(b + d::kBands) == ref.telemetry(b + d::kBands));
        }
    }
}

TEST_CASE("dynamic EQ: a cleared insert replays the preset exactly across sample rates", "[fx][dynamiceq]")
{
    Tone reused;
    std::array<float, base::kEffectKnobs> saved{};
    for (const auto& p : fx::kDynamicEqParamSet.params)
        saved[p.k] = p.defInsert;
    saved[0] = 0.23f;
    saved[d::index(0, d::Shape)] = 0;
    saved[d::index(3, d::Shape)] = 1;
    saved[d::index(3, d::Gain)] = 0.8f;
    saved[d::index(0, d::Attack)] = 0.041f;
    saved[d::kOutput] = 0.48f;
    for (double rate : {44100., 96000., 44100.})
    {
        CAPTURE(rate);
        Tone fresh(rate);
        reused.ctx.sampleRate = rate;
        reused.eq.prepare(rate, Tone::n);
        const auto activate = [&](Tone& t) {
            for (int k = 0; k < base::kEffectKnobs; ++k)
                t.eq.setParam(k, saved[k]);
            t.eq.reset();
            t.phase = 0;
            t.run(6, 0.5f, 65);
        };
        activate(fresh);
        activate(reused);
        reused.set(d::Frequency, 0.8f);
        reused.set(d::Threshold, 0.14f);
        reused.run(1, 0.2f);
        reused.eq.setOption(fx::kClearState, 1);
        activate(reused);
        CHECK(fresh.left == reused.left);
        CHECK(fresh.right == reused.right);
        for (int i = 0; i < 2 * d::kBands; ++i)
            CHECK(fresh.eq.telemetry(i) == reused.eq.telemetry(i));
    }
}

TEST_CASE("dynamic EQ: unprimed replay matches individual edits for every key pair", "[fx][dynamiceq]")
{
    Tone replay, edits;
    std::array<float, base::kEffectKnobs> saved{};
    constexpr float attacks[] = {0.00311f, 0.05981f, 0.1471f, 0.9465f};
    for (int pattern = 0; pattern < 9; ++pattern)
    {
        CAPTURE(pattern);
        const float offset = pattern % 2 ? 0.0021f : 0.0f;
        for (int b = 0; b < d::kBands; ++b)
        {
            saved[b] = (b % 2 ? 0.8f : 0.3f) + offset;
            saved[d::index(b, d::Frequency)] = 0.18f + 0.21f * b + offset;
            saved[d::index(b, d::Gain)] = 0.72f - 0.043f * b + offset;
            saved[d::index(b, d::Q)] = 0.1f + 0.017f * b + offset;
            saved[d::index(b, d::Threshold)] = 0.3f + 0.087f * b + offset;
            saved[d::index(b, d::Ratio)] = 0.371f + 0.081f * b + offset;
            saved[d::index(b, d::Attack)] = attacks[b] + offset;
            saved[d::index(b, d::Release)] = 0.0367f + 0.259f * b + offset;
            saved[d::index(b, d::Mode)] = b % 2 ? 0.5f : 1.0f;
            saved[d::index(b, d::Shape)] = 0.5f * (b % 2 ? pattern % 3 : pattern / 3);
        }
        saved[d::kOutput] = 0.44f + offset;
        saved[d::kMix] = 0.5f;
        replay.eq.restoreParams(saved);
        for (int k = 0; k < base::kEffectKnobs; ++k)
            edits.eq.setParam(k, saved[k]);
        replay.eq.reset();
        edits.eq.reset();
        for (float amplitude : {0.5f, 0.001f})
        {
            replay.run(1, amplitude);
            edits.run(1, amplitude);
            CHECK(replay.left == edits.left);
            CHECK(replay.right == edits.right);
            for (int k = 0; k < 2 * d::kBands; ++k)
                CHECK(replay.eq.telemetry(k) == edits.eq.telemetry(k));
        }
    }
}

TEST_CASE("dynamic EQ: both pipelined bands advance the mix on the same sample", "[fx][dynamiceq]")
{
    using dsp::strip::Svf;
    constexpr int n = dsp::strip::kSub;
    for (bool bells : {true, false})
    {
        CAPTURE(bells);
        Svf a, b;
        a.design(bells ? Svf::Bell : Svf::LowShelf, 44100, 180, 1.3, -12);
        b.design(bells ? Svf::Bell : Svf::HighShelf, 44100, 8200, 0.7, 9);
        auto refA = a, refB = b;
        const Svf::Mix fromA{1, 0.25f, 0}, fromB{1, -0.75f, 0};
        std::array<float, n> left{}, right{};
        for (int i = 0; i < n; ++i)
        {
            left[i] = (i + 1) * 0.02f;
            right[i] = i % 2 == 0 ? -0.2f : 0.125f;
        }
        auto expectedL = left, expectedR = right;
        // Independent serial reference, one sample per filter at a time.
        const auto reference = [&](Svf& f, Svf::Mix m) {
            const Svf::Mix delta{(f.m0 - m.m0) / n, (f.m1 - m.m1) / n, (f.m2 - m.m2) / n};
            for (int i = 0; i < n; ++i)
            {
                f.m0 = (m.m0 += delta.m0);
                f.m1 = (m.m1 += delta.m1);
                f.m2 = (m.m2 += delta.m2);
                f.processScalar(&expectedL[i], &expectedR[i], 1);
            }
        };
        reference(refA, fromA);
        reference(refB, fromB);
        if (bells)
            Svf::processPair<Svf::Ramp::Bell>(a, b, left.data(), right.data(), n, fromA, fromB);
        else
            Svf::processPair<Svf::Ramp::Full>(a, b, left.data(), right.data(), n, fromA, fromB);
        CHECK(left == expectedL);
        CHECK(right == expectedR);
    }
}

TEST_CASE("dynamic EQ: four moving bands preserve stereo polarity and detector levels", "[fx][dynamiceq]")
{
    for (double fs : {44100., 48000., 96000.})
    {
        Tone normal(fs), swapped(fs);
        for (int b = 0; b < d::kBands; ++b)
            for (auto* t : {&normal, &swapped})
            {
                t->eq.setParam(b, b % 2 ? 0.35f : 0.65f);
                t->eq.setParam(d::index(b, d::Gain), b % 2 ? 0.4f : 0.6f);
                t->eq.setParam(d::index(b, d::Q), 0.1f + b * 0.1f);
                t->eq.setParam(d::index(b, d::Shape), 0.5f);
            }
        normal.eq.reset();
        swapped.eq.reset();
        for (int block = 0; block < 64; ++block)
        {
            CAPTURE(fs, block);
            for (int b = 0; b < d::kBands; ++b)
            {
                const float position = static_cast<float>((block * 3 + b * 13) % 64) / 64;
                const float shape = block < 16 ? 0.5f : block < 32 ? 1.0f : 0.5f * (b % 3);
                for (auto* t : {&normal, &swapped})
                {
                    t->eq.setParam(d::index(b, d::Frequency), position);
                    t->eq.setParam(d::index(b, d::Shape), shape);
                }
            }
            for (int i = 0; i < Tone::n; ++i)
            {
                normal.left[i] = swapped.right[i] = (i + block) % 7 == 0 ? 0.125f : -0.03125f;
                normal.right[i] = swapped.left[i] = -0.25f * normal.left[i];
            }
            for (auto* t : {&normal, &swapped})
                t->eq.process(t->left.data(), t->right.data(), t->ctx);
            REQUIRE(normal.left == swapped.right);
            REQUIRE(normal.right == swapped.left);
            for (int i = 0; i < Tone::n; ++i)
                REQUIRE(normal.right[i] == -0.25f * normal.left[i]);
            for (int k = 0; k < 2 * d::kBands; ++k)
                REQUIRE(normal.eq.telemetry(k) == swapped.eq.telemetry(k));
        }
    }
}

TEST_CASE("dynamic EQ: a lone moving bell follows the same stereo ramp in any band", "[fx][dynamiceq]")
{
    Tone a, b;
    for (int i = 0; i < d::kBands; ++i)
        for (auto* t : {&a, &b})
        {
            t->eq.setParam(i, 0.5f);
            t->eq.setParam(d::index(i, d::Gain), 0.5f);
            t->eq.setParam(d::index(i, d::Shape), 0.5f);
            t->eq.setParam(d::index(i, d::Mode), 0.5f);
            t->eq.setParam(d::index(i, d::Frequency), 0.45f);
            t->eq.setParam(d::index(i, d::Q), 0.12f);
        }
    a.eq.reset();
    b.eq.reset();
    constexpr int last = d::kBands - 1;
    for (int block = 0; block < 96; ++block)
    {
        const float gain = block < 32 ? 0.8f : (block < 64 ? 0.2f : 0.5f);
        a.eq.setParam(d::index(0, d::Gain), gain);
        b.eq.setParam(d::index(last, d::Gain), gain);
        for (int j = 0; j < Tone::n; ++j)
        {
            a.left[j] = b.left[j] = j == 3 ? 0.375f : 0.0f;
            a.right[j] = b.right[j] = j == 27 ? -0.25f : 0.0f;
        }
        a.eq.process(a.left.data(), a.right.data(), a.ctx);
        b.eq.process(b.left.data(), b.right.data(), b.ctx);
        REQUIRE(a.left == b.left);
        REQUIRE(a.right == b.right);
        if (block == 24)
            CHECK(a.left[4] != 0.0f);
    }
}

TEST_CASE("dynamic EQ: changing an adjacent key cannot reset a held stereo peak", "[fx][dynamiceq]")
{
    for (int focus = 0; focus < d::kBands; ++focus)
    {
        Tone fixed, moving;
        for (auto* t : {&fixed, &moving})
        {
            for (int i = 0; i < d::kBands; ++i)
            {
                t->eq.setParam(i, 0.25f);
                t->eq.setParam(d::index(i, d::Frequency), 0.1f + 0.2f * i);
                t->eq.setParam(d::index(i, d::Shape), i == focus ? 1.0f : 0.5f);
                t->eq.setParam(d::index(i, d::Threshold), 0.5f);
            }
            t->eq.reset();
        }
        for (int block = 0; block < 144; ++block)
        {
            moving.eq.setParam(d::index(focus ^ 1, d::Shape), 0.5f * ((block / 12) % 3));
            for (auto* t : {&fixed, &moving})
            {
                t->left.fill(0);
                t->right.fill(0);
                if (block % 5 == 0)
                    (block % 2 ? t->left : t->right)[block % Tone::n] = block % 3 ? -0.625f : 0.5f;
                t->eq.process(t->left.data(), t->right.data(), t->ctx);
            }
            CAPTURE(focus, block);
            REQUIRE(fixed.eq.telemetry(focus) == moving.eq.telemetry(focus));
            REQUIRE(fixed.eq.telemetry(focus + d::kBands) == moving.eq.telemetry(focus + d::kBands));
        }
    }
}
