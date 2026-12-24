#include "platform/imx6/DeckPanel.h"
#include "platform/imx6/io/PanelLampCache.h"

#include "deck/boards/sp16/Controls.h"
#include "deck/platforms/sp16/io/PanelLink.h"
#include "deck/platforms/sp16/io/PanelMap.h"

#include <array>
#include <atomic>
#include <utility>

namespace platform::imx6
{
namespace
{
constexpr auto toDeck = [] {
    std::array<deck::hal::Control, hal::kControlCount> controls {};
    for (std::size_t i = 0; i < controls.size(); ++i)
        controls[i] = deck::sp16::controlFromName(hal::kControls[i].name).value_or(deck::hal::kNoControl);
    return controls;
}();
static_assert(toDeck[static_cast<std::size_t>(hal::Control::UsbStop)] == deck::sp16::Control::UsbStop);
static_assert(toDeck[static_cast<std::size_t>(hal::Control::UsbConnect)] == deck::sp16::Control::UsbConnect);
constexpr auto fromDeck = [] {
    std::array<hal::Control, deck::sp16::kControlCount> controls {};
    controls.fill(hal::Control::Count);
    for (std::size_t i = 0; i < toDeck.size(); ++i)
        if (toDeck[i] != deck::hal::kNoControl)
            controls[static_cast<std::size_t>(toDeck[i])] = static_cast<hal::Control>(i);
    return controls;
}();

// Check both physical maps at build time. Software-only controls can differ between the two HALs.
constexpr bool mapped(deck::hal::Control c)
{
    const auto i = static_cast<std::size_t>(c);
    return i < fromDeck.size() && fromDeck[i] != hal::Control::Count &&
           toDeck[static_cast<std::size_t>(fromDeck[i])] == c;
}
constexpr bool mappedRoles(const auto& roles)
{
    for (const auto& role : roles)
        if (! mapped(role.control))
            return false;
    return true;
}
namespace panel = deck::platform::imx6::io;
namespace djs = panel::djs1000;
constexpr int kDefaultPadSetting = 5;
static_assert(mapped(deck::sp16::Control::Power));
static_assert(mappedRoles(panel::kButtons) && mappedRoles(panel::kCounters) && mappedRoles(panel::kAnalog) &&
              mappedRoles(panel::kLamps));
static_assert(mappedRoles(djs::kButtons) && mappedRoles(djs::kCounters) && mappedRoles(djs::kAnalog) &&
              mappedRoles(djs::kLamps));
} // namespace

class DeckPanel::Backend final : public deck::hal::TriggerSink
{
public:
    explicit Backend(Options options)
        : djs1000(options.djsAudio != nullptr), link(map, linkOptions(std::move(options)))
    {
    }

    deck::base::threads::ThreadMap map;
    hal::TriggerSink* triggers = nullptr;
    io::PanelLampCache lamps;
    int threshold = kDefaultPadSetting, sensitivity = kDefaultPadSetting;
    const bool djs1000;
    std::atomic<bool> powerOff {false}; // debounced, unlike the link's raw level
    std::function<void(bool off)> powerHook;
    deck::platform::imx6::io::PanelLink link;

private:
    deck::platform::imx6::io::PanelLinkOptions linkOptions(Options options)
    {
        deck::platform::imx6::io::PanelLinkOptions out;
        // UTILITY's two defaults must reproduce the original Deck pressure and velocity tables exactly.
        auto& pads = out.decoder.pads;
        pads.threshold -= (kDefaultPadSetting - 1) * 8;
        pads.thresholdStep = kDefaultPadSetting;
        pads.sensitivity = pads.neutralSensitivity = kDefaultPadSetting;
        out.decoder.powerActiveLow = options.powerActiveLow;
        out.decoder.powerReleasedBefore = options.powerReleasedBefore;
        if (options.djsAudio != nullptr)
        {
            out.decoder.unit = deck::platform::imx6::io::Unit::Djs1000;
            out.phonesLevel = &options.djsAudio->phonesLevel;
            out.audioLive = &options.djsAudio->live;
        }
        out.afterStart = std::move(options.afterStart);
        out.inputReady = std::move(options.inputReady);
        out.powerChanged = [this](bool off)
        {
            powerOff.store(off, std::memory_order_release);
            if (powerHook)
                powerHook(off);
        };
        return out;
    }

    void padHit(int pad, int velocity, std::int64_t timeNs) noexcept override
    {
        triggers->padHit(base::PadIndex {pad}, velocity, timeNs);
    }

    void padRelease(int pad, std::int64_t timeNs) noexcept override
    {
        triggers->padRelease(base::PadIndex {pad}, timeNs);
    }
};

DeckPanel::DeckPanel(const base::threads::ThreadMap& map, Options options)
    : map_(map), backend_(std::make_unique<Backend>(std::move(options)))
{
}

DeckPanel::~DeckPanel() = default;

hal::PanelCaps DeckPanel::caps() const noexcept { return {true, true, true, true, ! backend_->djs1000}; }

base::Result<void> DeckPanel::start(hal::TriggerSink* triggers)
{
    if (backend_->link.running())
        return {};
    const auto& spec = map_[base::threads::Role::Panel];
    backend_->map[deck::base::threads::Role::Panel] = {spec.realtime, spec.priority, spec.cores, spec.stackBytes};
    backend_->triggers = triggers;
    const auto result = backend_->link.start(triggers != nullptr ? backend_.get() : nullptr);
    if (! result)
        return base::Result<void>::failure(result.error().message, result.error().detail);
    backend_->lamps.republish();
    return {};
}

void DeckPanel::stop()
{
    backend_->link.stop();
    backend_->triggers = nullptr;
}

bool DeckPanel::powerHeld() const noexcept { return backend_->powerOff.load(std::memory_order_acquire); }
void DeckPanel::setPowerHook(std::function<void(bool off)> hook) { backend_->powerHook = std::move(hook); }

bool DeckPanel::switchOff() { return backend_->link.switchOff(); }

std::vector<std::uint8_t> DeckPanel::releaseForStandby()
{
    deck::platform::imx6::io::TxFrame frame;
    if (! backend_->link.releaseForStandby(frame))
        return {};
    backend_->triggers = nullptr;
    return {frame.bytes().begin(), frame.bytes().end()};
}

void DeckPanel::commitLamps() noexcept
{
    if (backend_->lamps.takeChanges())
        backend_->link.commitLamps();
}
void DeckPanel::hardMute(bool on) noexcept { backend_->link.hardMute(on); }
void DeckPanel::setPadCurve(int threshold, int sensitivity) noexcept
{
    if (threshold == backend_->threshold && sensitivity == backend_->sensitivity)
        return;
    backend_->threshold = threshold;
    backend_->sensitivity = sensitivity;
    backend_->link.setPadCurve(threshold, sensitivity);
}
std::string DeckPanel::describe() const { return "Deck " + backend_->link.describe(); }

bool DeckPanel::pop(hal::ControlEvent& out) noexcept
{
    deck::hal::ControlEvent event;
    while (backend_->link.pop(event))
    {
        const auto id = static_cast<std::size_t>(event.control);
        if (id >= fromDeck.size() || fromDeck[id] == hal::Control::Count)
            continue;
        out = {static_cast<hal::ControlEvent::Kind>(event.kind), fromDeck[id], event.value, event.source,
               event.timeNs, event.x, event.y};
        return true;
    }
    return false;
}

void DeckPanel::setLamp(hal::Control control, hal::Rgb rgb, std::uint8_t level) noexcept
{
    const auto id = static_cast<std::size_t>(control);
    if (id < toDeck.size() && toDeck[id] != deck::hal::kNoControl && backend_->lamps.update(control, rgb, level))
        backend_->link.setLamp(toDeck[id], {rgb.r, rgb.g, rgb.b}, level);
}

bool DeckPanel::popTouch(hal::TouchEvent& out) noexcept
{
    deck::hal::TouchEvent event;
    if (! backend_->link.touch().pop(event))
        return false;
    out = {static_cast<hal::TouchEvent::Kind>(event.kind), event.x, event.y, event.finger, event.timeNs};
    return true;
}

void DeckPanel::setCalibration(const hal::TouchCalibration& c)
{
    backend_->link.touch().setCalibration({c.a, c.b, c.c, c.d, c.e, c.f});
}

} // namespace platform::imx6
