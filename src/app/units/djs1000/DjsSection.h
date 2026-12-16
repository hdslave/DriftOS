// DJS-1000 front-panel tempo, sync, FX and live sampling. UI thread only.
#pragma once

#include "app/units/djs1000/DeckTempo.h"
#include "hal/Input.h"

namespace engine
{
struct UiFeed;
}
namespace gui
{
class Shell;
}
namespace surface
{
class ShellPort;
struct LampFrame;
}

namespace app
{
class EngineHost;
class SettingsValues;

class DjsSection
{
public:
    DjsSection(gui::Shell& shell, surface::ShellPort& port, EngineHost* engine, SettingsValues* settings);

    bool control(const hal::ControlEvent& event);
    void frame(const engine::UiFeed& feed, bool nudging);
    void lamps(surface::LampFrame& frame) const;

private:
    bool following() const;
    void toggleSync();
    void fxControl(const hal::ControlEvent& e);

    gui::Shell& shell_;
    surface::ShellPort& port_;
    EngineHost* engine_;
    SettingsValues* settings_;
    DeckTempo tempo_;
    int lastSyncSource_ = 1; // MIDI CLOCK
    bool levelSeen_ = false;
};
} // namespace app
