#include "dsp/stretch/GrainStretcher.h"

#include "base/IntMath.h"
#include "base/simd/F32x4.h"
#include "dsp/stretch/StretchKernels.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace dsp::stretch
{
namespace
{
std::int64_t nextPow2(std::int64_t v) noexcept
{
    std::int64_t p = 1;
    while (p < v)
        p <<= 1;
    return p;
}

void copyFloats(float* dst, const float* src, std::int64_t n) noexcept
{
    if (n > 0)
        std::memcpy(dst, src, static_cast<std::size_t>(n) * sizeof(float));
}
} // namespace

void GrainStretcher::prepare(double sampleRate, int maxBlock, int channels)
{
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 44100.0;
    maxBlock_ = std::max(1, maxBlock);
    channels_ = std::clamp(channels, 1, 2);

    int maxW = 0, maxHop = 0, minHop = 1 << 30, maxSearch = 0, maxWarm = 0;
    for (int t = 0; t < kTiers; ++t)
    {
        const Geometry g = geometryFor(t, sampleRate_);
        maxW = std::max(maxW, g.window);
        maxHop = std::max(maxHop, g.hop);
        minHop = std::min(minHop, g.hop);
        maxSearch = std::max(maxSearch, g.search);
        maxWarm = std::max(maxWarm, g.window / g.hop - 1);
    }
    // Grains one call can compute, and the farthest core frame they read (Ha ≤ hop / (0.25 · 0.5)).
    const std::int64_t grainsPerCall = maxWarm + (maxBlock_ + minHop - 1) / minHop + 2; // + 1 for the compute-ahead
    const double maxHa = maxHop / (kMinTimeRatio * kMinPitch);
    const auto coreSpan = static_cast<std::int64_t>(grainsPerCall * maxHa) + maxW + 2 * maxSearch + 64;
    // (In spread mode one grain at the most, at no less than half the speed, and what is read ahead of it: seven windows
    // with the five hops before a grain that the bass is looked for in.)
    const std::int64_t coreSize = nextPow2(spread_ ? 8 * maxW : coreSpan);
    coreMask_ = coreSize - 1;
    // Input frames per call: Ha · pitch = hop / timeRatio ≤ 4 · hop per grain, plus one grain's span at pitch 2.
    maxIn_ = spread_ ? kSpreadInput
                     : static_cast<int>(grainsPerCall * maxHop / kMinTimeRatio + kMaxPitch * (maxW + maxSearch) + 8);
    const std::int64_t fifoSize = nextPow2(maxBlock_ + 2 * maxHop + 1); // + the compute-ahead (< one hop)
    fifoMask_ = fifoSize - 1;
    for (int c = 0; c < 2; ++c)
    {
        const bool used = c < channels_;
        stage_[c].assign(used && ! spread_ ? static_cast<std::size_t>(maxIn_ + 16) : 0u, 0.0f);
        core_[c].assign(used ? static_cast<std::size_t>(coreSize) : 0u, 0.0f);
        acc_[c].assign(used ? static_cast<std::size_t>(maxW) : 0u, 0.0f);
        fifo_[c].assign(used ? static_cast<std::size_t>(fifoSize) : 0u, 0.0f);
    }
    tier_ = pendingTier_;
    geo_ = geometryFor(tier_, sampleRate_);
    allocateCore(channels_);
    grains_ = 0;
    reset();
}

void GrainStretcher::reset() noexcept
{
    tier_ = pendingTier_;
    geo_ = geometryFor(tier_, sampleRate_);
    anaHop_ = toFixed(geo_.hop / ratio_);
    runIn_ = spread_ && geo_.window == 2 * geo_.hop;
    // Two zero frames before input frame 0 (the Hermite resampler reads x[i − 1]).
    stageBase_ = -2;
    inWritten_ = 0;
    for (int c = 0; c < channels_; ++c)
    {
        if (! spread_)
            stage_[c][0] = stage_[c][1] = 0.0f;
        // (After a first hop in spread mode startTail() writes what the next grain meets, and addHalfOverlap() no more.)
        if (! runIn_ || reference_)
            std::fill(acc_[c].begin(), acc_[c].end(), 0.0f);
    }
    rpos_ = 0;
    coreWritten_ = 0;
    // Grain 0's synthesis span is [hop − W, hop); its centre hop − W/2 maps to the analysis centre (hop − W/2) / R.
    const double s0 = geo_.hop - geo_.window;
    const double a0 = (s0 + geo_.window * 0.5) / ratio_ - geo_.window * 0.5;
    anaPos_ = toFixed(a0);
    prevAna_ = floorOf(anaPos_);
    warm_ = geo_.window / geo_.hop - 1;
    fifoRead_ = fifoWrite_ = 0;
    firstGrainIndex_ = grains_;
    part_ = workLeft_ = 0;
    shift_ = shiftTo_ = 0;
    shiftAt_ = shiftFade_ = 0;
    if (runIn_)
    {
        // As if the first two grains were made.
        grains_ += 2;
        warm_ = 0;
        fifoWrite_ = geo_.hop;
        prevAna_ = floorOf(toFixed(geo_.hop / ratio_ - geo_.hop));
        anaPos_ = toFixed(geo_.window / ratio_ - geo_.hop);
    }
    resetCore();
}

void GrainStretcher::setRatios(double timeRatio, double pitchScale) noexcept
{
    timeRatio_ = std::isfinite(timeRatio) ? std::clamp(timeRatio, spread_ ? kMinPitch : kMinTimeRatio,
                                                       spread_ ? kMaxPitch : kMaxTimeRatio) : 1.0;
    pitch_ = std::isfinite(pitchScale) ? std::clamp(pitchScale, kMinPitch, kMaxPitch) : 1.0;
    ratio_ = timeRatio_ * pitch_;
    anaHop_ = toFixed(geo_.hop / ratio_);
    step_ = toFixed(pitch_);
}

int GrainStretcher::framesNeeded(int outFrames) const noexcept
{
    if (starting() && outFrames <= fifoLevel())
    {
        // It plays what it has read; and what comes after that tells where a hit has to sound, so its share comes first.
        const auto last = fifoRead_ + std::max<std::int64_t>({shift_, shiftTo_, 0}) + outFrames;
        const auto worth = static_cast<int>((shareOf(outFrames) - asideWork(outFrames)) / kQuickReadWork);
        const auto share = std::min(lacks(), worth & ~3);
        return static_cast<int>(std::clamp<std::int64_t>(last - inWritten_, std::clamp(share, 0, maxIn_), maxIn_));
    }
    const int need = (outFrames > 0 ? outFrames + ahead() : 0) - fifoLevel();
    if (need <= 0)
        return 0;
    const std::int64_t grains = warm_ + (need + geo_.hop - 1) / geo_.hop;
    const std::int64_t lastStart = floorOf(anaPos_ + (grains - 1) * anaHop_);
    const std::int64_t coreNeed = lastStart + geo_.window + inputPadding() - coreWritten_;
    if (coreNeed <= 0)
        return 0;
    if (spread_)
        return static_cast<int>(std::min<std::int64_t>(coreNeed, maxIn_));
    const std::int64_t last = floorOf(rpos_ + (coreNeed - 1) * step_);
    const std::int64_t inNeed = last + 3 - inWritten_;
    return inNeed <= 0 ? 0 : static_cast<int>(std::min<std::int64_t>(inNeed, maxIn_));
}

double GrainStretcher::soundsIn() const noexcept
{
    // The next grain's middle sounds a hop after what is made.
    const double middle = base::toDouble(anaPos_) * (1.0 / 4294967296.0) + geo_.window / 2;
    return static_cast<double>(fifoLevel() + geo_.hop) + (base::toDouble(inWritten_) - middle) * ratio_;
}

// The work until the next grain is needed, shared out over the calls up to then; and that with the one after it, whose
// input may be read by then too. The greater share is the least that has no call do more later.
float GrainStretcher::shareOf(int outFrames) const noexcept
{
    const auto level = static_cast<float>(fifoLevel()), out = static_cast<float>(outFrames);
    const auto hop = static_cast<float>(geo_.hop);
    const auto next = static_cast<float>(std::max(0, lacks())) * readWork() +
                      (part_ > 0 ? static_cast<float>(workLeft_) : workOf(false)) +
                      asideWork(fifoLevel());
    if (level <= out)
        return next;
    const auto after = static_cast<float>(floorOf(anaHop_)) * kReadWork + workOf(true);
    return out * std::max(next / level, (next + after) / (level + hop));
}

int GrainStretcher::framesToSpare() const noexcept
{
    const auto left = std::min(static_cast<int>((share_ - done_) / readWork()), maxIn_) & ~3;
    const int due = lacks();
    if (left <= 0 || due > 0) // the next grain's first
        return std::max(0, std::min(left, due));
    const auto ahead = due + static_cast<int>(static_cast<double>(geo_.hop - fifoLevel()) / ratio_) + kReadAhead;
    return std::max(0, std::min(left, ahead)) & ~3;
}

void GrainStretcher::setStartShift(std::int64_t shift, int at, int fade) noexcept
{
    shiftTo_ = shift;
    if (fade == 0)
        shift_ = shift;
    shiftAt_ = at;
    shiftFade_ = fade;
}

void GrainStretcher::leave(float* const* out, int n) noexcept
{
    if (starting())
        return playStart(out, n);
    const int made = std::min(n, fifoLevel());
    for (int c = 0; c < channels_; ++c)
    {
        const std::int64_t at = fifoRead_ & fifoMask_, first = std::min<std::int64_t>(made, fifoMask_ + 1 - at);
        copyFloats(out[c], fifo_[c].data() + at, first);
        copyFloats(out[c] + first, fifo_[c].data(), made - first);
        readCore(c, goesOnAt(), n - made, out[c] + made);
    }
}

// Before the first frame there is nothing: its value goes on into it without a step.
void GrainStretcher::readStart(int c, std::int64_t start, int n, float* dst) const noexcept
{
    const int before = static_cast<int>(std::clamp<std::int64_t>(-start, 0, n));
    std::fill(dst, dst + before, coreSample(c, 0));
    readCore(c, start + before, n - before, dst + before);
}

void GrainStretcher::startTail(int c, const float* frame, const float* window) noexcept
{
    using base::simd::F32x4;
    float* const tail = acc(c);
    for (int i = 0; i < geo_.hop; i += 4)
        (F32x4::load(frame + i) * F32x4::load(window + i)).store(tail + i);
}

void GrainStretcher::playStart(float* const* out, int n) noexcept
{
    alignas(16) float to[64];
    for (int done = 0; done < n;)
    {
        const auto at = static_cast<int>(fifoRead_) + done;
        int m = std::min(n - done, static_cast<int>(std::size(to)));
        const bool fades = shiftTo_ != shift_ && at >= shiftAt_;
        if (shiftTo_ != shift_)
            m = std::min(m, (fades ? shiftAt_ + shiftFade_ : shiftAt_) - at);
        const float slope = fades ? 1.0f / static_cast<float>(shiftFade_) : 0.0f;
        for (int c = 0; c < channels_; ++c)
        {
            float* const x = out[c] + done;
            readStart(c, at + shift_, m, x);
            if (! fades)
                continue;
            readStart(c, at + shiftTo_, m, to);
            using base::simd::F32x4;
            const auto from = static_cast<float>(at - shiftAt_ + 1);
            auto count = F32x4::set(from, from + 1.0f, from + 2.0f, from + 3.0f);
            int i = 0;
            for (; i + 4 <= m; i += 4, count = count + F32x4::splat(4.0f))
            {
                const auto old = F32x4::load(x + i);
                (old + (F32x4::load(to + i) - old) * (count * F32x4::splat(slope))).store(x + i);
            }
            for (; i < m; ++i)
                x[i] += (to[i] - x[i]) * ((from + static_cast<float>(i)) * slope);
        }
        done += m;
        if (fades && at + m == shiftAt_ + shiftFade_)
            shift_ = shiftTo_;
    }
}

void GrainStretcher::append(const float* const* in, int inFrames) noexcept
{
    if (spread_) // at the pitch already
        return keep(in, inFrames);
    const std::int64_t room = static_cast<std::int64_t>(stage_[0].size()) - (inWritten_ - stageBase_);
    const std::int64_t n = std::clamp<std::int64_t>(inFrames, 0, room);
    for (int c = 0; c < channels_; ++c)
    {
        float* dst = stage_[c].data() + (inWritten_ - stageBase_);
        if (in != nullptr && in[c] != nullptr)
            copyFloats(dst, in[c], n);
        else
            std::fill(dst, dst + n, 0.0f);
    }
    inWritten_ += n;
}

void GrainStretcher::feed(const float* const* in, int inFrames) noexcept
{
    keep(in, inFrames);
    done_ += static_cast<float>(inFrames) * readWork();
    work();
}

float* GrainStretcher::inputPlace(int c, int n) noexcept
{
    const std::int64_t at = coreWritten_ & coreMask_;
    const bool fits = spread_ && n <= std::min(oldest() - coreWritten_, -at) + coreMask_ + 1;
    return fits ? core_[static_cast<std::size_t>(c)].data() + at : nullptr;
}

void GrainStretcher::keep(const float* const* in, int inFrames) noexcept
{
    const auto n = std::min<std::int64_t>(inFrames, oldest() + coreMask_ + 1 - coreWritten_);
    if (n <= 0)
        return;
    const std::int64_t at = coreWritten_ & coreMask_;
    const std::int64_t first = std::min(n, coreMask_ + 1 - at);
    for (int c = 0; c < channels_; ++c)
    {
        float* const ring = core_[c].data();
        if (in[c] == ring + at) // see inputPlace()
            continue;
        copyFloats(ring + at, in[c], first);
        copyFloats(ring, in[c] + first, n - first);
    }
    coreWritten_ += n;
    inWritten_ = coreWritten_;
    inputCame();
}

int GrainStretcher::process(const float* const* in, int inFrames, float* const* out, int outFrames) noexcept
{
    if (spread_)
    {
        share_ = shareOf(outFrames);
        last_ = fifoLevel() < outFrames + maxBlock_ + ahead();
        done_ = static_cast<float>(inFrames) * readWork() + asideWork(outFrames);
    }
    // 1  append the input to the staging buffer
    append(in, inFrames);
    // 2  resample into the core ring, 3  grains until the FIFO can serve the request
    if (! spread_)
        resample();
    const int target = outFrames > 0 ? outFrames + ahead() : 0;
    while (fifoLevel() < target)
    {
        if (part_ == 0 && ! grainReady())
            break;
        emitGrain();
    }
    // 4  pop (an underrun — the caller fed less than framesNeeded — plays zeros)
    int start = 0; // of the first hop in spread mode
    if (starting() && outFrames > 0)
    {
        startAt(static_cast<int>(fifoRead_), floorOf(anaPos_));
        start = static_cast<int>(std::min<std::int64_t>(outFrames, geo_.hop - fifoRead_));
        playStart(out, start);
        fifoRead_ += start;
    }
    const int m = std::min(outFrames - start, fifoLevel());
    for (int c = 0; c < channels_; ++c)
    {
        const std::int64_t r = fifoRead_ & fifoMask_;
        const std::int64_t first = std::min<std::int64_t>(m, fifoMask_ + 1 - r);
        copyFloats(out[c] + start, fifo_[c].data() + r, first);
        copyFloats(out[c] + start + first, fifo_[c].data(), m - first);
        std::fill(out[c] + start + m, out[c] + outFrames, 0.0f);
    }
    fifoRead_ += m;
    // 5  parts of the next grain
    if (spread_ && outFrames > 0)
        work();
    return outFrames;
}

// The parts that go into this call's share; the first in any case, if nothing was read; all, if the next call needs them.
void GrainStretcher::work() noexcept
{
    if (fifoLevel() > geo_.hop)
        return;
    while (part_ > 0 || grainReady())
    {
        const auto next = static_cast<float>(partWork());
        if (! last_ && done_ > 0.0f && done_ + 0.5f * next > share_)
            return;
        emitPart();
        done_ += next;
        if (part_ == 0)
        {
            last_ = false;
            return;
        }
    }
}

std::int64_t GrainStretcher::oldest() const noexcept
{
    return std::max<std::int64_t>(std::min(prevAna_, floorOf(anaPos_)) - geo_.search, 0);
}

void GrainStretcher::resample() noexcept
{
    const std::int64_t limit = oldest() + coreMask_ + 1;
    if (step_ == kOne && (rpos_ & (kOne - 1)) == 0)
    {
        // Pitch 1 on an integer position: a copy (the same 2-frame look-ahead as the Hermite path).
        const std::int64_t i0 = floorOf(rpos_);
        const std::int64_t count = std::min(inWritten_ - 2 - i0, limit - coreWritten_);
        if (count > 0)
        {
            for (int c = 0; c < channels_; ++c)
            {
                const float* src = stage_[c].data() + (i0 - stageBase_);
                float* ring = core_[c].data();
                const std::int64_t w = coreWritten_ & coreMask_;
                const std::int64_t first = std::min(count, coreMask_ + 1 - w);
                copyFloats(ring + w, src, first);
                copyFloats(ring, src + first, count - first);
            }
            coreWritten_ += count;
            rpos_ += count * kOne;
        }
    }
    else
    {
        // n more frames can be read while the last one's taps are staged (frames come in order, so the earlier are).
        const auto staged = [this](std::int64_t n) noexcept
        {
            return floorOf(rpos_ + (n - 1) * step_) + 2 < inWritten_;
        };
        while (coreWritten_ < limit)
        {
            const std::int64_t w = coreWritten_ & coreMask_;
            // Whole groups of four frames in one kernel call (kernels::hermiteRun: the arithmetic below in four
            // lanes): as many as stay under the limit, before the ring's end and inside the staged input. The most
            // that are staged is found by halving, without the 64-bit division its formula would take.
            const std::int64_t room = std::min(limit - coreWritten_, coreMask_ + 1 - w);
            if (! reference_ && room >= 4 && staged(4))
            {
                std::int64_t lo = 4, hi = room;
                while (lo < hi)
                {
                    const std::int64_t mid = (lo + hi + 1) >> 1;
                    if (staged(mid))
                        lo = mid;
                    else
                        hi = mid - 1;
                }
                const std::int64_t run = lo & ~std::int64_t {3};
                float* dst[2] = {core_[0].data() + w, channels_ > 1 ? core_[1].data() + w : nullptr};
                const float* src[2] = {stage_[0].data(), channels_ > 1 ? stage_[1].data() : nullptr};
                kernels::hermiteRun(dst, src, channels_, rpos_ - stageBase_ * kOne, step_, static_cast<int>(run));
                coreWritten_ += run;
                rpos_ += run * step_;
                continue;
            }
            const std::int64_t i = floorOf(rpos_);
            if (i + 2 >= inWritten_)
                break;
            const float f = kernels::fractionOf(rpos_);
            const std::int64_t k = i - stageBase_;
            for (int c = 0; c < channels_; ++c)
            {
                const float* x = stage_[c].data() + k;
                const float xm1 = x[-1], x0 = x[0], x1 = x[1], x2 = x[2];
                const float c1 = 0.5f * (x1 - xm1);
                const float c2 = xm1 - 2.5f * x0 + 2.0f * x1 - 0.5f * x2;
                const float c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
                core_[c][static_cast<std::size_t>(w)] = ((c3 * f + c2) * f + c1) * f + x0;
            }
            ++coreWritten_;
            rpos_ += step_;
        }
    }
    // Drop the staged input no future core frame reads (keep x[i − 1] of the next one).
    const std::int64_t keep = floorOf(rpos_) - 1;
    if (keep > stageBase_)
    {
        const std::int64_t shift = std::min(keep, inWritten_) - stageBase_;
        const std::int64_t left = inWritten_ - stageBase_ - shift;
        const auto bytes = static_cast<std::size_t>(left > 0 ? left : 0) * sizeof(float);
        for (int c = 0; c < channels_; ++c)
            if (bytes > 0)
                std::memmove(stage_[c].data(), stage_[c].data() + shift, bytes);
        stageBase_ += shift;
    }
}

void GrainStretcher::addHalfOverlap(int c, const float* frame, const float* window) noexcept
{
    const int h = geo_.hop;
    float* tail = acc(c);
    const auto start = fifoWrite_ & fifoMask_;
    if (reference_ || h % 4 != 0 || start + h > fifoMask_ + 1)
    {
        kernels::addWindowed(tail, frame, window, 2 * h);
        return;
    }
    // The second half of a 50% overlap is the only contribution to carry
    // forward. Avoid copying and clearing a full window on every hop.
    using base::simd::F32x4;
    if (warm_ == 0)
        kernels::overlapAdd(fifo_[c].data() + start, tail, frame, window, h);
    else
        for (int i = 0; i < h; i += 4) // (the same +0 even for negative zero input)
            (F32x4::zero() + F32x4::load(frame + h + i) * F32x4::load(window + h + i)).store(tail + i);
    wroteHop_ = true;
}

void GrainStretcher::emitGrain() noexcept
{
    do
        emitPart();
    while (part_ > 0);
}

void GrainStretcher::emitPart() noexcept
{
    const std::int64_t a = floorOf(anaPos_);
    const int hop = firstGrain() ? 0 : static_cast<int>(a - prevAna_);
    if (part_ == 0)
        wroteHop_ = false;
    if (spread_)
        workLeft_ = synthesisePart(part_, a, hop);
    else
        synthesise(a, hop);
    if (workLeft_ > 0)
    {
        ++part_;
        return;
    }
    part_ = 0;
    prevAna_ = a;
    anaPos_ += anaHop_;
    ++grains_;
    if (! wroteHop_)
        shiftOverlap();
    if (warm_ > 0)
        --warm_;
    else
        fifoWrite_ += geo_.hop;
}

void GrainStretcher::shiftOverlap() noexcept
{
    const int hs = geo_.hop, w = geo_.window;
    for (int c = 0; c < channels_; ++c)
    {
        float* x = acc_[c].data();
        if (warm_ == 0)
        {
            const std::int64_t at = fifoWrite_ & fifoMask_;
            const std::int64_t first = std::min<std::int64_t>(hs, fifoMask_ + 1 - at);
            copyFloats(fifo_[c].data() + at, x, first);
            copyFloats(fifo_[c].data(), x + first, hs - first);
        }
        std::memmove(x, x + hs, static_cast<std::size_t>(w - hs) * sizeof(float));
        std::fill(x + (w - hs), x + w, 0.0f);
    }
}

void GrainStretcher::readCore(int c, std::int64_t start, int n, float* dst) const noexcept
{
    const auto silence = [dst](std::int64_t from, std::int64_t to) {
        if (from < to)
            std::memset(dst + from, 0, static_cast<std::size_t>(to - from) * sizeof(float));
    };
    const auto before = std::clamp<std::int64_t>(-start, 0, n); // the first input frame
    silence(0, before);
    const std::int64_t end = std::min<std::int64_t>(start + n, coreWritten_);
    std::int64_t p = start + before;
    const float* ring = core_[c].data();
    while (p < end)
    {
        const std::int64_t at = p & coreMask_;
        const std::int64_t run = std::min(end - p, coreMask_ + 1 - at);
        copyFloats(dst + (p - start), ring + at, run);
        p += run;
    }
    silence(p - start, n); // not written yet (never in normal use)
}
} // namespace dsp::stretch
