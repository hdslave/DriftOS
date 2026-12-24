// The way OSCILLOSCOPE's beam goes from one pair of samples to the next, for XY and PHASE, and a trace's from one
// sample to the next, for WAVE and OVERLAY.
//
//   between samples   A signal with nothing above half the sample rate has one way through its samples, the one a
//                     converter's output filter gives it. 16 taps find places on it, within 0.04 % of a tone up to
//                     16 kHz: a 9 kHz ring is as round as a 100 Hz one, and so is every ellipse. It is drawn as
//                     straight lines that keep within a part of a pixel of it: many a step where it bends, one for
//                     many steps where it hardly does. Their ends lie a little outside a bend and their middles as much
//                     inside it: half the lines' error for nothing.
//   corners           A drawn figure has bends and jumps no such signal has: the way turns at one sample, or at two
//                     neighbours, and goes straight on for two on either side. The beam goes straight in and out there,
//                     to where the two lines meet when that is between samples. Of two traces up to four neighbours
//                     do: a quick jump, from between two samples to between two others. Where the 16 taps would reach
//                     over a corner a cubic through the nearest four samples stands in for them, so nothing rings.
//
// load() takes a block of steps out of the ring and turns it into pixels; the rest reads that copy. Nothing allocates.
#pragma once

#include "gui/screens/mixer/GlowPicture.h"

#include <array>
#include <cstdint>

namespace gui::screens
{
class ScopeCurve
{
public:
    static constexpr int kTaps = 16;
    static constexpr int kParts = 16;  // straight lines a step, at most
    static constexpr int kBefore = 11; // samples before a step's first one that its way depends on
    static constexpr int kAfter = 12;  // … and after it
    static constexpr int kBlock = 128; // steps, at most
    static constexpr float kFlat = 0.07f; // pixels a straight line may leave the way by, if not within() others
    void within(float pixels) noexcept { straight_ = 256.0f * pixels * pixels; }
    struct Point
    {
        float x = 0.0f, y = 0.0f;
    };
    struct Axis // zero + scale · sample, in pixels
    {
        const float* samples = nullptr;
        float zero = 0.0f, scale = 1.0f;
    };

    // The steps from sample `first` (of rings of mask + 1) to the next, and the `count` − 1 after it.
    void load(const Axis& x, const Axis& y, std::uint32_t mask, std::uint32_t first, int count) noexcept;
    void load(const Axis& x, std::uint32_t mask, std::uint32_t first, int count) noexcept; // one trace: y is 0

    // Sample i of the block; step i goes from it to i + 1.
    Point at(int i) const noexcept { return {x_[place(i)], y_[place(i)]}; }
    bool corner(int i) const noexcept { return corner_[place(i)] != 0; }
    bool cut(int step) const noexcept { return corner_[place(step)] >= kCut; } // its two lines meet between its samples
    // How far the way bends at sample i, squared: the second difference. For bends · steps⁴ under straight() all of a
    // stretch of so many steps is close enough to the straight line between its ends as end() gives them.
    float bend(int i) const noexcept { return bend_[place(i)]; }
    float bendOf(int step) const noexcept; // of both its ends; a corner does not count (but a cut one is not straight)
    float straight() const noexcept { return straight_; }

    // Sample i as an end of a straight line over `steps` steps: a sixteenth of the bend over it outside (not a corner).
    Spot end(int i, float steps) const noexcept
    {
        const auto n = place(i);
        const float out = corner_[n] != 0 ? 0.0f : steps * steps / 16.0f;
        return spot(x_[n] - out * bendX_[n], y_[n] - out * bendY_[n]);
    }
    // Step i as straight lines: how many, and the ends of all of them, from sample i to i + 1.
    int trace(int step, std::array<Spot, kParts + 1>& ends) const noexcept;
    float meeting(int step) const noexcept; // of a cut step: how much of it is over where its two lines meet

    // For two: the way without corners, from a sample back to an older one, as straight lines that are each as long as
    // is close enough: any number of sixteenths of a step, over the samples as well.
    struct Way
    {
        static constexpr int kLines = GlowPicture::kLines;
        int at = 0, lines = 0; // where it has got to, in sixteenths of a step; how many it has at a time
        alignas(16) std::array<float, kLines + 4> x {}, y {}; // the ends of those, …
        alignas(16) std::array<float, kLines + 4> steps {};   // … and how many steps each is long
    };
    void begin(int sample, Way& way) const noexcept;
    void next(int oldest, Way& way) const noexcept; // more of it, no further than that sample; the step after it is …
    // Or a step as pieces of a curve, for GlowPicture::strokeSteps() on a picture of `side`: how many. None (0) where a
    // line goes over two steps and more, or where some of it could be off the picture. Not for one near a corner.
    int curved(int step, float side) noexcept
    {
        if (longest_[static_cast<std::size_t>(step) + 1] >= 2 * kParts)
            return 0;
        const auto four = static_cast<std::size_t>(step) / 4;
        if (! solved_[four])
            solve(static_cast<int>(four) * 4, side);
        return pieces_[static_cast<std::size_t>(step)];
    }
    GlowPicture::Steps steps() const noexcept
    {
        return {samples(), samplesUp(), both_.data(), powersX_.data(), powersY_.data(), pieces_.data(), parts_.data()};
    }
    // Four steps' halfway places.
    void halfway(int step, float* x, float* y) const noexcept;
    bool nearCorner(int step) const noexcept { return (near_[place(step)] & kNear) != 0; } // … not one of these

    // For one trace alone: the way as a cubic (Catmull-Rom) through points at even distances, where it has no corners.
    bool corners() const noexcept { return corners_; } // in the block or near it
    bool besideCorner(int step) const noexcept { return near_[place(step)] != 0; } // this or the next to it is near one
    // The points can be the samples; then it is within so many pixels of the way over the `count` steps from `from` on.
    const float* samples() const noexcept { return x_.data() + kBefore; }
    const float* samplesUp() const noexcept { return y_.data() + kBefore; } // of the second
    float missed(int from, int count) const noexcept;
    // Or two or kDense a step, each time a sixteenth of that, given from step `from`'s sample on.
    static constexpr int kDense = 4;
    static constexpr int kPoints = kDense * (kBlock + 14);
    const float* dense(int from, int count, int parts,
                       std::array<float, static_cast<std::size_t>(kPoints)>& to) const noexcept;
    // The way at four places, t[k] (0 … 1, not 1) of a step on from x[steps[k]], from the seven samples before that and
    // the eight after it. Next to a corner it rings.
    static void between(const float* x, const int* steps, const float* t, float* values) noexcept;
    // Or only how low and how high each of the steps goes, times `one`, from 1, 2 or kDense points of it and the tops
    // and bottoms between them. The `count` from step `from` on; writes up to three more.
    void spans(int from, int count, int parts, float one, float* low, float* high) const noexcept;

private:
    static constexpr std::uint8_t kCorner = 1, kCut = 2, kLeaves = 3, kArrives = 4; // corner_'s
    static constexpr std::uint8_t kBeside = 1, kNear = 2; // near_'s
    static constexpr int kHeld = kBefore + kBlock + kAfter;
    static constexpr std::size_t place(int i) noexcept { return static_cast<std::size_t>(i + kBefore); }
    static Spot spot(float x, float y) noexcept
    {
        return {static_cast<int>(x * Spot::kOne), static_cast<int>(y * Spot::kOne)};
    }
    bool isCorner(int i) const noexcept;
    void mark(int i) noexcept;
    bool meets(int i) const noexcept;
    void find(int count) noexcept;    // the bends and corners
    void measure(int count) noexcept; // how long a line may be in each step
    void solve(int step, float side) noexcept; // four steps' curves
    std::array<bool, kBlock / 4> solved_ {};
    alignas(16) std::array<float, 4 * kBlock> both_ {}, powersX_ {}, powersY_ {};
    alignas(16) std::array<int, kBlock> pieces_ {};
    alignas(16) std::array<float, kBlock> parts_ {};
    void ends(const int* at, const float* steps, float* x, float* y) const noexcept; // four of a way's

    float straight_ = 256.0f * kFlat * kFlat;
    bool flat_ = false;    // one trace
    bool corners_ = false; // any in the block
    alignas(16) std::array<float, static_cast<std::size_t>(kHeld) + 3> x_ {}, y_ {}; // + 3: whole vectors
    alignas(16) std::array<float, static_cast<std::size_t>(kHeld) + 3> bendX_ {}, bendY_ {}, bend_ {};
    std::array<std::uint8_t, static_cast<std::size_t>(kHeld)> corner_ {}, near_ {}; // of a sample; of a step
    std::array<int, static_cast<std::size_t>(kBlock) + 8> longest_ {}; // a line in each step, from step −1 on
};
} // namespace gui::screens
