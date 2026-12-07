// FX slots selected by the UI. These indices also appear in the app's FX commands.
#pragma once

#include "base/Limits.h"

#include <array>
#include <cstdint>
#include <string_view>

namespace base
{
enum class FxSlot : std::uint8_t
{
    Fx1, Fx2, Send, Master, Fx3, Fx4, Fx5, Fx6,
    Rack1, Rack2, Rack3, Rack4,
    Send2, Send3, Send4,
    SendB1, SendB2, SendB3, SendB4,
    Master2, Master3, Master4, Master5, Master6,
    Count_
};
inline constexpr int kFxSlotCount = static_cast<int>(FxSlot::Count_);

constexpr bool validFxSlot(int slot) noexcept { return slot >= 0 && slot < kFxSlotCount; }

constexpr std::array<FxSlot, kInsertsPerTrack> kInsertFxSlots{
    FxSlot::Fx1, FxSlot::Fx2, FxSlot::Fx3, FxSlot::Fx4, FxSlot::Fx5, FxSlot::Fx6};
inline constexpr std::array kRackFxSlots{FxSlot::Rack1, FxSlot::Rack2, FxSlot::Rack3, FxSlot::Rack4};
inline constexpr std::array kSendAFxSlots{FxSlot::Send, FxSlot::Send2, FxSlot::Send3, FxSlot::Send4};
inline constexpr std::array kSendBFxSlots{FxSlot::SendB1, FxSlot::SendB2, FxSlot::SendB3, FxSlot::SendB4};
inline constexpr std::array kMasterFxSlots{FxSlot::Master, FxSlot::Master2, FxSlot::Master3,
                                         FxSlot::Master4, FxSlot::Master5, FxSlot::Master6};
enum class FxScope : std::uint8_t { Track, Rack, SendA, SendB, Master };
constexpr FxScope effectScope(FxSlot slot) noexcept
{
    if (slot >= FxSlot::Rack1 && slot <= FxSlot::Rack4)
        return FxScope::Rack;
    if (slot == FxSlot::Send || (slot >= FxSlot::Send2 && slot <= FxSlot::Send4))
        return FxScope::SendA;
    if (slot >= FxSlot::SendB1 && slot <= FxSlot::SendB4)
        return FxScope::SendB;
    if (slot == FxSlot::Master || (slot >= FxSlot::Master2 && slot <= FxSlot::Master6))
        return FxScope::Master;
    return FxScope::Track;
}
constexpr bool isFxSend(FxSlot slot) noexcept
{
    const auto scope = effectScope(slot);
    return scope == FxScope::SendA || scope == FxScope::SendB;
}
using InsertOrder = std::array<std::uint8_t, kInsertsPerTrack>;
inline constexpr InsertOrder kDefaultInsertOrder {0, 1, 2, 3, 4, 5};

constexpr InsertOrder validInsertOrder(const InsertOrder& candidate) noexcept
{
    unsigned seen = 0;
    for (unsigned unit : candidate)
    {
        if (unit >= kInsertsPerTrack || (seen & (1u << unit)) != 0)
            return kDefaultInsertOrder;
        seen |= 1u << unit;
    }
    return candidate;
}
constexpr FxSlot insertFxSlot(int unit) noexcept { return kInsertFxSlots[static_cast<std::size_t>(unit)]; }
constexpr int insertFxUnit(FxSlot slot) noexcept
{
    for (int i = 0; i < kInsertsPerTrack; ++i)
        if (kInsertFxSlots[static_cast<std::size_t>(i)] == slot)
            return i;
    return -1;
}

constexpr std::string_view effectSlotTab(FxSlot slot) noexcept
{
    constexpr std::string_view tabs[] = {"FX1", "FX2", "SEND FX", "MASTER FX", "FX3", "FX4", "FX5", "FX6",
        "RACK 1", "RACK 2", "RACK 3", "RACK 4", "SEND A 2", "SEND A 3", "SEND A 4",
        "SEND B 1", "SEND B 2", "SEND B 3", "SEND B 4", "MASTER 2", "MASTER 3", "MASTER 4", "MASTER 5", "MASTER 6"};
    return tabs[static_cast<std::size_t>(slot)];
}

constexpr std::string_view effectSlotPrefix(FxSlot slot) noexcept
{
    constexpr std::string_view prefixes[] = {"fx1", "fx2", "send", "master", "fx3", "fx4", "fx5", "fx6",
        "rack1", "rack2", "rack3", "rack4", "send2", "send3", "send4", "sendb1", "sendb2", "sendb3", "sendb4",
        "master2", "master3", "master4", "master5", "master6"};
    return prefixes[static_cast<std::size_t>(slot)];
}

constexpr std::string_view effectSlotPage(FxSlot slot) noexcept
{
    constexpr std::string_view pages[] = {"track.fx1", "track.fx2", "mixer.busFx", "mixer.busFx",
        "track.fx3", "track.fx4", "track.fx5", "track.fx6", "rack.fx1", "rack.fx2", "rack.fx3", "rack.fx4",
        "send.fx2", "send.fx3", "send.fx4", "sendb.fx1", "sendb.fx2", "sendb.fx3", "sendb.fx4",
        "master.fx2", "master.fx3", "master.fx4", "master.fx5", "master.fx6"};
    return pages[static_cast<std::size_t>(slot)];
}
} // namespace base
