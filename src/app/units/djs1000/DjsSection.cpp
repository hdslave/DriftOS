// The DJS-1000's DJ section (see DjsSection.h).
#include "app/units/djs1000/DjsSection.h"

#include "app/EngineHost.h"
#include "app/SettingsValues.h"
#include "gui/core/Shell.h"
#include "gui/screens/effects/ChainScreens.h"
#include "gui/screens/effects/FxView.h"
#include "surface/LampRules.h"
#include "surface/ShellPort.h"

#include <algorithm>

namespace app
{
namespace
{
using hal::Control;
using Kind = hal::ControlEvent::Kind;
using gui::screens::FxSlot;

constexpr std::string_view kSyncSource = "midi.syncSource"; // 0 INTERNAL, 1 MIDI CLOCK, 2 PRO DJ LINK, 3 AUDIO IN, 4 LINK
constexpr std::string_view kClockOut = "midi.out.clock";
} // namespace

DjsSection::DjsSection(gui::Shell& shell, surface::ShellPort& port, EngineHost* engine, SettingsValues* settings)
    : shell_(shell), port_(port), engine_(engine), settings_(settings)
{
    tempo_.post = [this](double bpm)
    {
        // The engine's tempo only: the project keeps its BPM (a deck's pitch fader).
        return engine_ != nullptr && engine_->bridge().setParam(params::ParamId::ProjectTempo, base::Scope::project(),
                                                                static_cast<float>(bpm));
    };
}

bool DjsSection::control(const hal::ControlEvent& e)
{
    // Deck reports all pot positions on the first frame. Only a subsequent turn edits a resumed project.
    const bool firstLevel = ! levelSeen_ && e.control == Control::FxLevel && e.kind == Kind::Value &&
                            e.source == hal::kSourcePanel;
    levelSeen_ |= firstLevel;
    // Leave blocked controls to the progress overlay, including CANCEL.
    if (port_.blocksNavigation())
        return false;
    if (firstLevel)
        return true;
    // UTILITY can select an external clock earlier in this input batch, just like the SYNC key.
    if ((e.control == Control::TempoFader || e.control == Control::TempoRange || e.control == Control::TempoReset) &&
        following())
        tempo_.holdForSync();
    const bool press = e.kind == Kind::Press;
    switch (e.control)
    {
    case Control::TempoFader:
        if (e.kind == Kind::Value)
            tempo_.move(e.value);
        return true;
    case Control::TempoRange:
        if (press)
            tempo_.nextRange();
        return true;
    case Control::TempoReset:
        if (press)
            tempo_.toggleReset();
        return true;
    case Control::Sync:
        if (press)
            toggleSync();
        return true;
    case Control::Master:
        if (press && settings_ != nullptr)
            settings_->set(kClockOut, 0, settings_->get(kClockOut, 0) >= 0.5f ? 0.0f : 1.0f);
        return true;
    case Control::LiveSampling:
        if (press && ! port_.showing(surface::Destination::LiveSampling))
            port_.open(surface::Destination::LiveSampling);
        return true;
    case Control::FxSelect:
    case Control::FxOn:
    case Control::FxLevel:
        fxControl(e);
        return true;
    case Control::PadModeHotSlice:
    case Control::PhonesLevel: // the platform's (it scales PHONES)
        return true;
    default:
        return false;
    }
}

bool DjsSection::following() const { return settings_ != nullptr && settings_->get(kSyncSource, 0) >= 0.5f; }

void DjsSection::toggleSync()
{
    if (settings_ == nullptr)
        return;
    const int source = static_cast<int>(settings_->get(kSyncSource, 0) + 0.5f);
    if (source != 0)
        lastSyncSource_ = source;
    else
        tempo_.holdForSync();
    settings_->setSession(kSyncSource, static_cast<float>(source == 0 ? lastSyncSource_ : 0));
}

void DjsSection::fxControl(const hal::ControlEvent& e)
{
    using namespace gui::screens;
    if (e.kind != Kind::Press && e.kind != Kind::Value)
        return;
    const auto* master = shell_.viewAs<MasterFxView>("fx.master");
    const bool none = master == nullptr || ! master->assigned;
    if (e.kind == Kind::Press && (e.control == Control::FxSelect || (e.control == Control::FxOn && none)))
    {
        // DEVICE CHAIN on the MASTER bus, at MASTER 1: the device these FX keys and the FX LEVEL knob control.
        shell_.command({"mixer.busPage", 1});
        shell_.state().rackSlot = FxSlot::Master;
        shell_.open(chain::kMixer);
    }
    else if (e.kind == Kind::Press && e.control == Control::FxOn)
        shell_.command({"fx.toggleBypass", static_cast<int>(FxSlot::Master), shell_.state().scene - 1, 0});
    else if (e.kind == Kind::Value && e.control == Control::FxLevel && ! none && ! master->mixKey.empty())
    {
        const auto key = master->mixKey;
        if (const auto* spec = shell_.values().spec(key))
        {
            const float t = std::clamp(static_cast<float>(e.value) / 1023.0f, 0.0f, 1.0f);
            shell_.values().set(key, shell_.state().trackScope(), spec->minValue + t * (spec->maxValue - spec->minValue));
        }
    }
}

void DjsSection::frame(const engine::UiFeed& feed, bool nudging)
{
    // A full bridge can delay the clock change. Wait for the audio thread to confirm INTERNAL.
    tempo_.frame(static_cast<double>(feed.bpm), feed.blocks, following() || feed.syncSource != 0, nudging);
}

void DjsSection::lamps(surface::LampFrame& f) const
{
    using namespace gui::screens;
    const auto lit = [](bool on) { return on ? surface::LampMode::On : surface::LampMode::Off; };
    const auto* master = shell_.viewAs<MasterFxView>("fx.master");
    f[Control::FxOn].mode = lit(master != nullptr && master->active);
    f[Control::TempoReset].mode = lit(tempo_.reset());
    f[Control::LiveSampling].mode = lit(port_.showing(surface::Destination::LiveSampling));
    f[Control::Sync].mode = lit(following());
    f[Control::Master].mode = lit(settings_ != nullptr && settings_->get(kClockOut, 0) >= 0.5f);
}
} // namespace app
