// SPDX-License-Identifier: GPL-3.0-only
// A port of VMPC2000XL's Mpc2000XlAmpEnvelope (izzyreal/mpc e1cb01f1, src/main/engine/Mpc2000XlAmpEnvelope.cpp;
// Copyright Izmar and the VMPC2000XL contributors; GPL-3.0). What it models and what DriftOS changed:
// Mode2000AmpEnvelope.h. Integer divisions truncate toward zero, as VMPC's truncDiv does.
// Modified for DriftOS, 2026-12-15 to 2026-12-19 (ported to C++ real-time code; the changes are listed in
// engine/mod/Mode2000AmpEnvelope.h).
#include "engine/mod/Mode2000AmpEnvelope.h"

#include "base/simd/Stream.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdlib>

namespace engine::mod
{
namespace
{
constexpr std::int64_t kQ32One = std::int64_t {1} << 32;
using base::simd::F32x4;

// Four levels in eighths over 0x3fff · 8, the same float as the division, which has no vector form on ARMv7 and stalls
// the core once a frame. 1 / 131064 is 2^-17 + 2^-31 + 2^-45 + …: the first two products are exact, `lost` is what
// their sum rounds away, and the third product settles the ties. Exact for every level a note can reach
// (tests/unit/engine/test_mode2000_envelope.cpp goes through them all).
APP_ALWAYS_INLINE F32x4 gainOf(F32x4 level) noexcept
{
    const auto a = level * F32x4::splat(0x1p-17f), b = level * F32x4::splat(0x1p-31f);
    const auto sum = a + b;
    const auto lost = (a - sum) + b;
    return sum + (lost + level * F32x4::splat(0x1p-45f));
}

std::int64_t hardwarePerOutputQ32(double outputRate) noexcept
{
    const double rate = outputRate > 0.0 ? outputRate : 44100.0;
    return static_cast<std::int64_t>(44100.0 / rate * static_cast<double>(kQ32One) + 0.5); // VMPC: llround
}
} // namespace

int Mode2000AmpEnvelope::shutdownCurve(double outputRate, std::array<float, kShutdownCurveFrames>& curve) noexcept
{
    const std::int64_t step = hardwarePerOutputQ32(outputRate);
    for (int k = 0; k < kShutdownCurveFrames; ++k)
    {
        const double elapsed = static_cast<double>(static_cast<std::int64_t>(k) * step) / static_cast<double>(kQ32One);
        const double m = model::ampenv2000::shutdownGain(elapsed);
        curve[static_cast<std::size_t>(k)] = static_cast<float>(m);
        if (m == 0.0)
            return k + 1;
    }
    curve.back() = 0.0f; // an output rate above the table's reach: the tail ends at its last frame
    return kShutdownCurveFrames;
}

void Mode2000AmpEnvelope::configure(const Parameters& in, double outputRate) noexcept
{
    const auto same = [&](const Parameters& a) noexcept // startEighths is no part of the plan
    {
        return a.attackMs == in.attackMs && a.decayMs == in.decayMs && a.holdMs == in.holdMs &&
               a.velocity == in.velocity && a.velocityToAttack == in.velocityToAttack &&
               a.velocityToLevel == in.velocityToLevel && a.soundLevel == in.soundLevel &&
               a.note.frames44 == in.note.frames44 && a.note.pitchStep == in.note.pitchStep;
    };
    if (! planned_ || askedRate_ != outputRate || ! same(asked_))
    {
        model::ampenv2000::Setup setup;
        setup.attackMs = in.attackMs;
        setup.decayMs = in.decayMs;
        setup.holdMs = in.holdMs;
        setup.velocity = in.velocity;
        setup.velocityToAttack = in.velocityToAttack;
        setup.velocityToLevel = in.velocityToLevel;
        setup.soundLevel = in.soundLevel;
        setup.note = in.note;
        const auto plan = model::ampenv2000::plan(setup);
        p_.attackMs = plan.in.attackMs;
        p_.decayMs = plan.in.decayMs;
        p_.holdMs = plan.in.holdMs;
        p_.velocity = plan.in.velocity;
        p_.velocityToAttack = plan.in.velocityToAttack;
        p_.velocityToLevel = plan.in.velocityToLevel;
        p_.soundLevel = plan.in.soundLevel;
        p_.note = plan.in.note;
        hardwarePerOutputQ32_ = hardwarePerOutputQ32(outputRate);

        target_ = plan.target;
        attackRate_ = plan.attackRate;
        decayRate_ = plan.decayRate;
        attackDuration_ = plan.attackMs;
        decayDuration_ = plan.decayMs;
        playable_ = plan.playableMs;
        plannedTransition_ = plan.transitionTicks;
        plannedStop_ = plan.forcedStopTicks;
        asked_ = in;
        askedRate_ = outputRate;
        planned_ = true;
    }
    p_.startEighths = in.startEighths;
    transitionTicks_ = plannedTransition_;
    forcedStopTicks_ = plannedStop_;
    stage_ = Stage::Complete;
    currentRate_ = 0;
    shutdownFrame_ = shutdownStartEighths_ = 0;
    levelEighths_ = remainderQ32_ = elapsedQ32_ = 0;
    if (target_ <= 0 || playable_ <= 0)
        return; // no level, or nothing of the sample left to play: the note is silent (Plan::silent)

    currentRate_ = attackRate_;
    const std::int64_t full = static_cast<std::int64_t>(target_) * 8, from = p_.startEighths;
    levelEighths_ = from < 0 ? 0 : (from > full ? full : from);
    stage_ = Stage::Attack;
}

void Mode2000AmpEnvelope::beginDecay() noexcept
{
    stage_ = Stage::Decay;
    currentRate_ = -decayRate_;
}

void Mode2000AmpEnvelope::beginShutdown() noexcept
{
    if (stage_ == Stage::Complete || stage_ == Stage::Shutdown)
        return;
    stage_ = Stage::Shutdown;
    shutdownFrame_ = 0;
    shutdownStartEighths_ = static_cast<int>(levelEighths_);
}

void Mode2000AmpEnvelope::advance() noexcept
{
    remainderQ32_ += static_cast<std::int64_t>(currentRate_) * hardwarePerOutputQ32_;
    const auto delta = remainderQ32_ / kQ32One;
    remainderQ32_ -= delta * kQ32One;
    levelEighths_ += delta;
    const auto targetEighths = static_cast<std::int64_t>(stage_ == Stage::Attack ? target_ : 0) * 8;
    levelEighths_ = currentRate_ >= 0 ? std::min(levelEighths_, targetEighths) : std::max(levelEighths_, targetEighths);
}

float Mode2000AmpEnvelope::next(const float* curve, int curveFrames) noexcept
{
    if (stage_ == Stage::Complete)
        return 0.0f;
    // The instrument runs these timers on a global 10 ms scheduler; like VMPC, the ticks count from the note's start.
    if (stage_ != Stage::Shutdown)
    {
        if (forcedStopTicks_ != kNoTick && elapsedQ32_ >= tickQ32(forcedStopTicks_))
            beginShutdown();
        else if (transitionTicks_ != kNoTick && stage_ == Stage::Attack && elapsedQ32_ >= tickQ32(transitionTicks_))
            beginDecay();
    }
    float result = 0.0f;
    if (stage_ == Stage::Shutdown)
    {
        const float m = shutdownFrame_ < curveFrames ? curve[shutdownFrame_] : 0.0f;
        ++shutdownFrame_;
        result = static_cast<float>(shutdownStartEighths_) / (kFullScaleTarget * 8) * m;
        if (m == 0.0f)
            stage_ = Stage::Complete;
    }
    else
    {
        advance();
        result = static_cast<float>(levelEighths_) / (kFullScaleTarget * 8);
    }
    addElapsed(1);
    return result;
}

void Mode2000AmpEnvelope::addElapsed(std::int64_t frames) noexcept
{
    // frames is one call's n (the bank's runs: ≤ 64 frames). At an output rate of 1 kHz or more the step is under
    // 2^38, so any n under 2^24 fits.
    const std::int64_t add = frames * hardwarePerOutputQ32_;
    elapsedQ32_ = elapsedQ32_ >= kElapsedCap - add ? kElapsedCap : elapsedQ32_ + add;
}

int Mode2000AmpEnvelope::framesToNextCheck() const noexcept
{
    // Only at the hardware's rate: elapsedQ32_ is a whole number of frames and a tick is 441 of them.
    const std::int64_t frames = elapsedQ32_ >> 32;
    std::int64_t k = INT_MAX;
    if (forcedStopTicks_ != kNoTick)
        k = std::min(k, std::int64_t {forcedStopTicks_} * 441 - frames);
    if (transitionTicks_ != kNoTick && stage_ == Stage::Attack)
        k = std::min(k, std::int64_t {transitionTicks_} * 441 - frames);
    return k <= 0 ? 0 : static_cast<int>(k);
}

bool Mode2000AmpEnvelope::holdsFor(int n) const noexcept
{
    if (hardwarePerOutputQ32_ != kQ32One || remainderQ32_ != 0)
        return false; // render()'s frame-by-frame fallback
    if (stage_ == Stage::Attack ? levelEighths_ != std::int64_t {target_} * 8
                                : (stage_ != Stage::Decay || levelEighths_ != 0))
        return false;
    return framesToNextCheck() >= n;
}

template <bool Write>
void Mode2000AmpEnvelope::run(float* out, int n, const float* curve, int curveFrames, float by) noexcept
{
    int i = 0;
    while (i < n)
    {
        if (stage_ == Stage::Complete)
        {
            if constexpr (Write)
                std::fill(out + i, out + n, 0.0f);
            return;
        }
        if (stage_ == Stage::Shutdown)
        {
            // next()'s shutdown frames: the start level times the table, to its first 0 (then Complete).
            const float from = static_cast<float>(shutdownStartEighths_) / kScale;
            const int begin = i;
            while (i < n)
            {
                const float m = shutdownFrame_ < curveFrames ? curve[shutdownFrame_] : 0.0f;
                ++shutdownFrame_;
                if constexpr (Write)
                    out[i] = from * m * by;
                ++i;
                if (m == 0.0f)
                {
                    stage_ = Stage::Complete;
                    break;
                }
            }
            addElapsed(i - begin);
            continue;
        }
        if (hardwarePerOutputQ32_ != kQ32One || remainderQ32_ != 0)
        {
            const float g = next(curve, curveFrames); // other rates are tests only
            if constexpr (Write)
                out[i] = g * by;
            ++i;
            continue;
        }
        const int k = framesToNextCheck();
        if (k == 0)
        {
            const float g = next(curve, curveFrames); // the check fires on this frame
            if constexpr (Write)
                out[i] = g * by;
            ++i;
            continue;
        }
        // A run of k frames or the block's rest: no check, so the stage holds and advance() is level += rate
        // (at this rate the remainder starts at 0 and stays there), clamped at the stage's end level.
        const int m = std::min(k, n - i);
        const int rate = currentRate_;
        const int end = stage_ == Stage::Attack ? target_ * 8 : 0;
        int level = static_cast<int>(levelEighths_); // 0 … 0x7fff · 8 (soundLevel ≤ 200): exact in a float too
        const auto levelAt = [level, rate, end](int frames) noexcept
        {
            const std::int64_t sum = level + std::int64_t {frames} * rate;
            return static_cast<int>(rate >= 0 ? std::min<std::int64_t>(sum, end) : std::max<std::int64_t>(sum, end));
        };
        if constexpr (Write)
        {
            // Up to the stage's end level these are whole numbers a float holds exactly, and past it every one is
            // clamped to it: the float ramp is the integer one.
            float* dst = out + i;
            const auto from = static_cast<float>(level), each = static_cast<float>(rate);
            const auto stop = F32x4::splat(static_cast<float>(end));
            auto ramp = F32x4::set(from + each, from + 2.0f * each, from + 3.0f * each, from + 4.0f * each);
            const auto step = F32x4::splat(4.0f * each), scale = F32x4::splat(by);
            // How far the level has to go, how far a frame takes it (no more than that) and how far it has come.
            const int distance = rate >= 0 ? end - level : level - end;
            const int pace = std::min(std::abs(rate), std::max(distance, 0));
            int j = 0, gone = 0;
            if (std::int64_t {pace} * m < distance) // the end level lies past this run
                for (; j + 4 <= m; j += 4)
                {
                    (gainOf(ramp) * scale).store(dst + j);
                    ramp = ramp + step;
                }
            else
                for (; j + 4 <= m && gone < distance; j += 4, gone += 4 * pace)
                {
                    (gainOf(rate >= 0 ? min(ramp, stop) : max(ramp, stop)) * scale).store(dst + j);
                    ramp = ramp + step;
                }
            if (j < m)
            {
                // Arrived: one gain for all that is left. Otherwise the ramp already holds the last frames.
                const bool arrived = gone >= distance;
                const auto gain = gainOf(arrived ? stop : rate >= 0 ? min(ramp, stop) : max(ramp, stop)) * scale;
                for (float* to = dst + j; j + 4 <= m; j += 4)
                    base::simd::storeNext(to, gain);
                alignas(16) float rest[4];
                gain.store(rest);
                for (int k4 = 0; j < m; ++j, ++k4)
                    dst[j] = rest[k4];
            }
        }
        level = levelAt(m);
        levelEighths_ = level;
        addElapsed(m);
        i += m;
    }
}

template void Mode2000AmpEnvelope::run<true>(float*, int, const float*, int, float) noexcept;
template void Mode2000AmpEnvelope::run<false>(float*, int, const float*, int, float) noexcept;

void Mode2000AmpEnvelope::startRelease() noexcept
{
    if (stage_ == Stage::Complete)
        return;
    if (p_.note.frames44 < 0 && p_.holdMs < 0) // a looping END note: the decay starts 10 ms after the release
    {
        transitionTicks_ = 1;
        forcedStopTicks_ = std::max(2, (decayDuration_ + 5) / 10);
        elapsedQ32_ = 0;
        remainderQ32_ = 0;
        stage_ = Stage::Attack;
        return;
    }
    beginShutdown();
}
} // namespace engine::mod
