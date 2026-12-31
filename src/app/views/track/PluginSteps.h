// The steps a plug-in's own page reads and writes (org.sixteen.steps/1, plugin/clap/Steps.h): those of the selected
// PLUGIN track in the pattern on screen, the same notes as on the step keys and in the piano roll. A write is one undo
// step. Message thread.
#pragma once

#include "plugin/clap/Steps.h"

#include <array>
#include <cstdint>
#include <functional>

#include "base/Limits.h"

namespace app::track
{
struct Shared;

class PluginSteps final : public plugin::clap::StepSource
{
public:
    // here: the plug-in that asks still plays the selected track.
    PluginSteps(const Shared& shared, std::function<bool()> here) : sh_(shared), here_(std::move(here)) {}

    bool info(sixteen_steps_info_t& out) override;
    bool read(std::uint32_t step, sixteen_step_t& out) override;
    bool write(std::uint32_t first, std::span<const sixteen_step_t> values, std::uint32_t edit) override;

private:
    struct Seen // everything read() and info() answer from
    {
        std::uint64_t project = 0, pattern = 0;
        int scene = -1, number = -1, track = -1;
        int length = 0, first = 0, loopFirst = 0, loopLength = 0;
        double beats = 0.0;
        // What a step without values of its own takes from its track.
        std::array<int, base::kMidiNotesPerStep> notes {};
        double noteLength = 0.0;
        int offset = 0, probability = 0, repeats = 0;
        friend bool operator== (const Seen&, const Seen&) = default;
    };

    const Shared& sh_;
    std::function<bool()> here_;
    Seen seen_;
    std::uint32_t serial_ = 0;
};
} // namespace app::track
