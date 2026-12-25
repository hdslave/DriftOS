// Adapts Deck's SPI panel and touch input to the DriftOS HAL.
#pragma once

#include "base/threads/ThreadMap.h"
#include "hal/Input.h"
#include "platform/imx6/audio/DeckDjsAudio.h"

#include <functional>
#include <memory>

namespace platform::imx6
{
class DeckPanel final : public hal::Panel
{
public:
    struct Options
    {
        bool powerActiveLow = true;
        bool powerReleasedBefore = false; // see Deck's DecoderConfig
        DjsAudioState* djsAudio = nullptr;
        std::function<void()> afterStart;
        std::function<void()> inputReady;
    };

    DeckPanel(const base::threads::ThreadMap& map, Options options);
    ~DeckPanel() override;

    hal::PanelCaps caps() const noexcept override;
    base::Result<void> start(hal::TriggerSink* triggers) override;
    void stop() override;
    bool powerHeld() const noexcept override;
    void setPowerHook(std::function<void(bool off)> hook) override;
    bool switchOff() override;
    std::vector<std::uint8_t> releaseForStandby() override;
    bool pop(hal::ControlEvent& out) noexcept override;
    void setLamp(hal::Control control, hal::Rgb rgb, std::uint8_t level) noexcept override;
    void commitLamps() noexcept override;
    void hardMute(bool on) noexcept override;
    void setPadCurve(int threshold, int sensitivity) noexcept override;
    bool popTouch(hal::TouchEvent& out) noexcept;
    void setCalibration(const hal::TouchCalibration& calibration);
    std::string describe() const;

private:
    class Backend;
    const base::threads::ThreadMap& map_;
    std::unique_ptr<Backend> backend_;
};
} // namespace platform::imx6
