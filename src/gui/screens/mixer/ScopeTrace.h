// OSCILLOSCOPE's traces as columns of the screen: what each of the two passes through in every column.
//
//   standing  (windows under 200 ms) the newest stretch of the signal that begins where the TRIGGER trace rises through
//             zero, at a tenth of the screen. Of the places it could begin, the newest whose picture is as near to the
//             last one's as the nearest (within 2 % of the picture's own size): a tone's harmonics or a filter's sweep
//             do not make it jump, and it moves on with the signal every frame. The rise is found between samples too,
//             so a short window stands still.
//             The curve between the samples is the signal's own (ScopeCurve.h): a high tone has its full height
//             and shape, and a square its corners.
//   rolling   (200 ms and more) the newest at the right edge. A column holds the same samples as long as it is on the
//             screen, so the picture moves by whole columns and does not flicker; only new columns are worked out.
//
// The view's samples end at `total`: a held view gives the same picture again.
#pragma once

#include "gui/screens/mixer/ScopeCurve.h"
#include "gui/screens/mixer/ScopeSpans.h"
#include "gui/screens/mixer/ScopeView.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace gui::screens
{
class ScopeTrace
{
public:
    static constexpr int kMaxColumns = 1248; // a column a pixel, at most
    static constexpr double kRollSeconds = 0.2;
    static constexpr float kTriggerAt = 0.1f; // of the width
    struct Ask
    {
        double seconds = 0.02;
        int columns = 760;
        int trigger = 0; // the trace, −1 = the newest, wherever it begins
        float pixels = 100.0f; // full scale's height on the screen, for how closely to follow a bend
    };
    // The signal at the column's left and right edge, and the lowest and highest in it (1 = full scale).
    struct Column
    {
        float from = 0.0f, to = 0.0f, low = 0.0f, high = 0.0f;
    };

    void step(const ScopeView& v, const Ask& ask);

    // The columns that have a signal: [begin, end).
    int begin() const noexcept { return begin_; }
    int end() const noexcept { return begin_ < columns_ ? columns_ : begin_; }
    const Column& at(int trace, int column) const noexcept
    {
        auto c = static_cast<std::size_t>(column);
        if (rolling_ && (c += rollHead_) >= rollSize_)
            c -= rollSize_;
        return lines_[static_cast<std::size_t>(trace)][c];
    }
    bool rolling() const noexcept { return rolling_; }
    bool triggered() const noexcept { return triggered_; } // the trigger trace rose through zero
    float peak() const noexcept { return peak_; }          // the furthest from zero any column goes
    double triggerSample() const noexcept { return at_; }  // the sample at the trigger's place (tests)

    static constexpr int kMarks = 64; // places in the last picture, to find it again
    struct Places                     // … from its beginning: whole steps and the rest of one
    {
        std::array<int, kMarks> steps {};
        std::array<float, kMarks> on {};
    };

private:
    using Line = std::vector<Column>;
    static constexpr int kMostPer = ScopeCurve::kBlock - 3; // samples a column
    static constexpr double kWide = 2.0; // … from which on its steps are looked up
    void roll(const ScopeView& v, const Ask& ask);
    void stand(const ScopeView& v, const Ask& ask);
    double findTrigger(const ScopeView& v, double latest, double frames);
    double refined(const ScopeView& v, double rise, float scale) noexcept;
    void follow(const ScopeView& v, int trace, double left, double per, float scale) noexcept;
    struct Edges // of `count` columns next to each other, in points or steps
    {
        float first = 0.0f, per = 1.0f;
        int count = 0;
    };
    void look(const ScopeView& v, int trace, double left, double per) noexcept;
    void smooth(Edges e, Column* line, float one) noexcept;
    void points(const float* p, const Edges& e, Column* line, float one) noexcept;
    void lines(const Edges& e, Column* line, float one) noexcept;
    void remember(const ScopeView& v, double left, double frames) noexcept;

    std::array<Line, ScopeView::kTraces> lines_ {};
    ScopeCurve curve_;
    std::array<ScopeSpans, ScopeView::kTraces> spans_ {};
    std::array<float, static_cast<std::size_t>(ScopeCurve::kPoints)> points_ {};
    int columns_ = 0, begin_ = 0;
    bool rolling_ = false, triggered_ = false;
    float peak_ = 0.0f;
    double at_ = 0.0;
    // Rolling: column k of the signal holds the samples [k · perColumn, (k + 1) · perColumn] and lies at k % rollSize_.
    std::size_t rollSize_ = 1, rollHead_ = 0;
    std::int64_t rolledFrom_ = 0, rolledTo_ = -1, peakColumn_ = -1; // the columns worked out
    double perColumn_ = 0.0;
    std::uint64_t take_ = ~0ull; // the first sample of the take they are of
    // Standing: the last picture's trigger trace.
    Places places_;
    std::array<float, kMarks> marks_ {};
    float markSize_ = 0.0f;                      // Σ |marks|
    std::vector<std::pair<double, float>> rises_; // this look's: where, and how far from the last picture
    double markedFrames_ = 0.0;
    std::uint64_t markedTake_ = ~0ull;
    int markedTrace_ = -1;
    bool marked_ = false;
};
} // namespace gui::screens
