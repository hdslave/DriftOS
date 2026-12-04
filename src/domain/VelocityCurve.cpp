#include "domain/VelocityCurve.h"

#include "model/AftertouchLaw.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace domain
{
namespace
{
constexpr int kMaxVelocity = 127;

int clampVelocity(long v) noexcept
{
    return v < 1 ? 1 : (v > kMaxVelocity ? kMaxVelocity : static_cast<int>(v));
}
} // namespace

int applyVelocityCurve(int raw, VelocityCurve curve, int fixed) noexcept
{
    if (raw <= 0)
        return 0;
    if (curve == VelocityCurve::Fixed)
        return clampVelocity(fixed);
    const int v = raw > kMaxVelocity ? kMaxVelocity : raw;
    const int n = static_cast<int>(curve) - static_cast<int>(VelocityCurve::Linear); // −3 … +3
    if (n == 0)
        return v;
    const double k = 1.0 + 0.5 * std::abs(n);
    const double exponent = n < 0 ? k : 1.0 / k; // HARD: steeper (soft hits quieter); SOFT: flatter
    return clampVelocity(std::lround(kMaxVelocity * std::pow(static_cast<double>(v) / kMaxVelocity, exponent)));
}

int shapePressure(int raw, const PressureFeel& feel) noexcept
{
    if (raw <= 0)
        return 0;
    namespace at = model::aftertouch;
    const int threshold = std::clamp(feel.threshold, 0, at::kThresholdMax);
    const int sensitivity = std::clamp(feel.sensitivity, at::kSensitivityMin, at::kSensitivityMax);
    const int v = raw > kMaxVelocity ? kMaxVelocity : raw;
    if (v <= threshold)
        return 0; // below the threshold: as if not pressed
    double x = static_cast<double>(v - threshold) * kMaxVelocity / (kMaxVelocity - threshold);
    x = x * sensitivity / at::kSensitivityNeutral;
    const int scaled = clampVelocity(std::lround(x));
    const auto curve = feel.curve == VelocityCurve::Fixed ? VelocityCurve::Linear : feel.curve;
    return applyVelocityCurve(scaled, curve, kMaxVelocity);
}

int padVelocity(int raw, const PadFeel& feel) noexcept
{
    if (raw <= 0)
        return 0;
    if (! feel.velocityOn)
        return kMaxVelocity;
    return applyVelocityCurve(raw, feel.curve, feel.fixed);
}
} // namespace domain
