// The screens' data and commands in the application (plan §12.2 viewmodel / domain commands): the GUI asks
// ScreenHost::view(name) for a screen's data struct (the <Name>View.h structs next to the screens) and sends
// ScreenHost::command(UiCommand) for every model edit or action that is not a parameter. The router maps both to the
// providers the app's areas register (app/views/*): a view provider fills its struct from the model and the engine and
// returns it; a command handler applies the edit (domain:: operations through the CommandBus, or a subsystem call).
//
// Command ids match exactly, or by prefix when registered with a trailing '.' ("arranger." takes every
// "arranger.*"); an exact registration wins over a prefix. Frame hooks run once per GUI frame before the shell builds
// (state that must follow the engine: queued scene switches, capture progress).
//
// Keys a screen reads that are neither catalogue parameters nor UTILITY settings (afs.*, render.*, seq.* …) are served
// by the area that owns them: addValues(prefix, source) puts a ParamSource for "prefix…" keys into values(), the layer
// the GUI's ModelParamSource falls back to (and which itself falls back to the UTILITY settings).
//
// Message thread only. Providers return pointers valid until the next call of the same provider.
#pragma once

#include "base/Types.h"

#include "gui/core/ScreenHost.h"
#include "model/Track.h"
#include "presets/PresetFiles.h"

#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace edit
{
class CommandBus;
}

namespace hal
{
class AnalogLoop;
class KeyBindings;
class Platform;
} // namespace hal

namespace gui
{
class GlyphAtlas;
struct UiState;
} // namespace gui

namespace domain
{
class Performer;
}

namespace app
{
class Document;
class EngineHost;
class AnalogFilterCv;
class ControllerHost;
class DeckHost;
class ExtAudioHost;
class MidiHost;
class PluginHost;
class PowerHost;
class SampleHost;
class SettingsValues;
class WaveTables;
class WebDisplay;
struct StripLive;

// What an area's providers may reach. Pointers may be null (no engine without a device is still an engine; no document
// with document=0; no platform in tests). `host` is set once the shell exists.
struct AppContext
{
    edit::CommandBus* bus = nullptr; // never null once the GUI runs
    EngineHost* engine = nullptr;
    SampleHost* samples = nullptr;
    WaveTables* waveTables = nullptr;      // TIME STRETCH WAVE's tables (null: tests)
    Document* document = nullptr;
    SettingsValues* settings = nullptr;
    hal::Platform* platform = nullptr;
    MidiHost* midi = nullptr;              // the MIDI ports (null: midi=0, tests)
    ExtAudioHost* extAudio = nullptr;      // the external audio interface (null: no master device, tests)
    ControllerHost* controllers = nullptr; // the MIDI controllers (null: no MIDI, tests)
    hal::KeyBindings* keys = nullptr;      // KEYBOARD MAP (null: the platform has no keyboard)
    const StripLive* strip = nullptr;      // the touch strip's live contact (null: not observed)
    PowerHost* power = nullptr;            // SCREEN SAVER / AUTO STANDBY / LCD BRIGHTNESS (null: tests)
    PluginHost* plugins = nullptr;         // PLUGIN tracks' CLAP host (null: plugins=0, tests)
    DeckHost* decks = nullptr;             // the DECK tracks' songs (null: tests)
    presets::Root fxPresetsFolder;         // the built-in effects' user presets (app/PresetsRoot.h, "FX")
    hal::AnalogLoop* analogLoop = nullptr; // the unit's analog filter board (null: a computer, tests)
    AnalogFilterCv* analogCv = nullptr;    // owns the DAC when its worker started
    std::filesystem::path synthPresetFile;
    gui::GlyphAtlas* atlas = nullptr; // one that is loaded already: taken if the screen has its scale (null: none)
    gui::ScreenHost* host = nullptr;
    // Why the open project may not be replaced or left now (OPEN, CREATE NEW, the boot menu): a take still armed,
    // recording or finishing (the sampling session sets it). "" or null: it may.
    std::function<std::string()> projectChangeBlocked;
    // The same for IMPORT SCENE into one scene (0-based): an unsaved take there, or one on its way there.
    std::function<std::string(int scene)> sceneImportBlocked;
    std::function<bool()> unsavedTakes; // some scene has a take not saved yet
    domain::Performer* performer = nullptr; // panel transport, for a PLAY requested during OPEN; what a new step takes
    std::map<std::string, std::string, std::less<>> audioOverrides;
    std::function<std::string()> driftnetStatus;
    WebDisplay* webDisplay = nullptr;
    std::function<void()> exitToBootmenu;
    bool bootFilm = false; // a film to play at start-up is installed (UTILITY offers BOOT FILM)
    std::function<void(int)> stripMode;
    // STRIP QUICK MAP: while strip MODE is held, a control the user moves joins the strip's USER bank (SystemArea).
    // The surface fills these (GuiHost): armed while a plain MODE press is down, `hold` tells presses apart, `used`
    // keeps the release from cycling the mode or opening the editor, `mode` is the strip's model::ribbon::Mode.
    struct StripQuickMap
    {
        std::function<bool()> armed;
        std::function<std::uint32_t()> hold;
        std::function<void()> used;
        std::function<int()> mode;
        std::function<void(const std::string&)> map; // SystemArea's; rememberStrip calls it
    } stripQuickMap;
    std::vector<std::string> stripRecent;
    std::uint64_t stripGeneration = 0;
    void rememberStrip(std::string key);
    std::function<bool(const std::filesystem::path&, std::function<void()>)> trashSample;
    // FILES owns the reference scan and move. A take must still be current when the user confirms it.
    struct SampleNameRequest
    {
        std::filesystem::path file;
        bool save = false;
        std::function<bool()> current;
        std::function<void()> kept;
    };
    std::function<bool(SampleNameRequest)> nameSample;
    std::function<void(const std::filesystem::path&, const std::filesystem::path&)> sampleMoved;
    std::function<bool(const std::filesystem::path&)> openChop;
    // CHOP's slice editor on a file already cut: where each slice starts (a fraction, 0 … 1, of the file's length), the
    // one to open on (−1: none is chosen yet), and each one's own sound on the track (empty: as it is in the file).
    struct ChopCuts
    {
        ChopCuts(std::vector<double> at) : starts(std::move(at)) {}
        std::vector<double> starts;
        int selected = -1;
        std::vector<model::SliceSound> sounds {}; // one a start
    };
    std::function<bool(const std::filesystem::path&, ChopCuts)> openChopAt;
    std::function<void(std::string_view, base::Scope, double)> motionGesture;
    // MOTION RECORD: a move of (scene, pattern, track 0-based, lane key) records now (RECORDED MOTION's RECORDING).
    std::function<bool(int, int, int, std::string_view)> motionMoving;
    // The UI's selection (1-based track / scene / pattern as UiState holds them).
    const gui::UiState* state() const;
};

class UiRouter
{
public:
    using Command = std::function<bool(const gui::UiCommand&)>;
    using View = std::function<const void*()>;
    using Frame = std::function<void(double nowMs)>;

    void addCommand(std::string_view idOrPrefix, Command c);
    void addView(std::string_view name, View v);
    void addFrame(Frame f) { frames_.push_back(std::move(f)); }
    // Keys outside the catalogue an area serves, asked after the catalogue and before the UTILITY settings (GuiHost
    // chains values()). Two ways to register, both must outlive the router:
    //   addValues(prefix, source)  every key starting with `prefix` (e.g. "afs."), longest prefix first;
    //   addValues(source)          the keys the layer's spec() knows (FX knobs and options, seq.triggerType, browse.*),
    //                              asked in registration order after the prefix layers.
    //                              A layer whose spec() knows no key is asked for live values only (liveOf).
    void addValues(std::string_view prefix, gui::ParamSource* source);
    void addValues(gui::ParamSource* layer) { values_.owned.push_back(layer); }
    // The layers as one ParamSource whose unknown keys go to `fallback` (null: unknown).
    gui::ParamSource& values() noexcept { return values_; }
    void setValuesFallback(gui::ParamSource* f) noexcept { values_.fallback = f; }

    // False: no handler, or the handler refused (the screen shows its own refusal).
    bool command(const gui::UiCommand& c) const;
    const void* view(std::string_view name) const;
    void frame(double nowMs) const;

    bool hasCommand(std::string_view id) const;
    std::size_t commands() const noexcept { return exact_.size() + prefixes_.size(); }
    std::size_t views() const noexcept { return views_.size(); }

private:
    class Values final : public gui::ParamSource
    {
    public:
        const gui::ColumnSpec* spec(std::string_view key) const override;
        float get(std::string_view key, std::uint16_t scope) const override;
        void set(std::string_view key, std::uint16_t scope, float value) override;
        bool reset(std::string_view key, std::uint16_t scope) override;
        void setParams(std::uint16_t scope, std::span<const ParamEdit> edits, std::uint64_t gesture = 0) override;
        bool lockOf(std::string_view key, std::uint16_t scope, int step, float& value) const override;
        void setLock(std::string_view key, std::uint16_t scope, int step, float value) override;
        void setLocks(std::uint16_t scope, std::span<const LockEdit> edits, std::uint64_t gesture = 0) override;
        int clearLocks(std::string_view key, std::uint16_t scope, base::StepMask steps, bool apply = true) override;
        int lockEndOf(std::string_view key, std::uint16_t scope, int step) const override;
        unsigned lockEnds(std::string_view key) const override;
        void setLockEnd(std::string_view key, std::uint16_t scope, int step, int mode) override;
        void setLockEnds(std::string_view key, std::uint16_t scope, base::StepMask steps, int mode) override;
        bool columnDisabled(std::string_view key, std::uint16_t scope) const override;
        bool liveOf(std::string_view key, std::uint16_t scope, float& value) const override;
        std::uint32_t liveSerial() const override; // the sum of every layer's
        std::uint32_t liveSerialOf(std::string_view key) const override; // the sum of every layer's for `key`
        std::uint32_t liveSerialAt(std::string_view key, std::uint16_t scope) const override; // ... at `scope`
        std::string_view motionKey(std::string_view key, std::uint16_t scope) const override;
        gui::ParamSource* find(std::string_view key) const;
        std::vector<std::pair<std::string, gui::ParamSource*>> layers; // longest prefix first
        std::vector<gui::ParamSource*> owned;                          // by spec(), in registration order
        gui::ParamSource* fallback = nullptr;
    };

    std::map<std::string, Command, std::less<>> exact_;
    std::vector<std::pair<std::string, Command>> prefixes_; // longest first
    std::map<std::string, View, std::less<>> views_;
    std::vector<Frame> frames_;
    Values values_;
};
} // namespace app
