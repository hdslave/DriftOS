// HOME (07-ui-design/screens/home.md; 03-ui/screens.md UI-210…217; UID-500…504; v1 ui/screens/home/HomeScreen.cpp):
// template content+meter, context bar menu, the TrackTile grid and the MASTER meter (a touch on it opens MASTER METER),
// knob strip VOLUME, PAN, PITCH, TIME STRETCH, LOOP, TRIGGER MODE of the selected sample track. THRU has no playback
// columns. MIDI and AS-1 show note, velocity and length, with the chord intervals available on MIDI tracks. A PLUGIN
// track shows VOLUME, PAN and TRANSPOSE, then VELOCITY (the track's ON/OFF switch). Knobs 5 and 6 follow recent
// plug-in edits. Tap either parameter to keep it there, then tap it again to follow edits.
#include "gui/screens/home/TrackGrid.h"

#include "gui/core/Feeds.h"
#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/screens/miditrack/SynthPresetView.h"
#include "gui/screens/plugin/PluginView.h"
#include "gui/screens/touchstrip/TouchStripView.h"
#include "gui/theme/CloudPop.h"
#include "gui/widgets/Button.h"

#include <algorithm>
#include <cstdio>

namespace gui::screens
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;

constexpr int kTracks = base::kTracks;

constexpr StripSpec kHomeStrip {
    "TRACK {track}",
    {"track.volume", "track.pan", "playback.pitch", "playback.stretch", "playback.loop", "track.triggerMode"}};
constexpr StripSpec kHomeThruStrip {"TRACK {track}", {"track.volume", "track.pan", "", "", "", "track.triggerMode"}};
constexpr StripSpec kHomeDeckStrip {"TRACK {track}", {"track.volume", "track.pan", "deck.tempo", "send.amount", "", ""}};
constexpr StripSpec kHomeMidiStrip {
    "TRACK {track}",
    {"midi.note", "midi.velocity", "midi.length", "midi.note2", "midi.note3", "midi.note4"}};
constexpr StripSpec kHomeAs1Strip {"TRACK {track}", {"midi.note", "midi.velocity", "midi.length", "", "", ""}};
constexpr StripSpec kHomePluginStrip {
    "TRACK {track}",
    {"track.volume", "track.pan", "seq.transpose", "env.velocitySensitive", kHomePluginKeys[0], kHomePluginKeys[1]}};

constexpr std::string_view kNumbers[] = {"#01", "#02", "#03", "#04", "#05", "#06", "#07", "#08",
                                         "#09", "#10", "#11", "#12", "#13", "#14", "#15", "#16"};
static_assert(std::size(kNumbers) == kTracks);
} // namespace

TrackGrid::TrackGrid(const BodyArgs& a, TrackTileModel::Variant v) noexcept : host_(a.host), variant_(v) {}

RectF TrackGrid::bounds() const noexcept
{
    return {16, L::contentTop, 1144, L::contentH};
}

RectF TrackGrid::tileBounds(int track, const UiContext& ctx) const noexcept
{
    const auto& p = ctx.palette;
    const bool classicHome = variant_ == TrackTileModel::Variant::Home && p.classic && ! p.driftos;
    return p.cloudPop ? theme::cloud::pad(track) : L::trackTile(track, classicHome);
}

TrackTileModel TrackGrid::model(int t, const UiContext& ctx) const noexcept
{
    TrackTileModel m;
    m.track = t;
    m.variant = variant_;
    if (host_ == nullptr)
        return m;
    const auto& state = host_->state();
    const auto& s = state.tracks[static_cast<std::size_t>((t - 1) & (kTracks - 1))];
    const auto& feeds = host_->feeds();
    m.summary = &s;
    m.selected = t == state.selectedTrack;
    m.focused = m.selected && ctx.focus.focused < 0;
    const double since = ctx.nowMs - std::max(s.lastHitMs, feeds.lastHitMs(t));
    if (since >= 0 && since < tk::motionPadFlashMs && trigFlash_)
        m.flash = static_cast<float>(1.0 - since / tk::motionPadFlashMs);
    m.levelDb = feeds.live() ? std::max(feeds.track(t).db[0], feeds.track(t).db[1]) : s.levelDb;
    m.loading = s.loading;
    m.colour = padColour(*host_, t);
    if (state.take.track == t && state.take.scene == state.scene)
        m.takeBadge = state.take.recording ? "RECORDING" : "ARMED";
    if (variant_ == TrackTileModel::Variant::Setting)
    {
        auto& vel = vel_[static_cast<std::size_t>((t - 1) & (kTracks - 1))];
        auto& choke = choke_[static_cast<std::size_t>((t - 1) & (kTracks - 1))];
        char vb[24], cbuf[24];
        const auto v = trackLabel(*host_, "env.velocitySensitive", t, vb, sizeof vb); // v1 track.padVelocity
        const auto c = trackLabel(*host_, "track.choke", t, cbuf, sizeof cbuf);
        std::snprintf(vel, sizeof vel, "VEL %.*s", static_cast<int>(v.size()), v.data());
        std::snprintf(choke, sizeof choke, "CHOKE %.*s", c.empty() ? 2 : static_cast<int>(c.size()),
                      c.empty() ? "--" : c.data());
        m.velBadge = vel;
        m.chokeBadge = choke;
        m.colourBadge = kNumbers[static_cast<std::size_t>((m.colour - 1) & (kTracks - 1))];
    }
    return m;
}

std::string_view TrackGrid::stripTab() const
{
    namespace a = params::display::touch;
    if (! host_ || variant_ != TrackTileModel::Variant::Home || host_->state().stripMode < 2 ||
        host_->state().stripMode > 3)
        return {};
    if (const auto* arp = host_->viewAs<a::Arp>(touchstrip::kArmedArpView))
        return (*arp)[a::Source] ? "TRACK {track} · ARP KEYS" : "TRACK {track} · ARP";
    return {};
}

// Selection and an encoder turn can arrive before the next draw. Resolve the selected track at input time too.
const StripSpec* TrackGrid::contextualStrip() const
{
    if (host_ == nullptr || variant_ != TrackTileModel::Variant::Home)
        return nullptr;
    switch (trackMode(*host_, host_->state().selectedTrack))
    {
    case kExternalMidi: return usesAs1(*host_) ? &kHomeAs1Strip : &kHomeMidiStrip;
    case 2: return &kHomeThruStrip;
    case 4: return &kHomePluginStrip;
    case 5: return &kHomeDeckStrip;
    default: return nullptr;
    }
}

const PluginPageView* TrackGrid::pluginPage() const
{
    return contextualStrip() == &kHomePluginStrip ? host_->viewAs<PluginPageView>("plugin.page") : nullptr;
}

const ColumnSpec* TrackGrid::stripSpec(std::string_view key) const
{
    const int i = homePluginIndex(key);
    return i >= 0 ? &pluginKnobs_[i].spec : nullptr;
}

void TrackGrid::stripColumn(int column, ParamColumnModel& model) const
{
    const int i = column - kFirstHomePluginKnob;
    if (i < 0 || column >= base::kKnobs || model.spec != &pluginKnobs_[i].spec)
        return;
    const auto* page = pluginPage();
    const auto* param = page && page->status == PluginPageView::Status::Live ? &page->home[i] : nullptr;
    pluginKnobs_[i].fill(*host_, param, model);
    pluginKnobScope_ = host_->state().trackScope();
}

bool TrackGrid::stripTurn(int column, const ColumnSpec& spec, int detents, bool fine)
{
    const int i = column - kFirstHomePluginKnob;
    if (i < 0 || column >= base::kKnobs || &spec != &pluginKnobs_[i].spec)
        return false;
    host_->command({"plugin.home.turn", i, detents, fine ? 1 : 0});
    return true;
}

UiCommand TrackGrid::stripTapCommand(int column) const
{
    const int i = column - kFirstHomePluginKnob;
    if (i < 0 || column >= base::kKnobs || contextualStrip() != &kHomePluginStrip ||
        pluginKnobScope_ != host_->state().trackScope() || pluginKnobs_[i].id == UINT32_MAX)
        return {};
    return {"plugin.home.pin", i, static_cast<int>(pluginKnobs_[i].id)};
}

bool TrackGrid::stripReset(int, std::string_view key)
{
    const int i = homePluginIndex(key);
    return i >= 0 && host_->command({"plugin.home.reset", i});
}

void TrackGrid::build(DrawList& dl, const UiContext& ctx) const
{
    const auto* page = pluginPage();
    drawnPluginChanges_ = page ? page->changes : 0;
    readTrigFlash(ctx.nowMs);
    for (int t = 1; t <= kTracks; ++t)
    {
        const auto bounds = tileBounds(t, ctx);
        const auto tile = model(t, ctx);
        TrackTile::draw(dl, ctx, bounds, tile);
        if (tile.loading >= 0)
            wave_.draw(dl, ctx.palette, ctx.nowMs, host_->state().reduceMotion,
                       {bounds.x + 16, bounds.y + 43, 92, 24});
    }
}

bool TrackGrid::dirty(double nowMs) const
{
    if (host_ == nullptr)
        return false;
    const auto& state = host_->state();
    const auto& feeds = host_->feeds();
    const auto* page = pluginPage();
    if ((page ? page->changes : 0) != drawnPluginChanges_)
        return true;
    readTrigFlash(nowMs);
    const bool flashes = trigFlash_; // OFF: a trigger redraws nothing (the level bar still does)
    for (int t = 1; t <= kTracks; ++t)
    {
        const auto& s = state.tracks[static_cast<std::size_t>(t - 1)];
        if (flashes && nowMs - std::max(s.lastHitMs, feeds.lastHitMs(t)) < tk::motionPadFlashMs + 20)
            return true;
        if (feeds.track(t).levelNeedsRedraw() || s.loading >= 0)
            return true;
    }
    return false;
}

// TRACK TRIG FLASH OFF: the tiles keep still on a pad press, a step or a MIDI note. A host without the setting (a
// preview) flashes, as before the setting existed. Read at most every 250 ms (as the panel reads its settings), not
// once a tile: a settings lookup scans the table and builds a key.
void TrackGrid::readTrigFlash(double nowMs) const
{
    if (host_ == nullptr || (nowMs >= trigFlashReadMs_ && nowMs - trigFlashReadMs_ < 250))
        return;
    trigFlashReadMs_ = nowMs;
    const auto& values = host_->values();
    trigFlash_ = values.spec("ui.trackTrigFlash") == nullptr || values.get("ui.trackTrigFlash", 0) >= 0.5f;
}

void TrackGrid::swapSelection(int picked)
{
    auto& state = host_->state();
    const int sceneIndex = state.scene - 1;
    host_->selectTrack(picked);
    if (sourceTrack_ == 0 || sourceScene_ != sceneIndex)
    {
        sourceTrack_ = picked;
        sourceScene_ = sceneIndex;
        host_->showToast("Tap the destination track");
        return;
    }
    const int source = sourceTrack_ - 1;
    const int destination = picked - 1;
    sourceTrack_ = 0;
    if (source == destination)
        return;
    if (state.tracks[static_cast<std::size_t>(source)].unsavedTake ||
        state.tracks[static_cast<std::size_t>(destination)].unsavedTake)
    {
        host_->showToast("Save the temporary take before swapping tracks");
        return;
    }
    host_->command({"track.exchange", sceneIndex, source, destination});
}

bool TrackGrid::handle(const hal::ControlEvent& e, UiContext& ctx)
{
    if (host_ == nullptr)
        return false;
    auto& state = host_->state();
    const bool home = variant_ == TrackTileModel::Variant::Home;
    if (e.control == hal::Control::Selector && e.kind == Kind::Turn) // selection follows the rotary, wraps 1 → 16
    {
        host_->selectTrack(((state.selectedTrack - 1 + e.value) % kTracks + kTracks) % kTracks + 1);
        return true;
    }
    if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
    {
        // push = TRACK MENU of the selected track (UI-401); SHIFT + push = its BROWSE (UI-403; a track without
        // BROWSE — THRU, MIDI — opens its TRACK MENU)
        if (home)
        {
            const int mode = trackMode(*host_, state.selectedTrack);
            host_->open(state.shift && (mode == 0 || mode == 5) ? "track.browse" : "track.menu");
        }
        else
            swapSelection(state.selectedTrack);
        return true;
    }
    if (touch::isTouch(e) && e.value == touch::kDown)
        for (int t = 1; t <= kTracks; ++t)
            if (const auto pad = tileBounds(t, ctx); contains(pad, touch::x(e), touch::y(e)))
            {
                const auto& summary = state.tracks[static_cast<std::size_t>(t - 1)];
                if (home && summary.motion != 0 && summary.loading < 0 &&
                    contains(TrackTile::motionBadge(pad, ctx.palette, summary), touch::x(e), touch::y(e)))
                    host_->command({"motion.open", t - 1, -1, state.shift ? 1 : 0}); // SHIFT: clear (the app asks)
                else if (! home)
                    swapSelection(t);
                else if (state.selectedTrack == t)
                    host_->open("track.menu");
                else
                    host_->selectTrack(t);
                return true;
            }
    // HOME's MASTER meter opens MASTER METER, as MIXER's does; its back arrow comes back here.
    if (home && touch::isTouch(e) && e.value == touch::kDown &&
        contains(ctx.palette.cloudPop ? theme::cloud::master : L::bodyRects(BodyTemplate::ContentMeter).meter,
                 touch::x(e), touch::y(e)))
    {
        host_->open("mixer.meter");
        return true;
    }
    return false;
}

std::unique_ptr<Widget> makeTrackTileGrid(const ScreenSpec& s, const BodyArgs& a)
{
    return std::make_unique<TrackGrid>(a, s.id == "trackSetting" ? TrackTileModel::Variant::Setting
                                                                 : TrackTileModel::Variant::Home);
}

void registerHome(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("TrackTile", &makeTrackTileGrid);
    screens.add(ScreenSpec {.id = "home",
                            .title = "HOME",
                            .parent = {},
                            .body = BodyTemplate::ContentMeter,
                            .contextBar = ContextBarKind::Menu,
                            .rail = {},
                            .bodyComponent = "TrackTile",
                            .strip = kHomeStrip,
                            .meter = "master"});
}
} // namespace gui::screens
