// SPDX-License-Identifier: GPL-3.0-only
// 2000 MODE's amp-envelope law: a port of VMPC2000XL's Mpc2000XlAmpEnvelope setup (izzyreal/mpc e1cb01f1,
// src/main/engine/Mpc2000XlAmpEnvelope.cpp; Copyright Izmar and the VMPC2000XL contributors; GPL-3.0), and DriftOS's
// readings of it for the screens. See Mode2000Envelope.h. Integer divisions truncate toward zero, as VMPC's truncDiv
// does.
// Modified for DriftOS, 2026-12-15 to 2026-12-19 (ported to C++ real-time code; the changes are listed in
// engine/mod/Mode2000AmpEnvelope.h).
#include "model/Mode2000Envelope.h"
#include "model/Mode2000.h"

#include "base/Limits.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>

namespace model::ampenv2000
{
namespace
{
constexpr int kRateDenominator = 0x57db;
constexpr std::int64_t kNever = INT64_MAX;

std::int64_t ticksToFrames(int ticks) noexcept
{
    return ticks == kNoTick ? kNever : static_cast<std::int64_t>(ticks) * kTickFrames;
}

// The level in eighths once `n` frames have advanced with no shutdown: the attack's ramp to the target until the
// decay's timer (frame count t), then the decay's ramp to 0.
std::int64_t rampLevel(const Plan& p, std::int64_t n, std::int64_t t) noexcept
{
    const std::int64_t full = static_cast<std::int64_t>(p.target) * 8;
    const std::int64_t a = std::min(n, t);
    const std::int64_t top = (full + p.attackRate - 1) / p.attackRate; // frames to the target
    std::int64_t level = a >= top ? full : a * p.attackRate;
    if (n > t)
    {
        const std::int64_t down = (level + p.decayRate - 1) / p.decayRate; // frames to 0
        level = n - t >= down ? 0 : level - (n - t) * p.decayRate;
    }
    return level;
}

// A one-shot's time to play at its pitch, in ms: its length less the 30 ms the 2000 keeps back (VMPC's configure()).
int playableMs(const Note& n) noexcept
{
    // The unit divides in software, and 64 bits cost it several times 32: a sample of up to 8 minutes fits in those.
    const auto step = std::clamp<std::int32_t>(n.pitchStep, 1, 0xffff);
    if (n.frames44 >= 0 && n.frames44 < 8 * 60 * kHardwareRate)
        return (n.frames44 * 10 / 441 - 30) * 4096 / step;
    const std::int64_t rawMs = std::int64_t {n.frames44} * 10 / 441 - 30; // − VELO>START's offset (0)
    const std::int64_t playable = rawMs * 4096 / step; // fits in 64 bits
    return playable > INT_MAX ? INT_MAX : static_cast<int>(playable);
}
} // namespace

int userCurveMs(int value) noexcept
{
    const int v = std::clamp(value, 0, 100);
    return (v * v + 1) / 2;
}

int rateForMs(int target, int pitchStep, int ms) noexcept
{
    // The usual note in 32 bits, as in playableMs: plan()'s target is at most 0x7fff and its step 0xffff.
    constexpr int kShortMs = 60000;
    if (ms > 0 && ms <= kShortMs && target >= 0 && target <= 0x7fff && pitchStep >= 0 && pitchStep <= 0xffff)
    {
        const auto over = static_cast<std::uint32_t>(target) * static_cast<std::uint32_t>(pitchStep);
        const auto under = static_cast<std::uint32_t>(kRateDenominator) * static_cast<std::uint32_t>(ms);
        return static_cast<int>((over + under / 2) / under);
    }
    const std::int64_t n = static_cast<std::int64_t>(target) * pitchStep;
    const std::int64_t d = static_cast<std::int64_t>(kRateDenominator) * ms;
    return static_cast<int>((n + d / 2) / d); // VMPC's roundedRatio
}

int durationMs(int target, int rate) noexcept
{
    return 2 * target / rate / 11;
}

Plan plan(const Setup& raw) noexcept
{
    Plan out;
    auto& p = out.in;
    p = raw;
    p.attackMs = std::clamp(raw.attackMs, 0, kMaxMs);
    p.decayMs = std::clamp(raw.decayMs, 0, kMaxMs);
    p.holdMs = raw.holdMs < 0 ? -1 : std::min(raw.holdMs, 1000000);
    p.velocity = std::clamp(raw.velocity, 1, 127);
    p.velocityToAttack = std::clamp(raw.velocityToAttack, 0, 100);
    p.velocityToLevel = std::clamp(raw.velocityToLevel, 0, 100);
    p.soundLevel = std::clamp(raw.soundLevel, 0, 200);
    p.note.pitchStep = std::clamp(raw.note.pitchStep, 1, 0xffff);

    const int velocityLevel = (12700 + (p.velocity - 127) * p.velocityToLevel) / 100;
    out.target = static_cast<int>(((static_cast<std::int64_t>(velocityLevel) * p.soundLevel) << 16) / 50801);
    if (out.target <= 0)
        return out;

    const int target = out.target, pitch = p.note.pitchStep;
    // VELO > ATTACK adds a second time from the same curve. Full velocity adds zero.
    const int attackBasis = p.attackMs + userCurveMs((128 - p.velocity) * p.velocityToAttack / 127);
    out.attackRate = attackBasis == 0 ? target : std::max(1, rateForMs(target, pitch, attackBasis));
    out.attackRate = std::min(out.attackRate, target);
    out.decayRate = p.decayMs == 0 ? 0x7fff : std::max(1, rateForMs(target, pitch, p.decayMs));
    out.attackMs = durationMs(target, out.attackRate);
    out.decayMs = durationMs(target, out.decayRate);

    const bool looping = p.note.frames44 < 0;
    if (looping)
        out.playableMs = INT_MAX;
    else
    {
        out.playableMs = playableMs(p.note);
        if (out.playableMs <= 0)
            return out; // nothing of the sample is left to play: the note is silent
        if (out.decayMs > out.playableMs)
        {
            out.attackMs = 0;
            out.attackRate = target;
            out.decayMs = out.playableMs;
            out.decayRate = std::max(1, rateForMs(target, pitch, out.playableMs));
        }
        else if (out.attackMs + out.decayMs > out.playableMs)
        {
            out.attackMs = out.playableMs - out.decayMs;
            out.decayRate = std::max(1, rateForMs(target, pitch, std::max(1, out.attackMs))); // as VMPC has it
        }
    }

    // Ticks of 10 ms, rounded to the nearest (in 64 bits: playableMs can be INT_MAX). A timer that lands on kNoTick
    // (655.35 s) fires one tick later rather than read as none.
    const auto ticks = [](std::int64_t ms, int least)
    {
        const auto t = static_cast<int>(std::max<std::int64_t>(least, (ms + 5) / 10));
        return t == kNoTick ? kNoTick + 1 : t;
    };
    if (p.holdMs >= 0) // START (HOLD 0: VMPC's START exactly)
    {
        const int decayFrom = std::max(out.attackMs, p.holdMs);
        out.transitionTicks = ticks(decayFrom, 2);
        out.forcedStopTicks = ticks(std::int64_t {decayFrom} + out.decayMs, 1);
    }
    else if (looping)
        out.transitionTicks = out.forcedStopTicks = kNoTick;
    else
    {
        out.transitionTicks = ticks(std::int64_t {out.playableMs} - out.decayMs, 2);
        out.forcedStopTicks = ticks(out.playableMs, 1);
    }
    return out;
}

std::int32_t pitchStep(float cents) noexcept
{
    if (cents == 0.0f)
        return kUnityPitch;
    // VMPC's Voice::initializeSamplerateDependents (its tune in tenths of a semitone): lround(2^(tune / 120) · 0x1000)
    return pitchStepForRate(std::exp2(static_cast<double>(cents) / 1200.0));
}

std::int32_t pitchStepForRate(double rate) noexcept
{
    return static_cast<std::int32_t>(std::lround(std::clamp(rate * kUnityPitch, 1.0, 65535.0)));
}

bool tooShort(const Note& n) noexcept
{
    return n.frames44 >= 0 && playableMs(n) <= 0;
}

std::int32_t frames44(std::int64_t frames, double sampleRate) noexcept
{
    const double rate = sampleRate > 0.0 ? sampleRate : base::kEngineRate;
    const double f = static_cast<double>(std::max<std::int64_t>(frames, 0)) * 44100.0 / rate;
    return static_cast<std::int32_t>(std::min(f, 2147483647.0));
}

int knobValue(ampenv::EnvStage stage, std::uint8_t index) noexcept
{
    if (stage == ampenv::EnvStage::Hold)
        return 0;
    return mode2000::value(index);
}

int stageMs(ampenv::EnvStage stage, std::uint8_t index) noexcept
{
    if (stage == ampenv::EnvStage::Hold)
        return ampenv::isInfinite(stage, index) ? -1 : 0;
    return userCurveMs(knobValue(stage, index));
}

double shutdownGain(double frames) noexcept
{
    if (frames <= kShutdownLinearFrames)
        return frames <= 0.0 ? 1.0 : 1.0 - 0.84 * frames / kShutdownLinearFrames;
    if (const double tail = frames - kShutdownLinearFrames; tail < kShutdownTailFrames)
        return 0.16 * std::exp(std::log(1e-5) * tail / kShutdownTailFrames);
    return 0.0;
}

double levelAfter(const Plan& p, std::int64_t frames) noexcept
{
    if (p.silent() || frames <= 0)
        return 0.0;
    constexpr double kScale = kFullScaleTarget * 8.0;
    const std::int64_t t = ticksToFrames(p.transitionTicks), s = ticksToFrames(p.forcedStopTicks);
    // The decay's timer only fires while the attack runs: the forced stop, if first, takes the note.
    const std::int64_t decayFrom = t < s ? t : kNever;
    if (frames <= s)
        return static_cast<double>(rampLevel(p, frames, decayFrom)) / kScale;
    // The shutdown starts on frame s from the level s frames left (its first frame keeps that level).
    return static_cast<double>(rampLevel(p, s, decayFrom)) / kScale * shutdownGain(static_cast<double>(frames - s - 1));
}

Stages stages(const Plan& p) noexcept
{
    Stages out;
    if (p.silent())
        return out;
    const std::int64_t t = ticksToFrames(p.transitionTicks), s = ticksToFrames(p.forcedStopTicks);
    const std::int64_t full = static_cast<std::int64_t>(p.target) * 8;
    out.attackEnd = std::min({(full + p.attackRate - 1) / p.attackRate, t, s});
    if (t < s)
    {
        out.decayStart = t;
        const std::int64_t level = rampLevel(p, t, t);
        out.decayEnd = std::min(s, t + (level + p.decayRate - 1) / p.decayRate);
    }
    else if (s != kNever)
        out.decayStart = out.decayEnd = s;
    return out;
}

int corners(const Plan& p, std::int64_t (&frames)[kMaxCorners]) noexcept
{
    if (p.silent())
        return 0;
    int n = 0;
    const auto add = [&](std::int64_t f)
    {
        if (f >= 0 && n < kMaxCorners && (n == 0 || f > frames[n - 1]))
            frames[n++] = f;
    };
    const auto st = stages(p);
    add(st.attackEnd);
    add(st.decayStart);
    add(st.decayEnd);
    if (const std::int64_t s = ticksToFrames(p.forcedStopTicks); s != kNever)
    {
        add(s);
        add(s + 1);
        add(s + 1 + kShutdownLinearFrames);
        add(s + 1 + kShutdownLinearFrames + kShutdownTailFrames);
    }
    return n;
}

std::int64_t sampleEndFrames(const Plan& p) noexcept
{
    if (p.in.note.frames44 < 0)
        return -1;
    return static_cast<std::int64_t>(p.in.note.frames44) * kUnityPitch / std::max(1, p.in.note.pitchStep);
}

int formatMs(int ms, char* buf, int bufSize) noexcept
{
    const auto n = static_cast<std::size_t>(bufSize > 0 ? bufSize : 0);
    if (ms < 1000)
        return std::snprintf(buf, n, "%d ms", std::max(ms, 0));
    if (ms < 10000)
        return std::snprintf(buf, n, "%.2f s", ms / 1000.0);
    return std::snprintf(buf, n, "%.1f s", ms / 1000.0);
}
} // namespace model::ampenv2000
