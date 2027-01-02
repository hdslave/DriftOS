#include "dsp/stretch/WsolaStretcher.h"

#include "base/simd/F32x4.h"
#include "dsp/stretch/StretchKernels.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace dsp::stretch
{
namespace k = kernels;

namespace wsola
{
namespace
{
// Every offset around the coarse winner, at full resolution.
template <bool Run>
int finePass(const float* t, const float* r, int overlap, int delta, int step, int best, const Scratch& x) noexcept
{
    const double eps = 1.0e-9 * overlap;
    double* e = x.energy;
    const int lo = std::max(-delta, best - step + 1), hi = std::min(delta, best + step - 1);
    // Only these few windows participate in the fine search. Sum the common region
    // once with the vector kernel and extend each side by at most two coarse steps.
    const int first = lo + delta, last = hi + delta;
    const int common = std::max(0, overlap - (hi - lo));
    const auto square = [](float a) { return static_cast<double>(a) * static_cast<double>(a); };
    e[first] = 0.0;
    for (int i = first; i < first + overlap - common; ++i)
        e[i + 1] = e[i] + square(r[i]);
    e[first + overlap] = e[first + overlap - common] + static_cast<double>(k::dot(r + last, r + last, common));
    for (int i = first + overlap; i < last + overlap; ++i)
        e[i + 1] = e[i] + square(r[i]);
    if (Run)
        k::dotRun(r + lo + delta, 1, t, overlap, x.corr, hi - lo + 1);
    int fine = best;
    double fineScore = -1.0e300;
    for (int d = lo; d <= hi; ++d)
    {
        const int off = d + delta;
        const double c = static_cast<double>(Run ? x.corr[d - lo] : k::dot(r + off, t, overlap));
        const double s = c * std::fabs(c) / (e[off + overlap] - e[off] + eps);
        if (s > fineScore)
        {
            fineScore = s;
            fine = d;
        }
    }
    return fine;
}

// Run: every candidate's correlation from one kernels::dotRun call per pass. Not Run: one kernels::dot per candidate.
template <bool Run>
int search(const float* t, const float* r, int overlap, int delta, int step, const Scratch& x) noexcept
{
    const int span = 2 * delta + overlap;
    // Coarse pass on the 2× decimated mid signal.
    float* rd = x.regionD;
    float* td = x.tmplD;
    const int halfSpan = span / 2, halfOverlap = overlap / 2;
    for (int i = 0; i < halfSpan; ++i)
        rd[i] = r[2 * i] + r[2 * i + 1];
    for (int i = 0; i < halfOverlap; ++i)
        td[i] = t[2 * i] + t[2 * i + 1];
    double* ed = x.energyD;
    ed[0] = 0.0;
    for (int i = 0; i < halfSpan; ++i)
        ed[i + 1] = ed[i] + static_cast<double>(rd[i]) * static_cast<double>(rd[i]);
    const double eps = 1.0e-9 * overlap;
    // The candidates d = −delta + m·step read the decimated region from m·step/2: a run of offsets step/2 apart
    // (step is even: 4 or 8).
    const bool coarseRun = Run && step % 2 == 0;
    if (coarseRun)
        k::dotRun(rd, step / 2, td, halfOverlap, x.corr, 2 * delta / step + 1);
    auto coarseDot = [&](int d) { return k::dot(rd + (d + delta) / 2, td, halfOverlap); };
    auto coarseScore = [&](int d, float correlation)
    {
        const int off = (d + delta) / 2;
        const double c = static_cast<double>(correlation);
        return c * std::fabs(c) / (ed[off + halfOverlap] - ed[off] + eps);
    };
    int best = 0;
    double bestScore = coarseScore(0, coarseDot(0));
    int m = 0; // the candidate's place in the run (counted, not divided out: a division is a library call on the unit)
    for (int d = -delta; d <= delta; d += step, ++m)
    {
        const double s = coarseScore(d, coarseRun ? x.corr[m] : coarseDot(d));
        if (s > bestScore)
        {
            bestScore = s;
            best = d;
        }
    }
    return finePass<Run>(t, r, overlap, delta, step, best, x);
}
} // namespace

int bestOffset(const float* tmpl, const float* region, int overlap, int delta, int step, const Scratch& s) noexcept
{
    return search<true>(tmpl, region, overlap, delta, step, s);
}

int bestOffsetDirect(const float* tmpl, const float* region, int overlap, int delta, int step,
                     const Scratch& s) noexcept
{
    return search<false>(tmpl, region, overlap, delta, step, s);
}

void beginParts(const float* tmpl, const float* region, int overlap, int delta, int step, const Scratch& x) noexcept
{
    const int count = delta / 2, window = overlap / 4; // offsets, and frames of a window
    k::quarter(x.regionD, region, count + window);
    k::quarter(x.tmplD, tmpl, window);
    k::windowPowers(x.power, x.regionD, window, count);
    if (const int stride = step / 4; stride > 1) // the candidates' alone
        for (int m = 1; m <= count / stride; ++m)
            x.power[m] = x.power[m * stride];
}

void coarsePart(int first, int count, int overlap, int step, const Scratch& x) noexcept
{
    k::dotRun(x.regionD + first * (step / 4), step / 4, x.tmplD, overlap / 4, x.corr + first, count);
}

int coarseBest(int overlap, int delta, int step, const Scratch& x) noexcept
{
    // c·|c| / e, compared without the divisions, four at a time. The middle offset wins where there is nothing to tell.
    using namespace base::simd;
    const int all = coarseCandidates(delta, step), middle = all / 2;
    const F32x4 least = F32x4::splat(1.0e-9f * static_cast<float>(overlap));
    F32x4 best = F32x4::splat(x.corr[middle] * std::fabs(x.corr[middle]));
    F32x4 over = max(F32x4::splat(x.power[middle]), F32x4::zero()) + least;
    I32x4 at = I32x4::splat(middle);
    const auto look = [&](int m, I32x4 places) {
        const F32x4 c = F32x4::load(x.corr + m), power = max(F32x4::load(x.power + m), F32x4::zero()) + least;
        const F32x4 score = c * abs(c);
        const M32x4 better = greaterThan(score * over, best * power);
        best = select(better, score, best);
        over = select(better, power, over);
        at = select(better, places, at);
    };
    I32x4 places = I32x4::set(0, 1, 2, 3);
    for (int m = 0; m + 4 <= all; m += 4, places = places + I32x4::splat(4))
        look(m, places);
    look(all - 4, I32x4::set(all - 4, all - 3, all - 2, all - 1)); // the last ones, some of them again
    float scores[4], powers[4];
    int offsets[4];
    best.store(scores);
    over.store(powers);
    at.store(offsets);
    int won = 0;
    for (int i = 1; i < 4; ++i)
        if (scores[i] * powers[won] > scores[won] * powers[i])
            won = i;
    return offsets[won] * step - delta;
}

int bestAround(int coarse, const float* tmpl, const float* region, int overlap, int delta, int step,
               const Scratch& x) noexcept
{
    return finePass<true>(tmpl, region, overlap, delta, step, coarse, x);
}
} // namespace wsola

namespace
{
constexpr int kShortWindow = 1024, kLongWindow = 2048; // up to 64 kHz and above it

// Periodic Hann: sums to 1 at hop W/2. Every stretcher reads the same one: worked out for each of the voices, the
// windows made the program's start on the SP-16 noticeably longer.
template <int W> const float* hann()
{
    static const auto window = [] {
        std::array<float, W> w {};
        for (int i = 0; i < W; ++i)
            w[static_cast<std::size_t>(i)] = static_cast<float>(0.5 - 0.5 * std::cos(2.0 * k::kPiD * i / W));
        return w;
    }();
    return window.data();
}
} // namespace

std::unique_ptr<TimeStretcher> WsolaStretcher::make()
{
    return std::make_unique<WsolaStretcher>(); // rt-ok: factory, message thread (StretcherBank::build)
}

GrainStretcher::Geometry WsolaStretcher::geometryFor(int, double sampleRate) const noexcept
{
    const int w = sampleRate > 64000.0 ? kLongWindow : kShortWindow;
    // Reserve for the largest shift from the nominal start at the shortest duration
    // and lowest pitch. The usual case reads one extra hop, not the entire reserve.
    const int hop = w / 2;
    return {w, hop, static_cast<int>(hop / (kMinTimeRatio * kMinPitch)) - hop, 0};
}

int WsolaStretcher::inputPadding() const noexcept
{
    // One output hop covers hop / R input samples. A compressed grain must see
    // attacks that far ahead, even when its unshifted waveform ends earlier.
    const int hop = geometry().hop;
    if (coreRatio() >= 0.5)
        return hop;
    const int extra = static_cast<int>(std::ceil(hop / coreRatio())) - hop;
    return (extra + kAttackTile - 1) & ~(kAttackTile - 1);
}

void WsolaStretcher::allocateCore(int)
{
    const Geometry g = geometryFor(0, sampleRate());
    const int w = g.window, overlap = g.window - g.hop, span = 2 * searchRadius(g.hop, 0) + overlap;
    win_ = w == kLongWindow ? hann<kLongWindow>() : hann<kShortWindow>();
    frame_.assign(static_cast<std::size_t>(w), 0.0f);
    tmp_.assign(static_cast<std::size_t>(std::max(w, span)), 0.0f);
    region_.assign(static_cast<std::size_t>(span), 0.0f);
    tmpl_.assign(static_cast<std::size_t>(overlap), 0.0f);
    regionD_.assign(static_cast<std::size_t>(span / 2), 0.0f);
    tmplD_.assign(static_cast<std::size_t>(overlap / 2), 0.0f);
    energy_.assign(static_cast<std::size_t>(span + 1), 0.0);
    energyD_.assign(static_cast<std::size_t>(span / 2 + 1), 0.0);
    // Tier 0 has the most coarse candidates, tier 1 the widest fine pass.
    corr_.assign(static_cast<std::size_t>(std::max(wsola::corrSize(searchRadius(g.hop, 0), stepFor(0)),
                                                   wsola::corrSize(searchRadius(g.hop, 1), stepFor(1)))),
                 0.0f);
    power_.assign(corr_.size(), 0.0f);
    steep_.assign(spreads() ? static_cast<std::size_t>(8 * w / kAttackTile) : 0u, 0.0f);
}

void WsolaStretcher::resetCore() noexcept
{
    prevActual_ = scanned_ = measured_ = outputAttack_ = 0;
    attack_ = previousAttack_ = -1;
    previousOutput_ = 0;
    attackPeak_ = prevEdge_ = olderEdge_ = 0.0f;
    startPlaced_ = false;
    added_ = 0;
}

// Look for a sharp leading edge against the previous two tiles in the resampled input.
// Read only new tiles. Keep each of the last two hits fixed on its output sample.
void WsolaStretcher::scanAttacks(std::int64_t center, int hop, int radius) noexcept
{
    const auto end = (center + hop + radius) & ~std::int64_t {kAttackTile - 1};
    // Bound the scan after a large ratio change or a run of unity grains.
    const auto oldest = end - (2 * hop + 2 * radius);
    if (scanned_ < oldest)
    {
        scanned_ = oldest;
        prevEdge_ = olderEdge_ = 0.0f;
    }
    scanTo(end, center, hop);
}

void WsolaStretcher::scanTo(std::int64_t end, std::int64_t center, int hop) noexcept
{
    constexpr int tile = kAttackTile;
    if (spreads()) // each tile is measured already
    {
        for (; scanned_ < end; scanned_ += tile)
        {
            const float peak = steep_[static_cast<std::size_t>(scanned_ / tile) & (steep_.size() - 1)];
            const float *l = nullptr, *r = nullptr;
            if (peak > threshold())
            {
                l = coreSpan(0, scanned_ - 1, tile + 1, frame_.data());
                r = channels() > 1 ? coreSpan(1, scanned_ - 1, tile + 1, tmp_.data()) : l;
                if (scanned_ == 0) // see inputCame()
                {
                    frame_[0] = frame_[1];
                    tmp_[0] = tmp_[1];
                }
            }
            scanTile(peak, l, r, scanned_, center, hop);
        }
        return;
    }
    while (scanned_ < end)
    {
        const int n = static_cast<int>(std::min<std::int64_t>(end - scanned_, 2 * hop - tile));
        const float* l = coreSpan(0, scanned_ - 1, n + 1, frame_.data());
        const float* r = channels() > 1 ? coreSpan(1, scanned_ - 1, n + 1, tmp_.data()) : l;
        for (int off = 0; off < n; off += tile)
            scanTile(k::steepest(l + off, r + off, tile), l + off, r + off, scanned_ + off, center, hop);
        scanned_ += n;
    }
}

// The tile from core frame `at` on, `peak` at its steepest. Its frames, and the one before them, are looked at only
// above the threshold.
void WsolaStretcher::scanTile(float peak, const float* l, const float* r, std::int64_t at, std::int64_t center,
                              int hop) noexcept
{
    constexpr int tile = kAttackTile;
    if (const float least = threshold(); peak > least)
    {
        using base::simd::F32x4;
        static_assert(tile % 8 == 0);
        // The slope of a low note with harmonics can triple every cycle, even
        // when the waveform is smooth. Only a sharp change relative to the
        // local signal level should interrupt the pitch alignment. In spread mode
        // that goes for the first tile too: a song may be in the middle of a swell.
        float level = 0.0f;
        if (prevEdge_ > 0.0f || olderEdge_ > 0.0f || spreads())
        {
            auto levels = F32x4::zero();
            for (int i = 1; i <= tile; i += 4)
                levels = base::simd::max(levels, base::simd::abs(F32x4::load(l + i)) + base::simd::abs(F32x4::load(r + i)));
            level = base::simd::horizontalMax(levels);
        }
        if (peak > 0.06f * level)
        {
            // A quiet lead-in and the first real attack can fall in the same tile.
            // Ignore tiny interpolation lobes before a much steeper leading edge.
            const float onset = std::max(least, peak * 0.125f);
            const auto edge = [&](int i) { return std::abs(l[i + 1] - l[i]) + std::abs(r[i + 1] - r[i]); };
            int i = 0;
            while (i < tile && edge(i) <= onset)
                ++i;
            // In spread mode the input starts anywhere in a song. The step there from nothing is no attack, and hides
            // none that is a good deal steeper than what sounds already.
            const float steeper = spreads() ? 3.0f : 12.0f;
            const auto hit = at + i;
            const bool newHit = attack_ < 0 || hit - attack_ > 2 * hop;
            if (newHit || (attack_ < tile && peak > steeper * attackPeak_))
            {
                if (newHit)
                {
                    previousAttack_ = attack_;
                    previousOutput_ = outputAttack_;
                }
                attack_ = hit;
                attackPeak_ = peak;
                outputAttack_ = static_cast<std::int64_t>(grainIndex()) * hop +
                                std::llround((base::toDouble(attack_ - center) - analysisFraction()) * coreRatio());
            }
        }
    }
    olderEdge_ = prevEdge_;
    prevEdge_ = peak;
}

// In spread mode a tile is measured when it is there: an octave down, a grain's search for attacks has eight to look at.
void WsolaStretcher::inputCame() noexcept
{
    constexpr int tile = kAttackTile;
    for (; measured_ + tile <= coreFrames(); measured_ += tile)
    {
        float before[2][tile + 1];
        const float* l = coreSpan(0, measured_ - 1, tile + 1, before[0]);
        const float* r = channels() > 1 ? coreSpan(1, measured_ - 1, tile + 1, before[1]) : l;
        if (measured_ == 0) // no step from nothing into the first frame
            for (int c = 0; c < channels(); ++c)
                before[c][0] = before[c][1];
        steep_[static_cast<std::size_t>(measured_ / tile) & (steep_.size() - 1)] = k::steepest(l, r, tile);
    }
}

// Return the right channel as well so a cancelled mid can use it directly.
const float* WsolaStretcher::readMid(std::int64_t start, int n, float* mid) noexcept
{
    if (channels() == 1)
    {
        readCore(0, start, n, mid);
        return mid;
    }
    const float* l = coreSpan(0, start, n, mid);
    const float* r = coreSpan(1, start, n, tmp_.data());
    k::sum(mid, l, r, n);
    return r;
}

// A sub-bass cycle can be much longer than the usual search window. Match smooth
// continuations against the history already in the ring. Require agreement in both
// level and shape, so the wider search cannot pull in a different note or a loud hit.
WsolaStretcher::Part WsolaStretcher::findBass(std::int64_t nominal, bool single, float energy, std::int64_t& found) noexcept
{
    const int h = geometry().hop;
    const float* t = tmpl_.data();
    float slope = 0.0f;
    for (int i = 1; i < h; i += 4)
    {
        const float d = t[i] - t[i - 1];
        slope += d * d;
    }
    // On a full deck mix, upper partials of an otherwise repeating low note can
    // dominate the derivative. Allow a wider search, still verified at full rate.
    const bool bright = slope > energy * 0.0002f;
    if (bright && (! spreads() || slope > energy * 0.003f))
        return Part::Region;

    // One hop of lookahead plus five hops of history covers a 16 Hz period at 48 kHz.
    // Stop at the last transient. A new attack in the lookahead keeps the usual search.
    const auto first = std::max(nominal - 5 * h, attack_ + kAttackTile);
    const auto last = nominal + h;
    constexpr int step = kBassStep;
    const int count = static_cast<int>((last - first) / step);
    if (count < 1)
        return Part::Region;
    const auto sample = [&](std::int64_t pos) {
        if (single)
            return coreSample(1, pos);
        return channels() > 1 ? coreSample(0, pos) + coreSample(1, pos) : coreSample(0, pos);
    };
    float* r = regionD_.data();
    float* a = tmplD_.data();
    const int n = h / (2 * step);
    for (int i = 0; i < n; ++i)
        a[i] = t[2 * i * step];
    for (int i = 0; i < count + 2 * n; ++i)
        r[i] = sample(first + i * step);
    // Score four adjacent offsets together. Squared differences avoid both a
    // prefix scan and subtracting almost equal energies on a sustained note.
    float* errors = frame_.data();
    int j = 0;
    if (! referencePaths())
    {
        using base::simd::F32x4;
        for (; j + 3 <= count; j += 4)
        {
            auto sum = F32x4::zero();
            for (int i = 0; i < n; ++i)
            {
                const auto d = F32x4::load(r + j + 2 * i) - F32x4::splat(a[i]);
                sum = sum + d * d;
            }
            sum.store(errors + j);
        }
    }
    for (; j <= count; ++j)
    {
        float sum = 0.0f;
        for (int i = 0; i < n; ++i)
        {
            const float d = r[j + 2 * i] - a[i];
            sum += d * d;
        }
        errors[j] = sum;
    }
    int best = 0;
    for (int k = 1; k <= count; ++k)
        if (errors[k] < errors[best])
            best = k;
    auto chosen = first + best * step;
    if (best > 0 && best < count)
    {
        const double left = static_cast<double>(errors[best - 1] - errors[best]);
        const double right = static_cast<double>(errors[best + 1] - errors[best]);
        if (left + right > 0.0)
            chosen += std::llround(0.5 * step * (left - right) / (left + right));
    }
    if (bright)
    {
        // Constrain all 16 candidates to the same retained interval. Leave the
        // normal search at full resolution if a bright match fails verification.
        found = std::clamp(chosen - step / 2, first, last - step + 1);
        return Part::BassFine;
    }
    found = chosen;
    step_ = stepFor(1); // a smooth waveform admits the coarser fallback search
    return Part::BassCheck;
}

// Refine a decimated match in a separate slice of the deck's work. Probe every
// sixteenth sample at four offsets together, then verify the winner in isBass().
void WsolaStretcher::refineBass() noexcept
{
    using base::simd::F32x4;
    const int h = geometry().hop;
    const auto start = bass_;
    float* r = frame_.data();
    if (cancelled_)
        readCore(1, start, h, r);
    else
        readMid(start, h, r);
    float best = energyOfTmpl_;
    for (int off = 0; off < kBassStep; off += 4)
    {
        auto sum = F32x4::zero();
        for (int i = 0; i < h; i += kBassStep)
        {
            const auto d = F32x4::load(r + i + off) - F32x4::splat(tmpl_[static_cast<std::size_t>(i)]);
            sum = sum + d * d;
        }
        float lanes[4];
        sum.store(lanes);
        for (int i = 0; i < 4; ++i)
            if (lanes[i] < best)
            {
                best = lanes[i];
                bass_ = start + off + i;
            }
    }
}

// Check the full waveform before accepting any sparsely sampled match.
bool WsolaStretcher::isBass(std::int64_t found, bool single, float energy) noexcept
{
    const int h = geometry().hop;
    const float* t = tmpl_.data();
    float* dots = frame_.data();
    if (single)
        readCore(1, found, h, dots);
    else
        readMid(found, h, dots);
    for (int i = 0; i < h; i += 4) // a hop is a multiple of 4
        (base::simd::F32x4::load(dots + i) - base::simd::F32x4::load(t + i)).store(dots + i);
    return k::dot(dots, dots, h) <= energy * 0.02f;
}

void WsolaStretcher::synthesise(std::int64_t anaStart, int anaHop) noexcept
{
    for (int part = 0; synthesisePart(part, anaStart, anaHop) > 0;)
        ++part;
}

wsola::Scratch WsolaStretcher::scratch() noexcept
{
    return {regionD_.data(), tmplD_.data(), energyD_.data(), energy_.data(), corr_.data(), power_.data()};
}

bool WsolaStretcher::place(std::int64_t anaStart, int anaHop) noexcept
{
    const Geometry& g = geometry();
    const int w = g.window, hs = g.hop, overlap = w - hs, delta = searchRadius(hs, quality());
    actual_ = anaStart;
    if (runsIn() && ! startPlaced_) // the first grain in spread mode: what plays until then goes on into it
    {
        startPlaced_ = true;
        prevActual_ = startShift();
        for (int c = 0; c < channels(); ++c)
            startTail(c, coreSpan(c, prevActual_ + hs, hs, frame_.data()), win_ + hs);
    }
    // A correlation match alone can replay a drum hit in both grains at different times.
    // Align the entire overlap, including a grain that could otherwise play it early.
    bool anchored = false;
    if (coreRatio() != 1.0)
    {
        const auto center = anaStart + hs;
        const int padding = inputPadding();
        scanAttacks(center, hs, padding);
        if (attack_ >= 0 && std::abs(attack_ - center) <= hs + padding)
        {
            const auto output = static_cast<std::int64_t>(grainIndex()) * hs;
            // The next attack may already be visible while the preceding one is
            // still audible. Align to the nearer output beat, keeping the other hit
            // outside both overlapping grains when stretching a short interval.
            const auto until = outputAttack_ - output;
            const auto prior = previousOutput_ - output;
            const bool usePrior = previousAttack_ >= 0 && std::abs(prior) < std::abs(until);
            const auto at = usePrior ? previousAttack_ : attack_;
            const auto distance = usePrior ? prior : until;
            if (std::abs(distance) <= hs || std::abs(at - center) <= hs + delta ||
                std::abs(attack_ - center) <= hs + delta)
            {
                auto desired = at - distance - hs;
                if (coreRatio() > 1.0 && previousAttack_ >= 0 && prior < -hs && until > hs)
                {
                    const auto latest = attack_ - w;
                    const auto earliest = std::min(latest, previousAttack_ + kAttackTile);
                    desired = std::clamp(desired, earliest, latest);
                }
                actual_ = std::clamp(desired, anaStart - padding, anaStart + padding);
                anchored = true;
            }
        }
    }
    // If the previous grain continues inside the normal search window it is already
    // an exact match, including the whole run when time ratio times pitch is one.
    const auto natural = prevActual_ + hs;
    if (! anchored && anaHop > 0 && std::abs(anaStart - natural) <= delta)
        actual_ = natural;
    else if (! anchored && anaHop > 0 && delta > 0)
    {
        // The template: the natural continuation of the previous grain over the overlap.
        float* t = tmpl_.data();
        const float* right = readMid(prevActual_ + hs, overlap, t);
        energyOfTmpl_ = k::dot(t, t, overlap);
        // The mid can vanish in wide stereo. Use the same channel for both sides of
        // the correlation when that happens. Both output channels retain one offset.
        // On a deck the low end can cancel while a centred treble line remains.
        const float minimumMid = spreads() ? 0.5f : 0.01f;
        cancelled_ = channels() == 2 && energyOfTmpl_ < minimumMid * k::dot(right, right, overlap);
        if (cancelled_)
        {
            std::copy_n(right, overlap, t);
            energyOfTmpl_ = k::dot(t, t, overlap);
        }
        step_ = coarseStep();
        return energyOfTmpl_ > 1.0e-12f;
    }
    return false;
}

// The first hop in spread mode plays the input as it comes. An attack in it has to sound where the ratio puts it, as the
// grains after it will place it: the input is moved so far, just before.
void WsolaStretcher::startAt(int frame, std::int64_t anaStart) noexcept
{
    if (startPlaced_ || coreRatio() == 1.0)
        return;
    constexpr int kFade = 128, kLeast = 32, kClear = 8;
    const int hop = geometry().hop;
    scanTo(coreFrames() & ~std::int64_t {kAttackTile - 1}, anaStart + hop, hop);
    const auto shift = startShift();
    if (shift != 0) // one is enough: the next attack is a grain's
        return;
    const bool prior = previousAttack_ > frame;
    const auto attack = prior ? previousAttack_ : attack_;
    const auto meant = prior ? previousOutput_ : outputAttack_;
    if (attack <= frame || std::abs(attack - meant) < kClear || std::min(attack, meant) >= 2 * hop)
        return;
    const auto until = std::min<std::int64_t>(std::min(attack, meant) - kClear, hop);
    const int fade = static_cast<int>(std::min<std::int64_t>(until - frame, kFade));
    if (frame == 0 && fade < kFade)
        setStartShift(attack - meant, 0, 0);
    else if (fade >= kLeast)
        setStartShift(attack - meant, static_cast<int>(until) - fade, fade);
}

int WsolaStretcher::synthesisePart(int part, std::int64_t anaStart, int anaHop) noexcept
{
    const Geometry& g = geometry();
    const int w = g.window, overlap = w - g.hop, delta = searchRadius(g.hop, quality());
    const auto x = scratch();
    float* const r = region_.data();
    if (part == 0)
        next_ = Part::Place;
    switch (next_)
    {
        case Part::Place:
            next_ = place(anaStart, anaHop) ? Part::Bass : Part::Add;
            break;
        case Part::Bass:
            next_ = findBass(anaStart, cancelled_, energyOfTmpl_, bass_);
            break;
        case Part::BassFine:
            refineBass();
            next_ = Part::BassCheck;
            break;
        case Part::BassCheck:
            next_ = Part::Region;
            if (isBass(bass_, cancelled_, energyOfTmpl_))
            {
                actual_ = bass_;
                next_ = Part::Add;
            }
            break;
        case Part::Region:
            if (cancelled_)
                readCore(1, anaStart - delta, 2 * delta + overlap, r);
            else
                readMid(anaStart - delta, 2 * delta + overlap, r);
            if (! spreads())
            {
                actual_ = anaStart + (referencePaths() ? wsola::bestOffsetDirect(tmpl_.data(), r, overlap, delta, step_, x)
                                                       : wsola::bestOffset(tmpl_.data(), r, overlap, delta, step_, x));
                next_ = Part::Add;
                break;
            }
            wsola::beginParts(tmpl_.data(), r, overlap, delta, step_, x);
            searched_ = 0;
            next_ = Part::Coarse;
            break;
        case Part::Coarse:
        {
            // (The last one alone would be a part of its own.)
            const int all = wsola::coarseCandidates(delta, step_);
            const int count = all - searched_ < kCoarseRun + 4 ? all - searched_ : kCoarseRun;
            wsola::coarsePart(searched_, count, overlap, step_, x);
            searched_ += count;
            if (searched_ == all)
                next_ = Part::Pick;
            break;
        }
        case Part::Pick:
            coarse_ = wsola::coarseBest(overlap, delta, step_, x);
            next_ = Part::Fine;
            break;
        case Part::Fine:
            actual_ = anaStart + wsola::bestAround(coarse_, tmpl_.data(), r, overlap, delta, step_, x);
            next_ = Part::Add;
            break;
        case Part::Add: // a channel
            addHalfOverlap(added_, coreSpan(added_, actual_, w, frame_.data()), win_);
            if (++added_ < channels())
                break;
            added_ = 0;
            prevActual_ = actual_;
            return 0;
    }
    return workFrom(next_, step_);
}

// (The first grain also takes up what plays before it, windowed.)
int WsolaStretcher::placeWork(bool first) const noexcept
{
    return (first ? 42 : 26) + static_cast<int>(static_cast<double>(geometry().hop) / coreRatio()) / 180;
}

int WsolaStretcher::workOf(Part part) const noexcept
{
    switch (part)
    {
        case Part::Place: return placeWork(runsIn() && ! startPlaced_);
        case Part::Bass: return 10;
        case Part::BassFine: return 16;
        case Part::BassCheck: return 12;
        case Part::Region: return 33;
        case Part::Coarse: return 14;
        case Part::Pick: return 10;
        case Part::Fine: return 29;
        case Part::Add: break;
    }
    return 12;
}

// What is left from a part on, at the most.
int WsolaStretcher::workFrom(Part part, int step) const noexcept
{
    const auto runs = [&](int left) { return workOf(Part::Coarse) * (left / kCoarseRun); };
    const auto candidates = [&] { return wsola::coarseCandidates(searchRadius(geometry().hop, quality()), step); };
    switch (part)
    {
        case Part::Place: return workOf(part) + workFrom(Part::Bass, step);
        case Part::Bass: return workOf(part) + workFrom(Part::BassFine, step);
        case Part::BassFine: return workOf(part) + workFrom(Part::BassCheck, step);
        case Part::BassCheck: return workOf(part) + workFrom(Part::Region, step);
        case Part::Region: return workOf(part) + runs(candidates()) + workFrom(Part::Pick, step);
        case Part::Coarse: return runs(candidates() - searched_) + workFrom(Part::Pick, step);
        case Part::Pick: return workOf(part) + workFrom(Part::Fine, step);
        case Part::Fine: return workOf(part) + workFrom(Part::Add, step);
        case Part::Add: break;
    }
    return workOf(part) * (channels() - added_);
}

// Where the grain before ends within the search's reach, place() goes on from there, or from an attack, with no search.
int WsolaStretcher::grainWork(std::int64_t anaStart, int anaHop, bool after) const noexcept
{
    const int hs = geometry().hop, delta = searchRadius(hs, quality());
    const auto goesOn = [&](std::int64_t from, std::int64_t to) { return std::abs(to - from - hs) <= delta; };
    const auto before = runsIn() && ! startPlaced_ ? startShift() : prevActual_;
    bool easy = goesOn(before, anaStart);
    if (after)
        easy = goesOn(easy ? before + hs : anaStart, anaStart + anaHop);
    return placeWork(runsIn() && ! startPlaced_ && ! after) +
           (easy ? workFrom(Part::Add, 0) : workFrom(Part::Bass, coarseStep()));
}

int WsolaStretcher::partWork() const noexcept
{
    return workOf(began() ? next_ : Part::Place);
}

std::unique_ptr<TimeStretcher> makeWsola() { return WsolaStretcher::make(); }
} // namespace dsp::stretch

