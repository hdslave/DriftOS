// RENDER AUDIO (REN-001…021): the screen's RenderHost over domain::render. A batch is one job per target (MIX first,
// then the tracks in number order), each rendered on its own offline engine from a copy of the project and the
// document's decoded samples, a few milliseconds of blocks per UI frame (the frame hook), then written as WAV into
// SampleHost::rendersDirectory through the store's atomic writer, or with EXTERNAL (REN-003) into the sampler's
// RenderedAudio folder on the USB stick chosen. The batch holds that stick's folder open: no other stick can take its
// device number, so one swapped in meanwhile is always told apart, and nothing is written to it.
// TO TRACK (REN-004) then puts the batch's files on the current scene's free SAMPLE tracks in one undo step (the pool
// gains them; the sample hook loads them). A batch that wrote files ends once the open project's recovery copy is
// written too. The render.* preferences are a router value layer kept for the session.
//
// CLAP plug-ins: each job's copy is taken with the PLUGIN slots' states as the user hears them when the job starts
// (app/PluginHost::forRender), and the job hosts its own instances of them on this thread; a file rendered without
// one (not installed, refused) is logged with the slots that are missing.
#include "app/Document.h"
#include "app/PluginHost.h"
#include "app/SampleHost.h"
#include "app/SettingsValues.h"
#include "app/UiRouter.h"
#include "app/WaveTables.h"
#include "app/views/frame/Exports.h"
#include "app/views/frame/FrameParts.h"
#include "base/Log.h"
#include "base/StickFolders.h"
#include "base/os/File.h"
#include "domain/Render.h"
#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "gui/screens/render/RenderColumns.h"
#include "gui/screens/render/RenderHost.h"
#include "hal/Platform.h"
#include "model/Project.h"
#include "services/library/Locations.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

namespace app::frame
{
namespace
{
namespace rd = domain::render;
namespace fs = std::filesystem;

class RenderValues final : public gui::ParamSource
{
public:
    const gui::ColumnSpec* spec(std::string_view key) const override { return gui::screens::renderColumn(key); }
    float get(std::string_view key, std::uint16_t) const override
    {
        const auto it = values_.find(key);
        return it != values_.end() ? it->second : gui::screens::renderDefault(key);
    }
    void set(std::string_view key, std::uint16_t, float value) override
    {
        if (const auto* c = gui::screens::renderColumn(key))
            values_[std::string(key)] = std::clamp(value, c->minValue, c->maxValue);
    }

private:
    std::map<std::string, float, std::less<>> values_;
};

class AppRenderHost final : public gui::screens::RenderHost, public std::enable_shared_from_this<AppRenderHost>
{
public:
    AppRenderHost(AppContext& c, const RenderValues& prefs) : c_(c), prefs_(prefs) {}

    bool start(const gui::screens::RenderRequest& req) override
    {
        status_.error.clear();
        if (status_.busy)
            return refuse("Rendering is busy");
        const bool toTrack = req.destination == 2;
        if (toTrack && c_.samples == nullptr)
            return refuse("Samples are not available");
        std::optional<UsbStick> stick;
        std::optional<base::os::OpenDirectory> held;
        if (req.destination == 1)
        {
            if (! choice_)
                return refuse(kNoStick);
            stick = choice_;
        }
        else if (c_.document != nullptr)
        {
            auto saving = savingStick(c_.document->place()); // SAVE TO's, for a DriftOS started inside
            if (! saving)
                return refuse(saving.error().message);
            stick = std::move(saving).value();
        }
        if (stick)
        {
            auto there = openStick(*stick);
            if (! there)
                return refuse(there.error().message);
            if (stick->readOnly)
                return refuse(SavePlace::kReadOnly);
            held.emplace(std::move(there.value()));
        }
        const auto dir = stick ? base::stick::player(stick->root, base::stick::kRenders) : folder();
        if (dir.empty())
            return refuse("The library is not available");
        const auto& p = c_.bus->project();
        rd::Job proto;
        proto.scene = req.scene & (base::kScenes - 1);
        proto.pattern = req.pattern & (base::kPatterns - 1);
        proto.repeats = std::max(1, req.repeats);
        proto.stretchBackend = stretchBackend(c_.settings);
        proto.maxSteps = maxPatternSteps(c_.settings); // BAR MODE: as the patterns play
        proto.ignoreSceneBpm = playsAtProjectTempo(c_.settings, p, proto.scene);
        const int depth = static_cast<int>(std::lround(prefs_.get("render.bitDepth", 0)));
        proto.bitDepth = depth <= 0 ? 16 : depth == 1 ? 24 : 32; // lint-ok: the BIT DEPTH values
        proto.normalize = prefs_.get("render.normalize", 0) >= 0.5f;
        const int rem = static_cast<int>(std::lround(prefs_.get("render.remainder", 0)));
        proto.remainder = rem == 0 ? rd::Remainder::Cut
            : rem == 1 && ! req.arrangement ? rd::Remainder::Wrap // the page shows it as LEAVE with ARRANGEMENT
                                            : rd::Remainder::Leave;
        if (req.arrangement && p.arrangement.sections.empty())
            return refuse("The arrangement is empty");
        std::vector<rd::Job> jobs;
        for (int output = 0; output < static_cast<int>(rd::Output::Count); ++output)
        {
            if (output == 0 ? ! req.mix : ((req.directOutputs >> (output - 1)) & 1u) == 0)
                continue;
            auto j = proto;
            j.output = static_cast<rd::Output>(output);
            if (req.arrangement)
                j.source = rd::Source::Arrangement;
            jobs.push_back(j);
        }
        for (int t = 0; t < base::kTracks; ++t)
            if ((req.tracks >> t) & 1u)
            {
                auto j = proto;
                j.source = req.arrangement ? rd::Source::SongTrack : rd::Source::Track;
                j.track = t;
                jobs.push_back(j);
            }
        if (jobs.empty())
            return refuse("Choose at least one target");
        if (toTrack && rd::freeTracks(p, proto.scene).size() < jobs.size())
            return refuse("Not enough empty tracks without steps");
        if (toTrack && ! fitsOnTracks(p, jobs))
            return refuse("Not enough memory to load the files on tracks");
        const auto finished = status_.finished;
        status_ = {};
        status_.finished = finished;
        status_.busy = true;
        status_.count = static_cast<int>(jobs.size());
        queue_ = std::move(jobs);
        dir_ = dir;
        stick_ = std::move(stick);
        held_ = std::move(held);
        cancelled_ = false;
        toTrack_ = toTrack;
        scene_ = proto.scene;
        placed_.clear();
        begin();
        return true;
    }
    void cancel() override
    {
        cancelled_ = true;
        if (job_)
            job_->cancel();
    }
    const gui::screens::RenderStatus& status() const override { return status_; }
    int freeTracks(int scene) const override
    {
        return static_cast<int>(rd::freeTracks(c_.bus->project(), scene).size());
    }
    std::uint16_t songTracks() const override { return rd::songTracks(c_.bus->project()); }
    std::string_view destinationName(bool external) const override
    {
        if (external)
            return "USB / RenderedAudio";
        if (c_.document == nullptr || c_.document->bootUsbRoot().empty())
            return "Library / RenderedAudio";
        const auto& place = c_.document->place(); // SAVE TO
        return place.toInternal()       ? "Internal / RenderedAudio"
               : place.startedInside() ? "USB / RenderedAudio"
                                       : "This stick / RenderedAudio";
    }
    std::vector<std::string> usbTargets(std::string& why) override
    {
        choice_.reset();
        choices_ = c_.platform != nullptr ? usbSticks(c_.platform->storage().volumes()) : std::vector<UsbStick> {};
        std::vector<std::string> out;
        for (const auto& stick : choices_)
            out.push_back(stick.badge);
        if (out.empty())
            why = kNoStick;
        return out;
    }
    void chooseUsbTarget(int index) override
    {
        choice_ = index >= 0 && static_cast<std::size_t>(index) < choices_.size()
                      ? std::optional<UsbStick>(choices_[static_cast<std::size_t>(index)])
                      : std::nullopt;
    }

    // Once per UI frame: renders for about `budgetMs`, then writes a finished job's file and starts the next one.
    void pump(double budgetMs)
    {
        if (status_.loading)
            begin();
        if (! job_)
            return;
        const auto t0 = std::chrono::steady_clock::now();
        while (job_->step(64)) // lint-ok: blocks per slice, not a count
        {
            const std::chrono::duration<double, std::milli> spent = std::chrono::steady_clock::now() - t0;
            if (spent.count() >= budgetMs)
                break;
        }
        status_.fraction = (static_cast<float>(status_.index) + job_->fraction()) / static_cast<float>(status_.count);
        if (! job_->done())
            return;
        auto r = job_->take();
        job_.reset();
        if (r.cancelled || cancelled_)
        {
            status_.cancelled = true;
            return finish();
        }
        const auto& job = queue_[static_cast<std::size_t>(status_.index)];
        double peakDb = -120;
        const auto written = write(job, r, peakDb);
        if (! written)
        {
            const auto& e = written.error();
            APP_LOG_WARN("render", "%s (%s)", e.message.c_str(), e.detail.c_str());
            status_.failed = true;
            status_.error =
                e.code == 0 ? e.message : base::os::systemReason(e.code, stick_ ? "the USB stick" : "the disk");
            return finish();
        }
        const auto& file = written.value();
        ++status_.written;
        status_.lastFile = file.string();
        for (const auto& what : r.missing)
            missing(what);
        if (! status_.missing.empty())
            APP_LOG_WARN("render", "%s: %zu missing so far, the first: %s", file.filename().string().c_str(),
                         status_.missing.size(), status_.missing.front().c_str());
        const double over = job.bitDepth < 32 ? std::max(peakDb, 0.0) : 0.0; // lint-ok: a bit depth
        status_.clippedDb = std::max(status_.clippedDb, over);
        status_.peakDb = std::max(status_.written > 1 ? status_.peakDb : -120.0, peakDb - over);
        status_.bars = r.sixteenths / 16.0; // lint-ok: sixteenths per bar
        status_.bpm = r.bpm;
        if (toTrack_)
        {
            auto id = services::library::contentIdOfFile(file);
            if (! id)
            {
                status_.failed = true;
                status_.error = id.error().message;
                return finish();
            }
            placed_.push_back(model::SampleRef {id.value(),
                                                services::library::modelPathOf(file, c_.samples->tracks().roots()),
                                                file.stem().string(), {}});
        }
        if (++status_.index < status_.count)
            return begin();
        if (toTrack_)
            place();
        finish();
    }

private:
    static constexpr const char* kNoStick = "No USB stick: insert one to render to it";

    // The job's file, written: its name in dir_. On a stick it is on the medium, and that stick is still in, before the
    // file counts as written.
    base::Result<fs::path> write(const rd::Job& job, const rd::Rendered& r, double& peakDb) const
    {
        if (! stick_)
        {
            auto file = rd::fileFor(dir_, projectName(), job);
            if (auto w = rd::writeWav(file, r, job.bitDepth, job.normalize, peakDb); ! w)
                return w.error();
            return file;
        }
        if (const auto there = openStick(*stick_); ! there)
            return there.error();
        const auto root = fs::path(held_->path());
        std::error_code ec;
        const auto folder = base::stick::player(root, base::stick::kRenders);
        fs::create_directories(folder, ec);
        if (ec)
            return base::Error {"The USB stick has a file where the folder RenderedAudio goes", ec.message(),
                                ec == std::errc::file_exists || ec == std::errc::not_a_directory ? 0 : ec.value()};
        const auto file = rd::fileFor(folder, projectName(), job);
        if (auto w = rd::writeWav(file, r, job.bitDepth, job.normalize, peakDb); ! w)
            return w.error();
        for (const auto& changed : {folder.parent_path(), root}) // the folders may be new
            if (auto synced = base::os::syncDirectory(changed.string()); ! synced)
                return synced.error();
        if (const auto still = openStick(*stick_); ! still)
            return still.error();
        return dir_ / file.filename();
    }
    // Whether the batch's files fit in memory beside what is loaded: a song's are minutes long, and there may be 16.
    // All are as long as the first; a tail kept by LEAVE comes on top.
    bool fitsOnTracks(const model::Project& p, const std::vector<rd::Job>& jobs) const
    {
        const int bits = jobs.front().bitDepth;
        const auto format = bits == 16 ? dsp::SampleFormat::Int16 // lint-ok: bit depths
            : bits == 24               ? dsp::SampleFormat::Int24 // lint-ok: bit depths
                                       : dsp::SampleFormat::Float32;
        const auto each = dsp::sampleBufferBytesFor(rd::nominalFrames(p, jobs.front()), 2, format);
        return static_cast<double>(each) * static_cast<double>(jobs.size()) <=
               static_cast<double>(c_.samples->pool().availableBytes());
    }
    bool refuse(std::string why)
    {
        status_.error = std::move(why);
        return false;
    }
    void missing(std::string what)
    {
        if (std::find(status_.missing.begin(), status_.missing.end(), what) == status_.missing.end())
            status_.missing.push_back(std::move(what));
    }
    // Whether every sample the job plays is in memory, or never will be: the render takes them as they are when it is
    // made. After a project is opened they come in one by one, the scene on the screen first.
    bool samplesReady(const rd::Job& job)
    {
        const auto& p = c_.bus->project();
        const auto tracks = rd::sampleTracksOf(p, job);
        auto& loaded = c_.samples->tracks();
        if (std::any_of(tracks.begin(), tracks.end(),
                        [&](const auto& t) { return loaded.loading(base::SceneIndex {t.scene}, base::TrackIndex {t.track}); }))
            return false;
        for (const auto& t : tracks)
        {
            if (! t.heard || loaded.current(base::SceneIndex {t.scene}, base::TrackIndex {t.track}) != nullptr)
                continue;
            const auto& track = p.scenes[static_cast<std::size_t>(t.scene)].tracks[static_cast<std::size_t>(t.track)];
            const auto* ref = track.isFrozen() ? nullptr : p.sample(track.playback.sample);
            const auto name = track.isFrozen()   ? std::string("its FREEZE")
                : ref == nullptr      ? std::string("its sample")
                : ! ref->name.empty() ? ref->name
                                      : fs::path(ref->path).stem().string();
            missing("Scene " + std::to_string(t.scene + 1) + ", track " + std::to_string(t.track + 1) + ": " + name);
        }
        return true;
    }
    // The next job, or another look at whether its samples are in.
    void begin()
    {
        auto* samples = c_.samples;
        status_.loading = false;
        if (cancelled_)
        {
            status_.cancelled = true;
            return finish();
        }
        if (samples != nullptr && ! samplesReady(queue_[static_cast<std::size_t>(status_.index)]))
        {
            status_.loading = true;
            return;
        }
        rd::SampleLookup lookup;
        if (samples != nullptr)
            lookup = [samples](int s, int t) {
                const base::SceneIndex scene {s};
                const base::TrackIndex track {t};
                return rd::RenderSample {samples->tracks().current(scene, track), samples->sourceBpm(scene, track)};
            };
        rd::WaveLookup waves; // the tables the pads play: building one here would hold the screen up
        if (c_.waveTables != nullptr)
            waves = [live = c_.waveTables](const domain::wave::Source& source) { return live->find(source); };
        const auto& job = queue_[static_cast<std::size_t>(status_.index)];
        if (c_.plugins == nullptr)
        {
            job_ = std::make_unique<rd::OfflineRender>(c_.bus->project(), job, lookup, rd::Plugins {}, waves);
            return;
        }
        const auto copy = std::make_unique<model::Project>(c_.bus->project()); // with the PLUGIN slots' states of now
        const auto plugins = c_.plugins->forRender(*copy);
        job_ = std::make_unique<rd::OfflineRender>(*copy, job, lookup, plugins, waves);
    }
    // The whole batch onto the free tracks (a cancelled or failed batch stays in the library only).
    void place()
    {
        auto cmd = rd::placeOnTracks(c_.bus->project(), scene_, placed_);
        if (! cmd)
        {
            status_.failed = true;
            status_.error = "Not enough empty tracks without steps: the files are in the library";
            return;
        }
        c_.bus->execute(std::move(cmd));
    }
    void finish()
    {
        status_.fraction = 1;
        queue_.clear();
        placed_.clear();
        cancelled_ = false;
        auto ended = [this] {
            status_.busy = false;
            ++status_.finished;
        };
        held_.reset();
        if (status_.written == 0)
            return ended();
        if (status_.cancelled) // the page is free at once, and what was written is backed up all the same
        {
            ended();
            return backUpExported(c_, weak_from_this(), [] {});
        }
        backUpExported(c_, weak_from_this(), [weak = weak_from_this(), ended] {
            if (const auto self = weak.lock())
                ended();
        });
    }
    fs::path folder() const
    {
        if (c_.samples != nullptr && ! c_.samples->rendersDirectory().empty())
            return c_.samples->rendersDirectory();
        if (c_.document != nullptr)
            return c_.document->dataDir() / base::stick::kRenders;
        return {};
    }
    std::string projectName() const { return c_.document != nullptr ? c_.document->name() : std::string("Untitled"); }

    AppContext& c_;
    const RenderValues& prefs_;
    gui::screens::RenderStatus status_;
    std::vector<rd::Job> queue_;
    std::unique_ptr<rd::OfflineRender> job_;
    fs::path dir_;
    std::vector<UsbStick> choices_; // usbTargets()
    std::optional<UsbStick> choice_, stick_; // the one chosen; the running batch's (EXTERNAL, SAVE TO)
    std::optional<base::os::OpenDirectory> held_; // stick_'s folder while the batch runs
    std::vector<model::SampleRef> placed_; // TO TRACK: the batch's files so far
    int scene_ = 0;
    bool cancelled_ = false, toTrack_ = false;
};

struct RenderState
{
    explicit RenderState(AppContext& c) : host(std::make_shared<AppRenderHost>(c, values)) {}
    RenderValues values;
    std::shared_ptr<AppRenderHost> host;
    gui::screens::RenderView view {host.get()};
};
} // namespace

void registerRenderViews(UiRouter& router, AppContext& context)
{
    if (context.bus == nullptr)
        return;
    auto state = std::make_shared<RenderState>(context);
    router.addValues("render.", &state->values);
    router.addView("render", [state] { return static_cast<const void*>(&state->view); });
    router.addFrame([state](double) { state->host->pump(8.0); }); // lint-ok: milliseconds of rendering per frame
}
} // namespace app::frame
