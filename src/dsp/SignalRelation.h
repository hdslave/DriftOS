// How one signal lies against another (OSCILLOSCOPE's PHASE view), over the last 0.28 s of both:
//
//   offset   how much later the second is: the place where their normalised cross-correlation is highest, within
//            ±20 ms, to a small part of a sample. A periodic signal fits itself at every period: the smallest offset of
//            those that fit as well is taken. `inverted`: they fit clearly better with one of them upside down. Not
//            valid: they do not resemble each other (a correlation under 0.6 wherever they are laid).
//   phase    the angle between them at the strongest frequency they share (20 Hz … 4 kHz), from their cross-spectrum.
//            Not valid: the angle does not hold from one half of the stretch to the other, nothing is shared within 30 dB
//            of either's strongest (up to 5 kHz), or nearly all of either lies higher (under 1/2500 of its power, −34 dB,
//            below 5 kHz: what folds down from above, 44 dB down at least, could then pass for a tone).
//
// Their means are taken out first (an offset of DC resembles itself everywhere). Neither is valid while one of them is
// silent (under −70 dBFS RMS below about 5 kHz).
//
// Message thread: prepare() allocates; find() does not (about 2 million operations a call).
#pragma once

#include "dsp/stretch/StretchFft.h"

#include <array>
#include <span>
#include <vector>

namespace dsp
{
struct SignalOffset
{
    bool valid = false, inverted = false;
    double samples = 0.0;  // the second is so much later than the first (below 0: earlier)
    float likeness = 0.0f; // the correlation there, 0 … 1
};
struct PhaseAngle
{
    bool valid = false;
    float degrees = 0.0f; // −180 … +180: the second is so far behind the first (below 0: ahead)
    float hz = 0.0f;
};
struct SignalRelation
{
    SignalOffset offset;
    PhaseAngle phase;
};

class RelationFinder
{
public:
    static constexpr int kSamples = 12288; // what a call looks at, the newest last
    static constexpr float kLikeness = 0.6f, kFloor = 1e-7f; // −70 dBFS RMS, as a mean square
    using Span = std::span<const float, kSamples>;

    void prepare();
    SignalRelation find(Span first, Span second, double sampleRate) noexcept;

private:
    // Both thinned to every fourth sample behind a low-pass, so that nothing above folds down into what is looked at.
    static constexpr int kThin = 4, kTaps = 48, kPoints = (kSamples - kTaps) / kThin, kMostLag = 256;
    static constexpr int kSize = 2048, kHalves = 2, kStep = kPoints - kSize; // the spectrum's, of either half
    static constexpr int kFine = kThin + 1, kMostTries = 12;
    struct Peak
    {
        double samples = 0.0;
        float height = -2.0f; // the correlation there, `sign` up
    };
    SignalOffset offset(double sampleRate) noexcept;
    Peak refine(int lag, float sign, int from, int count) const noexcept; // a coarse peak at the samples themselves
    PhaseAngle phase(double sampleRate) noexcept;

    std::array<float, kTaps> lowPass_ {};
    std::array<float, kSamples> first_ {}, second_ {}; // without their means
    std::array<float, kPoints> a_ {}, b_ {};
    std::array<float, 2 * kMostLag + 1> likeness_ {};
    stretch::StretchFft fft_;
    std::vector<float> window_;
    std::array<std::vector<float>, kHalves> re_, im_; // of first + i · second
};
} // namespace dsp
