// AMP ENVELOPE and the focused TRACK MENU card use the same controls and undoable routing command.
#pragma once

#include "base/TrackModRoute.h"
#include "gui/core/Owners.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "gui/screens/lfo/LfoView.h"

#include <algorithm>

namespace gui::screens::amp
{
inline constexpr std::string_view kDestination = "lfo.envelopeDestination";
inline constexpr StripSpec kStrip {
    .tab = "AMP ENVELOPE",
    .columns = {"env.velocity", "env.attack", "env.hold", "env.release", "track.triggerMode", kDestination},
    .shiftColumns = {"lfo.envelopeAttack", "lfo.envelopeHold", "env.decay", "env.sustain",
                     "lfo.envelopeDecay", "lfo.envelopeDepth"},
    .shiftTab = "MOD ENVELOPE"};
inline constexpr ColumnSpec kDestColumn {.label = "ENV DEST", .kind = ColumnSpec::Kind::Enum, .minValue = -1,
                                         .maxValue = 2047};

inline const LfoTargetsView* targets(ScreenHost& host)
{
    return host.viewAs<LfoTargetsView>("lfo.envelopeTargets");
}

inline std::string_view destination(ScreenHost& host)
{
    const auto* view = targets(host);
    return view == nullptr || view->name.empty() ? std::string_view("NONE") : view->name;
}

inline bool followsAmp(ScreenHost& host)
{
    return host.values().get("lfo.envelopeDecay", host.state().trackScope()) == 0;
}

inline void column(ScreenHost& host, int index, ParamColumnModel& c)
{
    if (c.spec == &kDestColumn)
    {
        const auto* v = targets(host);
        c.valueText = v == nullptr || v->name.empty() ? std::string_view("NONE") : v->name;
        c.value = v != nullptr && v->current >= 0 && v->current < static_cast<int>(v->targets.size())
                      ? static_cast<float>(v->targets[static_cast<std::size_t>(v->current)].id)
                      : -1.0f;
        c.inactive = v != nullptr && v->stale;
        c.stepped = true;
    }
    else if (host.state().shift && index < 2)
        c.inactive = followsAmp(host);
}

inline bool turn(ScreenHost& host, const ColumnSpec& spec, int detents)
{
    if (&spec != &kDestColumn)
        return false;
    const auto* v = targets(host);
    if (host.state().stepHeld == 0 && v != nullptr && ! v->targets.empty())
    {
        const int next = std::clamp(v->current + detents, 0, static_cast<int>(v->targets.size()) - 1);
        host.command({"lfo.setDestination", host.state().selectedTrack - 1,
                      v->targets[static_cast<std::size_t>(next)].id, static_cast<int>(base::TrackModRoute::Envelope)});
    }
    return true;
}
} // namespace gui::screens::amp
