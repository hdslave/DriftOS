// What the effects do to a level, as the pictures draw it (ResponseCurves, DynamicsVisuals): the effects' own formulas,
// MIX included, so that a curve is what is heard (tests/unit/app/test_effect_pictures.cpp measures the effects against
// these).
//
//   warped         the bilinear transform's frequency, which the effects' filters are made with, so the drawn response
//                  is the digital one up to 20 kHz. The laws below take it for the point and for the band.
//   EqLaw          |H|² of one EQ band. Two families of shelves and bells: CHANNEL EQ's and PARAMETRIC EQ's (a cut
//                  mirrors a boost), and 2 BAND EQ's (its own forms, used unchanged for cuts).
//   FilterLaw      FILTER and AUTO WAH in dB: the filter's complex response, its level, the shell's wet high-pass and
//                  the dry signal MIX leaves, added as the effect adds them (near the cut-off the two partly cancel).
//   dynamicsDb     the compressor's and limiter's static curve in dB, the knee as the compressor interpolates it.
//   mixedDb        a change of level as MIX leaves it, dry and wet in phase.
//   duckShape      the ducker's way between its two levels, 0 → 1 over the segment, bent by CURVE.
#pragma once

#include "base/Limits.h"
#include "gui/screens/effects/visuals/VisualModel.h"

#include <algorithm>
#include <cmath>

namespace gui::screens::fxvis
{
inline float warped(float hz) noexcept
{
    constexpr float perHz = 3.14159265f / static_cast<float>(base::kEngineRate);
    return std::tan(std::min(hz, 0.499f * static_cast<float>(base::kEngineRate)) * perHz);
}

// A filter's response at one frequency.
struct Response
{
    float re = 1, im = 0;
    float power() const noexcept { return re * re + im * im; }
    friend Response operator* (Response a, Response b) noexcept
    {
        return {a.re * b.re - a.im * b.im, a.re * b.im + a.im * b.re};
    }
};

// A resonant low-pass (0), high-pass (1) or band-pass (2, 1 at its centre) at `r` = warped(f) / warped(fc).
inline Response poleResponse(int type, float r, float q) noexcept
{
    const float r2 = r * r, a = 1 - r2, b = r / q, den = std::max(a * a + b * b, 1e-12f);
    const Response pole {a / den, -b / den};
    return type == 0 ? pole : type == 1 ? Response {-r2 * pole.re, -r2 * pole.im} : Response {b * b / den, a * b / den};
}

// AUTO WAH's band-pass: a state-variable filter without the bilinear transform, `q` at its centre. `w`, `centre`:
// warped frequencies.
inline Response wahResponse(float w, float centre, float q) noexcept
{
    const auto half = [](float t) { return 1 / std::sqrt(1 + t * t); }; // cos of half the angle; its sine is t times it
    const float c = half(w), s = w * c, u = s / (centre * half(centre)), d = u / q;
    // j·u·e^(jφ) / (1 − u² + j·d·e^(−jφ)), φ half the angle
    const float nr = -u * s, ni = u * c, dr = 1 - u * u + d * s, di = d * c;
    const float den = std::max(dr * dr + di * di, 1e-12f);
    return {(nr * dr + ni * di) / den, (ni * dr - nr * di) / den};
}

class EqLaw
{
public:
    EqLaw() = default;
    explicit EqLaw(const VisualModel::EqBand& band) noexcept :
        type_(band.type), own_(band.ownShelves), q_(std::max(band.q, 0.05f)),
        centre_(warped(std::max(band.freqHz, 1.0f)))
    {
        if (type_ >= 3) // 3 low-pass, 4 high-pass, their level on top
            gain_ = std::pow(10.0f, 0.1f * band.passDb);
        else if (own_)
            gain_ = std::pow(10.0f, 0.05f * band.gainDb);
        else
            gain_ = std::pow(10.0f, 0.025f * band.gainDb); // the square root of the gain
    }
    float power(float w) const noexcept // |H|² at a warped frequency
    {
        const float r = w / centre_, r2 = r * r, b = r / q_, b2 = b * b, off = (1 - r2) * (1 - r2);
        if (type_ >= 3)
            return poleResponse(type_ == 3 ? 0 : 1, r, q_).power() * gain_;
        if (own_)
        {
            const float v = gain_, den = off + b2;
            if (type_ == 2)
                return (off + v * v * b2) / den;
            const float x = type_ == 0 ? v : 1 / v; // the high shelf: the low one turned over, at the gain
            const float low = ((x - r2) * (x - r2) + x * b2) / den;
            return type_ == 0 ? low : low * v * v;
        }
        const float a = gain_;
        if (type_ == 2)
            return (off + a * a * b2) / (off + b2 / (a * a));
        const float up = (a - r2) * (a - r2) + a * b2, down = (1 - a * r2) * (1 - a * r2) + a * b2;
        return a * a * (type_ == 0 ? up / down : down / up);
    }

private:
    int type_ = 2;
    bool own_ = false;
    float q_ = 1, centre_ = 1, gain_ = 1;
};

class FilterLaw
{
public:
    explicit FilterLaw(const VisualModel& m) noexcept :
        type_(m.filterType), wah_(m.wah), two_(! m.wah && m.slopeDb >= 24),
        // 24 dB: two of the 12 dB stages, each at the root of RESONANCE.
        q_(two_ ? std::sqrt(m.resonance) : m.resonance), centre_(warped(std::max(m.cutoffHz, 1.0f))),
        dry_(1 - std::clamp(m.mix, 0.0f, 1.0f)), wet_((1 - dry_) * std::pow(10.0f, 0.05f * m.filterGainDb)),
        highPass_(m.wetHighPassHz > 0 ? warped(m.wetHighPassHz) : 0.0f)
    {
    }
    float db(float w) const noexcept // at a warped frequency
    {
        Response h;
        if (wah_)
            h = wahResponse(w, centre_, q_);
        else if (type_ < 3)
            h = poleResponse(type_, w / centre_, q_);
        if (two_ && type_ < 3)
            h = h * h;
        if (highPass_ > 0) // first order, as dsp::Hpf1 is made: j·r / (1 + j·r)
        {
            const float r = w / highPass_, den = 1 + r * r;
            h = h * Response {r * r / den, r / den};
        }
        return 10 * std::log10(std::max(Response {dry_ + wet_ * h.re, wet_ * h.im}.power(), 1e-12f));
    }

private:
    int type_;
    bool wah_, two_;
    float q_, centre_, dry_, wet_, highPass_;
};

// The graph's input and output run from −kDynamicsRangeDb to 0 dBFS (THRESHOLD's range).
inline constexpr float kDynamicsRangeDb = 52.0f;
// `knee`: the soft knee's half width in dB (0 = hard).
inline float dynamicsDb(float in, float threshold, float ratio, float knee) noexcept
{
    const float slope = 1 / std::max(ratio, 1.0f), low = threshold - knee;
    if (in <= low)
        return in;
    if (knee <= 0 || in > threshold + knee)
        return threshold + (in - threshold) * slope;
    const float way = (in - low) / (2 * knee), point = low + knee * way;
    return point + (in - point) * (1 + (slope - 1) * way);
}

// What is left of a change of `db` at MIX 0 … 1.
inline float mixedDb(float db, float mix) noexcept
{
    if (mix >= 1)
        return db;
    return 20 * std::log10(std::max(1 - mix + mix * std::pow(10.0f, 0.05f * db), 1e-6f));
}

// `curve` −1 … +1 (CURVE 0 … 100): linear at 0, late at +1, early at −1.
inline float duckShape(float t, float curve) noexcept
{
    const float c = std::pow(100.0f, curve);
    return std::abs(c - 1) < 1e-3f ? t : (std::pow(c, t) - 1) / (c - 1);
}
// Where the segment passes `y` (the inverse).
inline float duckPhase(float y, float curve) noexcept
{
    const float c = std::pow(100.0f, curve);
    return std::abs(c - 1) < 1e-3f ? y : std::log(1 + (c - 1) * y) / std::log(c);
}
} // namespace gui::screens::fxvis
