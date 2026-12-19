#include "gui/screens/mixer/MasterMeterRamp.h"

#include <algorithm>
#include <cmath>

namespace gui::screens
{
namespace
{
constexpr float kDegree = 3.14159265f / 180.0f;

struct Lab
{
    float l = 0, a = 0, b = 0;
    float chroma() const noexcept { return std::hypot(a, b); }
    float hue() const noexcept { return std::atan2(b, a); }
};

float linear(std::uint32_t channel) noexcept
{
    const float c = static_cast<float>(channel & 255u) / 255.0f;
    return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}
std::uint32_t channel(float v) noexcept
{
    v = std::clamp(v, 0.0f, 1.0f);
    const float c = v <= 0.0031308f ? 12.92f * v : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
    return static_cast<std::uint32_t>(c * 255.0f + 0.5f);
}

// sRGB to OKLab and back (Björn Ottosson's matrices).
Lab toLab(std::uint32_t ink) noexcept
{
    const float r = linear(ink >> 16), g = linear(ink >> 8), b = linear(ink);
    const float l = std::cbrt(0.4122214708f * r + 0.5363325363f * g + 0.0514459929f * b);
    const float m = std::cbrt(0.2119034982f * r + 0.6806995451f * g + 0.1073969566f * b);
    const float s = std::cbrt(0.0883024619f * r + 0.2817188376f * g + 0.6299787005f * b);
    return {0.2104542553f * l + 0.7936177850f * m - 0.0040720468f * s,
            1.9779984951f * l - 2.4285922050f * m + 0.4505937099f * s,
            0.0259040371f * l + 0.7827717662f * m - 0.8086757660f * s};
}
std::array<float, 3> toLinear(const Lab& c) noexcept
{
    const auto cube = [](float v) { return v * v * v; };
    const float l = cube(c.l + 0.3963377774f * c.a + 0.2158037573f * c.b);
    const float m = cube(c.l - 0.1055613458f * c.a - 0.0638541728f * c.b);
    const float s = cube(c.l - 0.0894841775f * c.a - 1.2914855480f * c.b);
    return {4.0767416621f * l - 3.3077115913f * m + 0.2309699292f * s,
            -1.2684380046f * l + 2.6097574011f * m - 0.3413193965f * s,
            -0.0041960863f * l - 0.7034186147f * m + 1.7076147010f * s};
}
// A colour the screen cannot show keeps its hue and gives up chroma with a little lightness until it can: cutting the
// channels off would bend the gradient where it leaves the gamut, chroma alone would bleach the orange between yellow
// and red.
std::uint32_t toInk(const Lab& c) noexcept
{
    const auto shows = [](const std::array<float, 3>& v) {
        return std::all_of(v.begin(), v.end(), [](float x) { return x > -0.002f && x < 1.002f; });
    };
    auto rgb = toLinear(c);
    if (! shows(rgb))
    {
        const auto less = [&c](float by) { return toLinear({c.l * (1 - 0.3f * by), c.a * (1 - by), c.b * (1 - by)}); };
        float out = 0.0f, in = 1.0f;
        for (int i = 0; i < 10; ++i)
        {
            const float by = (in + out) / 2;
            (shows(less(by)) ? in : out) = by;
        }
        rgb = less(in);
    }
    return 0xFF000000u | channel(rgb[0]) << 16 | channel(rgb[1]) << 8 | channel(rgb[2]);
}
Lab polar(float l, float chroma, float hue) noexcept
{
    return {l, chroma * std::cos(hue), chroma * std::sin(hue)};
}
Lab across(const Lab& a, const Lab& b, float t) noexcept
{
    return {std::lerp(a.l, b.l, t), std::lerp(a.a, b.a, t), std::lerp(a.b, b.b, t)};
}
Lab blend(const Lab& a, const Lab& b, float t) noexcept
{
    const float turn = std::remainder(b.hue() - a.hue(), 360.0f * kDegree);
    if (std::abs(turn) > 90.0f * kDegree || a.chroma() < 0.02f || b.chroma() < 0.02f)
        return across(a, b, t);
    return polar(std::lerp(a.l, b.l, t), std::lerp(a.chroma(), b.chroma(), t), a.hue() + turn * t);
}
Lab shade(const Lab& c, float lightness, float chroma) noexcept
{
    // Between orange and green a darker colour turns olive. Yellow (under 112°) turns toward amber instead, lime (over
    // it) toward green: most at 98° and at 128°, not at all at 112° and outside 65° to 165°.
    const float hue = c.hue() / kDegree;
    const auto peak = [hue](float from, float at, float to) {
        return std::max(0.0f, hue < at ? (hue - from) / (at - from) : (to - hue) / (to - at));
    };
    const float turn = hue < 112.0f ? -24.0f * peak(65.0f, 98.0f, 112.0f) : 16.0f * peak(112.0f, 128.0f, 165.0f);
    return polar(c.l * lightness, c.chroma() * chroma, (hue + turn) * kDegree);
}
} // namespace

std::uint32_t blendInk(std::uint32_t a, std::uint32_t b, float t) noexcept
{
    return toInk(blend(toLab(a), toLab(b), t));
}
std::uint32_t shadeInk(std::uint32_t ink, float lightness, float chroma) noexcept
{
    return toInk(shade(toLab(ink), lightness, chroma));
}

std::size_t MasterMeterRamp::row(float t) noexcept
{
    constexpr auto last = static_cast<float>(kRows - 1);
    return static_cast<std::size_t>(std::clamp(t, 0.0f, 1.0f) * last + 0.5f);
}

void MasterMeterRamp::set(std::span<const Stop> stops) noexcept
{
    stops = stops.first(std::min(stops.size(), kMaxStops));
    if (stops.empty() ||
        (count_ == stops.size() && std::equal(stops.begin(), stops.end(), stops_.begin())))
        return;
    count_ = stops.size();
    std::copy(stops.begin(), stops.end(), stops_.begin());
    // Every ramp's every change has its own serial: a renderer that kept the pixels of another ramp, or of one that
    // lay at this address before, takes these.
    static std::uint64_t serials = 0;
    ++serials;

    std::array<Lab, kMaxStops> at {};
    for (std::size_t i = 0; i < count_; ++i)
        at[i] = toLab(stops_[i].ink);
    std::size_t next = 1;
    for (std::size_t r = 0; r < kRows; ++r)
    {
        const float t = static_cast<float>(r) / static_cast<float>(kRows - 1);
        while (next < count_ && t > stops_[next].at)
            ++next;
        Lab c = at[count_ - 1];
        if (t <= stops_[0].at)
            c = at[0];
        else if (next < count_)
        {
            const float from = stops_[next - 1].at, to = stops_[next].at;
            const float f = to > from ? (t - from) / (to - from) : 1.0f;
            c = blend(at[next - 1], at[next], f * f * (3.0f - 2.0f * f)); // eased: no edge at a stop
        }
        litPx_[r] = toInk(c);
        const float alpha = std::lerp(0.62f, 0.0f, std::pow(t, 0.6f));
        areaPx_[r] = static_cast<std::uint32_t>(alpha * 255.0f + 0.5f) << 24 | (litPx_[r] & 0x00FFFFFFu);
        const auto rows = static_cast<std::uint16_t>(kRows - r);
        litTail_[r] = {litPx_.data() + r, 1, rows, 1, serials, {}};
    }
    area_ = {areaPx_.data(), 1, static_cast<std::uint16_t>(kRows), 1, serials, {}};
}
} // namespace gui::screens
