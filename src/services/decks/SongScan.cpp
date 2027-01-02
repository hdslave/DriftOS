#include "services/decks/SongScan.h"

#include "services/decks/SongBeats.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

namespace services::decks
{
using base::simd::F32x4;

namespace
{
constexpr double kLowHz = 200.0, kHighHz = 2500.0;
constexpr float kHold = 0.78f; // of a peak from one column to the next: a third is left after 40 ms

// What a one-pole low pass keeps of its last value; each split is two of them in a row.
float poleOf(double hz, double rate) noexcept
{
    return static_cast<float>(std::exp(-2.0 * std::numbers::pi * hz / rate));
}
std::uint8_t byteOf(float peak) noexcept
{
    return static_cast<std::uint8_t>(std::min(255.0f, peak * 255.0f + 0.5f));
}

// n samples of `step` stereo frames each, all channels' values added up.
void mix(const std::int16_t* stereo, int step, int n, float scale, float* out) noexcept
{
#if APP_SIMD_NEON
    const auto by = vdupq_n_f32(scale);
    if (step == 2)
    {
        for (int i = 0; i < n; i += 4, stereo += 16)
        {
            const auto a = vpaddlq_s16(vld1q_s16(stereo)), b = vpaddlq_s16(vld1q_s16(stereo + 8));
            const auto sums = vcombine_s32(vpadd_s32(vget_low_s32(a), vget_high_s32(a)),
                                           vpadd_s32(vget_low_s32(b), vget_high_s32(b)));
            vst1q_f32(out + i, vmulq_f32(vcvtq_f32_s32(sums), by));
        }
        return;
    }
    if (step == 1)
    {
        for (int i = 0; i < n; i += 4, stereo += 8)
            vst1q_f32(out + i, vmulq_f32(vcvtq_f32_s32(vpaddlq_s16(vld1q_s16(stereo))), by));
        return;
    }
#endif
    for (int i = 0; i < n; ++i)
    {
        int sum = 0;
        for (int k = 0; k < 2 * step; ++k)
            sum += *stereo++;
        out[i] = static_cast<float>(sum) * scale;
    }
}
} // namespace

SongScan::Split::Split(float pole) noexcept
    : gain(F32x4::splat((1.0f - pole) * (1.0f - pole))), once(F32x4::splat(pole)), twice(F32x4::splat(pole * pole)),
      four(F32x4::splat(pole * pole * pole * pole))
{
    clear();
}

void SongScan::Split::clear() noexcept { past.fill(F32x4::zero()); }

// y[n] = x[n] + q y[n - 1] is y[n] = q^4 y[n - 4] + the sum of q^k x[n - k] for k = 0 ... 3, and that sum is
// (1 + q^2 z^2) (1 + q z).
APP_ALWAYS_INLINE F32x4 SongScan::Split::operator() (F32x4 x) noexcept
{
    using base::simd::earlier;
    const auto pass = [this](F32x4 in, F32x4* state) {
        const auto one = in + earlier<1>(state[0], in) * once;
        const auto two = one + earlier<2>(state[1], one) * twice;
        state[0] = in;
        state[1] = one;
        return state[2] = two + state[2] * four;
    };
    return pass(pass(x * gain, past.data()), past.data() + 3);
}

int SongScan::framesPerSample(double sampleRate) noexcept
{
    return std::max(1, static_cast<int>(std::lround(sampleRate / 22050.0)));
}

std::int64_t SongScan::framesPerColumn(std::int64_t frames, double sampleRate) noexcept
{
    const auto group = kGroup * framesPerSample(sampleRate);
    auto groups = std::max<std::int64_t>(1, std::llround(sampleRate / group / dsp::SongPeaks::kPerSecond));
    while (frames / (group * groups) >= dsp::SongPeaks::kMaxColumns)
        groups *= 2;
    return group * groups;
}

SongScan::SongScan(dsp::SongPeaks& peaks, double sampleRate, SongBeats* beats) noexcept
    : SongScan(&peaks, sampleRate, beats, peaks.framesPerColumn())
{
}

SongScan::SongScan(SongBeats& beats, double sampleRate, std::int64_t framesPerColumn) noexcept
    : SongScan(nullptr, sampleRate, &beats, framesPerColumn)
{
}

SongScan::SongScan(dsp::SongPeaks* peaks, double sampleRate, SongBeats* beats, std::int64_t width) noexcept
    : peaks_(peaks), beats_(beats), step_(framesPerSample(sampleRate)), perColumn_(width / step_),
      scale_(1.0f / (32768.0f * 2.0f * static_cast<float>(step_))), lows_(poleOf(kLowHz, sampleRate / step_)),
      highs_(poleOf(kHighHz, sampleRate / step_))
{
    begin(0);
}

void SongScan::begin(std::int64_t first) noexcept
{
    const std::int64_t group = kGroup * step_, wide = perColumn_ * step_;
    drop_ = (group - first % group) % group;
    const auto from = first + drop_;
    column_ = from / wide;
    inColumn_ = from % wide / step_;
    warming_ = first != 0;
    sum_ = inStep_ = waiting_ = 0;
    lows_.clear(), highs_.clear();
    low_ = mid_ = high_ = lowSum_ = midSum_ = highSum_ = F32x4::zero();
}

void SongScan::take(std::int64_t first, const std::int16_t* stereo, std::int64_t n) noexcept
{
    if (first != next_)
        begin(first);
    next_ = first + n;
    const auto over = std::min(n, drop_);
    drop_ -= over;
    stereo += 2 * over;
    n -= over;
    constexpr int kSamples = 128;
    alignas(16) std::array<float, kSamples> samples;
    const std::int64_t group = kGroup * step_;
    while (n > 0)
    {
        if (inStep_ == 0 && waiting_ == 0 && n >= group)
        {
            const auto part = static_cast<int>(std::min<std::int64_t>(kSamples / kGroup, n / group)) * kGroup;
            mix(stereo, step_, part, scale_, samples.data());
            listen(samples.data(), part);
            stereo += 2 * part * step_;
            n -= part * step_;
            continue;
        }
        // The ends of a piece that is not made of whole groups.
        sum_ += stereo[0] + stereo[1];
        stereo += 2;
        --n;
        if (++inStep_ < step_)
            continue;
        group_[static_cast<std::size_t>(waiting_)] = static_cast<float>(sum_) * scale_;
        sum_ = inStep_ = 0;
        if (++waiting_ == kGroup)
        {
            waiting_ = 0;
            listen(group_.data(), kGroup);
        }
    }
}

void SongScan::hear(std::int64_t firstSample, const float* samples, std::int64_t n) noexcept
{
    if (firstSample * step_ != next_)
        begin(firstSample * step_);
    next_ = (firstSample + n) * step_;
    const auto whole = n / kGroup * kGroup;
    listen(samples, whole);
    for (auto i = whole; i < n; ++i)
        group_[static_cast<std::size_t>(waiting_++)] = samples[i]; // the song's last ones
}

void SongScan::finish() noexcept
{
    if (waiting_ > 0 || inStep_ > 0) // less than a group is left: its last value stands for the rest
    {
        const auto last = waiting_ > 0 ? group_[static_cast<std::size_t>(waiting_ - 1)] : static_cast<float>(sum_) * scale_;
        std::fill(group_.begin() + waiting_, group_.end(), last);
        sum_ = inStep_ = waiting_ = 0;
        listen(group_.data(), kGroup);
    }
    if (inColumn_ > 0)
        write();
    if (beats_ != nullptr)
        beats_->finish();
}

void SongScan::write() noexcept
{
    if (peaks_ && ! std::exchange(warming_, false))
        peaks_->set(column_, {byteOf(horizontalMax(low_)), byteOf(horizontalMax(mid_)), byteOf(horizontalMax(high_))});
    if (beats_ != nullptr)
    {
        const float per = 1.0f / static_cast<float>(inColumn_);
        const auto level = [per](F32x4 sum) { return std::sqrt(horizontalSum(sum) * per); };
        beats_->add({level(lowSum_), level(midSum_), level(highSum_)});
    }
    lowSum_ = midSum_ = highSum_ = F32x4::zero();
    ++column_;
    inColumn_ = 0;
    if (peaks_)
        low_ = low_ * kHold, mid_ = mid_ * kHold, high_ = high_ * kHold;
}

void SongScan::listen(const float* samples, std::int64_t n) noexcept
{
    if (peaks_)
        listenBlocks<true>(samples, n);
    else
        listenBlocks<false>(samples, n);
}

template<bool Picture>
void SongScan::listenBlocks(const float* samples, std::int64_t n) noexcept
{
    while (n > 0)
    {
        const auto part = std::min(n, perColumn_ - inColumn_);
        auto lows = lows_, highs = highs_;
        auto low = low_, mid = mid_, high = high_, lowSum = lowSum_, midSum = midSum_, highSum = highSum_;
        for (std::int64_t i = 0; i < part; i += kGroup)
        {
            const auto x = F32x4::load(samples + i);
            const auto l = lows(x), below = highs(x);
            const auto m = below - l, h = x - below;
            if constexpr (Picture)
            {
                low = max(low, abs(l));
                mid = max(mid, abs(m));
                high = max(high, abs(h));
            }
            lowSum = lowSum + l * l;
            midSum = midSum + m * m;
            highSum = highSum + h * h;
        }
        lows_ = lows, highs_ = highs;
        low_ = low, mid_ = mid, high_ = high;
        lowSum_ = lowSum, midSum_ = midSum, highSum_ = highSum;
        samples += part;
        n -= part;
        inColumn_ += part;
        if (inColumn_ == perColumn_)
            write();
    }
}
} // namespace services::decks
