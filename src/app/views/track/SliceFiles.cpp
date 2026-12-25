// SLICE's SAVE AS WAV FILES (setslice/Commands.md slice.save, slice.saveAll): the slices of a track written to Samples as
// its pads play them: the slice's REVERSE, PITCH and LEVEL with the track's, and its TIME STRETCH at the project's tempo.
// The track's own voice renders them on the edit worker, so a file is the audio its AMP ENVELOPE and effects would be
// given. WAVE has no end to write: its slices are saved as they play without it.
#include "app/views/track/TrackShared.h"

#include "app/SampleHost.h"
#include "app/SettingsValues.h"
#include "app/views/system/Chop.h"
#include "base/os/File.h"
#include "base/os/Fpu.h"
#include "domain/SliceEdits.h"
#include "edit/CommandBus.h"
#include "engine/voice/TrackVoice.h"
#include "engine/voice/stretch/StretcherBank.h"
#include "gui/widgets/Progress.h"
#include "model/Mode2000.h"
#include "model/PlaybackGrid.h"
#include "model/Project.h"
#include "platform/shared/audio/WavWriter.h"
#include "services/library/FileOps.h"
#include "services/library/Locations.h"
#include "services/store/AtomicWriter.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace app::track
{
namespace
{
namespace fs = std::filesystem;
namespace voice = engine::voice;
using Format = platform::shared::WavSampleFormat;
using Frame = std::int64_t;

struct Cut
{
    int number = 0; // 1-based
    Frame start = 0, end = 0;
    model::SliceSound sound {};
};

// What the pads play, taken when SAVE is pressed: edits made while it writes change nothing.
struct SliceRender
{
    services::library::SampleHandle sample;
    voice::PlaybackParams track {};
    double projectBpm = 0;
    float sampleBpm = 0;      // 0 = estimated, from the played loop or the sample
    Frame loopFrames = 0;
    bool stock = false, linear = false; // Sound Mode's sample reader, 2000 MODE's
    std::string_view backend {};
    std::vector<Cut> cuts;

    base::Result<fs::path> write(const fs::path& dir, const std::string& stem, bool folder, chop::Progress&) const;

private:
    double cents(const Cut& c) const { return static_cast<double>(track.pitchCents) + c.sound.pitchCents; }
    voice::stretch::StretchPlan plan(const Cut&) const;
    Frame frames(const Cut&) const;
    Format format(const Cut&) const;
};

voice::stretch::StretchPlan SliceRender::plan(const Cut& c) const
{
    voice::stretch::VoiceStretch tempo;
    tempo.setTempo(projectBpm, sampleBpm, loopFrames);
    auto p = tempo.plan(track.stretch, static_cast<float>(cents(c)), sample.get(), stock);
    if (track.stretch == model::StretchMode::Off || track.stretch == model::StretchMode::Grain) // the voice's own range
    {
        const bool narrow = stock && track.stretch == model::StretchMode::Off;
        const auto most = static_cast<double>(narrow ? voice::stretch::kOffMaxCents : voice::TrackVoice::kMaxTotalCents);
        p.rate = std::exp2(std::clamp(cents(c), -most, most) / 1200.0);
    }
    return p;
}

Frame SliceRender::frames(const Cut& c) const
{
    const auto p = plan(c);
    return std::max<Frame>(1, std::llround(static_cast<double>(c.end - c.start) * p.timeRatio / p.rate));
}

// The sample's own format while its frames are only cut and turned around; else float, which rounds and clips nothing.
Format SliceRender::format(const Cut& c) const
{
    const auto p = plan(c);
    const bool plain = ! stock && track.stretch != model::StretchMode::Grain && p.rate == 1.0 && p.timeRatio == 1.0 && p.pitchScale == 1.0 &&
                       c.sound.levelTenths == 0;
    if (! plain || sample->format == dsp::SampleFormat::Float32)
        return Format::Float32;
    return sample->format == dsp::SampleFormat::Int24 ? Format::Pcm24 : Format::Pcm16;
}

base::Result<fs::path> SliceRender::write(const fs::path& dir, const std::string& stem, bool folder, chop::Progress& progress) const
{
    using Result = base::Result<fs::path>;
    constexpr int kBlock = engine::kBlockFrames;
    const base::os::ScopedDenormalsOff ftz;
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec)
        return Result::failure("Cannot open the sample folder");
    const int channels = sample->channels;
    Frame total = 0;
    for (const auto& c : cuts)
        total += frames(c);
    const auto bytes = static_cast<std::uint64_t>(total) * static_cast<unsigned>(channels) * sizeof(float);
    const auto space = base::os::freeBytes(dir.string());
    if (! space || space.value() < bytes)
        return Result::failure("Not enough space in the sample folder");

    const auto fileName = [&stem](const Cut& c) {
        char number[24];
        std::snprintf(number, sizeof number, " slice %02d.wav", c.number);
        return stem + number;
    };
    const auto target = folder ? services::library::FileOps::uniqueChild(dir, stem + " slices")
                               : services::library::FileOps::uniqueSample(dir, fileName(cuts.front()));
    services::store::AtomicWriter staged(target);

    voice::stretch::StretcherBank bank;
    bank.select(backend);
    bank.prepare(base::kEngineRate, kBlock);
    voice::TrackVoice player;
    player.prepare(base::kEngineRate, kBlock);
    player.attachStretch(&bank, 0);
    if (linear)
        player.setQuality(voice::InterpolatorKind::Linear);
    player.setStockPlayback(stock);
    player.setSample(sample.get());
    player.setTempo(projectBpm, sampleBpm, loopFrames);

    std::vector<float> interleaved(static_cast<std::size_t>(kBlock * channels));
    alignas(16) float left[kBlock], right[kBlock], tail[2][kBlock];
    Frame done = 0;
    for (const auto& c : cuts)
    {
        platform::shared::WavWriter writer;
        if (auto opened = writer.open(staged.stagingFile(fileName(c)).string(), static_cast<int>(base::kEngineRate), channels,
                                      format(c)); ! opened)
            return opened.error();
        auto note = track;
        note.region = {c.start, c.start, c.end - c.start, false, track.region.reverse != c.sound.reverse};
        const float gain = static_cast<float>(std::pow(10.0, c.sound.levelTenths / 200.0));
        bank.beginBlock({}); // grants the stretched start
        player.start(note, static_cast<float>(c.sound.pitchCents), 0, 0.0f);
        for (Frame at = 0, end = frames(c); at < end; at += kBlock)
        {
            if (progress.cancelled)
                return Result::failure("Cancelled");
            player.render(left, right, tail[0], tail[1]);
            const auto n = static_cast<int>(std::min<Frame>(kBlock, end - at));
            for (int i = 0; i < n; ++i)
            {
                interleaved[static_cast<std::size_t>(i * channels)] = left[i] * gain;
                if (channels == 2)
                    interleaved[static_cast<std::size_t>(i * 2 + 1)] = right[i] * gain;
            }
            if (! writer.write(std::span<const float>(interleaved).first(static_cast<std::size_t>(n * channels))))
                return Result::failure("Could not write the slice");
            done += n;
            progress.fraction = static_cast<float>(static_cast<double>(done) / static_cast<double>(total));
        }
        if (auto closed = writer.close(); ! closed)
            return closed.error();
    }
    if (progress.cancelled)
        return Result::failure("Cancelled");
    if (auto published = folder ? staged.commitNew() : staged.commitNewFile(fileName(cuts.front())); ! published)
        return published.error();
    return target;
}

struct SaveJob
{
    SliceRender render;
    chop::Progress progress;
    gui::Progress* popup = nullptr;
    base::Result<fs::path> result = base::Result<fs::path>::failure("Not saved");
};

struct SliceFilesPart : std::enable_shared_from_this<SliceFilesPart>
{
    explicit SliceFilesPart(Shared& s) : sh(s) {}
    ~SliceFilesPart()
    {
        if (active != nullptr)
            active->progress.cancelled = true; // turning off does not wait for the rest
    }
    SliceFilesPart(const SliceFilesPart&) = delete;
    SliceFilesPart& operator= (const SliceFilesPart&) = delete;

    Shared& sh;
    std::shared_ptr<SaveJob> active; // being written

    bool refuse(std::string_view why)
    {
        sh.toast(why);
        return false;
    }

    // `slice` −1: every one, into a folder of their own.
    bool save(int t, int slice)
    {
        if (active != nullptr)
            return refuse("The last slices are still being saved");
        if (const auto why = sh.ctx.samples != nullptr ? sh.ctx.samples->cannotSave() : std::string(); ! why.empty())
            return refuse(why);
        const auto* buffer = sh.buffer(t);
        const auto dir = sh.ctx.samples != nullptr ? sh.ctx.samples->samplesDirectory() : fs::path {};
        if (buffer == nullptr || buffer->frames <= 0 || dir.empty())
            return refuse("This track has no sample to save");
        if (sh.ctx.samples->edits().threads() == 0)
            return refuse("Slices cannot be saved now");
        const auto& project = sh.project();
        const auto& track = project.scenes[static_cast<std::size_t>(sh.scene())].tracks[static_cast<std::size_t>(t)];
        const auto points = domain::slice::slicePoints(track.slices, buffer->frames);
        auto job = std::make_shared<SaveJob>();
        auto& r = job->render;
        for (int k = 0; k < points.count; ++k)
            if ((slice < 0 || k == slice) && points.end(k) > points.start(k))
                r.cuts.push_back({k + 1, points.start(k), points.end(k), domain::slice::sliceSound(track.slices, k)});
        if (r.cuts.empty())
            return false;
        r.sample = services::library::SampleHandle::retain(buffer);
        const auto& p = track.playback;
        const bool wave = p.stretch == model::StretchMode::Wave;
        r.track.region.reverse = p.reverse;
        const auto pitch = static_cast<float>(p.pitchCents);
        r.track.pitchCents = project.settings.mode2000 ? static_cast<float>(model::mode2000::tune(pitch) * 10) : pitch;
        r.track.stretch = wave ? model::StretchMode::Off : p.stretch;
        std::ranges::transform(p.grain, r.track.grain.begin(), [](int v) { return static_cast<float>(v); });
        r.projectBpm = project.settings.tempo;
        r.sampleBpm = p.sourceBpm > 0 ? static_cast<float>(p.sourceBpm)
                                      : sh.ctx.samples->sourceBpm(base::SceneIndex {sh.scene()}, base::TrackIndex {t});
        if (r.sampleBpm <= 0 && p.loop)
            r.loopFrames = model::playback::loopPeriod({p.start, p.loopStart, p.length > 0 ? p.length : model::playback::kWholeSample},
                                                       buffer->frames);
        r.linear = project.settings.mode2000;
        r.stock = project.settings.stockPlayback && ! r.linear;
        r.backend = stretchBackend(sh.ctx.settings);

        const auto* ref = project.sample(p.sample);
        auto stem = ref == nullptr ? std::string {} : ! ref->name.empty() ? ref->name : fs::path(ref->path).stem().string();
        if (fs::path(stem).extension() == ".wav" || fs::path(stem).extension() == ".WAV")
            stem.resize(stem.size() - 4);
        stem = services::library::safeFileName(stem.empty() ? "SAMPLE" : stem);
        active = job;
        if (sh.ctx.host != nullptr)
        {
            gui::ProgressRequest request {slice < 0 ? "SAVE ALL SLICES" : "SAVE SLICE " + std::to_string(slice + 1), stem, true, {}};
            request.onCancel = [job] {
                job->popup = nullptr;
                job->progress.cancelled = true;
            };
            job->popup = sh.ctx.host->showProgress(std::move(request));
        }
        sh.ctx.samples->edits().run(
            [job, dir, stem, folder = slice < 0] {
                try
                {
                    job->result = job->render.write(dir, stem, folder, job->progress);
                }
                catch (...)
                {
                    job->result = base::Result<fs::path>::failure("Not enough resources to save the slices");
                }
            },
            [weak = weak_from_this(), job, wave] {
                const auto part = weak.lock();
                if (! part)
                    return;
                part->active.reset();
                if (job->popup != nullptr)
                    std::exchange(job->popup, nullptr)->done();
                if (const auto why = part->sh.ctx.samples->cannotSave(); job->result && ! why.empty())
                    part->sh.toast(why); // it went out meanwhile
                else if (job->result)
                    part->sh.toast("Saved " + job->result.value().filename().string() + " in Samples" + (wave ? ", without WAVE" : ""));
                else if (! job->progress.cancelled)
                    part->sh.toast(job->result.error().message);
            });
        return true;
    }

    void frame() const
    {
        if (active != nullptr && active->popup != nullptr)
            active->popup->set(active->progress.fraction.load(std::memory_order_relaxed));
    }
};
} // namespace

void registerSliceFiles(UiRouter& r, Shared& sh)
{
    auto part = std::make_shared<SliceFilesPart>(sh);
    r.addCommand("slice.save", [part](const gui::UiCommand& c) { return part->save(c.a & (base::kTracks - 1), std::max(0, c.b)); });
    r.addCommand("slice.saveAll", [part](const gui::UiCommand& c) { return part->save(c.a & (base::kTracks - 1), -1); });
    r.addFrame([part](double) { part->frame(); });
}
} // namespace app::track
