#include "dsp/stretch/PaulStretcher.h"

#include "dsp/stretch/StretchKernels.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace dsp::stretch
{
std::int64_t PaulSettings::frames(std::int64_t input) const noexcept
{
    if (input <= 0 || ! (ratio >= 1 && ratio <= maxRatio) || (window != 4096 && window != 8192 && window != 16384))
        return 0;
    const double length = static_cast<double>(input) * ratio;
    return length < static_cast<double>(INT64_MAX - 65536) ? std::llround(length) : 0;
}

bool PaulStretcher::prepare(PaulSettings settings, int channels)
{
    if (! settings.frames(1) || channels < 1 || channels > 2)
        return false;
    const auto n = static_cast<std::size_t>(settings.window);
    if (fft_.size() != settings.window)
    {
        fft_.prepare(settings.window);
        analysis_.assign(n, 0);
        synthesis_.assign(n, 0);
        cosine_.assign(n, 1);
        sine_.assign(n, 0);
        for (auto& plane : spectrum_)
            plane.assign(n, 0);
        for (std::size_t i = 0; i < n; ++i)
        {
            const double hann = 0.5 - 0.5 * std::cos(2 * kernels::kPiD * static_cast<double>(i) / settings.window);
            analysis_[i] = static_cast<float>(hann);
            // Four overlapping squared Hann windows sum to 1.5. The inverse FFT is unscaled.
            synthesis_[i] = static_cast<float>(hann / (1.5 * settings.window));
        }
    }
    channels_ = channels;
    for (int c = 0; c < channels; ++c)
    {
        input_[c].assign(n, 0);
        acc_[c].assign(n, 0);
    }
    ratio_ = settings.ratio;
    centre_ = -hop(); // first synthesis span [-3H, H), including three warm-up hops
    read_ = 0;
    seed_ = 0;
    return true;
}

int PaulStretcher::advance(float** planes) noexcept
{
    // Derive each position from the absolute output frame so fractional hops never accumulate rounding error.
    const auto end = static_cast<std::int64_t>(std::floor(static_cast<double>(centre_) / ratio_)) + fft_.size() / 2;
    const int count = static_cast<int>(end - read_);
    const int keep = fft_.size() - count;
    for (int c = 0; c < channels_; ++c)
    {
        float* x = input_[c].data();
        std::memmove(x, x + count, static_cast<std::size_t>(keep) * sizeof(float));
        planes[c] = x + keep;
    }
    read_ = end;
    centre_ += hop();
    return count;
}

void PaulStretcher::synthesise() noexcept
{
    const int n = fft_.size();
    float* re = spectrum_[0].data();
    float* im = spectrum_[1].data();
    kernels::mulWindow(re, input_[0].data(), analysis_.data(), n);
    if (channels_ == 2)
        kernels::mulWindow(im, input_[1].data(), analysis_.data(), n);
    else
        std::fill_n(im, n, 0.0f);
    fft_.forward(re, im);

    // A single Hermitian rotation applied directly to FFT(L + iR) rotates both channels
    // by exactly the same phase. No unpacking or second transform. DC and Nyquist stay real.
    auto* cr = cosine_.data();
    auto* ci = sine_.data();
    for (int i = 1; i < n / 2; ++i)
    {
        // SplitMix64, with an explicit uniform conversion so both passes get identical rotations.
        auto z = (seed_ += 0x9e3779b97f4a7c15ULL);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        z ^= z >> 31;
        const float phase = static_cast<float>((static_cast<double>(z >> 11) * 0x1p-52 - 1.0) * kernels::kPiD);
        kernels::sinCos(phase, ci[i], cr[i]);
        cr[n - i] = cr[i];
        ci[n - i] = -ci[i];
    }
    kernels::rotate(re, im, cr, ci, n);
    fft_.inverse(re, im);
    for (int c = 0; c < channels_; ++c)
    {
        auto* out = acc_[c].data();
        std::memmove(out, out + hop(), static_cast<std::size_t>(n - hop()) * sizeof(float));
        std::fill(out + n - hop(), out + n, 0.0f);
        kernels::addWindowed(out, spectrum_[c].data(), synthesis_.data(), n);
    }
}
} // namespace dsp::stretch
