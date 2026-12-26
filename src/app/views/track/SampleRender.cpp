#include "app/views/track/SampleRender.h"

#include "app/views/system/ChopStretch.h"
#include "base/os/File.h"
#include "base/os/Fpu.h"
#include "gui/popups/SampleName.h"
#include "platform/shared/audio/WavWriter.h"
#include "services/library/FileOps.h"
#include "services/store/AtomicWriter.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace app::track
{
namespace
{
namespace fs = std::filesystem;
using Format = platform::shared::WavSampleFormat;
using Frame = std::int64_t;
constexpr int kBlock = 4096;
constexpr double kPeak = 0.9885530946569389; // -0.1 dBFS

Format formatOf(const SampleRender& render)
{
    const auto values = dsp::valueFormat(render.sample->format);
    if (values == dsp::SampleFormat::Float32)
        return Format::Float32;
    if (values == dsp::SampleFormat::Int24)
        return Format::Pcm24;
    return Format::Pcm16;
}

float fraction(Frame pos, Frame length)
{
    return static_cast<float>(static_cast<double>(pos) / static_cast<double>(length));
}
} // namespace

Frame SampleRender::frames() const
{
    if (op == Edit::Paul)
        return paul.frames(length);
    return trim() || op == Edit::Save ? length : sample->frames;
}

std::uint64_t SampleRender::wavBytes() const
{
    const auto format = formatOf(*this);
    const auto stride = static_cast<unsigned>(sample->channels) * (format == Format::Pcm16   ? 2u
                                                                   : format == Format::Pcm24 ? 3u
                                                                                             : 4u);
    const auto n = frames();
    return n > 0 && stride && n <= (UINT32_MAX - 64u) / stride ? static_cast<std::uint64_t>(n) * stride + 64 : 0;
}

bool SampleRender::playsFromDrive() const
{
    return static_cast<double>(frames()) > services::library::LongSamples::kLoadSeconds * sample->sampleRate;
}

std::size_t SampleRender::memoryBytes() const
{
    return dsp::sampleBufferBytesFor(frames(), sample->channels, dsp::valueFormat(sample->format));
}

bool SampleRender::fits(std::int64_t available) const
{
    if (playsFromDrive())
        return wavBytes() > 0;
    const auto bytes = memoryBytes();
    return bytes > 0 && available > 0 && bytes <= static_cast<std::uint64_t>(available) && wavBytes() > 0;
}

base::Result<fs::path> SampleRender::write(const fs::path& dir, const std::string& name, chop::Progress& progress) const
{
    using Result = base::Result<fs::path>;
    const base::os::ScopedDenormalsOff ftz;
    if (! sample || start < 0 || length <= 0 || start > sample->frames - length ||
        ! gui::popups::sampleNameError(name).empty() || op == Edit::ZeroSnap)
        return Result::failure("Invalid sample edit");
    if (! wavBytes())
        return Result::failure("The edit exceeds the WAV size limit");
    if (progress.cancelled)
        return Result::failure("Cancelled");
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec)
        return Result::failure("Cannot open the sample folder");
    const auto space = base::os::freeBytes(dir.string());
    if (! space || space.value() < wavBytes())
        return Result::failure("Not enough space in the sample folder");
    const auto file = services::library::FileOps::uniqueSample(dir, name + ".wav");
    const auto& source = *sample.get();
    const int channels = source.channels;
    const Frame total = frames();
    const bool level = op == Edit::Normalize || op == Edit::NormalizeWhole || op == Edit::NormalizeTake;
    double gain = op == Edit::Silence ? 0.0 : 1.0;
    if (level || op == Edit::Paul)
    {
        // A non-silent stretch only needs the first nonzero input to pass the silence check.
        float peak = 0;
        for (Frame pos = 0; pos < length; pos += kBlock)
        {
            if (progress.cancelled)
                return Result::failure("Cancelled");
            const auto end = std::min(length, pos + kBlock);
            for (int ch = 0; ch < channels; ++ch)
                for (Frame i = pos; i < end; ++i)
                    peak = std::max(peak, std::abs(dsp::sampleAt(source, ch, start + i)));
            if (level)
                progress.fraction = 0.25f * fraction(end, length);
            else if (peak > 0)
                break;
        }
        if (peak == 0)
            return Result::failure("The selection is silent");
        if (level)
            gain = (op == Edit::NormalizeTake ? 1.0 : kPeak) / static_cast<double>(peak);
    }

    services::store::AtomicWriter staged(file);
    platform::shared::WavWriter writer;
    const auto format = formatOf(*this);
    if (auto opened =
            writer.open(staged.stagingFile("edit.wav").string(), static_cast<int>(source.sampleRate), channels, format);
        ! opened)
        return opened.error();
    std::vector<float> interleaved(static_cast<std::size_t>(kBlock * channels));
    const auto writeBlock = [&](int n)
    { return writer.write(std::span(interleaved).first(static_cast<std::size_t>(n * channels))); };
    if (op == Edit::Paul)
    {
        // Repeating the seeded float render avoids an intermediate quantization, clipping and scratch file.
        dsp::stretch::PaulStretcher stretcher;
        for (int pass = normalize ? 0 : 1; pass <= 1; ++pass)
        {
            Frame cursor = start;
            const auto read = [&](int n, float* const* dst) -> base::Result<void>
            {
                for (int ch = 0; ch < channels; ++ch)
                    dsp::readFrames(source, ch, cursor, n, dst[ch]);
                cursor += n;
                return {};
            };
            float peak = 0;
            auto rendered = chop::renderPaulStretch(
                stretcher, paul, channels, length, total, read,
                [&](Frame at, int n, const float* left, const float* right)
                {
                    for (int ch = 0; ch < channels; ++ch)
                    {
                        const auto* in = ch ? right : left;
                        for (int i = 0; i < n; ++i)
                            if (pass == 0)
                                peak = std::max(peak, std::abs(in[i]));
                            else
                                interleaved[static_cast<std::size_t>(i * channels + ch)] =
                                    static_cast<float>(static_cast<double>(in[i]) * gain);
                    }
                    const float part = fraction(at + n, total);
                    progress.fraction = normalize ? (static_cast<float>(pass) + part) * 0.5f : part;
                    return pass == 0 || writeBlock(n);
                },
                progress);
            if (! rendered)
                return rendered.error();
            if (pass == 0)
            {
                if (! (peak > 0) || ! std::isfinite(peak))
                    return Result::failure("Cannot normalize this selection");
                gain = kPeak / static_cast<double>(peak);
            }
        }
    }
    else
    {
        const auto edge = std::min<Frame>((length - 1) / 2, std::llround(source.sampleRate * 0.002));
        for (Frame at = 0; at < total; at += kBlock)
        {
            if (progress.cancelled)
                return Result::failure("Cancelled");
            const int n = static_cast<int>(std::min<Frame>(total - at, kBlock));
            for (int i = 0; i < n; ++i)
            {
                Frame frame = at + i;
                double g = 1.0;
                if (trim() || op == Edit::Save)
                    frame += start;
                else if (frame >= start && frame < start + length)
                {
                    const Frame pos = frame - start;
                    if (op == Edit::Reverse)
                        frame = start + length - 1 - pos;
                    else if (op == Edit::NormalizeTake)
                        g = gain; // keep both LIVE NUDGE margins outside the normalized window
                    else if (level || op == Edit::Silence)
                    {
                        // Blend only where edited audio meets an unchanged neighbour.
                        Frame distance = start > 0 ? std::min(edge, pos) : edge;
                        if (start + length < source.frames)
                            distance = std::min(distance, length - 1 - pos);
                        g = distance < edge
                                ? 1.0 + (gain - 1.0) * static_cast<double>(distance) / static_cast<double>(edge)
                                : gain;
                    }
                    else
                    {
                        const double x = static_cast<double>(pos) / static_cast<double>(std::max<Frame>(1, length - 1));
                        g = op == Edit::FadeIn ? x : 1.0 - x;
                    }
                }
                for (int ch = 0; ch < channels; ++ch)
                    interleaved[static_cast<std::size_t>(i * channels + ch)] =
                        static_cast<float>(static_cast<double>(dsp::sampleAt(source, ch, frame)) * g);
            }
            if (! writeBlock(n))
                return Result::failure("Could not write the edited sample");
            progress.fraction = (level ? 0.25f : 0.0f) + (level ? 0.75f : 1.0f) * fraction(at + n, total);
        }
    }
    if (auto closed = writer.close(); ! closed)
        return closed.error();
    if (progress.cancelled)
        return Result::failure("Cancelled");
    if (auto published = staged.commitNewFile("edit.wav"); ! published)
        return published.error();
    return file;
}
} // namespace app::track
