// The steps a plug-in's own page reads and writes (org.sixteen.steps/1, plugin/clap/Steps.h): those of the selected
// PLUGIN track in the pattern on screen, the same notes as on the step keys and in the piano roll. A write is one undo
// step, and so are the writes of one drag. Message thread.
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

    void opened() noexcept // the page: the plug-in may count its edits from the start again
    {
        ++opening_;
        ++lights_.selection;
        edit_ = 0;
    }

    struct Lights
    {
        std::uint16_t hits = 0;
        std::uint64_t selection = 0;
    };
    bool toggle(const sixteen_step_focus_t& focus, bool ownTranspose, int step, int entry);
    Lights lights(const sixteen_step_focus_t& focus, bool ownTranspose);
    bool info(sixteen_steps_info_t& out) override;
    bool read(std::uint32_t step, sixteen_step_t& out) override;
    bool write(std::uint32_t first, std::span<const sixteen_step_t> values, std::uint32_t edit) override;

private:
    struct Place // whose steps they are
    {
        std::uint64_t project = 0;
        int scene = -1, number = -1, track = -1;
        friend bool operator== (const Place&, const Place&) = default;
    };
    struct Part
    {
        std::uint32_t key = 0, colour = 0;
        std::uint64_t keys[2] {};
        friend bool operator== (const Part&, const Part&) = default;
    };
    struct LampView
    {
        Place place;
        Part part;
        std::uint64_t changes = 0;
        int first = 0, end = 0, transpose = 0;
        friend bool operator== (const LampView&, const LampView&) = default;
    };
    struct Seen // everything read() and info() answer from
    {
        Place place;
        std::uint64_t pattern = 0;
        int length = 0, first = 0, loopFirst = 0, loopLength = 0;
        double beats = 0.0;
        // What a step without values of its own takes from its track.
        std::array<int, base::kMidiNotesPerStep> notes {};
        double noteLength = 0.0;
        int offset = 0, probability = 0, repeats = 0;
        friend bool operator== (const Seen&, const Seen&) = default;
    };

    Place place() const;

    const Shared& sh_;
    std::function<bool()> here_;
    LampView lampView_;
    Lights lights_;
    Seen seen_;
    std::uint32_t serial_ = 0, opening_ = 0;
    std::uint32_t edit_ = 0; // the last write's, 0 = none
    Place editAt_;
};
} // namespace app::track
