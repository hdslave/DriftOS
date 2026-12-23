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
    Send2, Send3, Send4,
    Master2, Master3, Master4, Master5, Master6,
    Count_
};
inline constexpr int kFxSlotCount = static_cast<int>(FxSlot::Count_);

constexpr bool validFxSlot(int slot) noexcept { return slot >= 0 && slot < kFxSlotCount; }

constexpr std::array<FxSlot, kInsertsPerTrack> kInsertFxSlots{
    FxSlot::Fx1, FxSlot::Fx2, FxSlot::Fx3, FxSlot::Fx4, FxSlot::Fx5, FxSlot::Fx6};
inline constexpr std::array kSendFxSlots{FxSlot::Send, FxSlot::Send2, FxSlot::Send3, FxSlot::Send4};
inline constexpr std::array kMasterFxSlots{FxSlot::Master, FxSlot::Master2, FxSlot::Master3,
                                         FxSlot::Master4, FxSlot::Master5, FxSlot::Master6};
enum class FxScope : std::uint8_t { Track, Send, Master };
constexpr FxScope effectScope(FxSlot slot) noexcept
{
    if (slot == FxSlot::Send || (slot >= FxSlot::Send2 && slot <= FxSlot::Send4))
        return FxScope::Send;
    if (slot == FxSlot::Master || (slot >= FxSlot::Master2 && slot <= FxSlot::Master6))
        return FxScope::Master;
    return FxScope::Track;
}
constexpr bool isFxSend(FxSlot slot) noexcept
{
    return effectScope(slot) == FxScope::Send;
}
// The order a chain's devices run in, as places of its slot list above: a device moves without changing its address.
using InsertOrder = std::array<std::uint8_t, kInsertFxSlots.size()>;
using SendOrder = std::array<std::uint8_t, kSendFxSlots.size()>;
using MasterOrder = std::array<std::uint8_t, kMasterFxSlots.size()>;
inline constexpr InsertOrder kDefaultInsertOrder {0, 1, 2, 3, 4, 5};
inline constexpr SendOrder kDefaultSendOrder {0, 1, 2, 3};
inline constexpr MasterOrder kDefaultMasterOrder {0, 1, 2, 3, 4, 5};

// The candidate if it names every place once, else (a damaged file) the default order.
template <std::size_t N>
constexpr std::array<std::uint8_t, N> validOrder(const std::array<std::uint8_t, N>& candidate) noexcept
{
    std::array<std::uint8_t, N> standard {};
    unsigned seen = 0;
    for (std::size_t i = 0; i < N; ++i)
    {
        standard[i] = static_cast<std::uint8_t>(i);
        if (candidate[i] < N)
            seen |= 1u << candidate[i];
    }
    return seen == (1u << N) - 1 ? candidate : standard;
}
constexpr InsertOrder validInsertOrder(const InsertOrder& candidate) noexcept { return validOrder(candidate); }

// A chain's slots in the order its devices run.
template <std::size_t N>
constexpr std::array<FxSlot, N> inOrder(const std::array<FxSlot, N>& slots,
                                        const std::array<std::uint8_t, N>& order) noexcept
{
    auto out = slots;
    const auto places = validOrder(order);
    for (std::size_t i = 0; i < N; ++i)
        out[i] = slots[places[i]];
    return out;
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
        "SEND 2", "SEND 3", "SEND 4",
        "MASTER 2", "MASTER 3", "MASTER 4", "MASTER 5", "MASTER 6"};
    return tabs[static_cast<std::size_t>(slot)];
}

constexpr std::string_view effectSlotPrefix(FxSlot slot) noexcept
{
    constexpr std::string_view prefixes[] = {"fx1", "fx2", "send", "master", "fx3", "fx4", "fx5", "fx6",
        "send2", "send3", "send4",
        "master2", "master3", "master4", "master5", "master6"};
    return prefixes[static_cast<std::size_t>(slot)];
}

constexpr std::string_view effectSlotPage(FxSlot slot) noexcept
{
    constexpr std::string_view pages[] = {"track.fx1", "track.fx2", "mixer.busFx", "mixer.busFx",
        "track.fx3", "track.fx4", "track.fx5", "track.fx6",
        "send.fx2", "send.fx3", "send.fx4",
        "master.fx2", "master.fx3", "master.fx4", "master.fx5", "master.fx6"};
    return pages[static_cast<std::size_t>(slot)];
}
} // namespace base
