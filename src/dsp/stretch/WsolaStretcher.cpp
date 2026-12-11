#include "dsp/stretch/WsolaStretcher.h"

#include "dsp/stretch/StretchKernels.h"

#include <algorithm>
#include <cmath>

namespace dsp::stretch
{
namespace k = kernels;

namespace wsola
{
namespace
{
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
    // Fine pass at full resolution around the coarse winner.
    double* e = x.energy;
    e[0] = 0.0;
    for (int i = 0; i < span; ++i)
        e[i + 1] = e[i] + static_cast<double>(r[i]) * static_cast<double>(r[i]);
    const int lo = std::max(-delta, best - step + 1), hi = std::min(delta, best + step - 1);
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
} // namespace wsola

std::unique_ptr<TimeStretcher> WsolaStretcher::make()
{
    return std::make_unique<WsolaStretcher>(); // rt-ok: factory, message thread (StretcherBank::build)
}

GrainStretcher::Geometry WsolaStretcher::geometryFor(int tier, double sampleRate) const noexcept
{
    const int w = sampleRate > 64000.0 ? 2048 : 1024;
    return {w, w / 2, tier <= 0 ? w / 4 : w / 8, 0};
}

void WsolaStretcher::allocateCore(int)
{
    const Geometry g = geometryFor(0, sampleRate()); // tier 0 has the widest search
    const int w = g.window, overlap = g.window - g.hop, span = 2 * g.search + overlap;
    win_.assign(static_cast<std::size_t>(w), 0.0f);
    for (int i = 0; i < w; ++i) // periodic Hann: sums to 1 at hop W/2
        win_[static_cast<std::size_t>(i)] = static_cast<float>(0.5 - 0.5 * std::cos(2.0 * k::kPiD * i / w));
    frame_.assign(static_cast<std::size_t>(w), 0.0f);
    tmp_.assign(static_cast<std::size_t>(std::max(w, span)), 0.0f);
    region_.assign(static_cast<std::size_t>(span), 0.0f);
    tmpl_.assign(static_cast<std::size_t>(overlap), 0.0f);
    regionD_.assign(static_cast<std::size_t>(span / 2), 0.0f);
    tmplD_.assign(static_cast<std::size_t>(overlap / 2), 0.0f);
    energy_.assign(static_cast<std::size_t>(span + 1), 0.0);
    energyD_.assign(static_cast<std::size_t>(span / 2 + 1), 0.0);
    // Tier 0 has the most coarse candidates, tier 1 the widest fine pass.
    const Geometry cheap = geometryFor(1, sampleRate());
    corr_.assign(static_cast<std::size_t>(std::max(wsola::corrSize(g.search, stepFor(0)),
                                                   wsola::corrSize(cheap.search, stepFor(1)))),
                 0.0f);
}

void WsolaStretcher::resetCore() noexcept { prevActual_ = 0; }

void WsolaStretcher::readMid(std::int64_t start, int n, float* mid) noexcept
{
    readCore(0, start, n, mid);
    if (channels() == 2)
    {
        readCore(1, start, n, tmp_.data());
        for (int i = 0; i < n; ++i)
            mid[i] += tmp_[static_cast<std::size_t>(i)];
    }
}

void WsolaStretcher::synthesise(std::int64_t anaStart, int anaHop) noexcept
{
    const Geometry& g = geometry();
    const int w = g.window, hs = g.hop, overlap = w - hs, delta = g.search;
    std::int64_t actual = anaStart;
    // A grain whose nominal start is exactly where the previous grain continues is its own best match, so skip the
    // search (it could only pull the grain off the continuation). That is every grain when time ratio × pitch is 1
    // (1.0x, or 0.5x at pitch ×2), and now and then a grain at other ratios when the previous grain's offset lands it
    // there, so output can change slightly at those ratios too.
    if (anaHop > 0 && delta > 0 && anaStart != prevActual_ + hs)
    {
        // The template: the natural continuation of the previous grain over the overlap.
        float* t = tmpl_.data();
        readMid(prevActual_ + hs, overlap, t);
        const float tmplEnergy = k::dot(t, t, overlap);
        if (tmplEnergy > 1.0e-12f)
        {
            const int span = 2 * delta + overlap;
            float* r = region_.data();
            readMid(anaStart - delta, span, r);
            const wsola::Scratch scratch {regionD_.data(), tmplD_.data(), energyD_.data(), energy_.data(),
                                          corr_.data()};
            const int step = coarseStep();
            actual = anaStart + (referencePaths() ? wsola::bestOffsetDirect(t, r, overlap, delta, step, scratch)
                                                  : wsola::bestOffset(t, r, overlap, delta, step, scratch));
        }
    }
    prevActual_ = actual;
    for (int c = 0; c < channels(); ++c)
    {
        readCore(c, actual, w, frame_.data());
        k::addWindowed(acc(c), frame_.data(), win_.data(), w);
    }
}

std::unique_ptr<TimeStretcher> makeWsola() { return WsolaStretcher::make(); }
} // namespace dsp::stretch

