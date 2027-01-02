// "wsola": the own time-domain backend (a cheap time-domain fallback). WSOLA on top
// of GrainStretcher: Hann grains of W = 1024 frames (2048 above 64 kHz) at hop W/2; each grain's analysis start moves
// by δ ∈ [−Δ, Δ] to where its first half best matches the natural continuation of the previous grain (normalised
// cross-correlation of the mid signal L + R; the same δ for both channels, so the stereo image is kept). The search is
// coarse on a 2× decimated mid signal (step 4 frames), then refined at full resolution around the best candidate.
// Low, smooth tones use a second search over up to six hops with a full-rate waveform check. When the mid
// cancels, use one channel for the search. At sharp attacks, keep the overlapping grains on the
// same attack position instead of searching for separate offsets. This can shift a grain beyond the search radius.
//   tier 0   Δ = W/4 (≈ 5.8 ms at 44.1 kHz: periods down to ≈ 86 Hz align), coarse step 4
//   tier 1   Δ = W/8, coarse step 8 ("cheaper")
// Cost per grain: about (2Δ/step)·W/4 + (2·step)·W/2 multiply-adds in kernels::dotRun (base::simd, four candidates'
// sums side by side), one grain per W/2 output frames; transients stay sharp (no spectral smearing), sustained
// harmonic sounds can show a faint grain rate.
#pragma once

#include "dsp/stretch/GrainStretcher.h"

#include <memory>

namespace dsp::stretch
{
// One grain's search (WsolaStretcher::synthesise), apart so that its two forms can be compared. δ ∈ [−delta, delta]
// is where `region` (2·delta + overlap frames of the mid signal; δ = 0 starts at region[delta]) best continues
// `tmpl` (overlap frames): coarse on the 2× decimated signals every `step` frames, then every frame around the
// coarse winner. bestOffset() takes the candidates' correlations from kernels::dotRun; bestOffsetDirect() takes one
// kernels::dot at a time, as the search was first written. The sums, scores and comparisons are the same, so the
// two return the same offset for every input (tests/unit/dsp/test_stretch_kernels.cpp).
namespace wsola
{
struct Scratch
{
    float* regionD;  // delta + overlap / 2 frames
    float* tmplD;    // overlap / 2
    double* energyD; // delta + overlap / 2 + 1
    double* energy;  // 2·delta + overlap + 1
    float* corr;     // corrSize(delta, step)
    float* power = nullptr; // delta / 2 + 1: beginParts()' alone
};
constexpr int corrSize(int delta, int step) noexcept
{
    const int coarse = 2 * delta / step + 1, fine = 2 * step - 1;
    return coarse > fine ? coarse : fine;
}
int bestOffset(const float* tmpl, const float* region, int overlap, int delta, int step, const Scratch& s) noexcept;
int bestOffsetDirect(const float* tmpl, const float* region, int overlap, int delta, int step,
                     const Scratch& s) noexcept;
// The same choice in parts, for DECK tracks: beginParts(), every coarse candidate once with coarsePart(), coarseBest(),
// then bestAround() that. The arguments and the arrays stay the same between them. The coarse pass goes by what lies
// below 5 kHz (4× decimated): half the work, and the fine pass around its winner is the one above. delta and overlap / 4
// are multiples of 8.
constexpr int coarseCandidates(int delta, int step) noexcept // step: 4 or 8, and no division (a call on the SP-16)
{
    return (step == 4 ? delta / 2 : delta / 4) + 1;
}
void beginParts(const float* tmpl, const float* region, int overlap, int delta, int step, const Scratch& s) noexcept;
void coarsePart(int first, int count, int overlap, int step, const Scratch& s) noexcept;
int coarseBest(int overlap, int delta, int step, const Scratch& s) noexcept;
int bestAround(int coarse, const float* tmpl, const float* region, int overlap, int delta, int step,
               const Scratch& s) noexcept;
} // namespace wsola

class WsolaStretcher final : public GrainStretcher
{
public:
    static std::unique_ptr<TimeStretcher> make();

protected:
    Geometry geometryFor(int tier, double sampleRate) const noexcept override;
    int inputPadding() const noexcept override;
    void allocateCore(int channels) override;
    void resetCore() noexcept override;
    void synthesise(std::int64_t anaStart, int anaHop) noexcept override;
    int synthesisePart(int part, std::int64_t anaStart, int anaHop) noexcept override;
    int grainWork(std::int64_t anaStart, int anaHop, bool after) const noexcept override;
    int partWork() const noexcept override;
    void startAt(int frame, std::int64_t anaStart) noexcept override;
    void inputCame() noexcept override;
    std::int64_t goesOnAt() const noexcept override { return prevActual_ + geometry().hop; }

private:
    static constexpr int kAttackTile = 128;
    // A grain's parts. Not every one is needed for each.
    enum class Part { Place, Bass, BassFine, BassCheck, Region, Coarse, Pick, Fine, Add };
    static constexpr int kCoarseRun = 16; // candidates in one of the coarse parts
    static constexpr int stepFor(int tier) noexcept { return tier <= 0 ? 4 : 8; }
    static int searchRadius(int hop, int tier) noexcept { return tier <= 0 ? hop / 2 : hop / 4; }
    int coarseStep() const noexcept { return stepFor(quality()); }
    int placeWork(bool first) const noexcept;
    int workOf(Part part) const noexcept;
    int workFrom(Part part, int step) const noexcept;
    void scanAttacks(std::int64_t center, int hop, int radius) noexcept;
    void scanTo(std::int64_t end, std::int64_t center, int hop) noexcept;
    void scanTile(float peak, const float* l, const float* r, std::int64_t at, std::int64_t center, int hop) noexcept;
    float threshold() const noexcept { return 3.0f * std::max(prevEdge_, olderEdge_) + 1.0e-6f; }
    static constexpr int kBassStep = 16;
    Part findBass(std::int64_t nominal, bool single, float energy, std::int64_t& found) noexcept;
    void refineBass() noexcept;
    bool isBass(std::int64_t found, bool single, float energy) noexcept;
    bool place(std::int64_t anaStart, int anaHop) noexcept; // true: actual_ is yet to be searched for
    wsola::Scratch scratch() noexcept;
    const float* readMid(std::int64_t start, int n, float* mid) noexcept;

    const float* win_ = nullptr; // the window, the same one for every stretcher (allocateCore)
    std::vector<float> frame_, tmp_;
    std::vector<float> region_, tmpl_, regionD_, tmplD_, corr_, power_;
    std::vector<double> energy_, energyD_;
    std::int64_t prevActual_ = 0;
    // The grain in the making: its start, and what the search for it goes by.
    Part next_ = Part::Place;
    std::int64_t actual_ = 0, bass_ = 0;
    int searched_ = 0; // of the coarse candidates
    int coarse_ = 0;   // the best of them
    int added_ = 0;    // channels
    bool startPlaced_ = false;
    float energyOfTmpl_ = 0;
    int step_ = 4;
    bool cancelled_ = false;
    std::vector<float> steep_; // spread mode: how steep each tile of the core ring is at the most, up to frame measured_
    std::int64_t measured_ = 0;
    std::int64_t scanned_ = 0, attack_ = -1, outputAttack_ = 0;
    std::int64_t previousAttack_ = -1, previousOutput_ = 0;
    float prevEdge_ = 0, olderEdge_ = 0, attackPeak_ = 0;
};
} // namespace dsp::stretch
