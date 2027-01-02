#include "app/SurfaceHost.h"

#include "app/DeckHost.h"
#include "app/Document.h"
#include "app/EngineHost.h"
#include "app/PluginHost.h"
#include "app/SampleHost.h"
#include "app/SettingsValues.h"
#include "app/UiSync.h"
#include "app/units/djs1000/DjsSection.h"
#include "base/Log.h"
#include "domain/SceneOps.h"
#include "engine/ExchangeBits.h"
#include "engine/bridge/EngineBridge.h"
#include "gui/core/Shell.h"
#include "gui/screens/setslice/SliceView.h"
#include "gui/screens/miditrack/ChordView.h"
#include "hal/Input.h"
#include "hal/Platform.h"
#include "model/AftertouchLaw.h"
#include "model/BarMode.h"
#include "model/PluginMotion.h"
#include "model/RibbonLaw.h"
#include "model/MuteLayers.h"
#include "params/Params.h"

#include <cmath>
#include <string>
#include <string_view>

namespace app
{
namespace
{
using surface::Destination;

// The capture masks (plan §12.2): which controls a screen's body takes for itself.
struct ScreenCapture
{
    std::string_view screen;
    std::uint32_t mask;
};
constexpr ScreenCapture kCaptures[] = {
    {"sampling.edit", surface::kCaptureRec | surface::kNoTrackMode}, // REC records; the pads play, as anywhere
    {"sampling.live", surface::kCaptureRec | surface::kShareTrackPads}, // a track pad arms its empty track, still plays
    {"track.sequence", surface::kCaptureSteps},                       // its step editor
    {"track.chords", surface::kCaptureSteps},
    {"sceneManager", surface::kSharePads},                             // the track tab follows the pads
};

constexpr double kSettingsEveryMs = 250.0;
constexpr double kLampFrameMs = 1000.0 / 60.0; // lamp frames limited to 60 Hz (the panel link's budget)
} // namespace

// The surface's view of the GUI shell.
class SurfaceHost::Port final : public surface::ShellPort
{
public:
    Port(gui::Shell& shell, const domain::Performer& perf, hal::Platform* platform, const Document* document,
         SampleHost* samples, const PluginHost* plugins, const DeckHost* decks,
         const std::function<void()>& exitToBootmenu)
        : shell_(shell), perf_(perf), platform_(platform), document_(document), samples_(samples), plugins_(plugins),
          decks_(decks), exitToBootmenu_(exitToBootmenu)
    {
    }

    // Route DJ keys through the shared modifier and hold logic first. A DJ press must cancel
    // deferred BACK before it opens a screen, just like a press on the common panel.
    std::unique_ptr<DjsSection> djs;
    void forward(const hal::ControlEvent& e, double nowMs) override
    {
        // With Chord Lock, leave the current screen and its encoders alone. The surface
        // still owns pad modifiers, and popups keep first use of their pads.
        if (hal::isPad(e.control) && shell_.current().id != "track.chords" && lockedPads())
        {
            using Kind = hal::ControlEvent::Kind;
            if (e.kind == Kind::Press || e.kind == Kind::Release)
                shell_.command({"chords.pad", hal::indexOf(e.control) - 1, e.source,
                                e.kind == Kind::Release ? 0 : e.value > 0 ? e.value : 100});
            return;
        }
        if (! djs || ! djs->control(e))
            shell_.dispatch(e, nowMs);
    }
    int selectedTrack() const override { return (shell_.state().selectedTrack - 1) & (base::kTracks - 1); }
    void selectTrack(int track0) override { shell_.selectTrack((track0 & (base::kTracks - 1)) + 1); }
    base::BarSelection& barSelection() override { return shell_.state().bars; }
    bool sequenceStepHeld() const override
    {
        return shell_.state().heldPatternStep() > 0 || shell_.state().sequenceStepTouched;
    }
    const surface::StepFocus* stepFocus() const override
    {
        if (shell_.current().id != "track.plugin" || shell_.state().scene != perf_.currentScene() + 1 ||
            shell_.state().pattern != perf_.currentPattern() + 1)
            return nullptr;
        return shell_.viewAs<surface::StepFocus>("plugin.stepFocus");
    }
    void toggleFocusedStep(int step, int entry) override { shell_.command({"plugin.toggleStep", step, entry}); }
    int stepEntry() const override { return shell_.state().stepEntry; }
    domain::HeldSteps takeHeldSteps() override
    {
        auto& state = shell_.state();
        const auto steps = state.heldPatternSteps();
        if (steps.none())
            return {};
        state.markStepKeysEdited();
        if (state.heldStepsMoved()) // the pattern changed under the hold
        {
            shell_.showToast("Release step to change target");
            return {};
        }
        return {{state.scene - 1, state.pattern - 1, selectedTrack()}, steps, {}, state.stepHolds()};
    }
    // A step is held that a pad can write on: one of the shown pattern and not past its end.
    bool stepTakesPads() const
    {
        const auto& state = shell_.state();
        if (state.heldPatternStep() == 0 || state.heldStepsMoved())
            return false;
        // The shift drops the keys past the pattern's end: they hold no step.
        const int length = perf_.patternLength(perf_.currentScene(), perf_.currentPattern());
        return (state.heldPatternSteps() << static_cast<std::size_t>(base::kStepsPerPattern - length)).any();
    }
    bool stepTakesPitch() const override
    {
        return stepTakesPads() && perf_.stepsTakePitch(perf_.currentScene(), selectedTrack());
    }
    int lastSlice() const override
    {
        const auto* v = shell_.viewAs<gui::screens::SliceView>("slices");
        return v != nullptr ? v->lastPadSlice : -1;
    }
    bool stepTakesSlices() const override
    {
        const auto& scene = perf_.bus().project().scenes[static_cast<std::size_t>(perf_.currentScene())];
        const auto type = scene.tracks[static_cast<std::size_t>(selectedTrack())].type;
        return stepTakesPads() && (type == model::TrackType::Sample || type == model::TrackType::Deck);
    }
    bool deferStepEntry() const override { return shell_.hasPluginStrip(); }
    bool stepKeyEdited(int key) const override
    {
        return key >= 1 && key <= base::kPads && shell_.state().stepKeyHold(key).edited;
    }
    void trackHit(int track0, double nowMs) override
    {
        shell_.state().tracks[static_cast<std::size_t>(track0 & (base::kTracks - 1))].lastHitMs = nowMs;
    }
    void slicePadHit(int pad) override { shell_.command({"slice.selectPad", pad}); }
    bool askSceneTempo(int scene, int pattern) override { return shell_.command({"scene.ask", scene, pattern}); }
    bool showing(Destination d) const override
    {
        const auto id = shell_.current().id;
        if (d == Destination::SetScale)
            return id == "track.playback.setScale" || id == "track.setScaleMidi";
        return id == target(d);
    }
    void open(Destination d) override
    {
        shell_.open(target(d));
    }
    void back() override { shell_.back(); }
    void closeOverlay() override { shell_.closeCurrent(); }
    bool handleEditHistory(bool undo) override
    {
        shell_.undoRedo(undo);
        return true;
    }
    bool blocksNavigation() const override { return shell_.blocksNavigation(); }
    bool lockedPads() const
    {
        return ! shell_.topPopup() && shell_.state().padMuteView == gui::UiState::PadMuteView::None &&
               shell_.view("chords.locked") != nullptr;
    }
    std::uint32_t captures() const override
    {
        const auto id = shell_.current().id;
        std::uint32_t mask = surface::kCaptureNone;
        for (const auto& c : kCaptures)
            if (c.screen == id)
                mask = c.mask;
        if (lockedPads())
            mask = (mask & ~(surface::kSharePads | surface::kShareTrackPads)) | surface::kCapturePads;
        else if (id == "track.chords" && ! shell_.topPopup() &&
            shell_.state().padMuteView == gui::UiState::PadMuteView::None)
            if (const auto* v = shell_.viewAs<gui::screens::ChordView>("chords"); v && v->mode == 2 && ! v->more)
                mask |= surface::kCapturePads;
        if (id == "track.playback.setSlice")
        {
            mask |= surface::kSliceScreen;
            if (const auto* v = shell_.viewAs<gui::screens::SliceView>("slices"); v && ! v->starts.empty() &&
                v->pads[static_cast<std::size_t>(selectedTrack())].type == 0) // a SAMPLE track with a sample
                mask |= surface::kSliceMode;
        }
        if (const auto* popup = shell_.topPopup(); popup && popup->capturesPads())
            return surface::kCapturePads | // TRACK mode, REC and the pads' SLICE mode stay the screen's
                   (mask & (surface::kNoTrackMode | surface::kCaptureRec | surface::kSliceMode | surface::kSliceScreen));
        return mask;
    }
    long long knobSteps(int knob0) const override
    {
        if (knob0 < 0 || knob0 >= base::kKnobs)
            return 0;
        const auto* spec = shell_.strip().model().columns[static_cast<std::size_t>(knob0)].spec;
        if (spec == nullptr || ! (spec->coarseStep > 0) || spec->kind == gui::ColumnSpec::Kind::Enum ||
            spec->kind == gui::ColumnSpec::Kind::Bool)
            return 0;
        if (spec->coarseFor != nullptr)
            return 100; // a live-sized time knob: cap the fast-turn multiplier at ×2 whatever the value's tier
        return std::llround(static_cast<double>(spec->maxValue - spec->minValue) / static_cast<double>(spec->coarseStep));
    }
    void safeEject() override
    {
        if (platform_ == nullptr || ! platform_->caps().safeEject)
            return;
        if (document_ != nullptr && document_->saving())
        {
            // A failed save must not be followed by an automatic eject or a success message.
            shell_.showToast("USB STOP: saving. Try again when finished");
            return;
        }
        auto& storage = platform_->storage();
        int ejected = 0;
        const auto volumes = storage.volumes();
        if (! storage.usbMedia().verified)
        {
            shell_.showToast("USB STOP: cannot verify mounts. Keep media inserted");
            return;
        }
        // The last blink before the hold ends may be dark. Keep the lamp lit through a slow sync.
        if (auto* panel = platform_->panel(); panel && panel->caps().lamps && ! storage.usbMedia().roots.empty())
        {
            panel->setLamp(hal::Control::UsbConnect, {0, 255, 0}, 255);
            panel->commitLamps();
        }
        bool bootStick = storage.usbMedia().bootStick;
        std::string lastError;
        for (const auto& v : volumes)
            if (v.removable)
            {
                if (storage.protectsVolume(v))
                {
                    bootStick = true;
                    continue;
                }
                if (loadingFrom(v.mountPoint))
                {
                    lastError = "Sample loading. Try again when it finishes";
                    continue;
                }
                if (auto r = storage.eject(v.id); r)
                    ++ejected;
                else
                {
                    lastError = r.error().message;
                    APP_LOG_WARN("surface", "eject %s: %s", v.id.c_str(), lastError.c_str());
                    if (plugins_ != nullptr && plugins_->loadedFrom(v.mountPoint))
                        lastError = "Plug-ins in use. Keep the stick inserted";
                    else if (decks_ != nullptr && decks_->openFrom(v.mountPoint))
                        lastError = "DECK song in use. Keep the stick inserted";
                }
            }
        // The platform flushes before unmounting. Refresh the lamp immediately, even on partial success.
        if (ejected > 0 || ! lastError.empty())
        {
            const auto remaining = storage.volumes();
            if (! storage.usbMedia().verified)
                lastError = "Cannot verify removal. Keep media inserted";
            bootStick = bootStick || storage.usbMedia().bootStick;
            for (const auto& v : remaining)
                if (v.removable && ! storage.protectsVolume(v) && lastError.empty())
                    lastError = "Media still mounted. Keep it inserted";
        }
        if (! lastError.empty())
            shell_.showToast("USB STOP: " + lastError);
        else if (ejected > 0 && bootStick)
            shell_.showToast("USB STOP: other media ejected. Keep the boot stick inserted");
        else if (ejected > 0)
            shell_.showToast("USB STOP: the media can be removed");
        else if (bootStick)
            shell_.showToast("USB STOP: keep boot stick inserted until power off");
        else
            shell_.showToast("USB STOP: nothing to remove");
    }
    bool loadingFrom(std::string_view root) const noexcept
    {
        return samples_ && (samples_->pool().loadingFrom(root) || samples_->preview().loadingFrom(root));
    }
    bool usbBusy(hal::UsbMedia usb) const noexcept
    {
        if (! usb.verified || (document_ && document_->saving()))
            return true;
        for (const auto& root : usb.roots)
            if (loadingFrom(root))
                return true;
        return false;
    }
    bool canHoldBackToExit() const override { return exitToBootmenu_ && ! shell_.popupOpen(); }
    void exitToBootmenu() override
    {
        if (exitToBootmenu_)
            exitToBootmenu_();
        else
            shell_.showToast("Boot menu not active");
    }

private:
    bool noteTrack() const noexcept { return perf_.track(perf_.currentScene(), selectedTrack()).noteTrack; }
    std::string_view target(Destination d) const noexcept
    {
        switch (d)
        {
        case Destination::TouchStrip:
            return "utility.touchStrip.live";
        case Destination::SceneManager: return "sceneManager";
        case Destination::SetScale: return noteTrack() ? "track.setScaleMidi" : "track.playback.setScale";
        case Destination::SetSlice: return "track.playback.setSlice";
        case Destination::LiveSampling: return "sampling.live";
        case Destination::Generate: return "track.generate";
        }
        return {};
    }

    gui::Shell& shell_;
    const domain::Performer& perf_;
    hal::Platform* platform_;
    const Document* document_;
    SampleHost* samples_;
    const PluginHost* plugins_;
    const DeckHost* decks_;
    const std::function<void()>& exitToBootmenu_;
};

SurfaceHost::SurfaceHost(gui::Shell& shell, edit::CommandBus& bus, EngineHost* engine, SettingsValues* settings,
                         hal::Platform* platform, const Document* document, SampleHost* samples,
                         const PluginHost* plugins, const DeckHost* decks)
    : shell_(shell), engine_(engine), settings_(settings), platform_(platform),
      perf_(bus, engine != nullptr ? &engine->bridge() : nullptr), recorder_(bus),
      port_(std::make_unique<Port>(shell, perf_, platform, document, samples, plugins, decks, exitToBootmenu)),
      router_(perf_, *port_)
{
    if (platform_ != nullptr && platform_->board().id == "djs1000")
        port_->djs = std::make_unique<DjsSection>(shell_, *port_, engine_, settings_);
    router_.log = [](const std::string& line) { APP_LOG_DEBUG("surface", "%s", line.c_str()); };
    // A lane being recorded rests in the engine while its move goes on (the knob / strip is heard).
    recorder_.onLive = [this](int scene, int track, std::string_view key, bool live)
    {
        if (const auto* spec = params::find(key))
            postLane(engine::bridge::ControlId::MotionLive, static_cast<int>(spec->id), live, track, scene, scene);
        else if (restPluginLane)
            restPluginLane(scene, track, key, false, live);
    };
    // A lane taken over with REC off rests in the engine until the pass ends (or the message thread ends it first).
    recorder_.onTakeOver = [this](int scene, int track, std::string_view key, bool on)
    {
        if (const auto* spec = params::find(key))
            postLane(engine::bridge::ControlId::MotionTakeOver, static_cast<int>(spec->id), on, track, scene);
        else if (restPluginLane)
            restPluginLane(scene, track, key, true, on);
    };
    // A track exchange: the engine moves the lanes' live and take-over state in the block that applies it; the
    // recorder's moves and take-overs go with their tracks now, so what it ends later ends on the right lane, and the
    // events the engine pushed before that block are translated when they are drained. One the engine did not get
    // (the bridge's queue full): the recorder ends its lanes on the old tracks and begins them on the new ones.
    if (engine_ != nullptr)
    {
        exchangeHook_ = engine_->sync().addExchangeHook([this](int scene, int a, int b) {
            exchanged_.posted(static_cast<std::uint32_t>(engine_->sync().stats().exchanges), scene, a, b);
            for (auto& l : lanes_) // still waiting: they reach the engine after the exchange
                if (l.scene == scene)
                    l.a = engine::exchangedTrack(l.a, a, b);
            recorder_.exchangeTracks(scene, a, b);
        });
        unpostedHook_ = engine_->sync().addExchangeHook(
            [this](int scene, int a, int b) { recorder_.exchangeTracks(scene, a, b, false); }, true);
    }
    // The ANALOG FILTER section: ACTIVE toggles afs.active, DRIVE and HP CUTOFF set their afs.* values (0–1023; LP
    // CUTOFF / RESONANCE act on the analog board only).
    router_.analogFilter = [this](const hal::ControlEvent& e)
    {
        auto& values = shell_.values();
        using Kind = hal::ControlEvent::Kind;
        if (e.control == hal::Control::AfsActive)
        {
            if (e.kind == Kind::Press)
                shell_.command({"afs.toggleActive"});
            return;
        }
        if (e.kind != Kind::Value)
            return;
        const std::string_view key = e.control == hal::Control::AfsDrive      ? "afs.drive"
                                     : e.control == hal::Control::AfsHpCutoff ? "afs.hpCutoff"
                                                                              : std::string_view {};
        if (! key.empty() && values.spec(key) != nullptr)
            values.set(key, 0, static_cast<float>(e.value));
    };
}

SurfaceHost::~SurfaceHost()
{
    if (engine_)
        engine_->triggers().setSilent(false);
    if (engine_ != nullptr && exchangeHook_ != 0)
        engine_->sync().removeExchangeHook(exchangeHook_);
    if (engine_ != nullptr && unpostedHook_ != 0)
        engine_->sync().removeExchangeHook(unpostedHook_);
}

void SurfaceHost::control(const hal::ControlEvent& e, double nowMs)
{
    nowMs_ = std::max(nowMs_, nowMs);
    const bool latched = router_.shiftLatched();
    router_.handle(e, nowMs);
    if (latched != router_.shiftLatched())
        shell_.showToast(router_.shiftLatched() ? "SHIFT ON" : "SHIFT OFF");
    updatePadsSilent();
    changed_ = true;
}

void SurfaceHost::holdPads(bool on)
{
    padsHeld_ = on;
    updatePadsSilent();
}

void SurfaceHost::updatePadsSilent()
{
    if (engine_)
        engine_->triggers().setSilent(padsHeld_ || perf_.padsSilent());
}

void SurfaceHost::readSettings()
{
    if (settings_ == nullptr)
        return;
    const auto get = [this](std::string_view key) { return static_cast<int>(std::lround(settings_->get(key, 0))); };
    surface::SurfaceOptions o = router_.options();
    o.feel.curve = static_cast<domain::VelocityCurve>(std::clamp(get("pads.velocityCurve"), 0,
                                                                 static_cast<int>(domain::VelocityCurve::Fixed)));
    o.shiftLatch = get("pads.shiftLatch") != 0;
    o.modeHoldMs = get("pads.modeSelectResponse") != 0 ? 1000.0 : 0.0; // OVER 1sec
    o.silentTrack = get("pads.trackMode") == 1;                         // TRACK MODE SILENT
    o.shiftPick = get("pads.trackMode") == 2;                           // TRACK MODE SHIFT+PAD
    o.preCountBars = get("transport.preCount");
    o.stopCutsAll = get("transport.stopCutsAll") != 0; // FIRST PRESS CUTS ALL
    o.stripApplyTo = std::clamp(static_cast<int>(std::lround(settings_->get("ribbon.applyTo", model::ribbon::kDefaultApplyTo))), 0, 2);
    o.stripRepeatZones = get("ribbon.repeatZones");
    o.brightness = static_cast<surface::LampBrightness>(std::clamp(get("lamps.brightness"), 0, 3));
    o.mutedPadLevel = surface::mutedPadLevel(get("lamps.mutedBrightness")); // MUTE LED BRIGHTNESS
    o.motionStepLeds = get("lamps.motionSteps") != 0;
    o.padPalette = static_cast<surface::PadPalette>(std::clamp(get("lamps.padPalette"), 0, surface::kPadPalettes - 1));
    o.sliceTrackColour = get("lamps.slicePadColour") == 1; // SLICE PAD COLOR: TRACK COLOR
    o.trigFlash = get("lamps.trigFlash") != 0;             // PAD TRIG FLASH
    o.sequenceFollow = static_cast<base::SequenceFollow>(get(base::BarSelection::kFollowSetting));
    o.chainAsHeld = get("seq.chainOrder") == 1; // CHAIN ORDER: ORDER HELD
    namespace at = model::aftertouch; // AFTERTOUCH FEEL (machine): the static stages of the pad pressure
    o.pressureFeel.sensitivity = std::clamp(get("pads.atSensitivity"), at::kSensitivityMin, at::kSensitivityMax);
    o.pressureFeel.curve = static_cast<domain::VelocityCurve>(
        std::clamp(get("pads.atCurve"), 0, static_cast<int>(domain::VelocityCurve::Soft3)));
    o.pressureFeel.threshold = std::clamp(get("pads.atThreshold"), 0, at::kThresholdMax);
    router_.setOptions(o);
    perf_.setMuteMemory(model::mutes::memoryOf(get("seq.muteMemory"))); // MUTE / SOLO MEMORY
    recorder_.setOffLaneTurnsOn(get("motion.recOffLane") == 0);          // REC INTO OFF LANE: TURN ON / LEAVE OFF
    // BAR MODE: 4 BARS plays and shows a pattern's first 64 steps (the rest stays stored) and hides the 8-bar keys.
    const auto barMode = model::barModeOf(static_cast<int>(std::lround(settings_->get("seq.barMode", 0))));
    perf_.setBarMode(barMode);
    recorder_.setMaxPatternSteps(model::maxSteps(barMode));
    if (engine_ != nullptr)
    {
        engine_->engine().setDeckBarStart(get("deck.syncStart") == 0, model::maxBars(barMode));
        engine_->sync().setMaxPatternSteps(perf_.bus().project(), model::maxSteps(barMode));
        engine_->triggers().setFeel(o.feel); // the fast path's pad curve
    }
}

void SurfaceHost::postLane(engine::bridge::ControlId id, int paramId, bool flag, int track, int scene, int b)
{
    if (engine_ == nullptr)
        return;
    lanes_.push_back({id, paramId, flag, track, b, scene});
    flushLanes();
}

void SurfaceHost::flushLanes()
{
    std::size_t sent = 0;
    while (sent < lanes_.size())
    {
        const Lane& l = lanes_[sent];
        if (! engine_->bridge().control(l.id, static_cast<float>(l.paramId), l.flag, l.a, l.b))
            break;
        ++sent;
    }
    lanes_.erase(lanes_.begin(), lanes_.begin() + static_cast<std::ptrdiff_t>(sent));
}

bool SurfaceHost::frame(double nowMs, const engine::UiFeed* feed)
{
    nowMs_ = std::max(nowMs_, nowMs);
    if (! lanes_.empty())
        flushLanes();
    const auto revision = settings_ != nullptr ? settings_->revision() : 0;
    if (revision != settingsReadRevision_ || nowMs - settingsReadMs_ >= kSettingsEveryMs)
    {
        settingsReadRevision_ = revision;
        settingsReadMs_ = nowMs;
        readSettings();
    }
    if (const bool direct = engine_ != nullptr && engine_->padsDirect(); direct != router_.directPads())
        router_.setDirectPads(direct);
    if (feed != nullptr)
    {
        perf_.observe(feed->playing, feed->scene, feed->pattern, feed->blocks);
        perf_.observeQueued(feed->pendingScene, feed->pendingPattern);
        perf_.observeChain(feed->chainActive, feed->chainNext);
        perf_.observeLinkedPads(feed->stripRootPads ? feed->stripTrack : -1, feed->stripPadKeys);
        perf_.observeOwnTranspose(feed->ownTranspose);
        if (port_->djs)
            port_->djs->frame(*feed, perf_.nudging() != 0);
    }
    if (engine_ != nullptr)
    {
        engine::EngineEvent ev;
        while (engine_->engine().events().pop(ev))
        {
            exchanged_.translate(ev, perf_.currentScene());
            if (ev.kind == engine::EngineEvent::Kind::MidiParam && ev.value >= 0 && ev.value < params::kParamCount)
                motionGesture(params::spec(static_cast<params::ParamId>(ev.value)).key,
                              base::Scope::ofTrack(base::SceneIndex {ev.step}, base::TrackIndex {ev.track}), static_cast<double>(ev.amount));
            if (! recorder_.onEvent(ev, perf_.currentScene(), perf_.currentPattern()) && ! perf_.onEngineEvent(ev) &&
                engineEvent)
                engineEvent(ev);
        }
    }
    {
        const auto clock = feed != nullptr ? motionClock(*feed) : std::nullopt;
        const int pitchMode =
            settings_ != nullptr ? static_cast<int>(std::lround(settings_->get("ribbon.pitchMode", 0))) : 0;
        const domain::StripTake strip {perf_.stripMode(), perf_.stripPosition(),
                                       feed != nullptr ? feed->ribbonTargets : std::uint16_t {0}, pitchMode};
        recorder_.stripFrame(clock ? &*clock : nullptr, strip, nowMs_);
        noticeFrozenPitch(feed, strip);
        recorder_.motionFrame(clock ? &*clock : nullptr, nowMs_);
        const auto playing = feed != nullptr ? playClock(*feed) : std::nullopt;
        recorder_.takeOverFrame(playing ? &*playing : nullptr);
    }
    recorder_.update(perf_.recArmed(), perf_.transport() != domain::TransportState::Stopped);
    router_.frame(nowMs);
    updatePadsSilent();
    // The status row: REC armed, the pads' MUTE / SOLO badge.
    auto& st = shell_.state();
    const auto copy = perf_.stepCopyStatus();
    shell_.setStepCopy(copy.source, copy.destination);
    st.recArmed = perf_.recArmed();
    st.stripMode = perf_.stripMode();
    st.stripHold = perf_.stripHold();
    st.stripScratch = perf_.stripScratch();
    using View = gui::UiState::PadMuteView;
    st.padMuteView = router_.pads().latching()                        ? View::Latch // mute latch: MUTE + TRACK held
                     : router_.pads().muteHeld()                      ? View::Solo
                     : perf_.muteArmed()                              ? View::Armed // waiting for the pattern end
                     : router_.pads().mode() == domain::PadMode::Mute ? View::Mute
                                                                      : View::None;
    if (perf_.takeArmCanceled())
        shell_.showToast("ARM CANCELED");
    const int step = playheadStep(feed);
    const int previousBar = st.bars.shown();
    router_.setPlayStep(step);
    paintLamps(nowMs, feed, step);
    // The header's bar counter shows what the BAR lamps do.
    const int steps = perf_.patternLength(perf_.currentScene(), perf_.currentPattern());
    const int maxBars = model::maxBars(perf_.barMode()), playBar = step < 0 ? -1 : step / base::kStepsPerBar;
    const bool barsChanged = steps != st.patternSteps || maxBars != st.maxBars || playBar != st.playBar;
    st.patternSteps = steps;
    st.maxBars = maxBars;
    st.playBar = playBar;
    const bool changed = changed_ || barsChanged || st.bars.shown() != previousBar;
    changed_ = false;
    return changed;
}

void SurfaceHost::motionGesture(std::string_view key, base::Scope scope, double value)
{
    if (engine_ == nullptr || ! scope.isTrack())
        return;
    const auto clock = playClock(engine_->feed());
    if (! clock || clock->scene != scope.scene.value())
        return;
    const int track = scope.track.value();
    if (perf_.recArmed() && recorder_.motionRecordable(clock->scene, track, key) &&
        recorder_.motionMove(*clock, track, key, value, nowMs_))
        return;
    recorder_.takeOver(*clock, track, key); // not recorded: a lane that plays is taken over until the pass ends
}

void SurfaceHost::motionGesture(const domain::PluginTarget& target, int scene, int track, double value, double nowMs)
{
    constexpr double kNoticeMs = 1000.0; // of rest before the toast comes again
    if (engine_ == nullptr || target == nullptr)
        return;
    nowMs_ = std::max(nowMs_, nowMs);
    const auto clock = playClock(engine_->feed());
    if (! clock || clock->scene != scene)
        return;
    if (perf_.recArmed() && recorder_.motionRecordable(scene, track, target->key))
    {
        if (recorder_.motionMove(*clock, track, target->key, value, nowMs_, target))
            return;
        const auto& moved = perf_.bus().project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];
        if (moved.motionRec && ! domain::scenes::roomForPluginLane(moved, clock->pattern, target->key))
        {
            if (nowMs_ - lanesFullMs_ >= kNoticeMs)
                shell_.showToast("NO MORE PLUG-IN MOTION LANES ON THIS TRACK");
            lanesFullMs_ = nowMs_;
        }
    }
    recorder_.takeOver(*clock, track, target->key);
}

std::optional<domain::MotionClock> SurfaceHost::playClock(const engine::UiFeed& feed) const
{
    if (engine_ == nullptr || ! feed.playing || feed.ppq < 0)
        return std::nullopt;
    return domain::MotionClock {feed.scene, feed.pattern, feed.heardPpq, feed.patternStartPpq, feed.runStartPpq};
}

std::optional<domain::MotionClock> SurfaceHost::motionClock(const engine::UiFeed& feed) const
{
    return perf_.recArmed() ? playClock(feed) : std::nullopt;
}

// The strip's PITCH bends a PLUGIN track's plug-in (Engine::stepStripBends), but a frozen one plays its print at the
// pitch it was recorded at: the print is locked to the pattern, and resampling it would move it off the beat, while
// at the recorded tempo it plays without a stretcher. Rather than leave the gesture silently without effect, the toast
// says so when the strip starts acting on a frozen track; again only once it has let go of all of them.
void SurfaceHost::noticeFrozenPitch(const engine::UiFeed* feed, const domain::StripTake& strip)
{
    std::uint16_t frozen = 0;
    if (feed != nullptr && strip.mode == static_cast<int>(model::ribbon::Mode::Pitch) && strip.position >= 0)
    {
        const auto& scene = perf_.bus().project().scenes[static_cast<std::size_t>(feed->scene % base::kScenes)];
        for (int t = 0; t < base::kTracks; ++t)
            if ((strip.targets & (1u << t)) != 0 && scene.tracks[static_cast<std::size_t>(t)].isFrozen())
                frozen = static_cast<std::uint16_t>(frozen | (1u << t));
    }
    if (frozen != 0 && frozenBent_ == 0)
        shell_.showToast("FROZEN TRACK: PITCH NOT APPLIED");
    frozenBent_ = frozen;
}

int SurfaceHost::playheadStep(const engine::UiFeed* feed) const noexcept
{
    if (feed == nullptr || (! feed->playing && perf_.transport() != domain::TransportState::Paused))
        return -1;
    const int length = std::clamp(perf_.patternLength(feed->scene, feed->pattern), 1, base::kStepsPerPattern);
    const auto& scene = perf_.bus().project().scenes[static_cast<std::size_t>(feed->scene % base::kScenes)];
    const auto& pattern = scene.patterns[static_cast<std::size_t>(feed->pattern % base::kPatterns)];
    return heardTrackStep(*feed, length, pattern.loops, port_->selectedTrack());
}

void SurfaceHost::paintLamps(double nowMs, const engine::UiFeed* feed, int playStep)
{
    auto* panel = platform_ != nullptr ? platform_->panel() : nullptr;
    if (panel == nullptr || ! panel->caps().lamps)
    {
        lampsAnimating_ = false;
        return;
    }
    if (nowMs - lampsMs_ < kLampFrameMs)
        return;
    lampsMs_ = nowMs;
    surface::LampFeed lf;
    lf.playStep = playStep;
    const auto usb = platform_->storage().usbMedia();
    lf.usbMounted = ! usb.verified || ! usb.roots.empty();
    lf.usbBusy = lf.usbMounted && port_->usbBusy(usb);
    if (feed != nullptr)
    {
        lf.playing = feed->playing && playStep >= 0;
        lf.beatPhase = feed->heardPpq - std::floor(feed->heardPpq);
        lf.afsOver = feed->afsOver >= engine::afs::kOverThreshold;
        lf.scratchStripLeds = feed->scratchStripLeds;
        if (feed->blocks != lampFeedBlock_)
        {
            lampFeedBlock_ = feed->blocks;
            lampFeedAtMs_ = nowMs;
        }
        // PAD TRIG FLASH: the counters are read on every lamp frame, the setting on or off, so turning it on flashes
        // only the triggers after it.
        trigFlashes_.observe(feed->trackHits, feed->blocks, nowMs);
        for (int t = 0; t < base::kTracks; ++t)
            lf.trackTrigMs[static_cast<std::size_t>(t)] = trigFlashes_.trigMs(t, nowMs);
        if (feed->stripRootPads)
        {
            lf.linkedScene = feed->scene;
            lf.linkedTrack = feed->stripTrack;
            lf.linkedRootPads = *feed->stripRootPads;
        }
        if (engine_ != nullptr && feed->scalePads.track >= 0)
        {
            lf.scaleScene = feed->scalePads.scene;
            lf.scaleTrack = feed->scalePads.track;
            const double blockMs = 1000.0 * engine::kBlockFrames / engine_->engine().sampleRate();
            for (std::size_t p = 0; p < lf.scaleHitMs.size(); ++p)
            {
                const auto block = feed->scalePads.blocks[p];
                if (block == 0 || block > feed->blocks)
                    continue;
                const double hit = lampFeedAtMs_ - static_cast<double>(feed->blocks - block) * blockMs;
                if (nowMs - hit < surface::kFlashMs)
                    lf.scaleHitMs[p] = hit;
            }
        }
    }
    const int scene = perf_.currentScene(), selected = port_->selectedTrack();
    const auto& picked = perf_.bus().project().scenes[static_cast<std::size_t>(scene & (base::kScenes - 1))]
                             .tracks[static_cast<std::size_t>(selected & (base::kTracks - 1))];
    if (router_.pads().mode() == domain::PadMode::Slice && picked.type == model::TrackType::Deck)
    {
        for (const auto& c : picked.deck.hotCues) // a deck's pads are its hot cues, each in its own colour
            if (c.pad >= 0 && c.pad < base::kPads)
            {
                lf.sliceColours[static_cast<std::size_t>(c.pad)] = c.pad % model::kPaletteColours;
                lf.sliceColoursPicked = static_cast<std::uint16_t>(lf.sliceColoursPicked | 1u << c.pad);
            }
    }
    else if (router_.pads().mode() == domain::PadMode::Slice)
        if (const auto* v = shell_.viewAs<gui::screens::SliceView>("slices"))
        {
            const auto first = static_cast<std::size_t>(v->area * v->areaStride);
            for (std::size_t pad = 0; pad < lf.sliceColours.size() && first + pad < v->starts.size(); ++pad)
                lf.sliceColours[pad] = v->colours[first + pad];
            lf.sliceColoursPicked = static_cast<std::uint16_t>(v->colourOverrides >> first);
        }
    lf.afsActive = shell_.values().spec("afs.active") != nullptr && shell_.values().get("afs.active", 0) >= 0.5f;
    surface::LampFrame f;
    router_.lamps(f, lf, nowMs);
    if (port_->djs)
        port_->djs->lamps(f);
    lampsAnimating_ = surface::apply(f, nowMs, router_.options().brightness, *panel);
}
} // namespace app
