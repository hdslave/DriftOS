// The GUI in the application (plan §12): the screens, the shell, the ParamSource over the document, the view state from
// the model and the engine feeds, and the software renderer into the platform's surface. Input: the panel / keyboard
// controls go through the physical UI (app/SurfaceHost: surface/ input router → domain::Performer, the rest to the
// shell); the touch screen (the desktop pointer) goes to the shell.
//
// The canvas (1280 × 768 lpx) is drawn at a scale an offline atlas exists for (1.0, else 0.625 = the unit's panel) into
// an offscreen buffer and copied centred into the window; frames in which nothing changed are not drawn (idle CPU).
// UI thread only.
#pragma once

#include "app/FrameStats.h"
#include "app/ModelParamSource.h"
#include "app/SettingsValues.h"
#include "app/UiRouter.h"
#include "gui/core/Shell.h"
#include "gui/render/GlyphAtlas.h"
#include "gui/render/Renderer.h"
#include "hal/Display.h"
#include "hal/Input.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace edit
{
class CommandBus;
}
namespace gui::film
{
class Player;
}

namespace app
{
class EngineHost;
class SurfaceHost;
class MidiMap;

class GuiHost
{
public:
    // `settingsFile`: where the UTILITY settings are kept (empty: not kept). `context`: what the screens' view and
    // command providers may reach (app/UiRouter.h); its bus and engine are filled in here, and its settings when the
    // application has none of its own (then the GUI keeps them in `settingsFile`).
    GuiHost(edit::CommandBus& bus, EngineHost* engine, std::string atlasDir, std::filesystem::path settingsFile = {},
            AppContext context = {});
    ~GuiHost();

    void control(const hal::ControlEvent& e, double nowMs);
    void touch(const hal::TouchEvent& e, double nowMs);
    // Web Display edits belong to the field the viewer saw. An empty string carries an editing key.
    std::uint32_t drawnTextFocus() const noexcept { return drawnTextFocus_; }
    void textInput(std::uint32_t focus, std::string_view text, gui::TextKey key, double nowMs);
    // Builds and, when something changed, draws and presents one frame. False: no frame was drawn.
    bool frame(hal::RenderSurface& surface, double nowMs);
    bool canIdle() const noexcept;
    // The boot film (gui/film/Player.h) covers the screens until it is over or an operation ends it; that operation
    // does nothing else, like the one that ends the screen saver, and a pad makes no sound. Everything behind it goes
    // on. Before the first frame.
    void playFilm(std::unique_ptr<gui::film::Player> film);
    void filmPresented(double nowMs);
    void endFilm(double nowMs);
    // Check again after draining input, before saving and leaving for the launcher.
    bool allowBootmenuExit();

    gui::Shell& shell() noexcept { return *shell_; }
    UiRouter& router() noexcept { return router_; }
    SurfaceHost& surface() noexcept { return *surface_; }
    AppContext& context() noexcept { return context_; }
    std::uint64_t framesDrawn() const noexcept { return drawn_; }
    // The last rendered image, in the renderer's own capture layout. Only the UI thread may read back GLES.
    bool captureFrame(gui::FrameCapture& out) const;
    // The last drawn canvas as a binary PPM (screenshot=<file> at quit; the console's "shot").
    bool writeScreenshot(const std::string& path) const;
    // Frame diagnostics (app/FrameStats.h; audio_diagnostics=1): on, each drawn frame is measured; off (the default),
    // frame() keeps nothing and reads no clock for them. Set before the first frame.
    void setFrameDiagnostics(bool on);
    const FrameStats* frameStats() const noexcept { return frameStats_.get(); }
    // The shutdown summary's "gui" lines; nothing when diagnostics are off or no frame was drawn.
    void reportFrameStats() const;

private:
    bool ensureRenderer(hal::RenderSurface& surface, std::string& error);
    // False when the event only ends the screen saver or the boot film (it, and the rest of its press or touch, go
    // nowhere).
    bool admit(const hal::ControlEvent& e, double nowMs);
    bool operation(double nowMs);
    std::uint32_t textFocus() const noexcept;
    bool filmKnobTurned(const hal::ControlEvent& e);
    void render(double nowMs, std::int64_t startNs, bool tickBeforeDrew); // dl_, on the screen
    // The film's part of a frame: whether it drew, or nothing when it is over and the screens are to be drawn.
    std::optional<bool> filmFrame(hal::RenderSurface& surface, double nowMs, std::int64_t startNs, bool tickBeforeDrew);
    void showFilmHome();

    edit::CommandBus& bus_;
    EngineHost* engine_;
    std::string atlasDir_;
    gui::ScreenRegistry screens_;
    gui::BodyRegistry bodies_;
    gui::PopupRegistry popups_;
    int pattern_ = 0;
    SettingsValues settings_;
    AppContext context_;
    UiRouter router_;
    ModelParamSource values_;
    std::unique_ptr<gui::Shell> shell_;
    std::unique_ptr<SurfaceHost> surface_;
    std::unique_ptr<MidiMap> midiMap_;
    std::uint32_t midiInSeen_ = 0, midiOutSeen_ = 0; // the ports' traffic the IN and OUT lights have shown
    gui::GlyphAtlas atlas_;
    std::unique_ptr<gui::Renderer> renderer_;
    class Presenter;
    Presenter* presenter_ = nullptr; // owned by renderer_
    gui::DrawList dl_;
    int canvasW_ = 0, canvasH_ = 0;
    hal::Size surfaceSize_ {};
    bool blanked_ = false;      // the screen saver's dark frame is on screen
    bool swallowTouch_ = false; // the touch that woke the screen, until it lifts
    // The press, or the finger on the strip, that woke the screen, until its release.
    hal::Control swallowControl_ = hal::Control::Count;
    std::uint64_t drawn_ = 0, visibleFrame_ = 0;
    std::uint32_t drawnTextFocus_ = 0;
    std::uint64_t drawnPluginScan_ = 0;
    gui::TextScrollCadence textScrollCadence_;
    bool atlasFailed_ = false;
    bool redrawPending_ = false;
    double refreshHz_ = 60.0;
    static constexpr double kWatchedHz = 30.0; // frames a second at most while the Web Display has a viewer
    double watchedGapMs_ = 25.0;               // the shortest gap between drawn frames then: 1000/30 less half a tick
    std::unique_ptr<FrameStats> frameStats_; // only while diagnostics are on
    bool lastTickDrew_ = false;              // the previous frame() call drew (its start is lastDrawnMs_)
    double lastDrawnMs_ = 0;

    std::unique_ptr<gui::film::Player> film_; // kept until its threads have ended
    bool filmShowing_ = false;
    bool filmDrawnOver_ = false; // the screens have been drawn since
    std::array<std::int16_t, hal::kControlCount> filmKnobs_ {}; // where each knob with a position stood; −1: not told yet
    double filmSinceMs_ = 0, filmHomeMs_ = 0;   // the screens' clock stands still behind the film
    std::unique_ptr<gui::Renderer> filmHome_;   // draws HOME into memory, for the film's splash
    gui::DrawList filmHomeList_;
    std::vector<std::uint32_t> filmHomePixels_;
};
} // namespace app
