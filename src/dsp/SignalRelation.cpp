#include "dsp/SignalRelation.h"

#include "dsp/BlockOps.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>

namespace dsp
{
void RelationFinder::Correlation::begin() noexcept
{
    ex = static_cast<double>(dot(x + at, x + at, n));
    ey = 0.0;
    for (int i = 0; i < n; ++i)
        ey += static_cast<double>(y[at - most + i]) * static_cast<double>(y[at - most + i]);
    lag = -most;
}

bool RelationFinder::Correlation::run(int lags) noexcept
{
    const auto record = [this](int place, float xy) {
        const double all = ex * std::max(ey, 0.0);
        out[place + most] = all > 1e-20 ? static_cast<float>(static_cast<double>(xy) / std::sqrt(all)) : 0.0f;
        if (place < most)
        {
            const auto gone = static_cast<double>(y[at + place]), come = static_cast<double>(y[at + place + n]);
            ey += come * come - gone * gone;
        }
    };
    // Four neighbouring lags share the reference window. Each sum has dot()'s four lanes and reduction order.
    using base::simd::F32x4;
    const int end = std::min(lag + lags, most + 1);
    for (; lag + 3 <= most && lag < end && n % 4 == 0; lag += 4)
    {
        auto a = F32x4::zero(), b = a, c = a, d = a;
        for (int i = 0; i < n; i += 4)
        {
            const auto v = F32x4::load(x + at + i);
            const auto* p = y + at + lag + i;
            a = a + v * F32x4::load(p);
            b = b + v * F32x4::load(p + 1);
            c = c + v * F32x4::load(p + 2);
            d = d + v * F32x4::load(p + 3);
        }
        record(lag, horizontalSum(a));
        record(lag + 1, horizontalSum(b));
        record(lag + 2, horizontalSum(c));
        record(lag + 3, horizontalSum(d));
    }
    for (; lag < end; ++lag)
        record(lag, dot(x + at, y + at + lag, n));
    return lag > most;
}

void RelationFinder::prepare() // rt-ok: message thread
{
    // A windowed sinc: −0.2 dB at 4 kHz, −6 dB at 0.12 of the rate (5.3 kHz), 44 dB down from 7 kHz, where content would
    // fold under 4 kHz (worked out for 44.1 and 48 kHz).
    double sum = 0.0;
    for (int i = 0; i < kTaps; ++i)
    {
        const double t = i - 0.5 * (kTaps - 1), w = 2.0 * std::numbers::pi * 0.12;
        const double window = 0.5 + 0.5 * std::cos(2.0 * std::numbers::pi * t / kTaps);
        const double tap = std::sin(w * t) / (std::numbers::pi * t) * window; // t is never 0: an even number of taps
        lowPass_[static_cast<std::size_t>(i)] = static_cast<float>(tap);
        sum += tap;
    }
    for (auto& tap : lowPass_)
        tap = static_cast<float>(static_cast<double>(tap) / sum);
    fft_.prepare(kSize);
    window_.resize(kSize); // rt-ok: message thread
    for (int i = 0; i < kSize; ++i)
        window_[static_cast<std::size_t>(i)] =
            static_cast<float>(0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * i / kSize));
    for (auto* parts : {&re_, &im_})
        for (auto& part : *parts)
            part.resize(kSize); // rt-ok: message thread
}

SignalRelation RelationFinder::find(Span first, Span second, double sampleRate) noexcept
{
    begin(first, second, sampleRate);
    while (working())
        work();
    return result_;
}

// Without the mean; gives the power.
float RelationFinder::centre(Span x, std::array<float, kSamples>& out) noexcept
{
    double sum = 0.0;
    for (const float v : x)
        sum += static_cast<double>(v);
    const auto mean = static_cast<float>(sum / kSamples);
    for (std::size_t i = 0; i < out.size(); ++i)
        out[i] = x[i] - mean;
    return dot(out.data(), out.data(), kSamples) / kSamples;
}

// Gives the power of what lies under the low-pass.
float RelationFinder::thin(const std::array<float, kSamples>& x, std::array<float, kPoints>& out) const noexcept
{
    for (std::size_t i = 0; i < out.size(); ++i)
        out[i] = dot(x.data() + i * kThin, lowPass_.data(), kTaps);
    return dot(out.data(), out.data(), kPoints) / kPoints;
}

void RelationFinder::begin(Span first, Span second, double sampleRate) noexcept
{
    result_ = {};
    stage_ = Stage::Done;
    if (window_.empty())
        return;
    // It takes both signals to measure a relation. A missing channel is commonly a ring of zeros.
    const auto silent = [](Span x) {
        return x.front() == 0.0f && std::all_of(x.begin(), x.end(), [](float sample) { return sample == 0.0f; });
    };
    if (silent(first) || silent(second))
        return;
    rate_ = sampleRate;
    allFirst_ = centre(first, first_);
    allSecond_ = centre(second, second_);
    stage_ = Stage::ThinFirst;
}

void RelationFinder::work() noexcept
{
    constexpr int kLags = 56; // of the coarse correlation: as much as a refinement
    switch (stage_)
    {
    case Stage::ThinFirst:
        lowFirst_ = thin(first_, a_);
        stage_ = lowFirst_ < kFloor ? Stage::Done : Stage::ThinSecond;
        break;
    case Stage::ThinSecond:
        lowSecond_ = thin(second_, b_);
        stage_ = lowSecond_ < kFloor ? Stage::Done : Stage::Coarse;
        if (stage_ == Stage::Coarse)
            beginOffset();
        break;
    case Stage::Coarse:
        if (correlation_.run(kLags))
        {
            choosePeaks();
            stage_ = Stage::Up;
        }
        break;
    case Stage::Up:
        up_ = refine(upLag_, 1.0f);
        stage_ = Stage::Down;
        break;
    case Stage::Down:
        down_ = refine(downLag_, -1.0f);
        choosePolarity();
        break;
    case Stage::Search:
        search();
        break;
    case Stage::Spectra:
        transform(half_++);
        if (half_ == kHalves)
            stage_ = Stage::Angle;
        break;
    case Stage::Angle:
        result_.phase = phase();
        stage_ = Stage::Done;
        break;
    case Stage::Done:
        break;
    }
}

RelationFinder::Peak RelationFinder::refine(int lag, float sign) const noexcept
{
    std::array<float, 2 * kFine + 1> fine {};
    const int centre = lag * kThin;
    Correlation near {first_.data(), second_.data() + centre, from_, count_, kFine, 0, fine.data()};
    near.begin();
    near.run(2 * kFine + 1);
    int top = 1;
    for (int i = 1; i < 2 * kFine; ++i)
        if (sign * fine[static_cast<std::size_t>(i)] > sign * fine[static_cast<std::size_t>(top)])
            top = i;
    // The top of the parabola through the three highest: its place, and its height (a peak between samples reads
    // nearly whole, so that two periods of a high tone compare).
    const float l = sign * fine[static_cast<std::size_t>(top - 1)], m = sign * fine[static_cast<std::size_t>(top)],
                h = sign * fine[static_cast<std::size_t>(top + 1)], bend = l - 2 * m + h;
    const float part = bend < 0.0f ? std::clamp(0.5f * (l - h) / bend, -0.5f, 0.5f) : 0.0f;
    return {static_cast<double>(centre + top - kFine) + static_cast<double>(part), m - 0.25f * (l - h) * part};
}

void RelationFinder::beginOffset() noexcept
{
    most_ = std::min(static_cast<int>(std::lround(0.02 * rate_ / kThin)), kMostLag - 1);
    // One lag more on either side, so that a peak at the end is one.
    const int reach = most_ + 1, n = (kPoints - 2 * reach - 1) / 4 * 4;
    correlation_ = {a_.data(), b_.data(), reach, n, reach, 0, likeness_.data()};
    correlation_.begin();
    // The samples themselves, over all that every lag of the refinement has.
    from_ = (reach + 1) * kThin + kFine;
    count_ = (kSamples - 2 * from_) / 4 * 4;
}

// The highest either way up, to be measured at the samples: a coarse peak can be far under its own height (a tone near
// 4 kHz has under 3 coarse points a turn), so neither the coarse heights nor their order are taken as they are.
void RelationFinder::choosePeaks() noexcept
{
    upLag_ = downLag_ = 0;
    for (int lag = -most_; lag <= most_; ++lag)
    {
        upLag_ = coarse(lag) > coarse(upLag_) ? lag : upLag_;
        downLag_ = coarse(lag) < coarse(downLag_) ? lag : downLag_;
    }
}

void RelationFinder::choosePolarity() noexcept
{
    result_.offset.inverted = down_.height > 1.15f * up_.height;
    sign_ = result_.offset.inverted ? -1.0f : 1.0f;
    best_ = chosen_ = result_.offset.inverted ? down_ : up_;
    distance_ = tries_ = 0;
    behind_ = found_ = false;
    stage_ = Stage::Search;
    if (best_.height < kLikeness)
    {
        result_.offset = {};
        endOffset();
    }
}

// Outward from 0: the smallest of those that fit as well. A coarse peak is a candidate down to 0.35 of the highest
// (what the grid shows of a 4 kHz peak at worst, 0.42). Measured, a candidate moves up to kFine samples, so the
// search goes on until no coarse lag further out can come nearer than the one found.
void RelationFinder::search() noexcept
{
    const int strongest = result_.offset.inverted ? downLag_ : upLag_;
    const float least = 0.35f * (sign_ * coarse(strongest));
    bool measured = false; // one of them
    while (! measured)
    {
        if (! behind_ && (distance_ > most_ || tries_ >= kMostTries ||
                          (found_ && distance_ * kThin - kFine > std::abs(chosen_.samples))))
        {
            if (! found_ || chosen_.height < 0.97f * best_.height)
                chosen_ = best_;
            result_.offset.valid = true;
            result_.offset.samples = chosen_.samples;
            result_.offset.likeness = std::min(chosen_.height, 1.0f);
            endOffset();
            return;
        }
        const int lag = behind_ ? -distance_ : distance_;
        const bool twice = behind_ && distance_ == 0; // 0 has no other side
        distance_ += behind_ ? 1 : 0;
        behind_ = ! behind_;
        const float v = sign_ * coarse(lag);
        if (twice || v < least || v < sign_ * coarse(lag - 1) || v < sign_ * coarse(lag + 1))
            continue;
        // The strongest coarse candidate was already refined to choose the polarity.
        measured = lag != strongest;
        const auto p = measured ? refine(lag, sign_) : result_.offset.inverted ? down_ : up_;
        ++tries_;
        best_ = p.height > best_.height ? p : best_;
        if (p.height >= 0.97f * best_.height && (! found_ || std::abs(p.samples) < std::abs(chosen_.samples)))
        {
            chosen_ = p;
            found_ = true;
        }
    }
}

void RelationFinder::endOffset() noexcept
{
    half_ = 0;
    stage_ = lowFirst_ >= 4e-4f * allFirst_ && lowSecond_ >= 4e-4f * allSecond_ ? Stage::Spectra : Stage::Done;
}

void RelationFinder::transform(int half) noexcept
{
    auto &re = re_[static_cast<std::size_t>(half)], &im = im_[static_cast<std::size_t>(half)];
    for (std::size_t i = 0; i < re.size(); ++i)
    {
        re[i] = a_[i + static_cast<std::size_t>(half * kStep)] * window_[i];
        im[i] = b_[i + static_cast<std::size_t>(half * kStep)] * window_[i];
    }
    fft_.forward(re.data(), im.data());
}

PhaseAngle RelationFinder::phase() const noexcept
{
    using Bin = std::complex<float>;
    // One transform holds both signals' spectra: the even part is the first's, the odd one i times the second's.
    const auto bins = [this](int h, int k)
    {
        const auto half = static_cast<std::size_t>(h), at = static_cast<std::size_t>(k),
                   back = static_cast<std::size_t>(kSize - k);
        const Bin z {re_[half][at], im_[half][at]}, y {re_[half][back], -im_[half][back]};
        const Bin sum = z + y, difference = z - y;
        return std::pair {0.5f * sum, Bin {0.5f * difference.imag(), -0.5f * difference.real()}};
    };
    const double perBin = rate_ / kThin / kSize;
    const int low = std::max(static_cast<int>(std::ceil(20.0 / perBin)), 2),
              high = std::min(static_cast<int>(4000.0 / perBin), kSize / 2 - 2);
    int best = 0;
    float most = 0.0f, mostA = 0.0f, mostB = 0.0f;
    for (int k = 2; k < kSize / 2; ++k) // either's strongest anywhere under the low-pass; the strongest shared in range
    {
        float a = 0.0f, b = 0.0f;
        for (int h = 0; h < kHalves; ++h)
        {
            const auto [x, y] = bins(h, k);
            a += std::norm(x);
            b += std::norm(y);
        }
        mostA = std::max(mostA, a);
        mostB = std::max(mostB, b);
        if (k >= low && k <= high && a * b > most)
        {
            most = a * b;
            best = k;
        }
    }
    if (best == 0)
        return {};
    // The peak and the bins beside it, both halves together: their angles have to agree.
    Bin cross {};
    float a = 0.0f, b = 0.0f;
    std::array<float, 3> height {};
    for (int d = -1; d <= 1; ++d)
        for (int h = 0; h < kHalves; ++h)
        {
            const auto [x, y] = bins(h, best + d);
            cross += x * std::conj(y);
            a += std::norm(x);
            b += std::norm(y);
            height[static_cast<std::size_t>(d + 1)] += std::norm(x) + std::norm(y);
        }
    constexpr float kShared = 1e-3f; // either has it within 30 dB of its own strongest
    if (a < kShared * mostA || b < kShared * mostB || std::abs(cross) < 0.95f * std::sqrt(a * b))
        return {};
    PhaseAngle r;
    r.valid = true;
    r.degrees = std::arg(cross) * 180.0f / std::numbers::pi_v<float>;
    const auto level = [&height](int i) { return std::log(std::max(height[static_cast<std::size_t>(i)], 1e-30f)); };
    const float bend = level(0) - 2 * level(1) + level(2);
    const float part = bend < 0.0f ? std::clamp(0.5f * (level(0) - level(2)) / bend, -0.5f, 0.5f) : 0.0f;
    r.hz = static_cast<float>((best + static_cast<double>(part)) * perBin);
    return r;
}
} // namespace dsp
