// The SP-16 (APP_PLATFORM=imx6, plan §13.1; also the sp16 emulator through its LD_PRELOAD shim): the panel and the LCD
// touch over the panel link, the touch strip, the internal codecs (CodecGroup) and USB audio interfaces, the DIN and
// USB-B MIDI ports and USB MIDI devices, the unit's storage, power (HardMute), the sysfs sensors, the unit's
// core map with IRQ and kthread pinning, and the LCD (Vivante GLES2 or soft RGB565).
//
// Settings (besides those of Imx6AudioSystem, Imx6Display, Imx6Storage and Imx6Tuning): panel=0 (no panel link),
// strip=0, power_key=high (the emulator's POWER bit reads 1 when pressed), brightness=<0…1> (the backlight at
// start; default: the system's level).
#pragma once

#include "deck/platforms/sp16/io/Unit.h"
#include "hal/Platform.h"
#include "platform/imx6/audio/Imx6AudioSystem.h"
#include "platform/imx6/display/Imx6Display.h"
#include "platform/imx6/io/CdcStrip.h"
#include "platform/imx6/DeckPanel.h"
#include "platform/imx6/midi/Imx6MidiSystem.h"
#include "platform/imx6/system/Imx6Clock.h"
#include "platform/imx6/system/Imx6Network.h"
#include "platform/imx6/system/Imx6Power.h"
#include "platform/imx6/system/Imx6Storage.h"
#include "platform/imx6/system/Imx6Tuning.h"
#include "platform/shared/linux/system/SysfsSensors.h"

#include <memory>

namespace platform::imx6
{
// The touch screen: the panel frame's touch, and under an X server the window's pointer too (the emulator's touch).
// The calibration is kept in <config>/touch-calibration (io/TouchCalibrationFile.h): applied at start, written on
// every setCalibration().
class UnitTouch final : public hal::TouchInput
{
public:
    UnitTouch(DeckPanel* panel, Imx6Display& display, std::string configDir);
    bool pop(hal::TouchEvent& out) noexcept override;
    void setCalibration(const hal::TouchCalibration& c) override;
    std::optional<hal::TouchCalibration> calibration() const override
    {
        return panel_ != nullptr ? std::optional(current_) : std::nullopt;
    }
    bool present() const noexcept { return panel_ != nullptr || display_.onX11(); }
    const std::string& note() const noexcept { return note_; }

private:
    DeckPanel* panel_;
    Imx6Display& display_;
    std::string file_, note_;
    hal::TouchCalibration current_; // the panel's map: the factory one, the saved one, or the last set
};

class Imx6Platform final : public hal::Platform
{
public:
    Imx6Platform(const hal::PlatformSettings& settings, deck::platform::imx6::io::Unit unit);
    ~Imx6Platform() override;

    std::string_view id() const noexcept override { return "imx6"; }
    std::string describe() const override;
    hal::Capabilities caps() const noexcept override;
    const hal::BoardProfile& board() const noexcept override;

    hal::Clock& clock() noexcept override { return clock_; }
    void configureInternalAudio(const hal::PlatformSettings& options) override { audio_.configure(options); }
    hal::AudioSystem& audio() noexcept override { return audio_; }
    hal::MidiSystem& midi() noexcept override { return midi_; }
    hal::Storage& storage() noexcept override { return storage_; }
    hal::Power& power() noexcept override { return power_; }
    hal::Sensors& sensors() noexcept override { return sensors_; }
    hal::SystemTuning& tuning() noexcept override { return tuning_; }
    hal::Network* network() noexcept override { return &network_; }
    base::threads::ThreadMap& threadMap() noexcept override { return map_; }
    hal::Display* display() noexcept override { return &display_; }
    hal::TouchInput* touch() noexcept override { return touch_.present() ? &touch_ : nullptr; }
    hal::Panel* panel() noexcept override { return panel_.get(); }
    hal::Strip* strip() noexcept override { return strip_.get(); }
    base::os::Event* inputWake() noexcept override { return inputWakeSource_; }

private:
    deck::platform::imx6::io::Unit unit_;
    hal::PlatformSettings settings_;
    base::threads::ThreadMap map_;
    Imx6Clock clock_;
    Imx6Tuning tuning_;
    DjsAudioState djsAudio_;
    Imx6AudioSystem audio_;
    Imx6MidiSystem midi_;
    Imx6Storage storage_;
    shared::linux_sys::SysfsSensors sensors_;
    Imx6Network network_;
    Imx6Display display_;
    base::os::Event inputReady_;
    base::os::Event* inputWakeSource_;
    std::unique_ptr<DeckPanel> panel_;
    std::unique_ptr<io::CdcStrip> strip_;
    Imx6Power power_;
    UnitTouch touch_;
};
} // namespace platform::imx6
