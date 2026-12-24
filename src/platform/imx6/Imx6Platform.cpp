#include "platform/imx6/Imx6Platform.h"

#include "base/Log.h"
#include "base/os/File.h"
#include "base/os/Process.h"
#include "base/os/Time.h"
#include "deck/platforms/sp16/boards/Djs1000Board.h"
#include "platform/imx6/boards/Sp16Board.h"
#include "platform/imx6/io/TouchCalibrationFile.h"
#include "platform/imx6/io/TouchDecoder.h"
#include "platform/shared/Settings.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <span>

namespace platform::imx6
{
namespace
{
std::unique_ptr<DeckPanel> makePanel(const hal::PlatformSettings& s, const base::threads::ThreadMap& map,
                                         Imx6Tuning& tuning, base::os::Event* inputWake, DjsAudioState* djsAudio)
{
    if (! shared::settingBool(s, "panel", true))
        return nullptr;
    DeckPanel::Options o;
    o.djsAudio = djsAudio;
    if (inputWake != nullptr)
        o.inputReady = [inputWake] { inputWake->signal(); };
    o.powerActiveLow = shared::setting(s, "power_key") != "high";
    // The boot menu sets it when it last read the POWER switch as on: one that is off now was switched off meanwhile.
    o.powerReleasedBefore = base::os::environment("BOOTMENU_POWER_ON").value_or("") == "1";
    // The driver's transfer kthread exists once its timer runs: beside the panel thread.
    o.afterStart = [&tuning, &map] { (void) tuning.pinInputDriverThreads(map[base::threads::Role::Panel].cores); };
    return std::make_unique<DeckPanel>(map, std::move(o));
}

std::unique_ptr<io::CdcStrip> makeStrip(const hal::PlatformSettings& s, const base::threads::ThreadMap& map,
                                        Imx6Tuning& tuning, base::os::Event* inputWake)
{
    if (! shared::settingBool(s, "strip", true))
        return nullptr;
    return std::make_unique<io::CdcStrip>(map, io::kStripDevice, &io::systemIoctl, -1, [&tuning, &map]
                                          { (void) tuning.pinInputDriverThreads(map[base::threads::Role::Strip].cores); },
                                          inputWake);
}

} // namespace

UnitTouch::UnitTouch(DeckPanel* panel, Imx6Display& display, std::string configDir)
    : panel_(panel), display_(display), file_(std::move(configDir) + "/" + io::kTouchCalibrationFile)
{
    auto bytes = base::os::readFile(file_, 4096);
    if (! bytes)
    {
        note_ = "touch: factory calibration";
        return;
    }
    const std::string text(reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size());
    if (const auto c = io::parseTouchCalibration(text); c && panel_ != nullptr)
    {
        panel_->setCalibration(*c);
        note_ = "touch: calibration from " + file_;
    }
    else
        note_ = "touch: factory calibration (" + file_ + " ignored)";
}

bool UnitTouch::pop(hal::TouchEvent& out) noexcept
{
    if (panel_ != nullptr && panel_->popTouch(out))
        return true;
    if (! display_.nextPointer(out))
        return false;
    out.finger = 0;
    out.rawX = out.rawY = -1; // window pointer has no readings from the panel's ADC
    out.timeNs = base::os::monotonicNs();
    return true;
}

std::optional<hal::TouchCalibration> UnitTouch::factoryCalibration() const
{
    return panel_ != nullptr ? std::optional(io::factoryTouchCalibration()) : std::nullopt;
}

bool UnitTouch::setCalibration(const hal::TouchCalibration& c)
{
    if (panel_ == nullptr || ! io::validTouchCalibration(c))
        return false;
    // Written aside, synced, then renamed over the old file: a power cut leaves the old calibration or the new one.
    const auto text = io::formatTouchCalibration(c);
    const std::string temp = file_ + ".new";
    auto r = base::os::writeFileSynced(temp, std::as_bytes(std::span(text.data(), text.size())));
    if (r)
        r = base::os::replaceFile(temp, file_);
    if (! r)
    {
        APP_LOG_WARN("touch", "calibration not saved: %s (%s)", r.error().message.c_str(), r.error().detail.c_str());
        return false;
    }
    // The rename already installed the file. Keep the running mapping and the file in agreement.
    panel_->setCalibration(c);
    r = base::os::syncDirectory(file_.substr(0, file_.rfind('/')));
    if (! r)
        APP_LOG_WARN("touch", "calibration directory sync failed: %s (%s)", r.error().message.c_str(),
                     r.error().detail.c_str());
    return true;
}

Imx6Platform::Imx6Platform(const hal::PlatformSettings& settings, deck::platform::imx6::io::Unit unit)
    : unit_(unit), settings_(settings), map_(base::threads::unitThreadMap()), tuning_(settings),
      audio_(map_, settings, unit_ == deck::platform::imx6::io::Unit::Djs1000 ? &djsAudio_ : nullptr),
      storage_(settings), display_(settings),
      inputWakeSource_(! display_.onX11() && inputReady_.valid() && shared::settingBool(settings, "ui_idle", true)
                           ? &inputReady_ : nullptr),
      panel_(makePanel(settings, map_, tuning_, inputWakeSource_,
                       unit_ == deck::platform::imx6::io::Unit::Djs1000 ? &djsAudio_ : nullptr)),
      strip_(makeStrip(settings, map_, tuning_, inputWakeSource_)), power_(panel_.get(), &display_),
      touch_(panel_.get(), display_, storage_.paths().config)
{
    // brightness=<0…1>: the backlight at start; without it the system's level stays.
    if (const auto b = shared::setting(settings, "brightness"); ! b.empty())
        display_.setBacklight(static_cast<float>(std::strtod(b.c_str(), nullptr)));
}

Imx6Platform::~Imx6Platform()
{
    if (strip_)
        strip_->stop();
    if (panel_)
        panel_->stop();
    display_.restore();
    tuning_.restore();
}

std::string Imx6Platform::describe() const
{
    return "imx6 (" + std::string(board().name) + "): " + audio_.describe() + "; display " + display_.describe() + "; panel " +
           (panel_ ? panel_->describe() : std::string("off")) + "; strip " + (strip_ ? io::kStripDevice : "off") +
           "; " + touch_.note() + "; data " + storage_.paths().data;
}

hal::Capabilities Imx6Platform::caps() const noexcept
{
    hal::Capabilities c;
    c.lamps = panel_ != nullptr;
    c.analogLoop = board().analogLoop;
    c.touchCalibration = panel_ != nullptr;
    c.massStorage = true;
    c.usbHost = true;
    c.hardwareMidiThru = true;
    c.multiDevice = true;
    c.standby = panel_ != nullptr;
    c.backlight = display_.hasBacklight();
    c.safeEject = true;
    c.network = true;
    return c;
}

const hal::BoardProfile& Imx6Platform::board() const noexcept
{
    static constexpr hal::BoardProfile djs {
        deck::djs1000::kBoardId,
        deck::platform::imx6::boards::kDjs1000.name,
        hal::bit(hal::OutputPort::Main) | hal::bit(hal::OutputPort::Phones),
        hal::bit(hal::InputPort::LineIn),
        false,
        deck::djs1000::kScreenWidth,
        deck::djs1000::kScreenHeight,
    };
    return unit_ == deck::platform::imx6::io::Unit::Djs1000 ? djs : boards::kSp16;
}
} // namespace platform::imx6

namespace hal
{
base::Result<std::unique_ptr<Platform>> createPlatform(const PlatformSettings& settings)
{
    namespace units = deck::platform::imx6::io;
    const auto requested = platform::shared::setting(settings, "unit");
    const auto menu = base::os::environment("BOOTMENU_UNIT").value_or("");
    std::error_code error;
    const auto unit = units::unitFrom(requested, menu, std::filesystem::exists(units::kDjsStockProgram, error));
    if (! unit)
        return base::Result<std::unique_ptr<Platform>>::failure("This build runs on the SP-16 and DJS-1000",
                                                                "unit " + (requested.empty() ? menu : requested));
    return std::unique_ptr<Platform>(std::make_unique<platform::imx6::Imx6Platform>(settings, *unit));
}
} // namespace hal
