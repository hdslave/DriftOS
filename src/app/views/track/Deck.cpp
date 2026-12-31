// DECK tracks for the screens: the selected track's song (gui/screens/trackmenu/DeckView.h) over the deck host, its
// buttons as commands on it, and its XY pad.
#include "app/DeckHost.h"
#include "app/XyPad.h"
#include "app/views/track/TrackShared.h"

#include "dsp/SongPeaks.h"
#include "edit/CommandBus.h"
#include "gui/screens/trackmenu/DeckView.h"
#include "gui/screens/xyfx/XyPadSurface.h"
#include "model/Project.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace app::track
{
namespace
{
static_assert(gui::screens::DeckView::Wave::kWhole == dsp::SongPeaks::kOverview);
static_assert(gui::screens::kDeckDevices == model::DeckTrack::kMaxDevices);
constexpr double kSeekCoarse = 1.0, kSeekFine = 0.05; // seconds a detent
constexpr int kMostBeats = 64; // of a jump

struct DeckPart
{
    explicit DeckPart(Shared& s) : sh(s) {}
    Shared& sh;
    gui::screens::DeckView view;
    bool loopKeys = false; // which keys the DECK page has, on every deck

    DeckStatus status() const
    {
        return sh.ctx.decks != nullptr ? sh.ctx.decks->status(sh.scene(), sh.track()) : DeckStatus {};
    }
    const gui::screens::DeckView* fill()
    {
        using State = gui::screens::DeckView::State;
        const auto s = status();
        view = {};
        view.state = s.load == DeckStatus::Load::Empty     ? State::Empty
                     : s.load == DeckStatus::Load::Loading ? State::Loading
                     : s.load == DeckStatus::Load::Ready   ? State::Ready
                                                           : State::Failed;
        view.name = s.name;
        view.error = s.error;
        view.playing = s.playing;
        view.waiting = s.waiting;
        view.cueing = s.cueing;
        view.held = s.held;
        view.padActive = s.padActive;
        view.key = s.key;
        view.speed = s.speed;
        view.bend = s.bend;
        view.beat = s.sampleRate > 0 ? s.grid.beat / s.sampleRate : 0.0;
        view.downbeat = s.sampleRate > 0 ? s.grid.downbeat / s.sampleRate : 0.0;
        view.searching = ! s.grid.known() && ! s.analysed;
        view.markedBar = s.markedBar;
        const auto place = [&s](std::int64_t frame) { return frame < 0 ? -1.0 : s.seconds(frame); };
        view.loop = {place(s.loop.in), place(s.loop.out), place(s.loop.returning), s.loop.active, s.loop.slip, s.loop.error};
        view.loopKeys = loopKeys;
        view.hotCues.fill(gui::screens::DeckView::kNoCue);
        const auto& scene = sh.ctx.bus->project().scenes[static_cast<std::size_t>(sh.scene())];
        const auto& deck = scene.tracks[static_cast<std::size_t>(sh.track())].deck;
        view.sync = deck.sync;
        view.quantize = deck.quantize;
        view.nudge = deck.nudge;
        view.cue = s.seconds(deck.cue);
        for (const auto& c : deck.hotCues)
            if (c.pad >= 0 && c.pad < base::kPads)
                view.hotCues[static_cast<std::size_t>(c.pad)] = s.seconds(c.frame);
        view.strip = sh.ctx.decks != nullptr ? static_cast<int>(sh.ctx.decks->strip(sh.track())) : 0;
        view.track = sh.track() + 1;
        for (int i = 1; i < base::kTracks && view.otherTrack == 0; ++i)
            if (const int t = (sh.track() + i) % base::kTracks;
                scene.tracks[static_cast<std::size_t>(t)].type == model::TrackType::Deck)
            {
                view.otherTrack = t + 1;
                if (sh.ctx.decks != nullptr)
                    view.otherName = sh.ctx.decks->status(sh.scene(), t).name;
            }
        view.seconds = s.seconds(s.position);
        view.length = s.seconds(s.frames);
        view.tempo = s.tempo;
        if (s.peaks != nullptr)
            view.wave = {s.peaks->columns(), s.peaks->overview(), s.peaks->count(), s.peaks->known(),
                         s.sampleRate / static_cast<double>(s.peaks->framesPerColumn())};
        return &view;
    }
    bool play()
    {
        const auto s = status();
        if (s.load != DeckStatus::Load::Ready)
            return false;
        sh.ctx.decks->setPlaying(sh.scene(), sh.track(), s.cueing || ! s.playing); // PLAY during CUE keeps it playing
        return true;
    }
    // A command on the loaded song.
    template <typename Do>
    auto with(Do act)
    {
        return [this, act](const gui::UiCommand& c) {
            if (status().load != DeckStatus::Load::Ready)
                return false;
            act(*sh.ctx.decks, sh.scene(), sh.track(), c);
            return true;
        };
    }
    // Something held on the loaded song (a = 1). Its end (a = 0) always arrives: another track may be selected by now.
    template <typename Do>
    auto held(Do act)
    {
        return [this, act](const gui::UiCommand& c) {
            if (sh.ctx.decks == nullptr || (c.a != 0 && status().load != DeckStatus::Load::Ready))
                return false;
            act(*sh.ctx.decks, sh.scene(), sh.track(), c.a != 0);
            return true;
        };
    }
    bool seek(double seconds)
    {
        const auto s = status();
        if (s.load != DeckStatus::Load::Ready)
            return false;
        const auto frame = static_cast<std::int64_t>(std::llround(std::max(0.0, seconds) * s.sampleRate));
        sh.ctx.decks->seek(sh.scene(), sh.track(), std::min(frame, s.frames));
        return true;
    }
};

// deck.strip and deck.sync, which are more than a value of the project, and the pad's own.
class DeckValues final : public gui::ParamSource
{
public:
    explicit DeckValues(UiRouter& router, Shared& s) : router_(router), sh_(s), none_(nothing())
    {
        strip_.label = "STRIP";
        strip_.kind = gui::ColumnSpec::Kind::Enum;
        strip_.maxValue = 2;
        strip_.coarseStep = strip_.fineStep = 1;
        strip_.format = [](const void*, float v, char* buf, int n) noexcept {
            constexpr const char* kLabels[] = {"OFF", "SEARCH", "JOG"};
            return std::snprintf(buf, static_cast<std::size_t>(std::max(0, n)), "%s",
                                 kLabels[std::clamp(static_cast<int>(std::lround(v)), 0, 2)]);
        };
    }
    XyPad* pad() const { return sh_.ctx.decks != nullptr ? sh_.ctx.decks->pad(sh_.scene(), sh_.track()) : nullptr; }
    const gui::screens::XyFxView& padView() const { return (pad() != nullptr ? *pad() : none_).view(); }

    const gui::ColumnSpec* spec(std::string_view key) const override
    {
        return key == gui::screens::kDeckStripKey ? &strip_ : none_.spec(key);
    }
    float get(std::string_view key, std::uint16_t scope) const override
    {
        if (key == gui::screens::kDeckStripKey)
            return sh_.ctx.decks != nullptr ? static_cast<float>(sh_.ctx.decks->strip(sh_.track())) : 0.0f;
        return (pad() != nullptr ? *pad() : none_).get(key, scope);
    }
    void set(std::string_view key, std::uint16_t scope, float value) override
    {
        if (sh_.ctx.decks == nullptr)
            return;
        if (key == gui::screens::kDeckXyKeys.touch)
            return sh_.ctx.decks->touchPad(sh_.scene(), sh_.track(), value >= 0.5f);
        if (key != gui::screens::kDeckStripKey)
        {
            if (auto* p = pad())
                p->set(key, scope, value);
            return;
        }
        const auto mode = static_cast<DeckHost::Strip>(std::clamp(static_cast<int>(std::lround(value)), 0, 2));
        sh_.ctx.decks->setStrip(sh_.track(), mode);
        if (mode != DeckHost::Strip::Off)
            for (const std::string_view other : {"xf.strip", "xy.strip"}) // one at a time has the strip
                if (router_.values().spec(other) != nullptr && router_.values().get(other, 0) >= 0.5f)
                    router_.values().set(other, 0, 0.0f);
    }
    bool lockOf(std::string_view, std::uint16_t, int, float&) const override { return false; }
    void setLock(std::string_view, std::uint16_t, int, float) override {}

private:
    static XyPad::Home nothing() // of a track without a song: the defaults, for the screen's sake
    {
        XyPad::Home h;
        h.prefix = "deck.xy.";
        h.text = [](std::string_view) { return std::string(); };
        h.setText = [](std::string_view, const std::string&) {};
        h.send = [](engine::fxbank::XyField, float, int) { return true; };
        h.feed = [] { return std::optional<XyPad::Feed>(); };
        return h;
    }
    UiRouter& router_;
    Shared& sh_;
    XyPad none_;
    gui::ColumnSpec strip_;
};
} // namespace

void registerDeck(UiRouter& r, Shared& sh)
{
    namespace screens = gui::screens;
    auto part = std::make_shared<DeckPart>(sh);
    auto values = std::make_shared<DeckValues>(r, sh);
    r.addView(screens::kDeckView, [part] { return static_cast<const void*>(part->fill()); });
    r.addValues("deck.xy.", values.get());
    r.addValues(screens::kDeckStripKey, values.get());
    r.addView(screens::kDeckXyView, [values] { return static_cast<const void*>(&values->padView()); });
    using Command = gui::UiCommand;
    r.addCommand(screens::kDeckRestart,
                 part->with([](DeckHost& d, int scene, int track, const Command&) { d.seek(scene, track, 0); }));
    r.addCommand(screens::kDeckCue,
                 part->held([](DeckHost& d, int scene, int track, bool down) { d.cue(scene, track, down); }));
    r.addCommand(screens::kDeckHotCue, part->with([](DeckHost& d, int scene, int track, const Command& c) {
        c.b != 0 ? d.clearHotCue(scene, track, c.a) : d.hotCue(scene, track, c.a);
    }));
    r.addCommand(screens::kDeckHotCueUp, part->held([](DeckHost& d, int, int, bool) { d.endHotCue(); }));
    r.addCommand(screens::kDeckLoop, part->with([](DeckHost& d, int scene, int track, const Command& c) {
        if (c.a >= 0 && c.a <= static_cast<int>(base::LoopAction::Auto))
            d.loop(scene, track, static_cast<base::LoopAction>(c.a), c.b);
    }));
    r.addCommand(screens::kDeckJump, [part](const Command& c) {
        const auto s = part->status();
        return s.grid.known() && s.sampleRate > 0 &&
               part->seek((static_cast<double>(s.position) + std::clamp(c.a, -kMostBeats, kMostBeats) * s.grid.beat) /
                          s.sampleRate);
    });
    r.addCommand(screens::kDeckBeatOne, [part](const Command& c) {
        return part->sh.ctx.decks != nullptr &&
               part->sh.ctx.decks->markBeatOne(part->sh.scene(), part->sh.track(), c.a != 0);
    });
    r.addCommand(screens::kDeckBank, [part](const Command& c) {
        part->loopKeys = c.a != 0;
        return true;
    });
    r.addCommand(screens::kDeckKey, part->with([](DeckHost& d, int scene, int track, const Command& c) {
        d.setKey(scene, track, c.a);
    }));
    r.addCommand(screens::kDeckGrab,
                 part->held([](DeckHost& d, int scene, int track, bool on) { d.grab(scene, track, on); }));
    r.addCommand(screens::kDeckDrag, part->with([part](DeckHost& d, int scene, int track, const Command& c) {
        d.drag(scene, track, part->status().sampleRate * c.a / screens::kDeckDragSpan);
    }));
    r.addCommand(screens::kDeckSyncKey, part->with([](DeckHost& d, int scene, int track, const Command& c) {
        d.setSync(scene, track, c.a != 0);
    }));
    r.addCommand(screens::kDeckPlay, [part](const gui::UiCommand&) { return part->play(); });
    r.addCommand(screens::kDeckSeek, [part](const gui::UiCommand& c) {
        const auto s = part->status();
        return part->seek(s.seconds(s.frames) * std::clamp(c.a, 0, screens::kDeckSeekSpan) / screens::kDeckSeekSpan);
    });
    r.addCommand(screens::kDeckSeekBy, [part](const gui::UiCommand& c) {
        const auto s = part->status();
        return part->seek(s.seconds(s.position) + c.a * (c.b != 0 ? kSeekFine : kSeekCoarse));
    });
}
} // namespace app::track
