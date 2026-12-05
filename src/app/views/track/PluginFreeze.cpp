#include "app/PluginHost.h"
#include "app/SampleHost.h"
#include "app/views/track/TrackShared.h"
#include "domain/Arrangement.h"
#include "domain/PluginState.h"
#include "domain/Render.h"
#include "domain/SceneOps.h"
#include "edit/CommandBus.h"
#include "gui/screens/plugin/PluginFreezeView.h"
#include "services/store/FreezeFiles.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <iterator>
#include <limits>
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
    std::unique_ptr<rd::OfflineRender> render;
    std::vector<float> left, right;
    std::vector<int> onsets;
    std::size_t hit = 0;
    int passStart = 0, passes = 2;
    bool again = false; // the pattern is being recorded again with more passes
    bool loading = false;
    bool ready = false; // written and loaded; waits for an open undo group (a recording pass) to end
};

// The pass printed is the last of several, so that it sounds as the pattern does looping: notes started in earlier
// passes and still held (a short pattern with a long gate builds up overlapping voices), plus up to one more pass of
// their release, are already playing on its downbeat. Two passes when no gate reaches past the pattern's end. A
// release longer than that is found when the notes are recorded one by one (passesFor), and the pattern recorded again.
int printPasses(const model::Project& p, int scene, int pattern, int track)
{
    const auto& sc = p.scenes[static_cast<std::size_t>(scene)];
    const auto& pat = sc.patterns[static_cast<std::size_t>(pattern)];
    const auto& t = sc.tracks[static_cast<std::size_t>(track)];
    const int len = std::clamp(pat.length, 1, base::kStepsPerPattern);
    const double swing = std::clamp(p.settings.swing, 0, 75) / 100.0; // lint-ok: SWING 0–75 % of a step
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
        const double late = ((s & 1) != 0 ? swing : 0.0) + std::max(0, offset) / 24.0; // lint-ok: 1/24 step units
        end = std::max(end, s + late + std::clamp(gate, 0.25, 64.0)); // lint-ok: MIDI LENGTH 0.25–64 steps
    }
    return std::max(2, static_cast<int>(std::ceil(end / len - 1e-9)) + 1);
}

// The passes the print needs so that each note's whole recording, release and tail included, from every earlier pass
// is in its last one.
int passesFor(const model::FrozenPhrase& phrase)
{
    int passes = 0;
    if (phrase.length > 0)
        for (const auto& hit : phrase.hits)
            passes = std::max(
                passes, static_cast<int>((static_cast<std::int64_t>(hit.offset) + hit.length + phrase.length - 1) /
                                         phrase.length));
    return passes;
}

// Use the last pass so releases and delay from the preceding passes are present on the downbeat.
// Blend the last millisecond into the actual audio immediately preceding that downbeat.
void appendPass(std::vector<float>& dest, const std::vector<float>& twoPasses, std::size_t frames)
{
    const auto begin = twoPasses.size() - frames;
    dest.insert(dest.end(), twoPasses.begin() + static_cast<std::ptrdiff_t>(begin), twoPasses.end());
    const auto fade = std::min({static_cast<std::size_t>(base::kEngineRate / 1000), begin, frames});
    for (std::size_t i = 0; i < fade; ++i)
    {
        auto& end = dest[dest.size() - fade + i];
        end = std::lerp(end, twoPasses[begin - fade + i], static_cast<float>(i + 1) / static_cast<float>(fade));
    }
}

// A held note's sustain loop, [release - loop, release): the stretch whose lead-in best matches the audio leading
// into the recorded Off, so the read head can jump back from there without a step in the waveform. It lies in the
// second half of the gate, past most attacks. A tie goes to the longer loop. 0 = the gate is too short for one.
int sustainLoop(const float* l, const float* r, int release)
{
    constexpr int kWindow = 512, kMaxLoop = 8192, kMinLoop = 2 * model::kFrozenFadeFrames, kCoarse = 4;
    const int maxLoop = std::min({kMaxLoop, release / 2, release - kWindow});
    if (maxLoop < kMinLoop)
        return 0;
    const auto score = [&](int loop, int stride)
    {
        double diff = 0.0, energy = 1e-12;
        for (int i = 0; i < kWindow; i += stride)
        {
            const int a = release - kWindow + i, b = a - loop;
            const double la = l[a], ra = r[a], lb = l[b], rb = r[b];
            diff += (la - lb) * (la - lb) + (ra - rb) * (ra - rb);
            energy += la * la + ra * ra + lb * lb + rb * rb;
        }
        return diff / energy;
    };
    const auto pick = [&](int from, int to, int step, int stride)
    {
        int best = from;
        double bestScore = 1e300;
        for (int loop = from; loop <= to; loop += step)
            if (const double s = score(loop, stride); s <= bestScore + 1e-3) // later (longer) wins a near tie
            {
                bestScore = std::min(bestScore, s);
                best = loop;
            }
        return best;
    };
    const int coarse = pick(kMinLoop, maxLoop, kCoarse, kCoarse);
    return pick(std::max(kMinLoop, coarse - kCoarse), std::min(maxLoop, coarse + kCoarse), 1, 1);
}

// Whether the instrument plays one voice at a time. At every onset where an earlier note's own recording is still
// sounding, the printed mix is compared with the new note alone and with the notes summed; the closer one votes.
// Overlaps the mix cannot decide (shared effects, quiet tails, a choke) do not vote. The note recordings carry no
// chokes, so a note a recorded choke ended does not count as sounding, and no window reaches past a choke.
bool monophonic(const std::vector<model::FrozenPhrase>& phrases, const std::vector<float>& left,
                const std::vector<float>& right)
{
    constexpr int kWindow = 2048, kMinWindow = 64;
    int cut = 0, sum = 0;
    for (const auto& phrase : phrases)
    {
        const int length = phrase.length;
        const auto& hits = phrase.hits;
        const auto& chokes = phrase.chokes; // ascending; they repeat with the loop
        if (length <= 0 || static_cast<std::size_t>(phrase.start) + length > left.size())
            continue;
        for (std::size_t k = 0; k < hits.size(); ++k)
        {
            const auto& hit = hits[k];
            int end = std::min(hit.offset + kWindow, length);
            for (std::size_t n = k + 1; n < hits.size(); ++n)
                if (hits[n].offset > hit.offset)
                {
                    end = std::min(end, hits[n].offset);
                    break;
                }
            const auto after = std::upper_bound(chokes.begin(), chokes.end(), hit.offset);
            if (after != chokes.end())
                end = std::min(end, *after);
            const long lastChoke = after != chokes.begin() ? *(after - 1)
                                   : chokes.empty()        ? std::numeric_limits<long>::min()
                                                           : static_cast<long>(chokes.back()) - length;
            if (end - hit.offset < kMinWindow)
                continue;
            // Every earlier onset of the looping pattern (this pass or an earlier one) still sounding here.
            std::vector<std::pair<const model::FrozenHit*, long>> sounding;
            for (const auto& other : hits)
                for (long onset = other.offset; onset + other.length > hit.offset && onset >= lastChoke;
                     onset -= length)
                    if (onset < hit.offset)
                        sounding.emplace_back(&other, onset);
            if (sounding.empty())
                continue;
            const auto sample = [](const std::vector<float>& ch, const model::FrozenHit& h, long age) {
                return age >= 0 && age < h.length ? static_cast<double>(ch[static_cast<std::size_t>(h.start + age)])
                                                  : 0.0;
            };
            double eSum = 0.0, eCut = 0.0, eOthers = 0.0, eMix = 0.0;
            for (int t = hit.offset; t < end; ++t)
            {
                double ol = 0.0, orr = 0.0;
                for (const auto& [other, onset] : sounding)
                {
                    ol += sample(left, *other, t - onset);
                    orr += sample(right, *other, t - onset);
                }
                const double ml = left[static_cast<std::size_t>(phrase.start + t)];
                const double mr = right[static_cast<std::size_t>(phrase.start + t)];
                const double kl = sample(left, hit, t - hit.offset), kr = sample(right, hit, t - hit.offset);
                eSum += (ml - kl - ol) * (ml - kl - ol) + (mr - kr - orr) * (mr - kr - orr);
                eCut += (ml - kl) * (ml - kl) + (mr - kr) * (mr - kr);
                eOthers += ol * ol + orr * orr;
                eMix += ml * ml + mr * mr;
            }
            if (eOthers < 0.01 * (eMix + 1e-12))
                continue;
            if (eCut < 0.25 * eSum)
                ++cut;
            else if (eSum < 0.25 * eCut)
                ++sum;
        }
    }
    return cut > sum;
}

void analyseNotes(std::vector<model::FrozenPhrase>& phrases, const std::vector<float>& left,
                  const std::vector<float>& right)
{
    const bool mono = monophonic(phrases, left, right);
    for (auto& phrase : phrases)
        for (auto& hit : phrase.hits)
        {
            hit.cuts = mono;
            if (hit.release > 0 && hit.release <= hit.length &&
                static_cast<std::size_t>(hit.start) + hit.length <= left.size())
                hit.loop = sustainLoop(left.data() + hit.start, right.data() + hit.start, hit.release);
        }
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
        if (const auto why = domain::scenes::freezeRefusal(sh.project().scenes[c.a], c.b); ! why.empty())
            return refuse(why);
        auto job = std::make_shared<Take>();
        auto state = host->freezeState(c.a, c.b, &job->plugins);
        if (! state)
            return refuse(state.error().message);
        job->instrument = host->tracks().stateMark(c.a, c.b);
        job->project = std::make_unique<model::Project>(sh.project());
        job->scene = c.a;
        job->track = c.b;
        const auto& scene = job->project->scenes[c.a];
        job->clip.tempo =
            scene.bpm && *scene.bpm >= domain::arrangement::kMinBpm ? *scene.bpm : job->project->settings.tempo;
        job->clip.padPattern = c.c;
        job->generation = sh.bus().generation();
        job->history = sh.bus().history().mark();
        take = std::move(job);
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
        if (j.generation != sh.bus().generation() || t.type != model::TrackType::Plugin || t.plugin != saved.plugin ||
            t.chokeGroup != saved.chokeGroup || now.bpm != before.bpm ||
            p.settings.tempo != j.project->settings.tempo || p.settings.swing != j.project->settings.swing ||
            t.seq != saved.seq || t.midi != saved.midi || t.midiScale != saved.midiScale ||
            t.triggerMode != saved.triggerMode || t.midiFx != saved.midiFx)
            return false;
        for (int i = 0; i < base::kPatterns; ++i)
            if (domain::scenes::printSignature(now, i, j.track) != j.signatures[i])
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
        const bool ok = sh.bus().execute(domain::plugins::setFrozenLoop(j->scene, j->track, j->clip));
        take.reset();
        sh.toast(ok ? "Track frozen" : "Could not freeze track");
    }

    void write(const std::shared_ptr<Take>& j)
    {
        using Result = base::Result<model::FreezeAudio>;
        j->loading = true;
        auto result = std::make_shared<Result>(Result::failure("Could not write freeze recording"));
        auto phrases = std::make_shared<std::vector<model::FrozenPhrase>>(std::move(j->clip.phrases));
        sh.ctx.samples->workers().run(
            [left = std::move(j->left), right = std::move(j->right), result, phrases]
            {
                try
                {
                    analyseNotes(*phrases, left, right);
                    double peak = 0;
                    *result =
                        services::store::freeze::create(rd::encodeWav(left, right, base::kEngineRate, 32, false, peak));
                }
                catch (const std::bad_alloc&)
                {
                    *result = Result::failure("Not enough memory to write freeze recording");
                }
            },
            [self = weak_from_this(), pending = std::weak_ptr<Take>(j), result, phrases]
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
                job->clip.phrases = std::move(*phrases);
                job->clip.audio = std::move(result->value());
                part->preload(job);
            });
    }

    void frame()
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
        if (j->pattern == base::kPatterns)
        {
            write(j);
            return;
        }
        const auto& scene = j->project->scenes[j->scene];
        if (! j->render)
        {
            const int p = j->pattern;
            if (j->onsets.empty() && ! j->again)
            {
                auto next = domain::scenes::printSignature(scene, p, j->track);
                const auto same = std::find(j->signatures.begin(), j->signatures.end(), next);
                if (same != j->signatures.end())
                {
                    const auto prev = static_cast<std::size_t>(same - j->signatures.begin());
                    j->clip.start[p] = j->clip.start[prev];
                    j->clip.length[p] = j->clip.length[prev];
                    j->signatures.push_back(std::move(next));
                    ++j->pattern;
                    return;
                }
                j->signatures.push_back(std::move(next));
                j->passes = printPasses(*j->project, j->scene, p, j->track);
            }
            rd::Job job;
            job.scene = j->scene;
            job.track = j->track;
            job.pattern = p;
            job.source = rd::Source::Track;
            job.instrumentOnly = true;
            job.repeats = j->passes; // each note's own render repeats the same timeline up to its onset
            if (! j->onsets.empty())
                job.isolatedOnset = j->onsets[j->hit];
            j->render = std::make_unique<rd::OfflineRender>(*j->project, job, rd::SampleLookup{}, j->plugins);
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(4);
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
        auto& pool = sh.ctx.samples->pool();
        const auto available = pool.limitBytes() - pool.residentBytes() + pool.cachedBytes();
        // The take's buffers once they hold `frames`, twice: write() encodes the WAV (32-bit float, the same size)
        // while it still holds them, and the pool then loads the file.
        const auto fits = [available](std::size_t frames)
        { return static_cast<std::int64_t>(frames * 2 * sizeof(float)) * 2 <= available; };
        if (! j->onsets.empty())
        {
            const int onset = j->onsets[j->hit];
            auto end = static_cast<int>(out.left.size());
            if (out.releaseFrame < onset || end <= 0)
            {
                fail("Could not capture the instrument note");
                return;
            }
            while (end > 0 && out.left[end - 1] == 0 && out.right[end - 1] == 0)
                --end;
            const int length = end;
            auto& phrase = j->clip.phrases.back();
            model::FrozenHit hit{std::max(0, onset - j->passStart), static_cast<int>(j->left.size()), length,
                                 out.releaseFrame - onset};
            const auto same = std::find_if(
                phrase.hits.begin(), phrase.hits.end(),
                [&](const auto& h)
                {
                    return h.length == length &&
                           std::equal(out.left.begin(), out.left.begin() + end, j->left.begin() + h.start) &&
                           std::equal(out.right.begin(), out.right.begin() + end, j->right.begin() + h.start);
                });
            if (same != phrase.hits.end())
                hit.start = same->start;
            else
            {
                if (! fits(j->left.size() + static_cast<std::size_t>(length)))
                {
                    fail("Not enough room for the frozen notes");
                    return;
                }
                j->left.insert(j->left.end(), out.left.begin(), out.left.begin() + end);
                j->right.insert(j->right.end(), out.right.begin(), out.right.begin() + end);
            }
            phrase.hits.push_back(hit);
            if (++j->hit == j->onsets.size())
            {
                j->onsets.clear();
                j->again = false;
                if (const int passes = passesFor(phrase); passes > j->passes)
                {
                    // A release outlasts the passes rendered, so the last one is not yet the pattern as it loops.
                    j->left.resize(static_cast<std::size_t>(phrase.start));
                    j->right.resize(static_cast<std::size_t>(phrase.start));
                    j->clip.phrases.pop_back();
                    j->passes = passes;
                    j->again = true;
                    return;
                }
                ++j->pattern;
            }
            return;
        }
        const auto frames = static_cast<std::size_t>(
            std::llround(out.sixteenths / j->passes * 15.0 * out.sampleRate / j->clip.tempo)); // one pass
        if (! frames || frames > out.left.size() || frames > out.right.size() || ! fits(j->left.size() + frames))
        {
            fail("Not enough room for the frozen recording");
            return;
        }
        j->clip.start[j->pattern] = static_cast<int>(j->left.size());
        j->clip.length[j->pattern] = static_cast<int>(frames);
        j->clip.phrases.push_back({j->signatures.back(), j->clip.start[j->pattern], static_cast<int>(frames)});
        appendPass(j->left, out.left, frames);
        appendPass(j->right, out.right, frames);
        j->passStart = static_cast<int>(out.left.size() - frames);
        for (int at : out.chokes)
            if (at >= j->passStart - 1 && at < static_cast<int>(out.left.size()))
                j->clip.phrases.back().chokes.push_back(std::max(0, at - j->passStart));
        for (int at : out.onsets)
            if (at >= j->passStart - 1 && at < static_cast<int>(out.left.size()))
                j->onsets.push_back(at);
        j->hit = 0;
        if (j->onsets.empty())
            ++j->pattern;
    }
};
} // namespace

void registerPluginFreeze(UiRouter& r, Shared& sh)
{
    auto part = std::make_shared<Part>(sh);
    r.addCommand("plugin.freeze", [part](const auto& c) { return part->toggle(c); });
    r.addView("plugin.freeze", [part] { return part->view(); });
    r.addFrame(
        [part](double)
        {
            try
            {
                part->frame();
            }
            catch (const std::bad_alloc&)
            {
                part->fail("Not enough memory to freeze");
            }
        });
}
} // namespace app::track
