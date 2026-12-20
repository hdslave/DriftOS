#include "engine/mod/PressureFollow.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

namespace engine::mod
{
namespace
{
constexpr float kMaxPressure = 127.0f; // lint-ok: pressure 0–127
} // namespace

void PressureFollow::prepare(double sampleRate) noexcept
{
    blockSeconds_ = kBlockFrames / (sampleRate > 0.0 ? sampleRate : base::kEngineRate);
    value_.fill(0.0f);
    held_.fill(0.0f);
    update();
}

void PressureFollow::setAttackMs(float ms) noexcept
{
    attackMs_ = std::isfinite(ms) && ms > 0.0f ? ms : 0.0f;
    update();
}

void PressureFollow::setReleaseMs(float ms) noexcept
{
    releaseMs_ = std::isfinite(ms) ? (ms < 0.0f ? -1.0f : ms) : -1.0f;
    update();
}

void PressureFollow::setPlaceReleaseMs(int place, float ms) noexcept
{
    if (place < 0 || place >= model::kRibbonItems)
        return;
    placeMs_[static_cast<std::size_t>(place)] = std::isfinite(ms) ? (ms < 0.0f ? -1.0f : ms) : -1.0f;
    update();
}

void PressureFollow::update() noexcept
{
    const double blockMs = blockSeconds_ * 1000.0;
    attackCoef_ =
        attackMs_ > 0.0f ? static_cast<float>(1.0 - std::exp(-blockMs / static_cast<double>(attackMs_))) : 1.0f;
    releaseStep_ =
        releaseMs_ > 0.0f ? static_cast<float>(std::min(1.0, blockMs / static_cast<double>(releaseMs_))) : 1.0f;
    times_.attack = attackMs_ > 0.0f;
    times_.rise = times_.attack ? attackCoef_ : 0.25f; // ATTACK OFF: the places' own de-zipper rate
    for (std::size_t i = 0; i < placeMs_.size(); ++i)
    {
        const float ms = placeMs_[i] >= 0.0f ? placeMs_[i] : releaseMs_;
        times_.explicitRelease[i] = ms >= 0.0f;
        times_.fall[i] = ms < 0.0f   ? static_cast<float>(blockSeconds_ / kAutoPlaceRelease)
                         : ms == 0.0f ? 1.0f
                                      : static_cast<float>(std::min(1.0, blockMs / static_cast<double>(ms)));
    }
}

void PressureFollow::process(std::span<const std::uint8_t> pressure) noexcept
{
    // A released pad can still have an audible decay. Only skip after the last follower settles.
    static constexpr std::array<std::uint8_t, kTracks> up {};
    static constexpr std::array<float, kTracks> silent {};
    if (pressure.size() >= up.size() && std::memcmp(pressure.data(), up.data(), up.size()) == 0 &&
        std::memcmp(value_.data(), silent.data(), silent.size() * sizeof(float)) == 0)
        return;
    for (std::size_t t = 0; t < value_.size(); ++t)
    {
        const std::uint8_t raw = t < pressure.size() ? pressure[t] : std::uint8_t {0};
        float v = value_[t];
        if (raw == 0 && v == 0.0f) // Fully released. held_ is always zero when value_ is zero.
            continue;
        const float p = static_cast<float>(std::min<int>(raw, 127)) / kMaxPressure; // lint-ok: pressure 0–127
        if (p > v)
            v = attackCoef_ >= 1.0f ? p : v + (p - v) * attackCoef_;
        else if (p < v)
            v = releaseStep_ >= 1.0f ? p : std::max(p, v - releaseStep_);
        value_[t] = v;
        held_[t] = raw > 0 ? v : 0.0f;
    }
}

float PressureFollow::ease(float current, float target) const noexcept
{
    if (target > current)
    {
        if (attackCoef_ >= 1.0f)
            return target;
        const float next = current + (target - current) * attackCoef_;
        return target - next < 0.5f ? target : next; // the last half step: the MIDI value is reached
    }
    if (target < current)
        return releaseStep_ >= 1.0f ? target : std::max(target, current - releaseStep_ * kMaxPressure);
    return current;
}

void PressureFollow::exchangeTracks(int a, int b) noexcept
{
    if (a < 0 || b < 0 || a >= kTracks || b >= kTracks || a == b)
        return;
    std::swap(value_[static_cast<std::size_t>(a)], value_[static_cast<std::size_t>(b)]);
    std::swap(held_[static_cast<std::size_t>(a)], held_[static_cast<std::size_t>(b)]);
}
} // namespace engine::mod
