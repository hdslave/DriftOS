// Message-thread spectrum of the currently metered slot. The audio callback only
// copies its input into the bank's single stereo ring. A complex FFT of L+iR keeps
// both channels, including anti-phase audio, for the cost of one transform.
#pragma once

#include "base/DynamicEq.h"
#include "base/rt/CaptureHub.h"
#include "dsp/stretch/StretchFft.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace app::track
{
class EqSpectrum
{
public:
    using Columns = std::array<float, base::deq::kBins>;

    void reset(const base::capture::CaptureRing& ring)
    {
        last_ = start_ = ring.head();
        columns_.fill(0);
        lastMs_ = -100;
    }

    const Columns& read(const base::capture::CaptureRing& ring, double nowMs)
    {
        if (nowMs >= lastMs_ && nowMs - lastMs_ < 40)
            return columns_;
        lastMs_ = nowMs;
        const auto end = ring.head();
        if (end == last_)
            return decay();
        if (end - start_ < kSize || ! ring.read(end - kSize, kSize, re_.data(), im_.data()))
            return columns_;
        last_ = end;
        // A master slot can keep receiving blocks of digital silence indefinitely.
        const auto silent = [](float x) { return x == 0; };
        if (std::all_of(re_.begin(), re_.end(), silent) && std::all_of(im_.begin(), im_.end(), silent))
            return decay();
        if (! fft_.size())
        {
            fft_.prepare(kSize);
            for (int i = 0; i < kSize; ++i)
                window_[i] = static_cast<float>((1.0 - std::cos(2 * std::numbers::pi * i / kSize)) * (2.0 / kSize));
            for (std::size_t i = 0; i <= columns_.size(); ++i)
            {
                const double hz = static_cast<double>(base::deq::frequency(static_cast<float>(i) / columns_.size()));
                edge_[i] = std::clamp(static_cast<int>(std::lround(hz * kSize / base::kEngineRate)), 1, kSize / 2 - 1);
            }
        }
        for (int i = 0; i < kSize; ++i)
        {
            re_[i] *= window_[i];
            im_[i] *= window_[i];
        }
        fft_.forward(re_.data(), im_.data());
        for (std::size_t i = 0; i < columns_.size(); ++i)
        {
            float power = 0;
            for (int k = edge_[i]; k < std::max(edge_[i] + 1, edge_[i + 1]); ++k)
            {
                const int j = kSize - k;
                power = std::max(power, re_[k] * re_[k] + im_[k] * im_[k] + re_[j] * re_[j] + im_[j] * im_[j]);
            }
            // Mean stereo power, -72 to 0 dBFS. Immediate rise, about 0.8 s to fall.
            const float level = 1.0f + 10.0f / 72 * std::log10(std::max(1.0e-9f, power * 0.25f));
            columns_[i] = std::clamp(std::max(level, columns_[i] - 0.05f), 0.0f, 1.0f);
        }
        return columns_;
    }

private:
    const Columns& decay()
    {
        for (auto& v : columns_)
            v = std::max(0.0f, v - 0.05f);
        return columns_;
    }

    static constexpr int kSize = 2048;
    dsp::stretch::StretchFft fft_;
    std::array<float, kSize> re_{}, im_{}, window_{};
    std::array<int, base::deq::kBins + 1> edge_{};
    Columns columns_{};
    std::int64_t start_ = 0, last_ = 0;
    double lastMs_ = -100;
};
} // namespace app::track
