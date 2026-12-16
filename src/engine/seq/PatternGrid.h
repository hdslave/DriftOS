// The transport's grid for a running pattern (engine/seq/Sequencer.cpp: the sequencer's passes): where the next and
// the previous grid line of a subdivision lie from a PPQ position. Shared by the touch strip's REPEAT
// (engine/mod/Ribbon) and LIVE QUANTIZE (engine/seq/LiveQuant). Header-only maths, no allocation, no state but a
// PatternCursor (a pattern's grid and a switch boundary).
#pragma once

#include <cmath>

namespace engine::seq
{
inline constexpr double kGridEpsPpq = 1e-9; // the sequencer's window epsilon (engine/seq/Sequencer.cpp)

// A pass start and length in quarter notes (length 0 = one endless pass: the PPQ grid from `start`).
struct PatternGrid
{
    double start = 0.0, lengthQ = 0.0;
};

// The start of the pass of `g` that holds t; length 0 = one endless pass.
inline double passStart(double t, const PatternGrid& g) noexcept
{
    return g.lengthQ > 0.0 ? g.start + std::floor((t - g.start + kGridEpsPpq) / g.lengthQ) * g.lengthQ : g.start;
}

// The first grid line k · q at or after `t` in pass g; the pass end is always one of them.
inline double gridAfter(double t, double q, const PatternGrid& g) noexcept
{
    const double s = passStart(t, g);
    const double line = s + std::ceil((t - s - kGridEpsPpq) / q) * q;
    return g.lengthQ > 0.0 && line > s + g.lengthQ - kGridEpsPpq ? s + g.lengthQ : line;
}

// The last grid line k · q at or before `t` in pass g.
inline double gridBefore(double t, double q, const PatternGrid& g) noexcept
{
    const double s = passStart(t, g);
    return s + std::floor((t - s + kGridEpsPpq) / q) * q;
}

// The grid of a pattern as the engine block sees it: the pattern's pass, the previous pattern's pass for frames
// before a pattern-switch boundary, and the plain PPQ grid during a pre-count (no pattern plays).
class PatternCursor
{
public:
    void set(double patternStartPpq, double lengthQuarters, bool boundary, double boundaryPpq, bool preCount) noexcept
    {
        before_ = grid_; // frames before a boundary still play the previous block's pattern
        grid_ = {patternStartPpq, lengthQuarters > 0.0 ? lengthQuarters : 0.0};
        boundary_ = boundary;
        boundaryPpq_ = boundaryPpq;
        preCount_ = preCount;
    }
    bool preCount() const noexcept { return preCount_; }
    double after(double t, double q) const noexcept
    {
        if (preCount_) // the count-in plays no pattern: the PPQ grid, which reaches step 1 at PPQ 0
            return gridAfter(t, q, PatternGrid {});
        if (boundary_ && t < boundaryPpq_ - kGridEpsPpq)
        {
            const double line = gridAfter(t, q, before_);
            if (line < boundaryPpq_ - kGridEpsPpq)
                return line;
            t = boundaryPpq_;
        }
        return gridAfter(t, q, grid_);
    }
    double before(double t, double q) const noexcept
    {
        const PatternGrid& g = preCount_ ? PatternGrid {} : (boundary_ && t < boundaryPpq_ - kGridEpsPpq ? before_ : grid_);
        return gridBefore(t, q, g);
    }

private:
    PatternGrid grid_, before_;
    bool boundary_ = false, preCount_ = false;
    double boundaryPpq_ = 0.0;
};
} // namespace engine::seq
