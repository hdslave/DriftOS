// The physical UI in the application (plan §12.3): the surface's input router over the domain's Performer and the GUI
// shell. GuiHost hands it every control event (it decides what reaches the shell) and calls frame() once per UI frame:
// the engine feed for the transport and the scene / pattern, the UTILITY settings it follows (PAD CURVE,
// PAD MODE SELECT RESPONSE, TRACK MODE, PRE-COUNT, PAD/BUTTON BRIGHTNESS, MUTE LED BRIGHTNESS), the timed parts, the
// lamps on the platform's panel (≤ 60 Hz) and the status row's REC / MUTE / SOLO state. It drains the engine's event
// queue: the recording events go to the domain's Recorder (one undo step per pass), every other event to `engineEvent`
// (the one consumer of the queue: other areas hook in there).
//
// The shell port maps the surface's Destinations to screen ids and declares which controls a screen takes for itself
// (kCaptures below: the capture masks of plan §12.2, kept here until ScreenSpec carries them). UI thread only.
#pragma once

#include "base/Types.h"
#include "domain/EventExchange.h"
#include "domain/Performer.h"
#include "domain/Recorder.h"
#include "surface/InputRouter.h"
#include "surface/ShellPort.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

namespace edit
{
class CommandBus;
}
namespace engine
{
struct EngineEvent;
struct UiFeed;
namespace bridge
{
enum class ControlId : std::uint8_t;
}
}
namespace gui
{
class Shell;
}
namespace hal
{
class Platform;
}

namespace app
{
class DeckHost;
class Document;
class EngineHost;
class PluginHost;
class SampleHost;
class SettingsValues;

class SurfaceHost
{
public:
    SurfaceHost(gui::Shell& shell, edit::CommandBus& bus, EngineHost* engine, SettingsValues* settings,
                hal::Platform* platform, const Document* document = nullptr, SampleHost* samples = nullptr,
                const PluginHost* plugins = nullptr, const DeckHost* decks = nullptr);
    ~SurfaceHost();

    void control(const hal::ControlEvent& e, double nowMs);
    // While the boot film covers the screens a pad only ends it: the hits that go straight to the engine are silent.
    void holdPads(bool on);
    // After the UI state is filled. True requests a redraw for an input event or a change to the shown bar.
    bool frame(double nowMs, const engine::UiFeed* feed);
    bool lampsAnimating() const noexcept { return lampsAnimating_; }

    domain::Performer& performer() noexcept { return perf_; }
    surface::InputRouter& router() noexcept { return router_; }
    domain::Recorder& recorder() noexcept { return recorder_; }
    // MOTION RECORD: a parameter of a track was moved (a knob, a controller): with REC armed and the engine playing, a
    // move of its lane (domain::Recorder::motionMove) when domain::motionRecordable; while playing and not recorded, the
    // take-over of a lane that plays (domain::Recorder::takeOver).
    void motionGesture(std::string_view key, base::Scope scope, double value);
    // The same for a parameter of a plug-in on (scene, track), whatever moved it (PluginHost::takeMotion, every UI frame
    // before frame()). A track has room for base::kPluginLanes such lanes in a pattern: a move that finds none is not
    // recorded, and a toast says so once.
    void motionGesture(const domain::PluginTarget& target, int scene, int track, double value, double nowMs);
    // Where the recorder's rests of plug-in lanes go (PluginHost::setMotionRest): `taken` a take-over, else a move.
    std::function<void(int scene, int track, std::string_view key, bool taken, bool on)> restPluginLane;

    // The engine events that are not the recorder's (scene switches, MIDI, overloads …).
    std::function<void(const engine::EngineEvent&)> engineEvent;
    // Requests a return to the launcher from either boot menu shortcut.
    std::function<void()> exitToBootmenu;

private:
    class Port;
    void readSettings();
    void updatePadsSilent();
    // MOTION RECORD's clock: REC armed and the engine playing (else none); playClock: the engine playing.
    std::optional<domain::MotionClock> motionClock(const engine::UiFeed&) const;
    std::optional<domain::MotionClock> playClock(const engine::UiFeed&) const;
    int playheadStep(const engine::UiFeed* feed) const noexcept;
    void noticeFrozenPitch(const engine::UiFeed* feed, const domain::StripTake& strip);
    void paintLamps(double nowMs, const engine::UiFeed* feed, int playStep);
    // The recorder's lane messages (MotionLive, MotionTakeOver) in order: one the bridge's queue had no room for waits
    // with those after it and is posted again each frame (a lost "ended" would leave a lane silent). `scene`: the
    // lane's; an exchange posted meanwhile reaches the engine first, so it renumbers the waiting ones of its scene.
    void postLane(engine::bridge::ControlId id, int paramId, bool flag, int track, int scene, int b = 0);
    void flushLanes();

    gui::Shell& shell_;
    EngineHost* engine_;
    SettingsValues* settings_;
    hal::Platform* platform_;
    domain::Performer perf_;
    domain::Recorder recorder_;
    std::unique_ptr<Port> port_;
    surface::InputRouter router_;
    double settingsReadMs_ = -1e12, lampsMs_ = -1e12;
    std::uint64_t settingsReadRevision_ = 0;
    double lampFeedAtMs_ = 0.0;
    double nowMs_ = 0.0; // the latest input or frame time (MOTION RECORD's moves)
    std::uint64_t lampFeedBlock_ = 0;
    int exchangeHook_ = 0;   // EngineSync's: a track exchange moves the recorder's moves with their tracks
    int unpostedHook_ = 0;   // ... and one the engine did not get: the recorder sends its lanes again
    domain::EventExchange exchanged_; // events in the queue that predate a posted exchange: their tracks moved
    struct Lane
    {
        engine::bridge::ControlId id;
        int paramId = 0;
        bool flag = false;
        int a = 0, b = 0;
        int scene = 0;
    };
    std::vector<Lane> lanes_;
    bool changed_ = true;
    bool padsHeld_ = false;
    bool lampsAnimating_ = false;
    double lanesFullMs_ = -1e12; // the last plug-in move the track had no lane for (one toast a gesture)
    std::uint16_t frozenBent_ = 0; // the frozen tracks the strip's PITCH last acted on (noticeFrozenPitch)
    surface::TrigFlashes trigFlashes_; // PAD TRIG FLASH: when the engine last triggered each track (paintLamps)
};
} // namespace app
