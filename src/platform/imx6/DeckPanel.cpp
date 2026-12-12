#include "platform/imx6/DeckPanel.h"

#include "deck/boards/sp16/Controls.h"
#include "deck/platforms/sp16/io/PanelLink.h"

#include <array>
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
} // namespace

class DeckPanel::Backend final : public deck::hal::TriggerSink
{
public:
    explicit Backend(Options options) : link(map, linkOptions(std::move(options))) {}

    deck::base::threads::ThreadMap map;
    hal::TriggerSink* triggers = nullptr;
    deck::platform::imx6::io::PanelLink link;

private:
    static deck::platform::imx6::io::PanelLinkOptions linkOptions(Options options)
    {
        deck::platform::imx6::io::PanelLinkOptions out;
        out.decoder.powerActiveLow = options.powerActiveLow;
        if (options.djsAudio != nullptr)
        {
            out.decoder.unit = deck::platform::imx6::io::Unit::Djs1000;
            out.phonesLevel = &options.djsAudio->phonesLevel;
            out.audioLive = &options.djsAudio->live;
        }
        out.afterStart = std::move(options.afterStart);
        out.inputReady = std::move(options.inputReady);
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
    return {};
}

void DeckPanel::stop()
{
    backend_->link.stop();
    backend_->triggers = nullptr;
}

bool DeckPanel::powerHeld() const noexcept { return backend_->link.powerHeld(); }

std::vector<std::uint8_t> DeckPanel::releaseForStandby()
{
    deck::platform::imx6::io::TxFrame frame;
    if (! backend_->link.releaseForStandby(frame))
        return {};
    backend_->triggers = nullptr;
    return {frame.bytes().begin(), frame.bytes().end()};
}

void DeckPanel::commitLamps() noexcept { backend_->link.commitLamps(); }
void DeckPanel::hardMute(bool on) noexcept { backend_->link.hardMute(on); }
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
    if (id < toDeck.size() && toDeck[id] != deck::hal::kNoControl)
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
