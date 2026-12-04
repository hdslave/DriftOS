#pragma once

#include <cstdint>

namespace base
{
// Output activity per track. The attack counter retains even notes shorter than a UI frame.
struct MidiActivity
{
    std::uint16_t attacks = 0;
    std::uint8_t velocity = 0, notes = 0;
};
}
