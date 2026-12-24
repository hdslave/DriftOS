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
// Message thread: prepare() allocates; the rest does not. It is about 2 million operations, too many for one frame of a
// moving picture: begin() copies the samples, and each work() does a piece of it, all of them of about the same size
// (0.15 million) and 29 at most, usually 14. find() is all of it at once, with the same result to the bit.
#pragma once

#include "dsp/stretch/StretchFft.h"

#include <array>
#include <cstdint>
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

    void begin(Span first, Span second, double sampleRate) noexcept; // what was begun before is dropped
    bool working() const noexcept { return stage_ != Stage::Done; }
    void work() noexcept;                                            // the next piece, while there is one
    void drop() noexcept { stage_ = Stage::Done; }
    const SignalRelation& result() const noexcept { return result_; } // once it is no longer working()

private:
    enum class Stage : std::uint8_t
    {
        ThinFirst,
        ThinSecond,
        Coarse,  // the correlation of the thinned ones, some lags at a time
        Up,      // its highest place and its lowest, at the samples themselves
        Down,
        Search,  // the smallest offset that fits as well, a candidate at a time
        Spectra, // of a half at a time
        Angle,
        Done
    };
    // A correlation of x[at, at + n) with y[at + lag, …) for lags from −most to +most, any number of lags at a time.
    struct Correlation
    {
        const float *x = nullptr, *y = nullptr;
        int at = 0, n = 0, most = 0, lag = 0;
        float* out = nullptr;
        double ex = 0.0, ey = 0.0; // ey: of y under the window, carried along
        void begin() noexcept;
        bool run(int lags) noexcept; // so many more, in fours; true: that was the last
    };
    // Both thinned to every fourth sample behind a low-pass, so that nothing above folds down into what is looked at.
    static constexpr int kThin = 4, kTaps = 48, kPoints = (kSamples - kTaps) / kThin, kMostLag = 256;
    static constexpr int kSize = 2048, kHalves = 2, kStep = kPoints - kSize; // the spectrum's, of either half
    static constexpr int kFine = kThin + 1, kMostTries = 12;
    struct Peak
    {
        double samples = 0.0;
        float height = -2.0f; // the correlation there, `sign` up
    };
    static float centre(Span x, std::array<float, kSamples>& out) noexcept;
    float thin(const std::array<float, kSamples>& x, std::array<float, kPoints>& out) const noexcept;
    float coarse(int lag) const noexcept { return likeness_[static_cast<std::size_t>(lag + most_ + 1)]; }
    void beginOffset() noexcept;
    void choosePeaks() noexcept;
    void choosePolarity() noexcept;
    void search() noexcept;
    void endOffset() noexcept;
    Peak refine(int lag, float sign) const noexcept; // a coarse peak at the samples themselves
    void transform(int half) noexcept;
    PhaseAngle phase() const noexcept;

    std::array<float, kTaps> lowPass_ {};
    std::array<float, kSamples> first_ {}, second_ {}; // without their means
    std::array<float, kPoints> a_ {}, b_ {};
    std::array<float, 2 * kMostLag + 1> likeness_ {};
    stretch::StretchFft fft_;
    std::vector<float> window_;
    std::array<std::vector<float>, kHalves> re_, im_; // of first + i · second

    // Where the work is.
    Stage stage_ = Stage::Done;
    SignalRelation result_;
    double rate_ = 0.0;
    float allFirst_ = 0.0f, allSecond_ = 0.0f, lowFirst_ = 0.0f, lowSecond_ = 0.0f; // powers: all of it, the thinned
    Correlation correlation_;
    int most_ = 0;                // the furthest lag looked at, thinned
    int from_ = 0, count_ = 0;    // the samples that every lag of a refinement has
    int upLag_ = 0, downLag_ = 0; // the highest coarse place and the lowest
    Peak up_, down_, best_, chosen_;
    float sign_ = 1.0f;
    int distance_ = 0, tries_ = 0, half_ = 0;
    bool behind_ = false, found_ = false; // behind_: of ±distance_ the second is next
};
} // namespace dsp
