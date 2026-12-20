// Touch-n-Turn. Screens offer the parameter under a touch before starting their normal edit.
#pragma once

#include <cstdint>
#include <string_view>

namespace gui
{
struct MidiMap
{
    struct Mark
    {
        enum State { Unavailable, Free, Waiting, Linked } state = Unavailable;
        int channel = 0, cc = 0, mode = 0;
        std::string_view input {};
    };
    virtual ~MidiMap() = default;
    virtual bool active() const = 0;
    virtual std::string_view status() const = 0;
    virtual int mode() const = 0;
    virtual void cycleMode() = 0;
    virtual void cancel() = 0;
    virtual void finish() = 0;
    virtual Mark mark(std::string_view key, std::uint16_t scope) const = 0;
    virtual void tap(std::string_view key, std::uint16_t scope, std::string_view label) = 0;
};
} // namespace gui
