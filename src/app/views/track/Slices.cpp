// SLICE (setslice/Commands.md): view "slices" — the selected track's slice grid in the current scene resolved
// against the buffer it plays (domain/SliceEdits slicePoints) — and its commands: slice.cut, slice.delete, slice.place
// (a dragged line, one undo step a drag), slice.move (a knob), slice.snapAll, slice.area, slice.setCount (GRID SLICE's
// choice: a = track, b = 1 … 64; the popup asks before anything is lost), slice.setReverse / setPitch / setLevel /
// resetSound / soundToAll (a slice's own sound), slice.play (the slice under a finger, as its SLICE pad plays it),
// slice.toPad / slice.toPads (a copy of a slice, or of each from one on, on other tracks, sharing the sample in
// memory), slice.process (the cuts in CHOP's file editor), slice.auto / slice.autoApply with the view "slice.auto" (the
// cuts at the hits, shown before they are made), and
// the wave screens' wave.audition / wave.loop / wave.region / wave.stop (a stretch of a track's sample through the
// preview voice: once, looped, its edges moved while it sounds) and wave.undo / wave.redo, which say what they undid.
// The engine's slice map follows through the sample hook (app/SampleHost installSlices).
#include "app/views/track/TrackShared.h"

#include "app/SampleHost.h"
#include "base/ZeroCrossing.h"
#include "app/views/system/Chop.h"
#include "domain/SampleEdits.h"
#include "domain/SliceEdits.h"
#include "domain/StepEdits.h"
#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "gui/screens/setslice/SliceView.h"
#include "model/Project.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace app::track
{
namespace
{
struct SlicesPart : std::enable_shared_from_this<SlicesPart>
{
    explicit SlicesPart(Shared& s) : sh(s) {}
    Shared& sh;
    gui::screens::SliceView view;
    std::array<std::int64_t, domain::slice::kMaxSlices> starts {};
    model::SliceSettings viewedSettings;
    std::int64_t viewedFrames = -1;
    // The slice each track's pads played last, for the open project (hitGeneration).
    struct Hit
    {
        std::uint64_t serial = 0; // 0 = none
        int slice = -1;
        bool deck = false;
    };
    std::array<std::array<Hit, base::kTracks>, base::kScenes> hits {};
    std::uint64_t hitSerial = 0, hitGeneration = 0;
    std::array<gui::screens::SlicePad, base::kTracks> pads {};
    std::array<std::string, base::kTracks> padSamples {};
    std::array<std::uint64_t, 3> padsRead {}; // the document (never 0), its state and the scene `pads` were read from
    struct Scan;
    gui::screens::AutoSliceView autoView;
    std::shared_ptr<Scan> found; // the cuts AUTO SLICE shows, null = none yet

    const auto& sceneTracks() const noexcept
    {
        return sh.project().scenes[static_cast<std::size_t>(sh.scene())].tracks;
    }
    const model::SliceSettings& settings(int track) const noexcept
    {
        return sceneTracks()[static_cast<std::size_t>(track & (base::kTracks - 1))].slices;
    }

    // What the sixteen pads play. The view is asked for every frame: read again only after an edit or in another scene.
    void fillPads()
    {
        const std::array<std::uint64_t, 3> now {sh.bus().generation() + 1, sh.bus().history().state(),
                                                static_cast<std::uint64_t>(sh.scene())};
        if (padsRead == now)
            return;
        padsRead = now;
        for (std::size_t i = 0; i < pads.size(); ++i)
        {
            const auto& track = sceneTracks()[i];
            const bool sample = track.type == model::TrackType::Sample;
            const auto* ref = sample ? sh.project().sample(track.playback.sample) : nullptr;
            padSamples[i].clear();
            if (ref != nullptr)
                padSamples[i] = ! ref->name.empty() ? ref->name : std::filesystem::path(ref->path).filename().string();
            pads[i] = {static_cast<int>(track.type), sample && track.playback.sample.empty(), padSamples[i]};
        }
    }

    std::int64_t frames(int track) const noexcept
    {
        const auto* b = sh.buffer(track);
        return b != nullptr ? b->frames : 0;
    }

    Hit& hitOf(int scene, int track) noexcept
    {
        if (hitGeneration != sh.bus().generation())
        {
            hits = {};
            hitGeneration = sh.bus().generation();
        }
        return hits[static_cast<std::size_t>(scene)][static_cast<std::size_t>(track)];
    }

    const gui::screens::SliceView* fill()
    {
        fillPads();
        const auto scene = view.scene = padsRead[0] * base::kScenes + padsRead[2];
        const int t = sh.track();
        const auto& s = settings(t);
        const auto n = frames(t);
        auto& hit = hitOf(sh.scene(), t);
        const bool deck = sceneTracks()[static_cast<std::size_t>(t)].type == model::TrackType::Deck;
        if (hit.deck != deck)
            hit = {++hitSerial, -1, deck};
        const bool loading = sh.ctx.samples != nullptr &&
                             sh.ctx.samples->tracks().loading(base::SceneIndex {sh.scene()}, base::TrackIndex {t});
        // SLICE and the panel lamps share this view. Leave a steady grid alone between frames.
        if (viewedFrames == n && view.hitSerial == hit.serial && view.loading == loading && viewedSettings == s)
            return &view;
        viewedFrames = n;
        viewedSettings = s;
        const auto pts = domain::slice::slicePoints(s, n);
        view = {};
        view.scene = scene;
        view.gridCount = domain::slice::gridCountOf(s);
        view.customPoints = s.gridStart != 0;
        view.hitSerial = hit.serial;
        view.loading = loading;
        if (hit.slice < (deck ? base::kPads : pts.count))
            view.lastPadSlice = hit.slice;
        for (int i = 0; i < pts.count; ++i)
        {
            const auto& p = pts.point[static_cast<std::size_t>(i)];
            starts[static_cast<std::size_t>(i)] = p.frame;
            view.colours[static_cast<std::size_t>(i)] = static_cast<std::int8_t>(domain::slice::sliceColour(s, i));
            if (domain::slice::colourOverride(s, i) >= 0)
                view.colourOverrides |= std::uint64_t {1} << i;
            const auto sound = domain::slice::sliceSound(s, i);
            view.pitchCents[static_cast<std::size_t>(i)] = static_cast<std::int16_t>(sound.pitchCents);
            view.levelTenths[static_cast<std::size_t>(i)] = static_cast<std::int16_t>(sound.levelTenths);
            view.reversed |= std::uint64_t {sound.reverse} << i;
            view.sounds |= std::uint64_t {sound != model::SliceSound {}} << i;
            if (p.grid < 0 || p.moved)
            {
                view.edited |= std::uint64_t {1} << i;
                view.customPoints = true;
            }
        }
        view.starts = {starts.data(), static_cast<std::size_t>(pts.count)};
        view.canAdd = domain::slice::canAdd(s, n);
        const auto area = domain::slice::padArea(s, pts.count > 0 ? pts.count : view.gridCount);
        view.area = area.position;
        view.lastArea = area.last;
        view.areaStride = area.stride;
        view.pads = pads;
        return &view;
    }

    bool selectPad(int pad)
    {
        if (pad < 0 || pad >= base::kPads)
            return false;
        if (sceneTracks()[static_cast<std::size_t>(sh.track())].type == model::TrackType::Deck)
        {
            hitOf(sh.scene(), sh.track()) = {++hitSerial, pad, true};
            giveToHeldSteps(pad);
            return true;
        }
        const auto* v = fill();
        const int index = v->area * v->areaStride + pad;
        if (static_cast<std::size_t>(index) >= v->starts.size())
        {
            if (sh.ctx.host != nullptr) // no slice on this pad: the held steps stay as they are
                sh.ctx.host->state().markStepKeysEdited();
            return false;
        }
        hitOf(sh.scene(), sh.track()) = {++hitSerial, index};
        giveToHeldSteps(index);
        return true;
    }

    // A pad hit under held steps puts its slice on them, and their release no longer toggles them.
    void giveToHeldSteps(int slice)
    {
        if (sh.ctx.host == nullptr)
            return;
        auto& state = sh.ctx.host->state();
        const auto steps = state.heldPatternSteps();
        if (steps.none())
            return;
        state.markStepKeysEdited();
        if (state.heldStepsMoved()) // the pattern changed under the hold
            sh.toast("Release step to change target");
        else
            domain::setStepSlice(sh.bus(), {sh.scene(), sh.pattern(), sh.track()}, steps, slice);
    }

    bool move(const gui::UiCommand& c)
    {
        const int t = c.a & (base::kTracks - 1);
        return domain::slice::movePoint(sh.bus(), sh.scene(), t, c.b, c.c, frames(t));
    }

    bool zeroSnap() const
    {
        return sh.ctx.host != nullptr && sh.ctx.host->values().get("wave.zeroSnap", 0) >= 0.5f;
    }

    // A dragged line, let go: its own undo step, whatever was moved within the last second.
    bool place(const gui::UiCommand& c)
    {
        sh.bus().history().seal();
        const bool moved = move(c);
        sh.bus().history().seal();
        return moved;
    }

    bool cut(const gui::UiCommand& c)
    {
        const int t = c.a & (base::kTracks - 1);
        return domain::slice::addPoint(sh.bus(), sh.scene(), t, c.b, frames(t));
    }

    bool snapAll(int track)
    {
        const auto* b = sh.buffer(track);
        if (b == nullptr)
            return false;
        const bool moved = domain::slice::snapToZero(sh.bus(), sh.scene(), track, *b);
        sh.toast(moved ? "Every cut is on a zero crossing" : "No nearer zero crossings for the cuts");
        return moved;
    }

    // A slice under the finger, as its SLICE pad plays it: the track's voice, effects and envelope, and the slice's own
    // sound. Never recorded. A LOOP and WAVE, which have no end of their own, stop with the finger in ONE SHOT too.
    bool play(const gui::UiCommand& c)
    {
        sh.touchNote.release();
        if (c.c == 0)
            return true;
        const int t = c.a & (base::kTracks - 1);
        const auto& track = sceneTracks()[static_cast<std::size_t>(t)];
        if (t != sh.track() || track.type != model::TrackType::Sample || c.b < 0 ||
            c.b >= domain::slice::slicePoints(track.slices, frames(t)).count)
            return false;
        return sh.touchNote.press({.velocity = 127,
                                   .auditionSlice = static_cast<std::int8_t>(c.b),
                                   .auditionHeld = track.playback.loop || track.playback.stretch == model::StretchMode::Wave});
    }

    static std::string padText(int track0) { return std::to_string(track0 + 1); }

    // What the pads have now, from `slice` on. A LEVEL with no room in their AMP ENVELOPE is left to the user.
    void sayCopied(int track, int slice, std::span<const domain::RegionSend> sends)
    {
        const auto left = std::ranges::count_if(sends, [&](const auto& s) {
            return ! domain::levelFits(sh.project(), sh.scene(), track, s.track, s.sound->levelTenths);
        });
        const bool one = sends.size() == 1;
        std::string text = one ? "A copy of slice " + std::to_string(slice + 1) + " is on pad " + padText(sends.front().track)
                               : "Copies of " + std::to_string(sends.size()) + " slices are on their pads";
        if (left > 0)
            text += ". Set LEVEL on " + (one ? std::string("that track") : std::to_string(left) + " of them");
        sh.toast(text);
    }

    bool toPad(int track, int slice, int pad)
    {
        const auto pts = domain::slice::slicePoints(settings(track), frames(track));
        if (slice < 0 || slice >= pts.count)
            return false;
        const domain::RegionSend send {pad, pts.start(slice), pts.end(slice) - pts.start(slice),
                                       domain::slice::sliceSound(settings(track), slice)};
        if (! domain::sendRegions(sh.bus(), sh.scene(), track, {&send, 1}, "SLICE TO PAD"))
        {
            sh.toast("Pad " + padText(pad) + " cannot take this slice");
            return false;
        }
        sayCopied(track, slice, {&send, 1});
        return true;
    }

    // The slices from `slice` on, one a pad from `pad` up: the source's own pad and pads that are no SAMPLE track are
    // passed over. Asked first when a pad among them has a sample already.
    bool toPads(int track, int slice, int pad)
    {
        const auto pts = domain::slice::slicePoints(settings(track), frames(track));
        const auto& tracks = sceneTracks();
        std::vector<domain::RegionSend> sends;
        for (int t = std::max(0, pad), i = std::max(0, slice); t < base::kTracks && i < pts.count; ++t)
            if (t != track && tracks[static_cast<std::size_t>(t)].type == model::TrackType::Sample)
            {
                sends.push_back({t, pts.start(i), pts.end(i) - pts.start(i), domain::slice::sliceSound(settings(track), i)});
                ++i;
            }
        if (sends.empty())
            return false;
        const auto send = [weak = weak_from_this(), sends, track, slice, scene = sh.scene(), generation = sh.bus().generation()] {
            const auto part = weak.lock();
            if (! part || part->sh.bus().generation() != generation ||
                ! domain::sendRegions(part->sh.bus(), scene, track, sends, "SLICES TO PADS"))
                return false;
            part->sayCopied(track, slice, sends);
            return true;
        };
        const auto taken = std::ranges::count_if(sends, [&](const auto& s) {
            return ! tracks[static_cast<std::size_t>(s.track)].playback.sample.empty();
        });
        if (taken == 0 || sh.ctx.host == nullptr)
            return send();
        gui::MessageRequest request;
        request.icon = gui::glyph::Kind::Caution;
        request.title = "COPY ACROSS THE PADS";
        request.lines = {"Put copies of slices " + std::to_string(slice + 1) + " to " + std::to_string(slice + static_cast<int>(sends.size())) +
                             " on pads " + padText(sends.front().track) + " to " + padText(sends.back().track) + "?",
                         taken == 1 ? "One of them has a sample, which is replaced. UNDO brings it back."
                                    : std::to_string(taken) + " of them have a sample, which is replaced. UNDO brings them back."};
        request.buttons = {{"CANCEL"}, {"REPLACE", gui::ButtonStyle::Destructive}};
        request.defaultButton = 0;
        request.onResult = [send](int button) {
            if (button == 1)
                send();
        };
        sh.ctx.host->showMessage(std::move(request));
        return true;
    }

    // The track's slices in CHOP's file editor, each with its own sound, open on the selected one.
    bool process(int track, int slice)
    {
        const auto* b = sh.buffer(track);
        if (b == nullptr || b->frames <= 0 || sh.ctx.samples == nullptr || ! sh.ctx.openChopAt)
            return false;
        const auto pts = domain::slice::slicePoints(settings(track), b->frames);
        AppContext::ChopCuts cuts({});
        for (int i = 0; i < pts.count; ++i)
        {
            cuts.starts.push_back(static_cast<double>(pts.start(i)) / static_cast<double>(b->frames));
            cuts.sounds.push_back(domain::slice::sliceSound(settings(track), i));
        }
        cuts.selected = slice;
        return sh.ctx.openChopAt(sh.ctx.samples->tracks().file(base::SceneIndex {sh.scene()}, base::TrackIndex {track}),
                                 std::move(cuts));
    }

    // Frames [from, to) of a track's sample through the preview voice: the raw audio, so an edge that clicks is heard.
    // Nothing is copied: the voice plays the sample in memory, and `restart` false moves the edges while it sounds.
    bool audition(const gui::UiCommand& c, bool loop, bool restart = true)
    {
        const int track = c.a & (base::kTracks - 1);
        if (sh.ctx.samples == nullptr || (! restart && sh.auditionTrack != track))
            return false;
        const auto* buffer = sh.buffer(track);
        if (buffer == nullptr || buffer->frames <= 0)
            return false;
        const base::SceneIndex scene {sh.scene()};
        if (! sh.ctx.samples->preview().audition(sh.ctx.samples->tracks().path(scene, base::TrackIndex {track}), buffer, c.b,
                                                 c.c, loop, restart))
            return false;
        sh.auditionTrack = track;
        sh.auditionBuffer = buffer;
        sh.auditionLoop = loop;
        return true;
    }

    bool stopAudition()
    {
        sh.auditionTrack = -1;
        sh.auditionBuffer = nullptr;
        sh.auditionLoop = false;
        if (sh.ctx.samples != nullptr)
            sh.ctx.samples->preview().stop();
        return true;
    }

    // The wave screens' UNDO key: it undoes the project's last edit, so it says which one that was.
    bool undo(bool again)
    {
        auto& bus = sh.bus();
        const std::string what(again ? bus.redoLabel() : bus.undoLabel());
        if (again ? ! bus.canRedo() : ! bus.canUndo())
        {
            sh.toast(again ? "Nothing to redo" : "Nothing to undo");
            return false;
        }
        const bool done = again ? bus.redo() : bus.undo();
        if (done) // refused: the guard has said why
            sh.toast((again ? "REDO: " : "UNDO: ") + (what.empty() ? std::string("EDIT") : what));
        return done;
    }

    // ---- AUTO SLICE (popup slice.auto): the cuts it would make, and APPLY. One scan runs at a time; a SENSITIVITY
    // turned meanwhile is scanned next.
    struct Scan
    {
        services::library::SampleHandle sample; // held while the scan reads it
        const dsp::SampleBuffer* buffer = nullptr;
        std::uint64_t content = 0;
        std::int64_t frames = 0;
        model::SliceSettings before; // the slices they are to replace
        int scene = 0, track = 0, sensitivity = 0;
        std::uint64_t generation = 0;
        std::int64_t reach = 0; // how far ZERO SNAP may have moved a cut that stays
        std::vector<std::int64_t> cuts;
    };

    bool autoSlice(int track, int sensitivity)
    {
        if (sensitivity > 0)
            autoView.sensitivity = std::clamp(sensitivity, 1, 100);
        const auto* buffer = sh.buffer(track);
        if (buffer == nullptr || buffer->frames <= 0 || sh.ctx.samples == nullptr)
            return false;
        if (found != nullptr && ! isTarget(*found)) // of another track, or of cuts that have changed since
            found.reset();
        ++autoView.serial;
        if (std::exchange(autoView.busy, true))
            return true; // the running scan starts the next one
        scan(track);
        return true;
    }

    void scan(int track)
    {
        auto job = std::make_shared<Scan>();
        job->buffer = sh.buffer(track);
        job->sample = services::library::SampleHandle::retain(job->buffer);
        job->content = job->buffer->contentId;
        job->frames = job->buffer->frames;
        job->before = settings(track);
        job->scene = sh.scene();
        job->track = track;
        job->sensitivity = autoView.sensitivity;
        job->generation = sh.bus().generation();
        const bool zero = zeroSnap();
        const int window = domain::slice::windowFrames(*job->buffer, base::zero::kNearMs);
        job->reach = zero ? window : 0;
        sh.ctx.samples->workers().run(
            [job, zero, window, first = domain::slice::slicePoints(job->before, job->frames).start(0)] {
                auto& cuts = job->cuts;
                cuts = chop::transientStarts(*job->buffer, first, job->sensitivity, domain::slice::kMaxSlices);
                for (std::size_t i = 1; zero && i < cuts.size(); ++i)
                {
                    const auto at = domain::slice::nearestZeroCrossing(*job->buffer, cuts[i], window);
                    if (at > cuts[i - 1] && at < cuts[i]) // never snap past a short attack
                        cuts[i] = at;
                }
            },
            [weak = weak_from_this(), job] {
                job->sample.reset();
                if (const auto part = weak.lock())
                    part->scanned(job);
            });
    }

    void scanned(const std::shared_ptr<Scan>& job)
    {
        const bool current = isTarget(*job);
        if (current)
            found = job;
        ++autoView.serial;
        autoView.busy = false;
        const int now = sh.track();
        if ((! current || job->sensitivity != autoView.sensitivity) && sliceScreen() && frames(now) > 0)
        {
            autoView.busy = true;
            scan(now); // turned, or for another track, while it ran
        }
    }

    const gui::screens::AutoSliceView* fillAuto()
    {
        autoView.cuts = found != nullptr ? std::span<const std::int64_t>(found->cuts) : std::span<const std::int64_t> {};
        return &autoView;
    }

    bool applyAuto(int track)
    {
        const auto job = std::exchange(found, nullptr);
        if (job == nullptr || job->track != track || ! isTarget(*job) || job->cuts.empty())
        {
            sh.toast("The slices have changed. Open AUTO SLICE again");
            return false;
        }
        if (! domain::slice::applyGrid(sh.bus(), job->scene, track, job->cuts, job->frames, job->reach))
            return false;
        sh.toast(std::to_string(job->cuts.size()) + (job->cuts.size() == 1 ? " slice" : " slices") + ". UNDO brings the old cuts back");
        return true;
    }

    bool sliceScreen() const { return sh.ctx.host != nullptr && sh.ctx.host->current().id == "track.playback.setSlice"; }
    bool isTarget(const Scan& s) const
    {
        const auto* now = sh.buffer(s.track);
        return sliceScreen() && sh.bus().generation() == s.generation && sh.scene() == s.scene && sh.track() == s.track &&
               now != nullptr && now == s.buffer && now->contentId == s.content && now->frames == s.frames &&
               settings(s.track) == s.before;
    }
};
} // namespace

void registerSlices(UiRouter& r, Shared& sh)
{
    auto part = std::make_shared<SlicesPart>(sh);
    r.addView("slices", [part] { return static_cast<const void*>(part->fill()); });
    r.addCommand("slice.delete", [part](const gui::UiCommand& c) {
        const int t = c.a & (base::kTracks - 1);
        return domain::slice::deletePoint(part->sh.bus(), part->sh.scene(), t, c.b, part->frames(t));
    });
    r.addCommand("slice.cut", [part](const gui::UiCommand& c) { return part->cut(c); });
    r.addCommand("slice.place", [part](const gui::UiCommand& c) { return part->place(c); });
    r.addCommand("slice.snapAll", [part](const gui::UiCommand& c) { return part->snapAll(c.a & (base::kTracks - 1)); });
    r.addCommand("slice.toPad", [part](const gui::UiCommand& c) { return part->toPad(c.a & (base::kTracks - 1), c.b, c.c); });
    r.addCommand("slice.toPads", [part](const gui::UiCommand& c) { return part->toPads(c.a & (base::kTracks - 1), c.b, c.c); });
    r.addCommand("slice.process", [part](const gui::UiCommand& c) { return part->process(c.a & (base::kTracks - 1), c.b); });
    r.addCommand("wave.audition", [part](const gui::UiCommand& c) { return part->audition(c, false); });
    r.addCommand("wave.loop", [part](const gui::UiCommand& c) { return part->audition(c, true); });
    r.addCommand("wave.region", [part](const gui::UiCommand& c) { return part->audition(c, part->sh.auditionLoop, false); });
    r.addCommand("wave.undo", [part](const gui::UiCommand&) { return part->undo(false); });
    r.addCommand("wave.redo", [part](const gui::UiCommand&) { return part->undo(true); });
    r.addCommand("wave.stop", [part](const gui::UiCommand&) { return part->stopAudition(); });
    r.addCommand("slice.move", [part](const gui::UiCommand& c) { return part->move(c); });
    r.addCommand("slice.area", [part](const gui::UiCommand& c) {
        const int t = c.a & (base::kTracks - 1);
        return domain::slice::setArea(part->sh.bus(), part->sh.scene(), t, c.b, part->frames(t));
    });
    r.addCommand("slice.selectPad", [part](const gui::UiCommand& c) { return part->selectPad(c.a); });
    r.addCommand("slice.setColour", [part](const gui::UiCommand& c) {
        const int t = c.a & (base::kTracks - 1);
        return domain::slice::setSliceColour(part->sh.bus(), part->sh.scene(), t, c.b, c.c, part->frames(t));
    });
    r.addCommand("slice.setReverse", [part](const gui::UiCommand& c) {
        const int t = c.a & (base::kTracks - 1);
        return domain::slice::setSliceReverse(part->sh.bus(), part->sh.scene(), t, c.b, c.c != 0, part->frames(t));
    });
    r.addCommand("slice.setPitch", [part](const gui::UiCommand& c) {
        const int t = c.a & (base::kTracks - 1);
        return domain::slice::setSlicePitch(part->sh.bus(), part->sh.scene(), t, c.b, c.c, part->frames(t));
    });
    r.addCommand("slice.setLevel", [part](const gui::UiCommand& c) {
        const int t = c.a & (base::kTracks - 1);
        return domain::slice::setSliceLevel(part->sh.bus(), part->sh.scene(), t, c.b, c.c, part->frames(t));
    });
    r.addCommand("slice.resetSound", [part](const gui::UiCommand& c) {
        const int t = c.a & (base::kTracks - 1);
        return domain::slice::resetSliceSound(part->sh.bus(), part->sh.scene(), t, c.b, part->frames(t));
    });
    r.addCommand("slice.soundToAll", [part](const gui::UiCommand& c) {
        const int t = c.a & (base::kTracks - 1);
        return domain::slice::soundToAllSlices(part->sh.bus(), part->sh.scene(), t, c.b, part->frames(t));
    });
    r.addCommand("slice.play", [part](const gui::UiCommand& c) { return part->play(c); });
    r.addCommand("slice.setCount", [part](const gui::UiCommand& c) {
        const int t = c.a & (base::kTracks - 1);
        return domain::slice::setCount(part->sh.bus(), part->sh.scene(), t, c.b, part->frames(t));
    });
    r.addView("slice.auto", [part] { return static_cast<const void*>(part->fillAuto()); });
    r.addCommand("slice.auto", [part](const gui::UiCommand& c) { return part->autoSlice(c.a & (base::kTracks - 1), c.b); });
    r.addCommand("slice.autoApply", [part](const gui::UiCommand& c) { return part->applyAuto(c.a & (base::kTracks - 1)); });
}
} // namespace app::track
