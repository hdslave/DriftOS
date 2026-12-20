#include "engine/mix/MasterMeter.h"

#include "base/Limits.h"
#include "dsp/BlockOps.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace engine::mix
{
namespace
{
namespace L = dsp::loudness;
constexpr double kLn10 = 2.302585092994046;
constexpr float kFloor = 1e-6f;           // −120 dB: silence for the peaks
constexpr double kMsFloor = 1e-12;        // −120 dB: silence for the mean squares
constexpr double kCorrelationFloor = 1e-6; // −60 dBFS RMS: below it the correlation is not shown
const std::array<float, base::kBlockFrames> kZeros {};

float flushed(float v) noexcept
{
    return v < kFloor ? 0.0f : v;
}

// Let a full block use the exact power-of-two scale. Keep division for partial blocks.
double blockMean(double sum, int frames) noexcept
{
    return frames == base::kBlockFrames ? sum / base::kBlockFrames : sum / frames;
}

// The output needs both peak/RMS pairs and the stereo product. Accumulate them together, with
// exactly the same lane and tail order as peakSum() and dot().
struct OutputStats
{
    dsp::PeakSum channel[2];
    float product;
};

OutputStats analyse(const float* l, const float* r, int frames) noexcept
{
    using base::simd::F32x4;
    if (frames != base::kBlockFrames)
        return {{dsp::peakSum(l, frames), dsp::peakSum(r, frames)}, dsp::dot(l, r, frames)};
    static_assert(base::kBlockFrames % 4 == 0);
    auto lp = F32x4::zero(), rp = lp, ll = lp, rr = lp, lr = lp;
    for (int i = 0; i < base::kBlockFrames; i += 4)
    {
        const auto a = F32x4::load(l + i), b = F32x4::load(r + i);
        lp = max(lp, abs(a));
        rp = max(rp, abs(b));
        ll = ll + a * a;
        rr = rr + b * b;
        lr = lr + a * b;
    }
    return {{{horizontalMax(lp), horizontalSum(ll)}, {horizontalMax(rp), horizontalSum(rr)}}, horizontalSum(lr)};
}
} // namespace

void MasterMeter::prepare(double sampleRate) // rt-ok: message thread (allocates the histograms)
{
    fs_ = sampleRate > 0.0 ? sampleRate : base::kEngineRate;
    stepFrames_ = std::max(1, static_cast<int>(std::lround(fs_ * 0.1)));
    fallPerFrame_ = static_cast<float>(-kFallDbPerSecond / 20.0 * kLn10 / fs_);
    rmsCoefPerFrame_ = static_cast<float>(1.0 / (kRmsSeconds * fs_));
    setHold(kHoldSeconds);
    fallBlock_ = std::exp(fallPerFrame_ * static_cast<float>(base::kBlockFrames));
    alphaBlock_ = 1.0f - std::exp(-rmsCoefPerFrame_ * static_cast<float>(base::kBlockFrames));
    const auto k = L::kWeighting(fs_);
    for (auto& f : kw_)
        f.setup(k);
    if (! blocks_.allocated())
        blocks_.allocate();
    if (! shortTerms_.allocated())
        shortTerms_.allocate();
    image_.prepare(fs_);
    feedDirty_ = true;
    active_ = false;
    s_ = {};
    clearProgram();
    start();
}

void MasterMeter::setField(MasterMeterField f, float v) noexcept
{
    feedDirty_ = true;
    const bool on = v >= 0.5f;
    switch (f)
    {
    case MasterMeterField::Active:
        if (on && ! active_)
            start();
        active_ = on;
        if (! on)
            image_.setActive(false);
        break;
    case MasterMeterField::Reset:
        clearProgram();
        image_.clearProgram();
        ++s_.resets;
        break;
    case MasterMeterField::Pause: s_.paused = on; break;
    case MasterMeterField::PlayingOnly: s_.playingOnly = on; break;
    case MasterMeterField::HoldSeconds: setHold(static_cast<double>(v)); break;
    case MasterMeterField::Image: image_.setActive(on && active_); break;
    case MasterMeterField::ImageSource:
        image_.setTap(std::clamp(static_cast<int>(v + 0.5f), 0, kMeterTaps - 1));
        break;
    case MasterMeterField::Source: setSource(std::clamp(static_cast<int>(v + 0.5f), 0, kMeterSources - 1)); break;
    case MasterMeterField::Count: break;
    }
}

void MasterMeter::setSource(int source) noexcept
{
    if (source == s_.source)
        return;
    s_.source = static_cast<std::uint8_t>(source);
    clearProgram(); // nothing of one signal is in the values of another
    start();
    if (image_.tap() == static_cast<int>(MeterTap::Output))
        image_.restart();
    else
        image_.clearProgram(); // the same signal, but the program starts over
    ++s_.resets;
}

void MasterMeter::start() noexcept
{
    for (auto& tap : taps_)
        for (auto& b : tap)
        {
            const float max = b.max;
            b = {};
            b.max = max;
        }
    for (auto& f : kw_)
        f.reset();
    for (auto& t : tp_)
        t.reset();
    tpShown_ = {};
    corrLR_ = corrLL_ = corrRR_ = 0.0;
    stepSum_ = 0.0;
    stepLeft_ = stepFrames_;
    stepAcc_ = true;
    ring_ = {};
    ringPos_ = ringValid_ = accRun_ = 0;
    accNow_ = false;
    s_.momentary = s_.shortTerm = L::kSilenceLufs;
}

void MasterMeter::clearProgram() noexcept
{
    blocks_.clear();
    shortTerms_.clear();
    for (auto& tap : taps_)
        for (auto& b : tap)
        {
            b.max = 0.0f;
            b.hold = 0.0f; // a held peak and a lit clip lamp go too (PEAK HOLD = HOLD keeps them until now)
            b.holdAge = 0;
            b.clipLeft = 0;
        }
    accRun_ = 0;       // a gating block never spans a RESET,
    stepAcc_ = false;  // nor does the step open at the time
    s_.integrated = s_.momentaryMax = s_.shortTermMax = L::kSilenceLufs;
    s_.range = 0.0f;
    s_.rangeValid = false;
    s_.truePeakMax = 0.0f;
    s_.overs = 0;
    s_.steps = 0;
    for (int i = 0; i < MasterMeterFeed::kRecent; ++i)
        s_.recentMomentary[i] = s_.recentShortTerm[i] = L::kSilenceLufs;
    s_.recentWhole = 0;
}

void MasterMeter::setHold(double seconds) noexcept
{
    constexpr int kForever = std::numeric_limits<int>::max();
    const double frames = seconds * fs_;
    holdFrames_ = seconds <= 0.0 ? kForever : static_cast<int>(std::min(frames, static_cast<double>(kForever)));
    clipFrames_ = std::max(holdFrames_, static_cast<int>(kHoldSeconds * fs_));
    for (auto& tap : taps_) // a running hold or lamp keeps its age under the new time
        for (auto& b : tap)
            b.clipLeft = std::min(b.clipLeft, clipFrames_);
}

float MasterMeter::fallOver(int frames) const noexcept
{
    return frames == base::kBlockFrames ? fallBlock_ : std::exp(fallPerFrame_ * static_cast<float>(frames));
}

float MasterMeter::rmsAlpha(int frames) const noexcept
{
    return frames == base::kBlockFrames ? alphaBlock_
                                        : 1.0f - std::exp(-rmsCoefPerFrame_ * static_cast<float>(frames));
}

void MasterMeter::ballistics(Ballistics& b, int frames, float blockPeak, double sumSq) noexcept
{
    const float fall = fallOver(frames);
    b.peak = flushed(std::max(blockPeak, b.peak * fall));
    if (blockPeak >= b.hold)
    {
        b.hold = blockPeak;
        b.holdAge = 0;
    }
    else
    {
        if (b.holdAge < holdFrames_) // counts up to the hold time, never past it (INT_MAX: held until RESET)
            b.holdAge += std::min(frames, holdFrames_ - b.holdAge);
        if (b.holdAge >= holdFrames_)
            b.hold = flushed(std::max(blockPeak, b.hold * fall));
    }
    b.ms += rmsAlpha(frames) * (static_cast<float>(blockMean(sumSq, frames)) - b.ms);
    if (b.ms < static_cast<float>(kMsFloor))
        b.ms = 0.0f;
    if (accNow_)
        b.max = std::max(b.max, blockPeak);
    b.clipLeft = blockPeak >= 1.0f ? clipFrames_ : std::max(0, b.clipLeft - frames);
}

void MasterMeter::tap(MeterTap t, const float* l, const float* r, int frames) noexcept
{
    if (! active_ || frames <= 0 || frames > base::kBlockFrames || t == MeterTap::Count)
        return;
    auto& tap = taps_[static_cast<std::size_t>(t)];
    const float* x[2] = {l != nullptr ? l : kZeros.data(), r != nullptr ? r : kZeros.data()};
    for (int c = 0; c < 2; ++c)
    {
        const auto ps = dsp::peakSum(x[c], frames);
        ballistics(tap[static_cast<std::size_t>(c)], frames, ps.peak, static_cast<double>(ps.sumSquares));
    }
    if (image_.tap() == static_cast<int>(t))
        image_.process(x[0], x[1], frames, accNow_); // accumulating as of the block before
}

void MasterMeter::output(const float* l, const float* r, int frames, bool playing) noexcept
{
    if (! active_ || frames <= 0 || frames > base::kBlockFrames)
        return;
    accNow_ = accumulating(playing);
    auto& tap = taps_[static_cast<std::size_t>(MeterTap::Output)];
    const float* x[2] = {l != nullptr ? l : kZeros.data(), r != nullptr ? r : kZeros.data()};
    if (image_.tap() == static_cast<int>(MeterTap::Output))
        image_.process(x[0], x[1], frames, accNow_);
    const float fall = fallOver(frames);
    const auto stats = analyse(x[0], x[1], frames);
    // Mono sources often arrive in two distinct buffers. Equal peaks alone cannot prove that they match.
    // A switch from stereo can also leave different histories in the two filters.
    const bool mono = stats.channel[0].peak > 0.0f && stats.channel[0].peak == stats.channel[1].peak &&
                      stats.channel[0].sumSquares == stats.channel[1].sumSquares &&
                      std::memcmp(x[0], x[1], sizeof(float) * static_cast<std::size_t>(frames)) == 0;
    const bool sharePeak = mono && tpShown_[0] == tpShown_[1] && tp_[0].sameHistory(tp_[1]);
    for (int c = 0; c < 2; ++c)
    {
        const auto ps = stats.channel[c];
        ballistics(tap[static_cast<std::size_t>(c)], frames, ps.peak, static_cast<double>(ps.sumSquares));
        if (c == 1 && sharePeak)
        {
            tp_[1] = tp_[0];
            tpShown_[1] = tpShown_[0];
        }
        else
        {
            // A true peak is never below the samples' own peak.
            auto& shown = tpShown_[static_cast<std::size_t>(c)];
            const float falling = shown * fall, floor = accNow_ ? std::min(falling, s_.truePeakMax) : falling;
            const float v =
                std::max(tp_[static_cast<std::size_t>(c)].processAbove(x[c], frames, ps.peak, floor), ps.peak);
            shown = flushed(std::max(v, falling));
            if (accNow_)
                s_.truePeakMax = std::max(s_.truePeakMax, v);
        }
        if (accNow_ && ps.peak >= 1.0f) // OVERS: the samples at or over full scale
            for (int i = 0; i < frames; ++i)
                s_.overs += (x[c][i] >= 1.0f || x[c][i] <= -1.0f) ? 1u : 0u;
    }
    const double lr = static_cast<double>(stats.product);
    const double ll = static_cast<double>(stats.channel[0].sumSquares);
    const double rr = static_cast<double>(stats.channel[1].sumSquares);
    const auto alpha = static_cast<double>(rmsAlpha(frames));
    corrLR_ += alpha * (blockMean(lr, frames) - corrLR_);
    corrLL_ += alpha * (blockMean(ll, frames) - corrLL_);
    corrRR_ += alpha * (blockMean(rr, frames) - corrRR_);
    if (corrLL_ < kMsFloor && corrRR_ < kMsFloor)
        corrLR_ = corrLL_ = corrRR_ = 0.0;
    // The 100 ms steps, cut at the exact frame.
    const bool shareWeight = mono && kw_[0].sameHistory(kw_[1]);
    for (int done = 0; done < frames;)
    {
        const int n = std::min(frames - done, stepLeft_);
        stepAcc_ = stepAcc_ && accNow_;
        const double left = kw_[0].sumSquares(x[0] + done, n);
        stepSum_ += left + (shareWeight ? left : kw_[1].sumSquares(x[1] + done, n));
        stepLeft_ -= n;
        done += n;
        if (stepLeft_ == 0)
        {
            closeStep();
            stepLeft_ = stepFrames_;
        }
    }
    if (shareWeight)
        kw_[1] = kw_[0];
}

void MasterMeter::closeStep() noexcept
{
    ring_[static_cast<std::size_t>(ringPos_)] = stepSum_ / static_cast<double>(stepFrames_);
    stepSum_ = 0.0;
    ringPos_ = (ringPos_ + 1) % kShortTermSteps;
    ringValid_ = std::min(ringValid_ + 1, kShortTermSteps);
    const auto mean = [this](int steps) noexcept {
        const int n = std::min(steps, ringValid_);
        double e = 0.0;
        for (int k = 1; k <= n; ++k)
            e += ring_[static_cast<std::size_t>((ringPos_ - k + kShortTermSteps) % kShortTermSteps)];
        return n > 0 ? e / n : 0.0;
    };
    const double m = mean(kMomentarySteps), st = mean(kShortTermSteps);
    s_.momentary = static_cast<float>(L::lufs(m));
    s_.shortTerm = static_cast<float>(L::lufs(st));
    const bool counted = stepAcc_;
    stepAcc_ = true;
    if (! counted)
    {
        accRun_ = 0;
        return;
    }
    ++accRun_;
    if (accRun_ >= kMomentarySteps) // a whole 400 ms gating block of accumulated steps
    {
        blocks_.add(m);
        s_.momentaryMax = std::max(s_.momentaryMax, s_.momentary);
        s_.integrated = static_cast<float>(blocks_.gated(L::kIntegratedGateLu));
    }
    const bool whole = accRun_ >= kShortTermSteps; // a whole 3 s short-term window
    if (whole)
    {
        shortTerms_.add(st);
        s_.shortTermMax = std::max(s_.shortTermMax, s_.shortTerm);
        double low = 0.0, high = 0.0;
        s_.rangeValid = shortTerms_.percentiles(L::kRangeGateLu, low, high);
        s_.range = s_.rangeValid ? static_cast<float>(high - low) : 0.0f;
    }
    ++s_.steps;
    const auto at = static_cast<std::size_t>((s_.steps - 1) % MasterMeterFeed::kRecent);
    s_.recentMomentary[at] = s_.momentary;
    s_.recentShortTerm[at] = s_.shortTerm;
    const auto bit = static_cast<std::uint16_t>(1u << at);
    s_.recentWhole = static_cast<std::uint16_t>(whole ? s_.recentWhole | bit : s_.recentWhole & ~bit);
}

void MasterMeter::publish(MasterMeterFeed& f) const noexcept
{
    f = s_;
    f.active = active_;
    f.accumulating = active_ && accNow_;
    if (image_.active())
        image_.publish(f.image);
    f.clip = 0;
    for (int t = 0; t < kMeterTaps; ++t)
        for (int c = 0; c < 2; ++c)
        {
            const auto& b = taps_[static_cast<std::size_t>(t)][static_cast<std::size_t>(c)];
            f.peak[t][c] = b.peak;
            f.hold[t][c] = b.hold;
            f.rms[t][c] = std::sqrt(b.ms);
            f.max[t][c] = b.max;
            if (b.clipLeft > 0)
                f.clip = static_cast<std::uint8_t>(f.clip | 1u << (2 * t + c));
        }
    f.truePeak[0] = tpShown_[0];
    f.truePeak[1] = tpShown_[1];
    f.correlationValid = corrLL_ > kCorrelationFloor && corrRR_ > kCorrelationFloor;
    f.correlation = f.correlationValid
                        ? static_cast<float>(std::clamp(corrLR_ / std::sqrt(corrLL_ * corrRR_), -1.0, 1.0))
                        : 0.0f;
}
} // namespace engine::mix
