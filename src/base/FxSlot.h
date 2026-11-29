// FX slots selected by the UI. These indices also appear in the app's FX commands.
#pragma once

#include "base/Limits.h"

#include <array>
#include <cstdint>
#include <string_view>

namespace base
{
enum class FxSlot : std::uint8_t { Fx1, Fx2, Send, Master, Fx3 };
inline constexpr int kFxSlotCount = kInsertsPerTrack + 2;

constexpr bool validFxSlot(int slot) noexcept { return slot >= 0 && slot < kFxSlotCount; }

constexpr std::array<FxSlot, kInsertsPerTrack> kInsertFxSlots{FxSlot::Fx1, FxSlot::Fx2, FxSlot::Fx3};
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
    constexpr std::string_view tabs[] = {"FX1", "FX2", "SEND FX", "MASTER FX", "FX3"};
    return tabs[static_cast<std::size_t>(slot)];
}

constexpr std::string_view effectSlotPrefix(FxSlot slot) noexcept
{
    constexpr std::string_view prefixes[] = {"fx1", "fx2", "send", "master", "fx3"};
    return prefixes[static_cast<std::size_t>(slot)];
}
} // namespace base
