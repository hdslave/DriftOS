// The LFO DESTINATION list of the selected track (v1 ui/screens/lfo/Targets.h built it from the parameter registry's
// LFO targets and the FX slots): view "lfo.targets" — the rows in popup order without the group headers (NONE first,
// then PLAYBACK, AMP ENVELOPE, FX1 : <effect>, FX2 : <effect>, MIXER), the current one, and its on-screen name. The
// model keeps the destination as a ParamId (model::Lfo::destination, no catalogue row). Null = NONE.
#pragma once

#include <algorithm>
#include <cmath>
#include <span>
#include <string_view>

namespace gui::screens
{
struct QuickRoutes
{
    // LFO SET has both 0..127 and -64..63 slots. Show the same signed percentage in both editors.
    static int percent(int value, int low, int high)
    {
        const auto amount = std::clamp(value, low, high);
        return static_cast<int>(std::lround(100.0 * amount / (amount < 0 ? -low : high)));
    }

    enum Status { Unsupported, Free, Linked, Full };
    struct Result { Status status = Unsupported; int amount = 0; bool muted = false; int low = -64, high = 63; };
    virtual ~QuickRoutes() = default;
    // Zero detents only inspects. A nonzero turn must never evict another destination.
    virtual Result route(std::string_view key, bool pressure, int delta) const = 0;
    virtual void unlink(std::string_view key, bool pressure) const = 0;
};

struct LfoTarget
{
    std::string_view name; // "PITCH", "FX1 CUT OFF"
    int id = -1;           // the target's ParamId, −1 = NONE
};

struct LfoTargetsView
{
    std::span<const LfoTarget> targets {};
    int current = 0;               // index of the current destination in targets (0 = NONE)
    std::string_view name = "NONE"; // the shown name (a stale target keeps its stored name)
    bool none = true;              // no destination
    bool stale = false;            // an FX target whose effect left its slot (LFO-013): text-3 + ⚠
    bool midi = false;             // use the MIDI pressure mode instead of audio modulation controls
};
} // namespace gui::screens
