#include "app/views/system/Chop.h"

#include "app/views/system/ChopStretch.h"
#include "base/os/File.h"
#include "platform/shared/audio/WavWriter.h"
#include "services/library/AudioFile.h"
#include "services/library/CompressedAudio.h"
#include "services/library/Decoder.h"
#include "services/library/FileOps.h"
#include "services/library/Locations.h"
#include "services/library/PreviewService.h"
#include "services/store/AtomicWriter.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <memory>
#include <span>
#include <vector>

namespace app::chop
{
namespace
{
namespace fs = std::filesystem;
namespace lib = services::library;
using Frame = std::int64_t;
using Format = platform::shared::WavSampleFormat;
constexpr int kChunk = 4096;
constexpr double kMaxTrackSeconds = 64.0;
constexpr double kSamplePeak = 0.9885530946569389; // -0.1 dBFS

class Reader
{
public:
    Reader(lib::ByteSource& source, const lib::AudioFileInfo& info) : source_(source), info_(info) {}

    base::Result<void> open()
    {
        if (info_.container == lib::AudioContainer::Flac || info_.container == lib::AudioContainer::Mp3)
        {
            auto decoder = lib::CompressedAudio::open(source_, info_.container, false);
            if (! decoder)
                return decoder.error();
            decoder_ = std::move(decoder.value());
        }
        return {};
    }

    template <class Visit> base::Result<void> visit(Frame begin, Frame end, Progress& progress, Visit visit)
    {
        if (decoder_ && begin < cursor_)
        {
            if (! decoder_->seek(begin))
                return base::Result<void>::failure("Could not seek within the compressed slice");
            cursor_ = begin;
        }
        if (! decoder_)
            cursor_ = begin;
        while (cursor_ < end)
        {
            if (progress.cancelled.load(std::memory_order_relaxed))
                return base::Result<void>::failure("Cancelled");
            const auto count = std::min<Frame>(kChunk, (cursor_ < begin ? begin : end) - cursor_);
            auto got = count;
            const unsigned char* pcm = scratch_->bytes.data();
            if (decoder_)
            {
                got = decoder_->read(count, scratch_->compressed.data());
                pcm = reinterpret_cast<const unsigned char*>(scratch_->compressed.data());
            }
            else
            {
                const auto bytes = static_cast<std::size_t>(count * info_.bytesPerFrame);
                const auto read = source_.read(info_.dataOffset + cursor_ * info_.bytesPerFrame, scratch_->bytes.data(), bytes);
                got = static_cast<Frame>(read / static_cast<std::size_t>(info_.bytesPerFrame));
            }
            if (got != count)
                return base::Result<void>::failure("The audio file ended before the last cut");
            if (cursor_ >= begin)
            {
                float* channels[] = {scratch_->left.data(), scratch_->right.data()};
                lib::convertPcm(pcm, info_.encoding, info_.bigEndian, info_.channels, count, channels, info_.channels);
                if (! visit(cursor_, static_cast<int>(count), scratch_->left.data(), scratch_->right.data()))
                    return base::Result<void>::failure("Could not write the audio file");
            }
            cursor_ += count;
        }
        return {};
    }

private:
    lib::ByteSource& source_;
    const lib::AudioFileInfo& info_;
    std::unique_ptr<lib::CompressedAudio> decoder_;
    Frame cursor_ = 0;
    // CHOP runs on the library worker. Nested scan passes must fit its fixed stack.
    struct Scratch
    {
        std::array<unsigned char, 2 * sizeof(double) * kChunk> bytes;
        std::array<float, 2 * kChunk> compressed;
        std::array<float, kChunk> left, right;
    };
    std::unique_ptr<Scratch> scratch_ = std::make_unique<Scratch>();
};

base::Result<std::vector<Frame>> cutsOf(lib::ByteSource& source, const lib::AudioFileInfo& info,
                                      const Options& opts, Progress& progress)
{
    using Result = base::Result<std::vector<Frame>>;
    if (! std::isfinite(opts.firstSeconds) || opts.firstSeconds < 0 || opts.firstSeconds >= info.seconds())
        return Result::failure("Invalid first cut");
    const auto start = std::min(info.frames - 1,
                               static_cast<Frame>(std::llround(std::clamp(opts.firstSeconds, 0.0, info.seconds()) *
                                                               info.sampleRate)));
    const auto remaining = info.frames - start;
    std::vector<Frame> cuts {start};
    if (opts.mode == Mode::Equal)
    {
        const auto parts = std::min<Frame>(remaining, std::clamp(opts.parts, 1, static_cast<int>(kMaxSlices)));
        for (Frame i = 1; i < parts; ++i)
            cuts.push_back(start + remaining / parts * i + remaining % parts * i / parts);
    }
    else if (opts.mode == Mode::BeatGrid)
    {
        if (! std::isfinite(opts.bpm) || ! std::isfinite(opts.beats) || opts.bpm < 20.0 || opts.bpm > 300.0 ||
            opts.beats < 0.25 || opts.beats > 16.0)
            return Result::failure("Invalid BPM grid");
        const double step = opts.beats * 60.0 * info.sampleRate / opts.bpm;
        for (int i = 1; std::llround(i * step) < remaining; ++i)
        {
            if (i == static_cast<int>(kMaxSlices))
                return Result::failure("The grid exceeds 999 slices. Use a larger beat division.");
            cuts.push_back(start + static_cast<Frame>(std::llround(i * step)));
        }
    }
    else if (opts.mode == Mode::Manual)
    {
        if (opts.cutsSeconds.empty())
            return Result::failure("Enter manual cut times before exporting");
        if (opts.cutsSeconds.size() >= kMaxSlices)
            return Result::failure("A maximum of 999 slices can be exported");
        for (double seconds : opts.cutsSeconds)
        {
            if (! std::isfinite(seconds) || seconds <= opts.firstSeconds || seconds >= info.seconds())
                return Result::failure("Manual cuts must be inside the selected audio");
            const auto cut = static_cast<Frame>(std::llround(seconds * info.sampleRate));
            if (cut > start && cut < info.frames)
                cuts.push_back(cut);
        }
        std::sort(cuts.begin(), cuts.end());
        cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());
    }
    else
    {
        Reader sourceReader(source, info);
        if (auto opened = sourceReader.open(); ! opened)
            return opened.error();
        const Frame window = std::max<Frame>(1, static_cast<Frame>(info.sampleRate * 0.005));
        const Frame spacing = static_cast<Frame>(info.sampleRate * 0.055);
        const float sensitivity = static_cast<float>(std::clamp(opts.sensitivity, 1, 100)) / 100.0f;
        float peak = 0.0f, envelope = 0.0f;
        auto scanned = sourceReader.visit(start, info.frames, progress,
            [&](Frame frame, int n, const float* l, const float* r) {
                for (int i = 0; i < n; ++i)
                {
                    peak = std::max(peak, std::fabs(l[i]));
                    if (info.channels == 2)
                        peak = std::max(peak, std::fabs(r[i]));
                    const auto end = frame + i + 1;
                    if ((end - start) % window != 0)
                        continue;
                    const auto cut = end - window;
                    if (peak > (0.13f - sensitivity * 0.125f) &&
                        peak > envelope * (2.8f - sensitivity * 1.65f) &&
                        cut - cuts.back() >= spacing && cuts.size() < kMaxSlices)
                        cuts.push_back(cut);
                    envelope = std::max(peak, envelope * 0.9f);
                    peak = 0.0f;
                }
                progress.fraction.store(0.45f * static_cast<float>(static_cast<double>(frame + n - start) /
                                                                  static_cast<double>(remaining)), std::memory_order_relaxed);
                return true;
            });
        if (! scanned)
            return scanned.error();
    }
    cuts.push_back(info.frames);
    return cuts;
}

base::Result<void> snapCuts(lib::ByteSource& source, const lib::AudioFileInfo& info, std::vector<Frame>& cuts,
                            Progress& progress)
{
    Reader reader(source, info);
    if (auto opened = reader.open(); ! opened)
        return opened.error();
    const auto window = static_cast<Frame>(std::llround(info.sampleRate * 0.005));
    // Non-overlapping search windows let compressed audio use the same single sequential pass as PCM.
    Frame previous = cuts.front();
    for (std::size_t i = 1; i + 1 < cuts.size(); ++i)
    {
        const Frame cut = cuts[i];
        const Frame lo = std::max(cut - window, previous + (cut - previous) / 2 + 1);
        const Frame hi = std::min(cut + window, cut + (cuts[i + 1] - cut) / 2 - 1);
        previous = cut;
        if (lo >= hi)
            continue;
        Frame best = cut, distance = window + 1;
        bool haveLast = false, negative = false;
        auto found = reader.visit(lo - 1, hi + 1, progress, [&](Frame at, int n, const float* l, const float* r) {
            for (int j = 0; j < n; ++j)
            {
                const bool next = std::signbit(l[j] + (info.channels == 2 ? r[j] : 0.0f));
                const Frame d = std::abs(at + j - cut);
                if (haveLast && next != negative && d < distance)
                {
                    best = at + j;
                    distance = d;
                }
                haveLast = true;
                negative = next;
            }
            return true;
        });
        if (! found)
            return found.error();
        cuts[i] = best;
    }
    return {};
}

base::Result<lib::AudioFileInfo> audioInfo(lib::ByteSource& source)
{
    auto info = lib::probeAudio(source);
    if (! info)
        return info.error();
    if (info->channels < 1 || info->channels > 2 || info->frames <= 0 || info->truncated)
        return base::Result<lib::AudioFileInfo>::failure("A complete mono or stereo file is required");
    if (info->sampleRate < lib::Decoder::kMinEngineRate || info->sampleRate > lib::Decoder::kMaxEngineRate)
        return base::Result<lib::AudioFileInfo>::failure("Sample rate is out of range");
    return info;
}

bool matchesSource(const SlicePlan& plan, const fs::path& input, const lib::ByteSource& source,
                   const lib::AudioFileInfo& info)
{
    std::error_code ec;
    return plan.source == input && plan.frames == info.frames && plan.rate == info.sampleRate &&
           plan.bytes == static_cast<std::uintmax_t>(source.size()) &&
           plan.modified == fs::last_write_time(input, ec) && ! ec;
}

Format sliceFormat(const lib::AudioFileInfo& info)
{
    if (info.container == lib::AudioContainer::Mp3 || info.bitsPerSample == 24)
        return Format::Pcm24;
    if (info.bitsPerSample == 16) // lint-ok: source PCM bit depth
        return Format::Pcm16;
    return Format::Float32;
}

Frame renderedFrames(Frame sourceFrames, const Slice& edit)
{
    constexpr double maxStretch = 4.0 * 4.0; // two stretch passes
    if (! std::isfinite(edit.durationRatio) || edit.durationRatio < 1.0 / maxStretch || edit.durationRatio > maxStretch ||
        edit.semitones < -24 || edit.semitones > 24)
        return 0;
    return std::max<Frame>(1, std::llround(static_cast<double>(sourceFrames) * edit.durationRatio));
}

template <class Consume>
base::Result<void> processRegion(Reader& reader, const lib::AudioFileInfo& info, Frame begin, Frame end,
                                 Frame outputLimit, const Slice& edit, double gain, Progress& progress,
                                 float from, float to, Consume consume)
{
    const Frame length = renderedFrames(end - begin, edit);
    const auto channels = static_cast<std::size_t>(edit.mono ? 1 : info.channels);
    const auto fadeFrames = [&](int ms) {
        return std::min<Frame>(length, static_cast<Frame>(std::llround(ms * info.sampleRate / 1000.0)));
    };
    const Frame fadeIn = fadeFrames(edit.fadeInMs), fadeOut = fadeFrames(edit.fadeOutMs);
    gain *= std::pow(10.0, edit.gainDb / 20.0);
    std::vector<float> samples(2 * kChunk);
    const auto emit = [&](Frame at, int count, const float* l, const float* r) {
        for (std::size_t j = 0; j < static_cast<std::size_t>(count); ++j)
        {
            const Frame index = at + static_cast<Frame>(j);
            double level = gain;
            if (index < fadeIn)
                level *= static_cast<double>(index) / static_cast<double>(fadeIn);
            if (length - 1 - index < fadeOut)
                level *= static_cast<double>(length - 1 - index) / static_cast<double>(fadeOut);
            const float left = edit.mono && info.channels == 2 ? 0.5f * (l[j] + r[j]) : l[j];
            samples[j * channels] = static_cast<float>(static_cast<double>(left) * level);
            if (channels == 2)
                samples[j * channels + 1] = static_cast<float>(static_cast<double>(r[j]) * level);
        }
        const double fraction = static_cast<double>(at + count) / static_cast<double>(outputLimit);
        progress.fraction.store(from + (to - from) * static_cast<float>(fraction), std::memory_order_relaxed);
        return consume(at, std::span(samples).first(static_cast<std::size_t>(count) * channels));
    };
    if (! edit.reverse && edit.durationRatio == 1.0 && edit.semitones == 0)
        return reader.visit(begin, begin + outputLimit, progress, [&](Frame at, int n, const float* l, const float* r) {
            return emit(at - begin, n, l, r);
        });

    Frame consumed = 0;
    const auto pull = [&](int count, float* const* dst) -> base::Result<void> {
        const auto available = std::min<Frame>(count, end - begin - consumed);
        const Frame first = edit.reverse ? end - consumed - available : begin + consumed;
        if (available > 0)
        {
            auto result = reader.visit(first, first + available, progress, [&](Frame at, int n, const float* l, const float* r) {
                for (int ch = 0; ch < info.channels; ++ch)
                {
                    const auto* in = ch == 0 ? l : r;
                    if (edit.reverse)
                        std::reverse_copy(in, in + n, dst[ch] + (available - (at - first) - n));
                    else
                        std::copy_n(in, n, dst[ch] + (at - first));
                }
                return true;
            });
            if (! result)
                return result;
        }
        for (int ch = 0; ch < info.channels; ++ch)
            std::fill(dst[ch] + available, dst[ch] + count, 0.0f);
        consumed += available;
        return {};
    };
    return renderAudio(info.sampleRate, info.channels, end - begin, edit.durationRatio, edit.semitones,
                       outputLimit, pull, emit, progress);
}

base::Result<std::vector<double>> gainsOf(lib::ByteSource& source, const lib::AudioFileInfo& info,
                                        const std::vector<Frame>& cuts, Progress& progress, float from, float to,
                                        const SlicePlan* plan = nullptr, std::size_t first = 0,
                                        const Options* selection = nullptr)
{
    Reader scan(source, info);
    if (auto opened = scan.open(); ! opened)
        return opened.error();
    std::vector<double> gains(cuts.size() - 1, 1.0);
    const auto fractionAt = [&](Frame frame) {
        const double part = static_cast<double>(frame - cuts.front()) / static_cast<double>(cuts.back() - cuts.front());
        return from + (to - from) * static_cast<float>(part);
    };
    for (std::size_t i = 0; i < gains.size(); ++i)
    {
        Slice edit = plan ? plan->slices[first + i] : Slice {};
        if (selection && ((selection->markedOnly && ! edit.marked) ||
            (selection->onlySlice >= 0 && static_cast<std::size_t>(selection->onlySlice) != first + i)))
            continue;
        edit.gainDb = edit.fadeInMs = edit.fadeOutMs = 0;
        // Reversing alone preserves the peak. Pitch and tempo edits need a peak scan of the transformed output.
        if (edit.semitones == 0 && edit.durationRatio == 1.0)
            edit.reverse = false;
        const Frame frames = renderedFrames(cuts[i + 1] - cuts[i], edit);
        if (frames < 1)
            return base::Result<std::vector<double>>::failure("Invalid pitch or time stretch ratio");
        float peak = 0;
        auto measured = processRegion(scan, info, cuts[i], cuts[i + 1], frames, edit, 1.0, progress,
            fractionAt(cuts[i]), fractionAt(cuts[i + 1]), [&](Frame, std::span<float> samples) {
                for (float sample : samples)
                    peak = std::max(peak, std::abs(sample));
                return true;
            });
        if (! measured)
            return measured.error();
        if (peak > 0)
            gains[i] = kSamplePeak / static_cast<double>(peak);
    }
    return gains;
}

base::Result<void> writeRegion(Reader& reader, const lib::AudioFileInfo& info, Frame begin, Frame end,
                               const fs::path& file, Format format, double gain, Progress& progress,
                               float from, float to, const Slice& edit = {})
{
    const auto channels = static_cast<std::size_t>(edit.mono ? 1 : info.channels);
    const std::size_t bytes = format == Format::Pcm24 ? 3 : format == Format::Pcm16 ? 2 : 4;
    constexpr std::uint64_t kMaxWavPayload = UINT32_MAX - 64u;
    const auto frames = renderedFrames(end - begin, edit);
    if (frames == 0)
        return base::Result<void>::failure("Invalid pitch or time stretch ratio");
    if (static_cast<std::uint64_t>(frames) > kMaxWavPayload / (bytes * channels))
        return base::Result<void>::failure("The output exceeds the WAV size limit");
    platform::shared::WavWriter stream;
    if (auto opened = stream.open(file.string(), static_cast<int>(std::lround(info.sampleRate)), static_cast<int>(channels), format); ! opened)
        return opened;
    auto written = processRegion(reader, info, begin, end, frames, edit, gain, progress, from, to,
        [&](Frame, std::span<float> samples) { return stream.write(samples); });
    return written ? stream.close() : written;
}
} // namespace

base::Result<std::vector<double>> parseCuts(std::string_view text)
{
    using Result = base::Result<std::vector<double>>;
    std::vector<double> cuts;
    while (! text.empty())
    {
        auto value = text.substr(0, text.find(','));
        auto first = value.find_first_not_of(' ');
        while (! value.empty() && value.back() == ' ')
            value.remove_suffix(1);
        if (first == std::string_view::npos || value.empty())
            return Result::failure("Enter cut times separated by commas");
        value.remove_prefix(first);
        double seconds = 0.0;
        const auto parsed = std::from_chars(value.data(), value.data() + value.size(), seconds);
        if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || ! std::isfinite(seconds) || seconds <= 0.0)
            return Result::failure("Enter positive cut times in seconds");
        if (cuts.size() == kMaxSlices - 1)
            return Result::failure("A maximum of 999 slices can be exported");
        cuts.push_back(seconds);
        const auto comma = text.find(',');
        if (comma == std::string_view::npos)
            break;
        text.remove_prefix(comma + 1);
        if (text.empty())
            return Result::failure("Enter a cut time after the comma");
    }
    if (cuts.empty())
        return Result::failure("Enter at least one cut time");
    return cuts;
}

bool SlicePlan::move(std::size_t i, Frame frame)
{
    if (i > slices.size() || slices.empty() || frame < 0 || frame > frames ||
        (i > 0 && frame <= boundary(i - 1)) || (i < slices.size() && frame >= boundary(i + 1)))
        return false;
    if (i == slices.size())
        end = frame;
    else
        slices[i].start = frame;
    return true;
}

bool SlicePlan::split(std::size_t i, Frame frame)
{
    if (i >= slices.size() || slices.size() >= kMaxSlices || frame <= boundary(i) || frame >= boundary(i + 1))
        return false;
    auto right = slices[i];
    right.start = frame;
    slices.insert(slices.begin() + static_cast<std::ptrdiff_t>(i + 1), right);
    return true;
}

bool SlicePlan::mergePrevious(std::size_t i)
{
    if (i == 0 || i >= slices.size())
        return false;
    slices.erase(slices.begin() + static_cast<std::ptrdiff_t>(i));
    return true;
}

base::Result<SlicePlan> planSlices(const fs::path& input, const Options& opts, Progress& progress, bool overview)
{
    if (progress.cancelled.load(std::memory_order_relaxed))
        return base::Result<SlicePlan>::failure("Cancelled");
    SlicePlan plan;
    plan.source = input;
    std::error_code ec;
    plan.modified = fs::last_write_time(input, ec);
    if (ec)
        return base::Result<SlicePlan>::failure("Could not inspect the source", ec.message());
    auto source = lib::FileSource::open(input);
    if (! source)
        return source.error();
    auto info = audioInfo(*source.value());
    if (! info)
        return info.error();
    auto cuts = cutsOf(*source.value(), info.value(), opts, progress);
    if (! cuts)
        return cuts.error();
    if (opts.zeroSnap)
        if (auto snapped = snapCuts(*source.value(), info.value(), cuts.value(), progress); ! snapped)
            return snapped.error();
    plan.frames = info->frames;
    plan.rate = info->sampleRate;
    plan.end = cuts->back();
    plan.bytes = static_cast<std::uintmax_t>(source.value()->size());
    for (auto it = cuts->begin(); it != cuts->end() - 1; ++it)
        plan.slices.push_back({*it});
    if (overview)
    {
        constexpr Frame kMaxBins = 4096;
        plan.framesPerBin = 1 + (plan.frames - 1) / kMaxBins;
        const auto bins = static_cast<std::size_t>(1 + (plan.frames - 1) / plan.framesPerBin);
        plan.low.assign(bins, 1.0f);
        plan.high.assign(bins, -1.0f);
        Reader scan(*source.value(), info.value());
        if (auto opened = scan.open(); ! opened)
            return opened.error();
        const float from = progress.fraction.load(std::memory_order_relaxed);
        auto scanned = scan.visit(0, plan.frames, progress, [&](Frame at, int count, const float* l, const float* r) {
            for (int j = 0; j < count;)
            {
                const auto frame = at + j;
                const auto bin = static_cast<std::size_t>(frame / plan.framesPerBin);
                const auto n = static_cast<int>(std::min<Frame>(count - j, plan.framesPerBin - frame % plan.framesPerBin));
                const auto add = [&](const float* ch) {
                    const auto [lo, hi] = std::minmax_element(ch + j, ch + j + n);
                    plan.low[bin] = std::min(plan.low[bin], *lo);
                    plan.high[bin] = std::max(plan.high[bin], *hi);
                };
                add(l);
                if (info->channels == 2)
                    add(r);
                j += n;
            }
            const double fraction = static_cast<double>(at + count) / static_cast<double>(plan.frames);
            progress.fraction.store(from + (1.0f - from) * static_cast<float>(fraction), std::memory_order_relaxed);
            return true;
        });
        if (! scanned)
            return scanned.error();
    }
    return plan;
}

base::Result<Output> exportSlices(const fs::path& input, const fs::path& directory, const Options& opts,
                                  Progress& progress)
{
    if (progress.cancelled.load(std::memory_order_relaxed))
        return base::Result<Output>::failure("Cancelled");
    auto plan = opts.edited;
    if (! plan)
    {
        auto generated = planSlices(input, opts, progress);
        if (! generated)
            return generated.error();
        plan = std::make_shared<SlicePlan>(std::move(generated.value()));
    }
    auto source = lib::FileSource::open(input);
    if (! source)
        return source.error();
    auto info = audioInfo(*source.value());
    if (! info)
        return info.error();
    std::error_code ec;
    if (! matchesSource(*plan, input, *source.value(), info.value()))
        return base::Result<Output>::failure("The source changed. Reopen CHOP.");
    const auto include = [&](std::size_t i) {
        return (opts.onlySlice < 0 || static_cast<int>(i) == opts.onlySlice) &&
               (! opts.markedOnly || plan->slices[i].marked);
    };
    std::vector<Frame> points;
    bool any = false;
    for (std::size_t i = 0; i < plan->slices.size(); ++i)
    {
        if (plan->boundary(i) < 0 || plan->boundary(i) >= plan->boundary(i + 1))
            return base::Result<Output>::failure("Invalid slice boundaries");
        points.push_back(plan->boundary(i));
        any |= include(i);
    }
    if (! any || plan->end > info->frames)
        return base::Result<Output>::failure("No valid slices selected");
    points.push_back(plan->end);
    float writeStart = opts.mode == Mode::Transient ? 0.45f : 0.0f;
    std::vector<double> gains(points.size() - 1, 1.0);
    if (opts.normalize)
    {
        const float scanEnd = writeStart + (1.0f - writeStart) * 0.5f;
        auto measured = gainsOf(*source.value(), info.value(), points, progress, writeStart, scanEnd, plan.get(), 0, &opts);
        writeStart = scanEnd;
        if (! measured)
            return measured.error();
        gains = std::move(measured.value());
    }
    fs::create_directories(directory, ec);
    if (ec)
        return base::Result<Output>::failure("Could not open the Samples folder", ec.message());
    auto lock = base::os::FolderLock::acquire(directory.string());
    if (! lock)
        return lock.error();
    auto stem = lib::safeFileName(input.stem().string());
    constexpr std::size_t kStemBytes = 48; // reserve space for slice numbers and file extensions
    auto keep = std::min(stem.size(), kStemBytes);
    while (keep < stem.size() && (static_cast<unsigned char>(stem[keep]) & 0xc0u) == 0x80u)
        --keep;
    stem.resize(keep);
    Output output;
    output.folder = lib::FileOps::uniqueChild(directory, lib::safeFileName(stem + " chops"));
    services::store::AtomicWriter writer(output.folder);
    Reader reader(*source.value(), info.value());
    if (auto opened = reader.open(); ! opened)
        return opened.error();
    const auto fractionAt = [&](Frame frame) {
        const double fraction = static_cast<double>(frame - points.front()) /
                                static_cast<double>(points.back() - points.front());
        return writeStart + (0.98f - writeStart) * static_cast<float>(fraction);
    };
    const auto format = sliceFormat(info.value());
    for (std::size_t i = 0; i < gains.size(); ++i)
    {
        if (! include(i))
            continue;
        const auto length = renderedFrames(points[i + 1] - points[i], plan->slices[i]);
        char number[20];
        std::snprintf(number, sizeof(number), " %03d.wav", static_cast<int>(i + 1));
        const auto path = writer.stagingFile(lib::safeFileName(stem + number));
        if (auto written = writeRegion(reader, info.value(), points[i], points[i + 1], path, format, gains[i], progress,
                                       fractionAt(points[i]), fractionAt(points[i + 1]), plan->slices[i]); ! written)
            return written.error();
        ++output.files;
        if (static_cast<double>(length) > kMaxTrackSeconds * info->sampleRate)
            ++output.over64Seconds;
    }
    if (progress.cancelled.load(std::memory_order_relaxed))
        return base::Result<Output>::failure("Cancelled");
    if (fs::last_write_time(input, ec) != plan->modified || ec || fs::file_size(input, ec) != plan->bytes || ec)
        return base::Result<Output>::failure("The source changed during export. Reopen CHOP.");
    if (auto committed = writer.commitNew(); ! committed)
        return committed.error();
    progress.fraction.store(1.0f, std::memory_order_relaxed);
    return output;
}

base::Result<lib::SampleBufferPtr> auditionSlice(const SlicePlan& plan, std::size_t i, bool normalize, Progress& progress)
{
    using Result = base::Result<lib::SampleBufferPtr>;
    if (progress.cancelled.load(std::memory_order_relaxed))
        return Result::failure("Cancelled");
    if (i >= plan.slices.size())
        return Result::failure("Select a slice to audition");
    auto source = lib::FileSource::open(plan.source);
    if (! source)
        return source.error();
    auto info = audioInfo(*source.value());
    if (! info)
        return info.error();
    if (! matchesSource(plan, plan.source, *source.value(), info.value()))
        return Result::failure("The source changed. Reopen CHOP.");
    const Frame begin = plan.boundary(i), end = plan.boundary(i + 1);
    if (begin < 0 || end <= begin || end > info->frames)
        return Result::failure("Invalid slice boundaries");
    const Frame rendered = renderedFrames(end - begin, plan.slices[i]);
    if (rendered == 0)
        return Result::failure("Invalid pitch or time stretch ratio");
    const Frame frames = std::min<Frame>(rendered, static_cast<Frame>(plan.rate * lib::PreviewService::kMaxSeconds));
    const auto& edit = plan.slices[i];
    const int channels = edit.mono ? 1 : info->channels;
    double gain = 1.0;
    if (normalize)
    {
        auto gains = gainsOf(*source.value(), info.value(), {begin, end}, progress, 0, 0.5f, &plan, i);
        if (! gains)
            return gains.error();
        gain = gains->front();
    }
    lib::SampleBufferPtr buffer(dsp::allocateSampleBuffer(frames, channels, plan.rate));
    if (! buffer)
        return Result::failure(lib::Decoder::kNoMemory);
    Reader reader(*source.value(), info.value());
    if (auto opened = reader.open(); ! opened)
        return opened.error();
    const auto format = sliceFormat(info.value());
    const int scale = format == Format::Pcm16 ? 32768 : format == Format::Pcm24 ? 8388608 : 0;
    auto result = processRegion(reader, info.value(), begin, end, frames, edit, gain, progress, 0.5f, 1,
        [&](Frame offset, std::span<float> samples) {
            const auto stride = static_cast<std::size_t>(channels);
            for (int ch = 0; ch < channels; ++ch)
            {
                auto* dst = dsp::writableChannel(buffer.get(), ch) + offset;
                for (auto j = static_cast<std::size_t>(ch); j < samples.size(); j += stride)
                    *dst++ = scale ? static_cast<float>(platform::shared::wavPcmCode(samples[j], scale)) /
                                         static_cast<float>(scale) : samples[j];
            }
            return true;
        });
    if (! result)
        return result.error();
    if (! matchesSource(plan, plan.source, *source.value(), info.value()))
        return Result::failure("The source changed during audition. Reopen CHOP.");
    return buffer;
}

base::Result<fs::path> normalizeCopy(const fs::path& input, Progress& progress)
{
    if (progress.cancelled.load(std::memory_order_relaxed))
        return base::Result<fs::path>::failure("Cancelled");
    auto source = lib::FileSource::open(input);
    if (! source)
        return source.error();
    auto info = audioInfo(*source.value());
    if (! info)
        return info.error();
    auto gains = gainsOf(*source.value(), info.value(), {0, info->frames}, progress, 0, 0.5f);
    if (! gains)
        return gains.error();
    auto lock = base::os::FolderLock::acquire(input.parent_path().string());
    if (! lock)
        return lock.error();
    const auto target = lib::FileOps::uniqueChild(input.parent_path(), lib::safeFileName(input.stem().string() + " NORM.wav"));
    services::store::AtomicWriter writer(target);
    Reader reader(*source.value(), info.value());
    if (auto opened = reader.open(); ! opened)
        return opened.error();
    constexpr auto name = "normalized.wav";
    if (auto written = writeRegion(reader, info.value(), 0, info->frames, writer.stagingFile(name), Format::Pcm24,
                                   gains->front(), progress, 0.5f, 0.99f); ! written)
        return written.error();
    if (progress.cancelled.load(std::memory_order_relaxed))
        return base::Result<fs::path>::failure("Cancelled");
    if (auto saved = writer.commitNewFile(name); ! saved)
        return saved.error();
    progress.fraction.store(1.0f, std::memory_order_relaxed);
    return target;
}
} // namespace app::chop
