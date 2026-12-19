#include "app/views/system/ChopStretch.h"

#include "app/views/system/Chop.h"
#include "dsp/stretch/TimeStretcher.h"
#include "base/os/Fpu.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <vector>

namespace app::chop
{
namespace
{
constexpr int kBlock = 1024;
using Frame = std::int64_t;

class StretchPass
{
public:
    StretchPass(double rate, int channels, double duration, double pitch, Frame frames, ReadAudio read,
                dsp::stretch::StretcherFactory backend)
        : channels_(channels), remaining_(frames), read_(std::move(read)), dsp_(backend())
    {
        dsp_->prepare(rate, kBlock, channels);
        dsp_->setRatios(duration, pitch);
        dsp_->reset();
    }

    base::Result<void> pull(int count, float* const* dst)
    {
        for (int written = 0; written < count;)
        {
            const auto n = static_cast<int>(std::min<Frame>({count - written, kBlock, remaining_}));
            if (n == 0)
            {
                for (int ch = 0; ch < channels_; ++ch)
                    std::fill(dst[ch] + written, dst[ch] + count, 0.0f);
                break;
            }
            const int need = dsp_->framesNeeded(n);
            float* input[2] {};
            float* output[2] {};
            for (int ch = 0; ch < channels_; ++ch)
            {
                auto& buf = scratch_[static_cast<std::size_t>(ch)];
                buf.resize(static_cast<std::size_t>(std::max(need, 1)));
                input[ch] = buf.data();
                output[ch] = dst[ch] + written;
            }
            if (need > 0)
                if (auto got = read_(need, input); ! got)
                    return got;
            dsp_->process(input, need, output, n);
            remaining_ -= n;
            written += n;
        }
        return {};
    }

private:
    int channels_;
    Frame remaining_;
    ReadAudio read_;
    std::unique_ptr<dsp::stretch::TimeStretcher> dsp_;
    std::array<std::vector<float>, 2> scratch_;
};
}

base::Result<void> renderPaulStretch(dsp::stretch::PaulStretcher& dsp, dsp::stretch::PaulSettings settings,
                                     int channels, Frame sourceFrames, Frame outputFrames, const ReadAudio& read,
                                     const EmitAudio& emit, Progress& progress)
{
    const base::os::ScopedDenormalsOff ftz;
    if (outputFrames <= 0 || outputFrames > settings.frames(sourceFrames) || ! dsp.prepare(settings, channels))
        return base::Result<void>::failure("Invalid Paul Stretch settings");
    Frame remaining = sourceFrames;
    const int hop = dsp.hop();
    for (Frame at = -3 * hop; at < outputFrames; at += hop)
    {
        if (progress.cancelled.load(std::memory_order_relaxed))
            return base::Result<void>::failure("Cancelled");
        float* planes[2] {};
        const int need = dsp.advance(planes);
        const int available = static_cast<int>(std::min<Frame>(need, remaining));
        for (int ch = 0; ch < channels; ++ch)
            std::fill(planes[ch] + available, planes[ch] + need, 0.0f);
        for (int pos = 0; pos < available;)
        {
            const int count = std::min(4096, available - pos);
            if (auto result = read(count, planes); ! result)
                return result;
            for (int ch = 0; ch < channels; ++ch)
                planes[ch] += count;
            pos += count;
        }
        remaining -= available;
        dsp.synthesise();
        if (at >= 0 && ! emit(at, static_cast<int>(std::min<Frame>(hop, outputFrames - at)),
                              dsp.output(0), channels == 2 ? dsp.output(1) : nullptr))
            return base::Result<void>::failure("Could not write the audio file");
    }
    return {};
}

base::Result<void> renderAudio(double rate, int channels, Frame sourceFrames, double durationRatio,
                               int semitones, Frame outputFrames, ReadAudio read, const EmitAudio& emit, Progress& progress)
{
    // Each built-in stretch pass supports one octave and a fourfold duration change.
    // Split larger edits between two streaming passes, so no full intermediate clip is needed.
    const double pitch = std::exp2(static_cast<double>(semitones) / 12.0);
    const int passes = durationRatio == 1.0 && semitones == 0 ? 0 :
        (durationRatio < 0.25 || durationRatio > 4.0 || std::abs(semitones) > 12 ? 2 : 1);
    const double d = passes == 2 ? std::sqrt(durationRatio) : durationRatio;
    const double p = passes == 2 ? std::sqrt(pitch) : pitch;
    // Cascaded pitch shifts can put bass below the WSOLA alignment window. Use phase locking there.
    const auto backend = passes == 2 ? dsp::stretch::makePvoc : dsp::stretch::makeWsola;
    std::array<std::unique_ptr<StretchPass>, 2> stages;
    Frame frames = sourceFrames;
    for (int i = 0; i < passes; ++i)
    {
        // The backends' signed Q32.32 analysis and resampling cursors need room for lookahead.
        if (static_cast<double>(frames) / std::min(1.0, p) >= std::numeric_limits<std::int32_t>::max() - 65536)
            return base::Result<void>::failure("Slice is too long for this stretch. Split it first.");
        frames = std::max<Frame>(1, std::llround(static_cast<double>(sourceFrames) * (i + 1 == passes ? durationRatio : d)));
        auto& stage = stages[static_cast<std::size_t>(i)];
        stage = std::make_unique<StretchPass>(rate, channels, d, p, frames, std::move(read), backend);
        read = [pass = stage.get()](int n, float* const* dst) { return pass->pull(n, dst); };
    }
    std::vector<float> samples(static_cast<std::size_t>(kBlock * channels));
    float* planes[] = {samples.data(), channels == 2 ? samples.data() + kBlock : nullptr};
    for (Frame at = 0; at < outputFrames;)
    {
        if (progress.cancelled.load(std::memory_order_relaxed))
            return base::Result<void>::failure("Cancelled");
        const int count = static_cast<int>(std::min<Frame>(outputFrames - at, kBlock));
        if (auto result = read(count, planes); ! result)
            return result;
        if (! emit(at, count, planes[0], planes[1]))
            return base::Result<void>::failure("Could not write the audio file");
        at += count;
    }
    return {};
}
}
