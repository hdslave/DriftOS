#pragma once

#include <array>
#include <cstdint>

namespace engine::notes
{
// Scratch storage owned by the instrument. The engine reads it after the render workers join.
struct PluginNotes
{
    struct Event
    {
        std::uint32_t frame;
        std::uint8_t channel, key, velocity; // zero velocity releases
        bool record;
        std::int32_t id = -1;
    };
    std::array<Event, 128> events {};
    unsigned count = 0;
    bool reset = false;
    std::uint64_t block = 0;

    bool add(Event e) noexcept
    {
        if (count == events.size())
        {
            reset = true; // a dropped release must not leave a voice or a recorded key held
            return false;
        }
        events[count++] = e;
        return true;
    }
};

inline constexpr int kPluginPort = 128; // virtual input ports, one per source, separate from hardware keys
} // namespace engine::notes
