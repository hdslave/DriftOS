// The UTILITY settings' values in the application (plan §12.2): the keys the UTILITY screens edit that are not model
// parameters (gui::screens::utility::findSetting — machine preferences, ports, channel maps, the touch strip's user
// ranges), as a ParamSource the GUI's ModelParamSource falls back to. Values start at the table's defaults; changed ones
// are kept in a small text file (one "key scope value" per line) written when they change. Message thread only.
//
// The keys the project stores (the MIDI switches and channel maps, the touch strip's user ranges: domain/SystemSettings)
// go to the project through the bus once attachProject() was called. Besides the table's values: a few text
// preferences ("audio.interface", "library.locations"), kept in the same file ("@key text" lines). The subsystems
// follow the values by polling revision() (app/MidiHost, app/ExtAudioHost).
#pragma once

#include "gui/core/ScreenHost.h"

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace edit
{
class CommandBus;
}

namespace model
{
struct Project;
}

namespace app
{
class SettingsValues final : public gui::ParamSource
{
public:
    // `file` empty: values live for the process only.
    explicit SettingsValues(std::filesystem::path file = {});

    const gui::ColumnSpec* spec(std::string_view key) const override;
    float get(std::string_view key, std::uint16_t scope) const override;
    void set(std::string_view key, std::uint16_t scope, float value) override;
    bool reset(std::string_view key, std::uint16_t scope) override;
    bool lockOf(std::string_view, std::uint16_t, int, float&) const override { return false; }
    void setLock(std::string_view, std::uint16_t, int, float) override {}

    // The project-stored keys go to `bus`'s project (null: kept here like the rest).
    void attachProject(edit::CommandBus* bus) noexcept { bus_ = bus; }

    // A hardware control can override an unscoped setting for this session. UTILITY edits clear the override.
    void setSession(std::string_view key, float value);
    bool inSession(std::string_view key) const { return sessions_.contains(key); }

    // Text preferences ("" when not set).
    std::string text(std::string_view key) const;
    void setText(std::string_view key, std::string value);
    // A list preference: lines of one text value.
    std::vector<std::string> list(std::string_view key) const;
    void setList(std::string_view key, const std::vector<std::string>& items);

    // Writes the changed values when there are unsaved ones; false on a write error.
    bool save();
    std::size_t size() const noexcept { return values_.size(); }
    // Bumped by every change of a preference (not of the project-stored keys: the project has its own changes).
    std::uint64_t revision() const noexcept { return revision_; }

private:
    void load();
    std::filesystem::path file_;
    std::map<std::pair<std::string, std::uint16_t>, float, std::less<>> values_;
    std::map<std::string, std::string, std::less<>> texts_;
    std::map<std::string, float, std::less<>> sessions_;
    edit::CommandBus* bus_ = nullptr;
    std::uint64_t revision_ = 0;
    bool unsaved_ = false;
};

// The persisted STRETCH ENGINE index follows the built-in backend table.
std::string_view stretchBackend(const gui::ParamSource* settings) noexcept;

// BAR MODE (UTILITY › PLAYBACK › SEQUENCE, model/BarMode.h): the most steps a pattern plays and shows, 64 in 4 BARS,
// 128 in 8 BARS and without settings.
int maxPatternSteps(const gui::ParamSource* settings) noexcept;

// AUTOSAVE (UTILITY › SYSTEM): whether timed recovery copies are written, and how long an unsaved edit waits for one.
struct AutosaveChoice
{
    bool on = true;
    double idleMs = 60000.0;
};
// The program's options come on top (app/Settings.h): `allowed` false (autosave=0) turns the copies off whatever the
// screen says, `fixedIdleMs` (autosave_interval) replaces its minutes. OFF on the screen counts with both.
AutosaveChoice autosaveChoice(const gui::ParamSource* settings, bool allowed = true,
                              std::optional<double> fixedIdleMs = std::nullopt) noexcept;

// RESUME (UTILITY › SYSTEM): the program starts with the last project, else with a new one. `allowed` false
// (driftos.conf's resume=0) always starts a new one. ON without settings.
bool resumesLastProject(const gui::ParamSource* settings, bool allowed = true) noexcept;

// SCENE BPM (UTILITY › PLAYBACK): what a switch to a scene with a tempo of its own does. Apply: the tempo steps to it.
// Ask: the player is asked first (FrameArea); a switch nobody asked for by hand keeps the tempo. Ignore: the tempo
// stays. Apply without settings.
enum class SceneBpmPolicy : std::uint8_t { Apply, Ask, Ignore };
SceneBpmPolicy sceneBpmPolicy(const gui::ParamSource* settings) noexcept;
// `scene` plays at the project's tempo, not at its own: with Ignore, and with Ask once it is selected (USE made them
// the same). For what is rendered, frozen or converted for it.
bool playsAtProjectTempo(const gui::ParamSource* settings, const model::Project& project, int scene) noexcept;
} // namespace app
