#pragma once

#include <cstdint>

// Optional desktop preview input in canvas pixels. False lets the host use its normal Select press.
inline constexpr char slinkSelectorPointerExt[] = "com.hdslave.slink.selector-pointer/1";
struct SlinkSelectorPointer
{
    bool (*pushAt)(const void* plugin, std::int32_t x, std::int32_t y);
};
