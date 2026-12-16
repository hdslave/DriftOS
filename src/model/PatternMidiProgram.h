#pragma once

#include <algorithm>

namespace model
{
struct PatternMidiProgram
{
    int bankMsb = -1, bankLsb = -1, program = -1; // -1 inherits the scene track's value

    static int resolve(int value, int sceneValue) noexcept { return value < 0 ? sceneValue : std::min(value, 127); }
    friend bool operator== (const PatternMidiProgram&, const PatternMidiProgram&) = default;
};
} // namespace model
