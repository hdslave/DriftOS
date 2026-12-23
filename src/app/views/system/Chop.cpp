#include "app/views/system/Chop.h"

#include "app/views/system/ChopStretch.h"
#include "base/ZeroCrossing.h"
#include "base/os/File.h"
#include "engine/voice/stretch/StretchMode.h"
#include "gui/popups/SampleName.h"
#include "model/SliceTable.h"
#include "platform/shared/audio/WavWriter.h"
#include "services/interop/sp16/StockDisk.h"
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
#include <map>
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

constexpr float kSilence = 0.001f; // -60 dBFS, also used by TRIM SILENCE

class TransientDetector
{
public:
    TransientDetector(double rate, Frame first, int sensitivity, std::size_t limit, std::vector<Frame>& cuts)
        : window_(std::max<Frame>(1, static_cast<Frame>(rate * 0.005))),
          spacing_(static_cast<Frame>(rate * 0.055)), end_(first + window_),
          sensitivity_(static_cast<float>(std::clamp(sensitivity, 1, 100)) / 100.0f), limit_(limit), cuts_(cuts)
    {
    }

    void frame(Frame at, float magnitude)
    {
        if (magnitude > kSilence && onset_ < 0)
            onset_ = at;
        peak_ = std::max(peak_, magnitude);
        if (at + 1 == end_)
        {
            finishWindow();
            end_ += window_;
        }
    }

    // Also flush a short last window. A cut always includes audio from its own window.
    void finishWindow()
    {
        if (onset_ >= 0 && cuts_.size() < limit_ &&
            (cuts_.empty() || (onset_ - cuts_.back() >= spacing_ &&
                               peak_ > (0.13f - sensitivity_ * 0.125f) &&
                               peak_ > envelope_ * (2.8f - sensitivity_ * 1.65f))))
            cuts_.push_back(onset_);
        envelope_ = std::max(peak_, envelope_ * 0.9f);
        peak_ = 0;
        onset_ = -1;
    }

private:
    Frame window_, spacing_, end_, onset_ = -1;
    float sensitivity_, peak_ = 0, envelope_ = 0;
    std::size_t limit_;
    std::vector<Frame>& cuts_;
};

class Reader
{
public:
    dsp::stretch::PaulStretcher paul; // scratch shared by the passes on this reader
    Reader(lib::ByteSource& source, const lib::AudioFileInfo& info) : source_(source), info_(info) {}

    base::Result<void> open()
    {
        if (info_.container == lib::AudioContainer::Flac || info_.container == lib::AudioContainer::Mp3)
        {
            auto decoder = lib::CompressedAudio::open(source_, info_.container, false, info_.dataOffset);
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
    const bool fromFrame = opts.firstFrame >= 0;
    if (! fromFrame &&
        (! std::isfinite(opts.firstSeconds) || opts.firstSeconds < 0 || opts.firstSeconds >= info.seconds()))
        return Result::failure("Invalid first cut");
    if (info.frames < 1)
        return Result::failure("The file holds no audio");
    // The part to cut: [start, last). AUTO SLICE searches only inside the selected range.
    const Frame last = opts.endFrame > 0 ? std::min(opts.endFrame, info.frames) : info.frames;
    const auto start = fromFrame ? std::min(opts.firstFrame, last - 1)
                                 : std::min(last - 1, static_cast<Frame>(std::llround(
                                                          std::clamp(opts.firstSeconds, 0.0, info.seconds()) *
                                                          info.sampleRate)));
    const auto remaining = last - start;
    std::vector<Frame> cuts;
    if (opts.mode != Mode::Transient)
        cuts.push_back(start);
    if (opts.mode == Mode::Equal)
    {
        const auto parts = std::min<Frame>(remaining, std::clamp(opts.parts, 1, static_cast<int>(kMaxSlices)));
        for (Frame i = 1; i < parts; ++i)
            cuts.push_back(start + remaining / parts * i + remaining % parts * i / parts);
    }
    else if (opts.mode == Mode::BeatGrid)
    {
        if (! std::isfinite(opts.bpm) || ! std::isfinite(opts.beats) || opts.bpm < kMinBpm || opts.bpm > kMaxBpm ||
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
            if (! std::isfinite(seconds) || (! fromFrame && seconds <= opts.firstSeconds) || seconds >= info.seconds())
                return Result::failure("Manual cuts must be inside the selected audio");
            const auto cut = static_cast<Frame>(std::llround(seconds * info.sampleRate));
            if (cut > start && cut < last) // in an edited plan: the cuts inside its kept start and end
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
        TransientDetector detector(info.sampleRate, start, opts.sensitivity, kMaxSlices, cuts);
        auto scanned = sourceReader.visit(start, last, progress,
            [&](Frame frame, int n, const float* l, const float* r) {
                for (int i = 0; i < n; ++i)
                    detector.frame(frame + i, info.channels == 2 ? std::max(std::fabs(l[i]), std::fabs(r[i]))
                                                                  : std::fabs(l[i]));
                progress.fraction.store(0.45f * static_cast<float>(static_cast<double>(frame + n - start) /
                                                                  static_cast<double>(remaining)), std::memory_order_relaxed);
                return true;
            });
        if (! scanned)
            return scanned.error();
        detector.finishWindow();
        if (cuts.empty())
            return Result::failure("No audio above -60 dB in selection");
    }
    cuts.push_back(last);
    return cuts;
}

base::Result<void> snapCuts(lib::ByteSource& source, const lib::AudioFileInfo& info, std::vector<Frame>& cuts,
                            Progress& progress, bool transient)
{
    Reader reader(source, info);
    if (auto opened = reader.open(); ! opened)
        return opened.error();
    const auto window = base::zero::frames(base::zero::kNearMs, info.sampleRate);
    // Non-overlapping search windows let compressed audio use the same single sequential pass as PCM.
    Frame previous = cuts.front();
    for (std::size_t i = 1; i + 1 < cuts.size(); ++i)
    {
        const Frame cut = cuts[i];
        const Frame lo = std::max(cut - window, previous + (cut - previous) / 2 + 1);
        // A forward snap could put a short attack entirely on the preceding pad.
        const Frame hi = transient ? cut : std::min(cut + window, cut + (cuts[i + 1] - cut) / 2 - 1);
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
    if (edit.paulStretch)
        return edit.paul.frames(sourceFrames);
    constexpr double maxStretch = 4.0 * 4.0; // two stretch passes
    if (! std::isfinite(edit.durationRatio) || edit.durationRatio < 1.0 / maxStretch || edit.durationRatio > maxStretch ||
        ! (std::abs(edit.semitones) <= 24.0))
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
    // An exactly cancelling pair must be silent before the FFT. Otherwise normalization
    // can amplify round-off in the two transformed channels to full scale.
    const bool foldInput = edit.paulStretch && edit.mono && info.channels == 2;
    const int inputChannels = foldInput ? 1 : info.channels;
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
            const float left = edit.mono && inputChannels == 2 ? 0.5f * (l[j] + r[j]) : l[j];
            samples[j * channels] = static_cast<float>(static_cast<double>(left) * level);
            if (channels == 2)
                samples[j * channels + 1] = static_cast<float>(static_cast<double>(r[j]) * level);
        }
        const double fraction = static_cast<double>(at + count) / static_cast<double>(outputLimit);
        progress.fraction.store(from + (to - from) * static_cast<float>(fraction), std::memory_order_relaxed);
        return consume(at, std::span(samples).first(static_cast<std::size_t>(count) * channels));
    };
    const bool reverse = edit.reverse && ! edit.paulStretch;
    if (! edit.paulStretch && ! reverse && edit.durationRatio == 1.0 && edit.semitones == 0)
        return reader.visit(begin, begin + outputLimit, progress, [&](Frame at, int n, const float* l, const float* r) {
            return emit(at - begin, n, l, r);
        });

    Frame consumed = 0;
    const auto pull = [&](int count, float* const* dst) -> base::Result<void> {
        const auto available = std::min<Frame>(count, end - begin - consumed);
        const Frame first = reverse ? end - consumed - available : begin + consumed;
        if (available > 0)
        {
            auto result = reader.visit(first, first + available, progress, [&](Frame at, int n, const float* l, const float* r) {
                if (foldInput)
                {
                    for (int j = 0; j < n; ++j)
                        dst[0][at - first + j] = 0.5f * (l[j] + r[j]);
                    return true;
                }
                for (int ch = 0; ch < inputChannels; ++ch)
                {
                    const auto* in = ch == 0 ? l : r;
                    if (reverse)
                        std::reverse_copy(in, in + n, dst[ch] + (available - (at - first) - n));
                    else
                        std::copy_n(in, n, dst[ch] + (at - first));
                }
                return true;
            });
            if (! result)
                return result;
        }
        for (int ch = 0; ch < inputChannels; ++ch)
            std::fill(dst[ch] + available, dst[ch] + count, 0.0f);
        consumed += available;
        return {};
    };
    if (edit.paulStretch)
        return renderPaulStretch(reader.paul, edit.paul, inputChannels, end - begin, outputLimit, pull, emit, progress);
    return renderAudio(info.sampleRate, info.channels, end - begin, edit.durationRatio, edit.semitones,
                       outputLimit, pull, emit, progress);
}

struct Region
{
    Frame begin, end;
    bool silent = false;
};

base::Result<Region> trimmedRegion(Reader& reader, const lib::AudioFileInfo& info, Frame begin, Frame end,
                                   const Slice& edit, Progress& progress, float from, float to)
{
    if (! edit.trimSilence)
        return Region {begin, end};
    Frame first = end, last = begin;
    auto scanned = reader.visit(begin, end, progress, [&](Frame at, int n, const float* left, const float* right) {
        for (int j = 0; j < n; ++j)
        {
            const float l = left[j], r = info.channels == 2 ? right[j] : l;
            const float level = edit.mono ? std::abs(0.5f * (l + r)) : std::max(std::abs(l), std::abs(r));
            if (level > kSilence)
            {
                first = std::min(first, at + j);
                last = at + j + 1;
            }
        }
        const double fraction = static_cast<double>(at + n - begin) / static_cast<double>(end - begin);
        progress.fraction.store(from + (to - from) * static_cast<float>(fraction), std::memory_order_relaxed);
        return true;
    });
    if (! scanned)
        return scanned.error();
    return first == end ? Region {begin, begin + 1, true} : Region {first, last};
}

base::Result<double> regionGain(Reader& reader, const lib::AudioFileInfo& info, Region region, Slice edit,
                                bool normalize, Progress& progress, float from, float to, Frame limit = INT64_MAX)
{
    if (region.silent || ! normalize)
        return region.silent ? 0.0 : 1.0;
    edit.gainDb = 0;
    edit.fadeInMs = edit.fadeOutMs = 0;
    // Only a full-slice peak is order independent. A reversed preview starts at the far end.
    if (edit.semitones == 0 && edit.durationRatio == 1.0 && limit >= region.end - region.begin)
        edit.reverse = false;
    const Frame frames = renderedFrames(region.end - region.begin, edit);
    if (frames < 1)
        return base::Result<double>::failure("Invalid pitch or time stretch ratio");
    float peak = 0;
    auto measured = processRegion(reader, info, region.begin, region.end, std::min(frames, limit), edit, 1.0, progress,
        from, to, [&](Frame, std::span<float> samples) {
            for (float sample : samples)
                peak = std::max(peak, std::abs(sample));
            return true;
        });
    if (! measured)
        return measured.error();
    return peak > 0 ? kSamplePeak / static_cast<double>(peak) : 1.0;
}

base::Result<void> writeRegion(Reader& reader, const lib::AudioFileInfo& info, Frame begin, Frame end,
                               const fs::path& file, Format format, double gain, Progress& progress,
                               float from, float to, const Slice& edit = {},
                               platform::shared::WavWriter* chain = nullptr, int chainChannels = 0)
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
    std::vector<float> stereo;
    auto written = processRegion(reader, info, begin, end, frames, edit, gain, progress, from, to,
        [&](Frame, std::span<float> samples) {
            if (! stream.write(samples))
                return false;
            if (! chain)
                return true;
            if (static_cast<int>(channels) == chainChannels)
                return chain->write(samples);
            stereo.resize(2 * samples.size());
            for (std::size_t i = 0; i < samples.size(); ++i)
                stereo[i * 2] = stereo[i * 2 + 1] = samples[i];
            return chain->write(stereo);
        });
    return written ? stream.close() : written;
}
} // namespace

std::vector<std::int64_t> transientStarts(const dsp::SampleBuffer& sample, std::int64_t first, int sensitivity,
                                           std::size_t maxSlices)
{
    if (first < 0 || first >= sample.frames || sample.channels < 1 || maxSlices == 0)
        return {};
    std::vector<Frame> cuts;
    TransientDetector detector(sample.sampleRate, first, sensitivity, maxSlices, cuts);
    const int right = sample.channels > 1 ? 1 : 0;
    for (auto i = first; i < sample.frames && cuts.size() < maxSlices; ++i)
        detector.frame(i, std::max(std::fabs(dsp::sampleAt(sample, 0, i)), std::fabs(dsp::sampleAt(sample, right, i))));
    detector.finishWindow();
    return cuts;
}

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
    right.id = 0;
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

SlicePlan SlicePlan::sourceOnly() const
{
    SlicePlan out;
    out.source = source;
    out.modified = modified;
    out.bytes = bytes;
    out.rate = rate;
    out.frames = frames;
    out.end = end;
    return out;
}

bool Slice::edited() const
{
    return paulStretch || mono || reverse || trimSilence || semitones != 0 || durationRatio != 1.0 || gainDb != 0 ||
           fadeInMs != 0 || fadeOutMs != 0;
}

bool Slice::exportOnly() const
{
    return paulStretch || mono || trimSilence || durationRatio != 1.0 || fadeInMs != 0 || fadeOutMs != 0 ||
           std::abs(semitones) * 100 > base::kSlicePitchCents || gainDb * 10 > base::kSliceLevelMax;
}

model::SliceSound Slice::sound() const
{
    return {.reverse = reverse,
            .pitchCents = static_cast<int>(std::lround(semitones * 100)),
            .levelTenths = std::max(static_cast<int>(std::lround(gainDb * 10)), base::kSliceLevelMin)};
}

void Slice::take(const model::SliceSound& s)
{
    reverse = s.reverse;
    semitones = s.pitchCents / 100.0;
    gainDb = s.levelTenths / 10.0;
}

std::string Slice::edits() const
{
    std::string text;
    char number[32];
    const auto add = [&](std::string_view part) { text.append(text.empty() ? "" : " ").append(part); };
    if (paulStretch) // it replaces reverse, pitch and tempo
    {
        std::snprintf(number, sizeof number, "PAUL x%.3g", paul.ratio);
        add(number);
    }
    if (! paulStretch && reverse)
        add("REV");
    if (! paulStretch && semitones != 0)
    {
        std::snprintf(number, sizeof number, "%+.4g", semitones);
        add(number);
    }
    if (! paulStretch && durationRatio != 1.0)
    {
        std::snprintf(number, sizeof number, "TIME x%.3g", durationRatio);
        add(number);
    }
    if (gainDb != 0)
    {
        std::snprintf(number, sizeof number, "%+.3g dB", gainDb);
        add(number);
    }
    if (fadeInMs != 0 || fadeOutMs != 0)
        add("FADE");
    if (trimSilence)
        add("TRIM");
    if (mono)
        add("MONO");
    return text;
}

bool SlicePlan::processed() const
{
    return std::any_of(slices.begin(), slices.end(), [](const Slice& s) { return s.exportOnly(); });
}

std::vector<Cut> SlicePlan::cuts() const
{
    std::vector<Cut> out;
    for (std::size_t i = 0; i < slices.size(); ++i)
        out.push_back({boundary(i), boundary(i + 1), slices[i].id, slices[i].sound()});
    return out;
}

bool SlicePlan::catchUp(std::span<const Cut> was, std::span<Cut> now, Frame near, int& ids)
{
    const auto to = pairCuts(was, now, near);
    for (std::size_t i = 0; i < to.size(); ++i)
        if (to[i] >= 0)
            now[static_cast<std::size_t>(to[i])].id = was[i].id;
    const auto known = [&](const Slice& s) { return s.id == 0 ? was.end() : std::ranges::find(was, s.id, &Cut::id); };
    const Frame front = slices.front().start;
    const bool trimmed = ! was.empty() && front != was.front().start; // slice 1 begins elsewhere here
    std::vector<Slice> next;
    for (auto slice : slices)
    {
        const auto its = known(slice);
        const bool made = its == was.end(); // … here: it has the sound of the slice it was a part of
        const auto after = made ? std::ranges::upper_bound(was, slice.start, {}, &Cut::start) : its + 1;
        if (after != was.begin())
        {
            const auto& old = *(after - 1);
            const bool sounds = slice.sound() == old.sound, stays = ! made && slice.start == old.start;
            if (const int i = to[static_cast<std::size_t>(after - was.begin() - 1)]; i >= 0)
            {
                const auto& cut = now[static_cast<std::size_t>(i)];
                if (sounds)
                    slice.take(cut.sound);
                if (stays && cut.start < end)
                    slice.start = cut.start;
            }
            else if (stays && sounds && ! slice.exportOnly())
                continue; // joined to the one before it
        }
        next.push_back(slice);
    }
    bool after = false;
    const auto taken = [&](const Slice& s) { return s.id != 0 && std::ranges::find(now, s.id, &Cut::id) != now.end(); };
    for (auto& cut : now) // the ones that were cut there
    {
        if (cut.id != 0)
            continue;
        const auto same = std::ranges::find_if(next, [&](const Slice& s) { // … and here
            return s.start == cut.start || (known(s) == was.end() && ! taken(s) && std::abs(s.start - cut.start) <= near);
        });
        if (same != next.end() && ! taken(*same))
        {
            if (same->id == 0)
                same->id = ++ids;
            cut.id = same->id;
            continue;
        }
        cut.id = ++ids;
        after = after || cut.start >= end;
        if (same == next.end() && cut.start < end && ! (trimmed && cut.start < front) && next.size() < kMaxSlices)
        {
            auto& slice = next.emplace_back();
            slice.start = cut.start;
            slice.id = cut.id;
            slice.take(cut.sound);
        }
    }
    std::ranges::stable_sort(next, {}, &Slice::start);
    const auto twice = std::ranges::unique(next, {}, &Slice::start);
    next.erase(twice.begin(), twice.end());
    if (next.empty())
        return false;
    const bool cut = after || ! std::ranges::equal(slices, next, {}, &Slice::start, &Slice::start);
    slices = std::move(next);
    return cut;
}

std::vector<int> pairCuts(std::span<const Cut> a, std::span<const Cut> b, Frame near)
{
    std::vector<int> out(a.size(), -1);
    std::size_t nextA = 0, nextB = 0; // after the last pair
    const auto between = [&](std::size_t endA, std::size_t endB) {
        if (endA - nextA == endB - nextB)
            for (; nextA < endA; ++nextA, ++nextB)
                out[nextA] = static_cast<int>(nextB);
    };
    const auto apart = [&](std::size_t i, std::size_t j) { return std::abs(a[i].start - b[j].start); };
    for (std::size_t i = 0, j = 0; i < a.size(); ++i)
    {
        while (j < b.size() && (b[j].start < a[i].start - near || (j + 1 < b.size() && apart(i, j + 1) < apart(i, j))))
            ++j;
        if (j == b.size())
            break;
        if (apart(i, j) > near || (i + 1 < a.size() && apart(i + 1, j) < apart(i, j)))
            continue;
        between(i, j);
        out[i] = static_cast<int>(j);
        nextA = i + 1;
        nextB = ++j;
    }
    between(a.size(), b.size());
    return out;
}

std::vector<int> followCuts(std::span<const Cut> before, std::span<const Cut> now, Frame near)
{
    const auto of = [](std::span<const Cut> cuts, int id) {
        const auto found = id == 0 ? cuts.end() : std::ranges::find(cuts, id, &Cut::id);
        return found == cuts.end() ? -1 : static_cast<int>(found - cuts.begin());
    };
    std::vector<int> out;
    for (const auto& old : before)
    {
        const int its = of(now, old.id);
        int beside = -1, plays = -1;
        Frame distance = near + 1;
        for (int j = 0; j < static_cast<int>(now.size()) && its < 0; ++j)
        {
            const auto& cut = now[static_cast<std::size_t>(j)];
            if (std::abs(cut.start - old.start) < distance && of(before, cut.id) < 0)
            {
                distance = std::abs(cut.start - old.start);
                beside = j;
            }
            if (old.start >= cut.start && old.start < cut.end)
                plays = j;
        }
        out.push_back(its >= 0 ? its : beside >= 0 ? beside : plays);
    }
    return out;
}

double fileTempo(const fs::path& file)
{
    namespace sp = services::interop::sp16;
    const auto beside = sp::sampleSidecar(file);
    if (beside.empty())
        return 0;
    const auto bytes = base::os::readFile(beside.string(), sp::kMaxWavDatBytes);
    const auto tag = bytes ? sp::parseWavDat(bytes.value()) : base::Result<sp::WavDat>(bytes.error());
    if (! tag || (tag->bpm <= 0 && tag->bar <= 0))
        return 0;
    const auto info = lib::probeAudioFile(file);
    return engine::voice::stretch::sampleTempo(tag->bpm, tag->bar, info ? info->seconds() : 0.0, 0.0).bpm;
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
        if (auto snapped = snapCuts(*source.value(), info.value(), cuts.value(), progress, opts.mode == Mode::Transient);
            ! snapped)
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
        plan.power.assign(bins, 0.0f);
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
                    for (int k = j; k < j + n; ++k) // summed here, the bin's mean below
                        plan.power[bin] += ch[k] * ch[k];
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
        for (std::size_t bin = 0; bin < bins; ++bin) // the mean square over the bin's samples (WAVEFORM STYLE TWO TONE)
        {
            const auto first = static_cast<Frame>(bin) * plan.framesPerBin;
            const auto count = std::min<Frame>(plan.framesPerBin, plan.frames - first) * (info->channels == 2 ? 2 : 1);
            plan.power[bin] = count > 0 ? plan.power[bin] / static_cast<float>(count) : 0.0f;
        }
    }
    return plan;
}

base::Result<Output> exportSlices(const fs::path& input, const fs::path& directory, const Options& opts,
                                  Progress& progress)
{
    if (progress.cancelled.load(std::memory_order_relaxed))
        return base::Result<Output>::failure("Cancelled");
    if (! opts.folderStem.empty() && ! gui::popups::sampleNameError(opts.folderStem).empty())
        return base::Result<Output>::failure("Invalid export folder name");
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
    struct Part { std::size_t index; Region region; double gain; Frame frames; };
    const auto format = sliceFormat(info.value());
    const std::uint64_t bytes = format == Format::Pcm24 ? 3 : format == Format::Pcm16 ? 2 : 4;
    std::uint64_t required = 0;
    Frame total = 0;
    int chainChannels = 1;
    std::vector<Part> parts;
    Reader reader(*source.value(), info.value());
    if (auto opened = reader.open(); ! opened)
        return opened.error();
    const float start = opts.mode == Mode::Transient ? 0.45f : 0.0f;
    const bool trim = std::any_of(plan->slices.begin(), plan->slices.end(), [](const auto& slice) { return slice.trimSilence; });
    const float measureStart = trim ? start + (1.0f - start) * 0.2f : start;
    const float writeStart = opts.normalize ? (measureStart + 1.0f) * 0.5f : measureStart;
    const auto fractionAt = [&](Frame frame) {
        return static_cast<float>(static_cast<double>(frame - plan->boundary(0)) /
                                  static_cast<double>(plan->end - plan->boundary(0)));
    };
    for (std::size_t i = 0; i < plan->slices.size(); ++i)
    {
        const Frame begin = plan->boundary(i), end = plan->boundary(i + 1);
        if (begin < 0 || begin >= end || end > info->frames)
            return base::Result<Output>::failure("Invalid slice boundaries");
        if (! include(i))
            continue;
        const auto& edit = plan->slices[i];
        const float from = start + (measureStart - start) * fractionAt(begin);
        const float to = start + (measureStart - start) * fractionAt(end);
        auto region = trimmedRegion(reader, info.value(), begin, end, edit, progress, from, to);
        if (! region)
            return region.error();
        const auto frames = renderedFrames(region->end - region->begin, edit);
        if (frames < 1)
            return base::Result<Output>::failure("Invalid pitch or time stretch ratio");
        const auto stride = bytes * static_cast<unsigned>(edit.mono ? 1 : info->channels);
        if (static_cast<std::uint64_t>(frames) > (UINT32_MAX - 64u) / stride)
            return base::Result<Output>::failure("A slice exceeds the WAV size limit");
        required += static_cast<std::uint64_t>(frames) * stride + 64;
        if (! edit.mono)
            chainChannels = info->channels;
        total += frames;
        parts.push_back({i, region.value(), 1.0, frames});
    }
    if (parts.empty())
        return base::Result<Output>::failure("No valid slices selected");
    fs::create_directories(directory, ec);
    if (ec)
        return base::Result<Output>::failure("Could not open the Samples folder", ec.message());
    const auto rate = static_cast<double>(std::lround(info->sampleRate));
    const bool canChain = parts.size() <= model::slice::kTableSlices && static_cast<double>(total) <= kMaxTrackSeconds * rate;
    if (opts.after == AfterExport::LoadTrack && canChain)
        required += static_cast<std::uint64_t>(total) * bytes * static_cast<unsigned>(chainChannels) + 64;
    const auto space = base::os::freeBytes(directory.string());
    if (! space || space.value() < required)
        return base::Result<Output>::failure("Not enough space for the exported slices");
    // Check exact trimmed lengths and disk space before an expensive normalized render.
    const auto measureFraction = [&](Frame frame) { return measureStart + (writeStart - measureStart) * fractionAt(frame); };
    for (auto& part : parts)
    {
        const auto i = part.index;
        auto gain = regionGain(reader, info.value(), part.region, plan->slices[i], opts.normalize, progress,
                               measureFraction(plan->boundary(i)), measureFraction(plan->boundary(i + 1)));
        if (! gain)
            return gain.error();
        part.gain = gain.value();
    }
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
    output.folder = lib::FileOps::uniqueChild(directory, (opts.folderStem.empty() ? stem : opts.folderStem) + " chops");
    services::store::AtomicWriter writer(output.folder);
    const auto writeFraction = [&](Frame frame) { return writeStart + (0.98f - writeStart) * fractionAt(frame); };
    output.rate = rate;
    platform::shared::WavWriter chain;
    if (opts.after == AfterExport::LoadTrack)
    {
        Frame offset = 0;
        for (const auto& part : parts)
        {
            output.chainStarts.push_back(offset);
            output.cuts.push_back({plan->boundary(part.index), plan->boundary(part.index + 1), plan->slices[part.index].id,
                                   plan->slices[part.index].sound()});
            offset += part.frames;
        }
        if (! canChain)
            output.notice = "Chain exceeds 64 slices or 64 seconds. Select fewer slices.";
        else
        {
            const auto name = lib::safeFileName(stem + "_chain.wav");
            if (auto opened = chain.open(writer.stagingFile(name).string(), static_cast<int>(std::lround(output.rate)),
                                         chainChannels, format); ! opened)
                return opened.error();
            output.trackFiles.push_back({0, output.folder / name});
        }
    }
    for (const auto& part : parts)
    {
        const auto i = part.index;
        char number[20];
        std::snprintf(number, sizeof(number), " %03d.wav", static_cast<int>(i + 1));
        const auto path = writer.stagingFile(lib::safeFileName(stem + number));
        if (auto written = writeRegion(reader, info.value(), part.region.begin, part.region.end, path, format, part.gain, progress,
                                       writeFraction(plan->boundary(i)), writeFraction(plan->boundary(i + 1)), plan->slices[i],
                                       chain.isOpen() ? &chain : nullptr, chainChannels); ! written)
            return written.error();
        if (static_cast<double>(part.frames) > kMaxTrackSeconds * info->sampleRate)
            ++output.over64Seconds;
        else if (opts.after == AfterExport::MakeKit && output.files < base::kTracks)
            output.trackFiles.push_back({output.files, output.folder / path.filename()});
        ++output.files;
    }
    if (chain.isOpen())
    {
        if (auto closed = chain.close(); ! closed)
            return closed.error();
        // The tempo that more than half of the audio keeps goes with the file: whoever loads it plays it as this track
        // does. PAUL STRETCH leaves none.
        std::map<double, Frame> tempos; // by duration ratio, how much of the source has it
        Frame all = 0;
        for (const auto& part : parts)
            if (const auto& slice = plan->slices[part.index]; ! slice.paulStretch)
            {
                const auto length = part.region.end - part.region.begin;
                tempos[slice.durationRatio] += length;
                all += length;
            }
        const auto most = std::ranges::find_if(tempos, [all](const auto& tempo) { return tempo.second > all / 2; });
        if (opts.bpmKnown && most != tempos.end())
        {
            output.bpm = opts.bpm / most->first;
            const auto bars = static_cast<double>(total) / rate * output.bpm / 240.0;
            const auto name = output.trackFiles.front().path.filename().string() + ".dat";
            if (auto written = writer.writeFile(name, services::interop::sp16::encodeWavDat({bars, output.bpm, total})); ! written)
                return written.error();
        }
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
    Reader reader(*source.value(), info.value());
    if (auto opened = reader.open(); ! opened)
        return opened.error();
    const auto& edit = plan.slices[i];
    const float trimmedAt = edit.trimSilence ? 0.25f : 0.0f;
    auto region = trimmedRegion(reader, info.value(), begin, end, edit, progress, 0, trimmedAt);
    if (! region)
        return region.error();
    const Frame rendered = renderedFrames(region->end - region->begin, edit);
    if (rendered == 0)
        return Result::failure("Invalid pitch or time stretch ratio");
    const Frame frames = std::min<Frame>(rendered, static_cast<Frame>(plan.rate * lib::PreviewService::kMaxSeconds));
    const int channels = edit.mono ? 1 : info->channels;
    auto gain = regionGain(reader, info.value(), region.value(), edit, normalize, progress, trimmedAt, 0.5f, frames);
    if (! gain)
        return gain.error();
    lib::SampleBufferPtr buffer(dsp::allocateSampleBuffer(frames, channels, plan.rate));
    if (! buffer)
        return Result::failure(lib::Decoder::kNoMemory);
    const auto format = sliceFormat(info.value());
    const int scale = format == Format::Pcm16 ? 32768 : format == Format::Pcm24 ? 8388608 : 0;
    auto result = processRegion(reader, info.value(), region->begin, region->end, frames, edit, gain.value(), progress, 0.5f, 1,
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

base::Result<Frame> zeroFrame(const SlicePlan& plan, Frame frame, int direction, Frame lo, Frame hi, Progress& progress)
{
    using Result = base::Result<Frame>;
    auto source = lib::FileSource::open(plan.source);
    if (! source)
        return source.error();
    auto info = audioInfo(*source.value());
    if (! info)
        return info.error();
    if (! matchesSource(plan, plan.source, *source.value(), info.value()))
        return Result::failure("The source changed. Reopen CHOP.");
    const Frame window = base::zero::frames(direction == 0 ? base::zero::kNearMs : base::zero::kNextMs, info->sampleRate);
    lo = std::max({lo, direction > 0 ? frame : frame - window, Frame {0}});
    hi = std::min({hi, direction < 0 ? frame : frame + window, info->frames - 1});
    if (hi <= lo || frame < lo || frame > hi)
        return frame;
    const Frame from = std::max<Frame>(0, lo - 1); // the frame before tells whether `lo` is a crossing
    std::vector<float> sum(static_cast<std::size_t>(hi + 1 - from));
    Reader reader(*source.value(), info.value());
    if (auto opened = reader.open(); ! opened)
        return opened.error();
    auto read = reader.visit(from, hi + 1, progress, [&](Frame at, int n, const float* l, const float* r) {
        for (int j = 0; j < n; ++j)
            sum[static_cast<std::size_t>(at + j - from)] = l[j] + (info->channels == 2 ? r[j] : 0.0f);
        return true;
    });
    if (! read)
        return read.error();
    const auto valueAt = [&](std::int64_t i) { return sum[static_cast<std::size_t>(i)]; };
    const auto count = static_cast<Frame>(sum.size());
    const Frame found = from + (direction == 0 ? base::zero::nearest(count, frame - from, window, valueAt)
                                               : base::zero::next(count, frame - from, direction > 0, window, valueAt));
    return found >= lo && found <= hi ? found : frame;
}

base::Result<fs::path> normalizeCopy(const fs::path& input, Progress& progress, std::string_view stem)
{
    if (progress.cancelled.load(std::memory_order_relaxed))
        return base::Result<fs::path>::failure("Cancelled");
    auto source = lib::FileSource::open(input);
    if (! source)
        return source.error();
    auto info = audioInfo(*source.value());
    if (! info)
        return info.error();
    Reader reader(*source.value(), info.value());
    if (auto opened = reader.open(); ! opened)
        return opened.error();
    auto gain = regionGain(reader, info.value(), {0, info->frames}, {}, true, progress, 0, 0.5f);
    if (! gain)
        return gain.error();
    auto lock = base::os::FolderLock::acquire(input.parent_path().string());
    if (! lock)
        return lock.error();
    if (! stem.empty() && ! gui::popups::sampleNameError(stem).empty())
        return base::Result<fs::path>::failure("Invalid file name");
    const auto nameWav = stem.empty() ? lib::safeFileName(input.stem().string() + " NORM.wav") : std::string(stem) + ".wav";
    const auto target = lib::FileOps::uniqueSample(input.parent_path(), nameWav);
    services::store::AtomicWriter writer(target);
    constexpr auto name = "normalized.wav";
    if (auto written = writeRegion(reader, info.value(), 0, info->frames, writer.stagingFile(name), Format::Pcm24,
                                   gain.value(), progress, 0.5f, 0.99f); ! written)
        return written.error();
    if (progress.cancelled.load(std::memory_order_relaxed))
        return base::Result<fs::path>::failure("Cancelled");
    if (auto saved = writer.commitNewFile(name); ! saved)
        return saved.error();
    progress.fraction.store(1.0f, std::memory_order_relaxed);
    return target;
}
} // namespace app::chop
