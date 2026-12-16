#pragma once

#include "midi/Profiles.h"
#include "model/Track.h"

namespace app
{
inline void applyCcDefaults(model::MidiTrack& track, const midi::InstrumentProfile& profile) noexcept
{
    const auto apply = [](auto& slots, const auto& defaults) {
        for (std::size_t i = 0; i < slots.size(); ++i)
        {
            slots[i].cc = defaults[i].cc;
            slots[i].value = defaults[i].value;
            slots[i].active = false;
        }
    };
    apply(track.cc1, profile.cc1);
    apply(track.cc2, profile.cc2);
    track.cc3 = {};
    track.cc4 = {};
    track.guideLabels.clear();
}
} // namespace app
