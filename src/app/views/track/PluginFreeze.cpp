#include "app/PluginHost.h"
#include "app/SampleHost.h"
#include "app/SettingsValues.h"
#include "app/views/track/TrackShared.h"
#include "domain/PluginState.h"
#include "domain/Render.h"
#include "domain/SceneOps.h"
#include "edit/CommandBus.h"
#include "gui/screens/plugin/PluginFreezeView.h"
#include "model/BarMode.h"
#include "model/MusicTime.h"
#include "services/store/FreezeFiles.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <iterator>
#include <utility>

namespace app::track
{
namespace
{
namespace rd = domain::render;
using State = gui::screens::PluginFreezeState;

struct Take
{
    std::unique_ptr<model::Project> project;
    rd::Plugins plugins;
    int scene = 0, track = 0, pattern = 0;
    std::uint64_t generation = 0;
    std::uint64_t history = 0;                                       // the undo history's mark() at the start
    std::optional<plugin::host::PluginTracks::StateMark> instrument; // the live instrument, its state just saved
    model::FrozenLoop clip;
    std::vector<std::string> signatures;
    std::uint64_t sceneRevision = 0;
    std::unique_ptr<rd::OfflineRender> render;
    std::vector<rd::Rendered> captures;
    std::size_t frames = 0; // unique loops, excluding their seams
    int maxSteps = base::kStepsPerPattern;
    bool projectTempo = false; // the scene plays at the project's tempo, not at its own (SCENE BPM)
    int gatePasses = 2, passes = 2;
    double passFrames = 0; // unrounded length of one pass
    bool again = false; // the pattern is being recorded again with more passes
    bool loading = false;
    bool ready = false; // written and loaded; waits for an open undo group (a recording pass) to end
};

// The pass printed is the last of several, so that it sounds as the pattern does looping: notes started in earlier
// passes and still held (a short pattern with a long gate builds up overlapping voices), plus up to one more pass of
// their release, are already playing on its downbeat. Two passes when no gate reaches past the pattern's end. A
// release longer than that is found by the render's own tail (passesFor), and the pattern recorded again.
int printPasses(const model::Project& p, int scene, int pattern, int track)
{
    const auto& sc = p.scenes[static_cast<std::size_t>(scene)];
    const auto& pat = sc.patterns[static_cast<std::size_t>(pattern)];
    const auto& t = sc.tracks[static_cast<std::size_t>(track)];
    const int len = std::clamp(pat.length, 1, base::kStepsPerPattern);
    // SWING in steps: the unit's %, swing / 300 of a step (model::musictime).
    const double swing = std::clamp(p.settings.swing, 0, model::musictime::kMaxSwing) /
                         static_cast<double>(model::musictime::kSwingPerStep);
    double end = 0.0;
    for (int s = 0; s < len; ++s)
    {
        const auto& c = pat.cells[static_cast<std::size_t>(track)][static_cast<std::size_t>(s)];
        if (c.trig != model::Trig::Full && c.trig != model::Trig::Half)
            continue;
        double gate = t.midi.length;
        if (const auto* lock = pat.lock(s, track, model::LockSlot::MidiLength))
            gate = lock->value;
        int offset = t.seq.offset;
        if (const auto* lock = pat.lock(s, track, model::LockSlot::Offset))
            offset = static_cast<int>(std::lround(lock->value));
        else if (c.offset != 0)
            offset = c.offset;
        const double late = ((s & 1) != 0 ? swing : 0.0) + static_cast<double>(std::max(0, offset)) / model::musictime::kOffsetsPerStep;
        end = std::max(end, s + late + std::clamp(gate, 0.25, 64.0)); // lint-ok: MIDI LENGTH 0.25–64 steps
    }
    return std::max(2, static_cast<int>(std::ceil(end / len - 1e-9)) + 1);
}

// The passes the print needs, from what rang on after the render's last pass once the transport paused there (every
// note released): `tail` frames. A note of that pass ends at most a pass and the tail after the pass began; a note
// whose gate runs past the pass is released there, so its release is at most the tail. That is printPasses, which
// counts the gates and allows one pass of release, less that pass, plus the passes the tail spans. (No more than
// printPasses: the render already holds it.)
int passesFor(int gatePasses, std::int64_t tail, double pass)
{
    return gatePasses - 1 + static_cast<int>(std::ceil(static_cast<double>(tail) / pass - 1e-9));
}

struct Part : std::enable_shared_from_this<Part>
{
    explicit Part(Shared& shared) : sh(shared) {}
    Shared& sh;
    gui::screens::PluginFreezeView status;
    std::shared_ptr<Take> take;

    bool refuse(std::string_view reason)
    {
        sh.toast(reason);
        return false;
    }

    const gui::screens::PluginFreezeView* view()
    {
        const auto& t = sh.project().scenes[sh.scene()].tracks[sh.track()];
        status = {};
        status.state = t.isFrozen() && ! t.plugin.frozen->audio.file                    ? State::Missing
                       : t.isFrozen()                                                   ? State::Frozen
                       : take && take->scene == sh.scene() && take->track == sh.track() ? State::Printing
                       : t.plugin.id.empty()                                            ? State::Empty
                                                                                        : State::Ready;
        if (t.isFrozen())
        {
            status.start = t.plugin.frozen->start[sh.pattern()];
            status.length = t.plugin.frozen->length[sh.pattern()];
        }
        return &status;
    }

    bool toggle(const gui::UiCommand& c)
    {
        if (c.a < 0 || c.a >= base::kScenes || c.b < 0 || c.b >= base::kTracks || c.c < 0 || c.c >= base::kPatterns)
            return false;
        const auto& t = sh.project().scenes[c.a].tracks[c.b];
        if (t.type != model::TrackType::Plugin)
            return false;
        if (take)
        {
            if (take->scene != c.a || take->track != c.b)
                return refuse("Another track is freezing");
            take.reset();
            sh.toast("Freeze cancelled");
            return true;
        }
        auto* host = sh.ctx.plugins;
        if (t.isFrozen() && ! t.plugin.frozen->audio.file)
            return relink(c.a, c.b);
        if (! host || ! sh.ctx.samples || t.plugin.id.empty())
            return refuse("No instrument available");
        if (t.isFrozen()) // the host's instrument check says why it refuses, or what it could not restore
            return sh.bus().execute(domain::plugins::setFrozenLoop(c.a, c.b, {}));
        if (t.plugin.bypass)
            return refuse("Enable the instrument before freezing");
        if (const auto why = domain::scenes::freezeRefusal(sh.project().scenes[c.a], c.b, sh.maxSteps()); ! why.empty())
            return refuse(why);
        try
        {
            auto job = std::make_shared<Take>();
            auto state = host->freezeState(c.a, c.b, &job->plugins);
            if (! state)
                return refuse(state.error().message);
            job->instrument = host->tracks().stateMark(c.a, c.b);
            job->project = std::make_unique<model::Project>(sh.project());
            job->maxSteps = sh.maxSteps();
            model::capLengths(*job->project, job->maxSteps);
            job->scene = c.a;
            job->track = c.b;
            job->projectTempo = playsAtProjectTempo(sh.ctx.settings, sh.project(), c.a);
            job->clip.tempo = rd::printTempo(*job->project, c.a, job->projectTempo);
            job->clip.padPattern = c.c;
            job->generation = sh.bus().generation();
            job->sceneRevision = sh.bus().sceneRevisions()[c.a].scene;
            job->history = sh.bus().history().mark();
            take = std::move(job);
        }
        catch (const std::bad_alloc&)
        {
            return refuse("Not enough memory to freeze");
        }
        sh.toast("Recording instrument loops");
        return true;
    }

    void fail(std::string_view why)
    {
        take.reset();
        sh.toast(why);
    }

    // MISSING WAV: the recording has no working copy. The bundle may still hold it (no room for the working copy at
    // OPEN, or the copy went with a cleaned folder), or the autosave copy a restore of unsaved changes came from: it is
    // opened again. A recording neither holds intact is detached (so is one of a project never saved that has no
    // autosave copy); any other failure leaves the reference, so a SAVE keeps the bundle's. With no plug-in host there
    // is no bundle to look in and no instrument to thaw to: the reference stays. A detach thaws the track, so it waits
    // for room under the DSP and active-instrument limits, as choosing the instrument does.
    bool relink(int scene, int track)
    {
        namespace freeze = services::store::freeze;
        const auto& t = sh.project().scenes[scene].tracks[track];
        const auto id = t.plugin.frozen->audio.id;
        const auto* host = sh.ctx.plugins;
        if (host == nullptr)
            return refuse("No instrument available");
        const std::filesystem::path from[] = {host->bundle(), host->autosaveCopy()};
        std::string kept; // a failure that leaves the reference: the recording may still be whole
        for (std::size_t i = 0; i < std::size(from); ++i)
        {
            std::error_code ec;
            if (from[i].empty() || (i > 0 && ! std::filesystem::is_directory(from[i], ec)))
                continue; // no bundle; no autosave copy now
            auto audio = freeze::open(from[i], id);
            if (audio)
            {
                if (! sh.bus().execute(
                        domain::plugins::relinkMissingLoop(sh.project(), scene, track, std::move(audio.value()))))
                    return false;
                sh.toast("Recording reopened");
                return true;
            }
            if (kept.empty() && audio.error().message != freeze::kRecordingLost)
                kept = audio.error().message;
        }
        if (! kept.empty())
            return refuse(kept);
        if (! t.plugin.id.empty())
            if (auto allowed = host->checkSelection(scene, false); ! allowed)
                return refuse(allowed.error().message);
        return sh.bus().execute(domain::plugins::detachMissingLoop(sh.project(), scene, track));
    }

    bool sourceMatches(const Take& j)
    {
        const auto& p = sh.project();
        const auto& now = p.scenes[j.scene];
        const auto& before = j.project->scenes[j.scene];
        const auto& t = now.tracks[j.track];
        const auto& saved = before.tracks[j.track];
        if (j.maxSteps != sh.maxSteps() || j.generation != sh.bus().generation() ||
            t.type != model::TrackType::Plugin || t.plugin != saved.plugin ||
            t.ampEnv.velocitySensitive != saved.ampEnv.velocitySensitive ||
            t.chokeGroup != saved.chokeGroup || now.bpm != before.bpm ||
            p.settings.tempo != j.project->settings.tempo || p.settings.swing != j.project->settings.swing ||
            (p.settings.swing > 0 && p.settings.retriggerSwing != j.project->settings.retriggerSwing) ||
            t.seq != saved.seq || t.midi != saved.midi || t.midiScale != saved.midiScale ||
            t.triggerMode != saved.triggerMode || t.midiFx != saved.midiFx)
            return false;
        // The bus updates this revision synchronously, including undo and redo. A scene edit can affect every
        // pattern through motion, solos or choke peers. With no edit the captured signatures are still current.
        if (sh.bus().sceneRevisions()[j.scene].scene != j.sceneRevision)
            for (int i = 0; i < base::kPatterns; ++i)
                if (domain::scenes::printSignature(now, i, j.track, p.settings.swing, j.maxSteps,
                                                   p.settings.retriggerSwing) != j.signatures[i])
                    return false;
        // The instrument as recorded: nothing changed its state since the start saved it (a plug-in may save other
        // bytes every time), else the same state saved again.
        if (j.instrument && sh.ctx.plugins->tracks().stateCurrent(j.scene, j.track, *j.instrument))
            return true;
        auto state = sh.ctx.plugins->freezeState(j.scene, j.track);
        return state && state.value() == saved.plugin.state;
    }

    void preload(const std::shared_ptr<Take>& j)
    {
        // The pool and the router have independent lifetimes. Only the active request may switch this track.
        sh.ctx.samples->pool().request(
            {*j->clip.audio.file, base::kEngineRate, false},
            [self = weak_from_this(), pending = std::weak_ptr<Take>(j)](auto loaded, const auto&)
            {
                auto part = self.lock();
                auto job = pending.lock();
                if (! part || ! job || part->take != job)
                    return;
                if (! loaded)
                {
                    part->fail(loaded.error().message);
                    return;
                }
                job->ready = true;
                part->frame();
            });
    }

    // Its own undo step: while a recording pass is open, its edits would take the freeze into their step.
    void apply(const std::shared_ptr<Take>& j)
    {
        if (sh.bus().inGroup())
            return;
        if (! sourceMatches(*j))
        {
            fail("Track changed during freeze");
            return;
        }
        if (sh.bus().history().redoSince(j->history)) // a new edit now would drop what that undo can redo
        {
            fail("Freeze cancelled by undo");
            return;
        }
        // A clipboard copied before Freeze has the stored LENGTH and no recording ID. Let the same
        // audio match both the length recorded in 4 BARS and the longer one kept in the project.
        const auto& project = sh.project();
        const auto& scene = project.scenes[j->scene];
        auto& phrases = j->clip.phrases;
        for (int i = 0; i < base::kPatterns; ++i)
        {
            if (scene.patterns[i].length <= j->maxSteps)
                continue;
            auto stored = domain::scenes::printSignature(scene, i, j->track, project.settings.swing,
                                                         base::kStepsPerPattern, project.settings.retriggerSwing);
            if (std::none_of(phrases.begin(), phrases.end(), [&](const auto& p) { return p.signature == stored; }))
                phrases.push_back({std::move(stored), j->clip.start[i], j->clip.length[i]});
        }
        const bool ok = sh.bus().execute(domain::plugins::setFrozenLoop(j->scene, j->track, j->clip));
        take.reset();
        sh.toast(ok ? "Track frozen" : "Could not freeze track");
    }

    void write(const std::shared_ptr<Take>& j)
    {
        using Result = base::Result<model::FreezeAudio>;
        j->loading = true;
        auto result = std::make_shared<Result>(Result::failure("Could not write freeze recording"));
        sh.ctx.samples->workers().run(
            [captures = std::move(j->captures), result]() mutable
            {
                try
                {
                    auto wav = rd::encodePrintWav(std::move(captures));
                    *result = wav ? services::store::freeze::create(wav.value()) : Result(wav.error());
                }
                catch (const std::bad_alloc&)
                {
                    *result = Result::failure("Not enough memory to write freeze recording");
                }
            },
            [self = weak_from_this(), pending = std::weak_ptr<Take>(j), result]
            {
                auto part = self.lock();
                auto job = pending.lock();
                if (! part || ! job || part->take != job)
                    return;
                if (! *result)
                {
                    part->fail(result->error().message);
                    return;
                }
                job->clip.audio = std::move(result->value());
                part->preload(job);
            });
    }

    bool fits(const Take& job, std::size_t nextFrames) const
    {
        const auto& pool = sh.ctx.samples->pool();
        const auto available = pool.limitBytes() - pool.residentBytes() + pool.cachedBytes();
        // Budget for each retained seam as well as both copies of the stereo frames during encoding.
        const auto frames = job.frames + nextFrames;
        const auto seams = (job.captures.size() + 1) * rd::kPrintSeamFrames;
        const auto bytes = (frames * 2 + seams) * 2 * sizeof(float);
        return static_cast<std::int64_t>(bytes) <= available;
    }

    void frame()
    {
        try
        {
            advance();
        }
        catch (const std::bad_alloc&)
        {
            fail("Not enough memory to freeze");
        }
    }

    void advance()
    {
        auto j = take;
        if (! j)
            return;
        if (j->generation != sh.bus().generation())
        {
            take.reset();
            return;
        }
        if (j->loading)
        {
            if (j->ready)
                apply(j);
            return;
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(4);
        const auto& scene = j->project->scenes[j->scene];
        while (! j->render)
        {
            if (j->pattern == base::kPatterns)
            {
                write(j);
                return;
            }
            const int p = j->pattern;
            if (! j->again)
            {
                auto next = domain::scenes::printSignature(scene, p, j->track, j->project->settings.swing,
                                                           base::kStepsPerPattern, j->project->settings.retriggerSwing);
                const auto same = std::find(j->signatures.begin(), j->signatures.end(), next);
                if (same != j->signatures.end())
                {
                    const auto prev = static_cast<std::size_t>(same - j->signatures.begin());
                    j->clip.start[p] = j->clip.start[prev];
                    j->clip.length[p] = j->clip.length[prev];
                    j->signatures.push_back(std::move(next));
                    ++j->pattern;
                    // Shared loops cost a signature check, not a whole UI frame apiece.
                    if (std::chrono::steady_clock::now() >= deadline)
                        return;
                    continue;
                }
                j->signatures.push_back(std::move(next));
                j->gatePasses = printPasses(*j->project, j->scene, p, j->track);
                j->passes = j->gatePasses;
            }
            rd::Job job;
            job.scene = j->scene;
            job.track = j->track;
            job.pattern = p;
            job.source = rd::Source::Track;
            job.instrumentOnly = true;
            job.maxSteps = j->maxSteps;
            job.ignoreSceneBpm = j->projectTempo;
            // One pass more than the print: what rings on after it, as the transport pauses, says whether the print
            // holds every earlier pass's release (passesFor).
            job.repeats = j->passes + 1;
            job.remainder = rd::Remainder::Leave;
            const int steps = std::clamp(scene.patterns[p].length, 1, base::kStepsPerPattern);
            j->passFrames = steps * 15.0 * base::kEngineRate / j->clip.tempo;
            // Reject an oversized take before starting an offline engine. Check again after rendering,
            // since other samples can load while the print is in progress.
            if (! fits(*j, static_cast<std::size_t>(std::llround(j->passFrames))))
            {
                fail("Not enough room for the frozen recording");
                return;
            }
            const auto end = std::llround(j->passes * j->passFrames);
            const auto first = end - std::llround(j->passFrames) - static_cast<std::int64_t>(rd::kPrintSeamFrames);
            job.printWindow = rd::PrintWindow{first, end};
            j->render = std::make_unique<rd::OfflineRender>(*j->project, job, rd::SampleLookup{}, j->plugins);
            if (std::chrono::steady_clock::now() >= deadline)
                return;
        }
        while (j->render->step(8))
            if (std::chrono::steady_clock::now() >= deadline)
                return;
        auto out = j->render->take();
        j->render.reset();
        if (! out.missing.empty())
        {
            fail(out.missing.front());
            return;
        }
        const auto frames = static_cast<std::size_t>(std::llround(j->passFrames));
        if (const int passes = passesFor(j->gatePasses, out.tailFrames, j->passFrames); passes > j->passes)
        {
            j->passes = passes; // a release outlasts the passes rendered: the print is not yet the pattern as it loops
            j->again = true;
            return;
        }
        j->again = false;
        if (! frames || out.left.size() != frames + rd::kPrintSeamFrames || out.right.size() != out.left.size() ||
            ! fits(*j, frames))
        {
            fail("Not enough room for the frozen recording");
            return;
        }
        j->clip.start[j->pattern] = static_cast<int>(j->frames);
        j->clip.length[j->pattern] = static_cast<int>(frames);
        j->clip.phrases.push_back({j->signatures.back(), j->clip.start[j->pattern], static_cast<int>(frames)});
        j->captures.push_back(std::move(out));
        j->frames += frames;
        ++j->pattern;
    }
};
} // namespace

void registerPluginFreeze(UiRouter& r, Shared& sh)
{
    auto part = std::make_shared<Part>(sh);
    r.addCommand("plugin.freeze", [part](const auto& c) { return part->toggle(c); });
    r.addView("plugin.freeze", [part] { return part->view(); });
    r.addFrame([part](double) { part->frame(); });
}
} // namespace app::track
