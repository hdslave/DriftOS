// SEQUENCE (sequence/Commands.md): view "sequence" (the selected track's cells of the current pattern, the playing
// step) and the commands seq.triggerType, seq.shift, seq.confirmClear, seq.quantize, seq.randomizeSlices, and POLYMETER's
// seq.loop, seq.rate, seq.reset over domain/StepEdits.
#include "app/views/track/TrackShared.h"

#include "app/EngineHost.h"
#include "domain/SliceEdits.h"
#include "domain/StepEdits.h"
#include "dsp/SampleBuffer.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/screens/sequence/SequenceView.h"
#include "model/Project.h"
#include "model/TrackLoop.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>

namespace app::track
{
namespace
{
using gui::StepKind;

gui::StepKind kindOf(model::Trig t) noexcept
{
    switch (t)
    {
    case model::Trig::Full:
        return StepKind::Full;
    case model::Trig::Half:
        return StepKind::Half;
    case model::Trig::Param:
        return StepKind::Param;
    case model::Trig::Off:
        break;
    }
    return StepKind::Empty;
}

struct SequencePart
{
    explicit SequencePart(Shared& s) : sh(s) {}
    Shared& sh;
    gui::screens::SequenceView view;

    int sliceCount(int t, const model::Track& track) const noexcept
    {
        const auto* buffer = sh.buffer(t);
        return track.type == model::TrackType::Sample && buffer != nullptr
                   ? domain::slice::slicePoints(track.slices, buffer->frames).count
                   : 0;
    }

    const gui::screens::SequenceView* fill()
    {
        const auto& p = sh.project();
        const auto& scene = p.scenes[static_cast<std::size_t>(sh.scene())];
        const auto& pat = scene.patterns[static_cast<std::size_t>(sh.pattern())];
        const int t = sh.track();
        const auto& track = scene.tracks[static_cast<std::size_t>(t)];
        const auto& seq = track.seq;
        int slices = -1;
        view.length = std::clamp(sh.playedSteps(pat.length), base::kMinPatternSteps, base::kStepsPerPattern);
        view.maxBars = sh.maxSteps() / base::kStepsPerBar;
        const auto& cells = pat.cells[static_cast<std::size_t>(t)];
        for (int s = 0; s < base::kStepsPerPattern; ++s)
        {
            const auto& c = cells[static_cast<std::size_t>(s)];
            auto& v = view.cells[static_cast<std::size_t>(s)];
            v = {};
            v.kind = kindOf(c.trig);
            v.offset48 = c.offset;
            v.retrigCount = c.retrig > 0 ? c.retrig : seq.retriggerCount;
            v.retrigSpeed = seq.retriggerSpeed;
        }
        for (const auto& l : pat.locks) // sorted by step: one pass
        {
            if (l.track != t)
                continue;
            auto& v = view.cells[l.step & (base::kStepsPerPattern - 1)];
            v.locked = true;
            if (l.slot == model::LockSlot::Offset)
                v.offset48 = static_cast<int>(std::lround(l.value));
            else if (l.slot == model::LockSlot::RetriggerCount)
                v.retrigCount = static_cast<int>(std::lround(l.value));
            else if (l.slot == model::LockSlot::RetriggerSpeed)
                v.retrigSpeed = static_cast<int>(std::lround(l.value));
            else if (l.slot == model::LockSlot::Slice)
            {
                if (slices < 0)
                    slices = sliceCount(t, track);
                v.slice = domain::sequencedSlice(pat, l, slices);
            }
        }
        view.sliceCount = std::max(0, slices);
        view.playStep = sh.playStep(view.length, &view.playFraction);
        fillLoop(pat, t);
        return &view;
    }

    // POLYMETER: the track's loop, RATE and RESET; an own-grid track's playhead walks its own loop.
    void fillLoop(const model::Pattern& pat, int t)
    {
        namespace tl = model::trackloop;
        const auto i = static_cast<std::size_t>(t);
        const auto loop = tl::effectiveLoop(view.length, pat.loops.start[i], pat.loops.length[i]);
        view.loopStart = loop.start;
        view.loopLength = loop.length;
        view.rate = static_cast<int>(pat.loops.rate[i]);
        view.reset = static_cast<int>(pat.loops.reset);
        if (view.playStep <= 0 || sh.ctx.engine == nullptr || ! tl::ownGrid(view.length, loop, pat.loops.rate[i]))
            return;
        const auto feed = sh.ctx.engine->feed();
        const auto g = tl::gridOf(view.length, loop.start, loop.length, pat.loops.rate[i], pat.loops.reset);
        double fraction = 0;
        view.playStep = tl::stepAt(g, pat.loops.reset, feed.heardPpq, feed.phaseOriginPpq, feed.patternStartPpq,
                                   &fraction) + 1;
        view.playFraction = static_cast<float>(fraction);
    }

    domain::TrackPattern at(int track) const noexcept
    {
        return {sh.scene(), sh.pattern(), track & (base::kTracks - 1)};
    }

    bool randomizeSlices(const gui::UiCommand& c)
    {
        const auto where = at(c.a);
        const auto& track = sh.project().scenes[static_cast<std::size_t>(where.scene)]
                                .tracks[static_cast<std::size_t>(where.track)];
        const std::uint32_t mask = c.c != 0 ? static_cast<std::uint32_t>(c.c) : 0xFFFFu;
        const auto steps = domain::barSteps(c.b, mask);
        const int n = domain::randomizeSlices(sh.bus(), where, steps, sliceCount(where.track, track));
        if (n == 0)
            return false;
        char text[48];
        std::snprintf(text, sizeof text, "Randomized %d slice%s", n, n == 1 ? "" : "s");
        sh.toast(text);
        return true;
    }

    bool confirmClear(const gui::UiCommand& c)
    {
        const auto where = at(c.a);
        const int bar = std::clamp(c.b, 0, base::kBarsPerPattern - 1);
        const std::uint32_t mask = c.c != 0 ? static_cast<std::uint32_t>(c.c) : 0xFFFFu;
        const auto steps = domain::barSteps(bar, mask);
        const auto& pat = sh.project().scenes[static_cast<std::size_t>(where.scene)]
                              .patterns[static_cast<std::size_t>(where.pattern)];
        const int n = domain::countTriggers(pat, where.track, steps);
        if (n == 0)
            return false;
        auto run = [this, where, steps] { domain::clearTriggers(sh.bus(), where, steps); };
        if (sh.ctx.host == nullptr) // no shell to ask (tests, the console): the question is answered CLEAR
        {
            run();
            return true;
        }
        gui::MessageRequest m;
        m.icon = gui::glyph::Kind::Caution;
        m.title = "CLEAR TRIGGERS";
        char line[96];
        std::snprintf(line, sizeof line, "Clear %d trigger%s on track %d, bar %d?", n, n == 1 ? "" : "s",
                      where.track + 1, bar + 1);
        m.lines.emplace_back(line);
        m.buttons = {{"CANCEL", gui::ButtonStyle::Plain}, {"CLEAR", gui::ButtonStyle::Destructive}};
        m.defaultButton = 0; // CANCEL is the default of a destructive question
        m.onResult = [run](int button) {
            if (button == 1)
                run();
        };
        sh.ctx.host->showMessage(std::move(m));
        return true;
    }
};
} // namespace

void registerSequence(UiRouter& r, Shared& sh)
{
    auto part = std::make_shared<SequencePart>(sh);
    r.addView("sequence", [part] { return static_cast<const void*>(part->fill()); });
    r.addCommand("seq.triggerType", [part](const gui::UiCommand& c) {
        if (auto* host = part->sh.ctx.host)
            host->state().stepEntry = std::clamp(c.a, 0, 2);
        return true;
    });
    r.addCommand("seq.shift", [part](const gui::UiCommand& c) {
        domain::shiftSteps(part->sh.bus(), part->at(c.a), c.b < 0 ? -1 : std::clamp(c.b, 0, base::kBarsPerPattern - 1), c.c,
                           part->sh.maxSteps());
        return true;
    });
    r.addCommand("seq.loop", [part](const gui::UiCommand& c) { // POLYMETER
        domain::setTrackLoop(part->sh.bus(), part->at(c.a), c.b, c.c, part->sh.maxSteps());
        return true;
    });
    r.addCommand("seq.rate", [part](const gui::UiCommand& c) {
        domain::setTrackRate(part->sh.bus(), part->at(c.a), model::trackloop::rateOf(c.b));
        return true;
    });
    r.addCommand("seq.reset", [part](const gui::UiCommand& c) {
        domain::setLoopReset(part->sh.bus(), part->at(0), model::trackloop::resetOf(c.b));
        return true;
    });
    r.addCommand("seq.confirmClear", [part](const gui::UiCommand& c) { return part->confirmClear(c); });
    r.addCommand("seq.randomizeSlices", [part](const gui::UiCommand& c) { return part->randomizeSlices(c); });
    r.addCommand("seq.quantize", [part](const gui::UiCommand& c) {
        const std::uint32_t mask = c.c != 0 ? static_cast<std::uint32_t>(c.c) : 0xFFFFu;
        domain::quantizeOffsets(part->sh.bus(), part->at(c.a), domain::barSteps(std::clamp(c.b, 0, base::kBarsPerPattern - 1), mask));
        return true;
    });
}
} // namespace app::track
