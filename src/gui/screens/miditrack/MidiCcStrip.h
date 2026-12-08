#pragma once

#include "gui/core/ScreenSpec.h"
#include "gui/screens/miditrack/SynthPresetView.h"
#include "gui/widgets/ParamColumn.h"

namespace gui::screens
{
// MIDI CC bindings shared by TRACK MENU and the individual controller pages.
class MidiCcStrip
{
public:
    explicit MidiCcStrip(ScreenHost* host) noexcept : host_(host) {}

    static constexpr const StripSpec& page(int page) { return kPages[static_cast<std::size_t>(page - 1)]; }
    static constexpr std::array<std::string_view, 3> kModes {"CC", "14-BIT CC", "NRPN"};
    static std::string_view numberKey(int page, int column);
    static std::string_view modeKey(int page, int column);
    int mode(int page, int column) const;
    int number(int page, int column) const;
    int numberMax(int page, int column) const;
    bool active(int page, int column) const;
    void toggleActive(int page, int column);
    void column(int page, int index, ParamColumnModel&, const SynthCcNames*, bool showAddress = false) const;
    bool turn(int page, int index, int detents, bool fine) const;

private:
    static constexpr std::array kPages {
        StripSpec {"CC1", {"midi.pitchBend", "midi.aftertouch", "midi.cc1.p3", "midi.cc1.p4", "midi.cc1.p5", "midi.cc1.p6"}},
        StripSpec {"CC2", {"midi.cc2.p1", "midi.cc2.p2", "midi.cc2.p3", "midi.cc2.p4", "midi.cc2.p5", "midi.cc2.p6"}},
        StripSpec {"CC3", {"midi.cc3.p1", "midi.cc3.p2", "midi.cc3.p3", "midi.cc3.p4", "midi.cc3.p5", "midi.cc3.p6"}},
        StripSpec {"CC4", {"midi.cc4.p1", "midi.cc4.p2", "midi.cc4.p3", "midi.cc4.p4", "midi.cc4.p5", "midi.cc4.p6"}},
    };
    ScreenHost* host_;
    mutable std::array<ColumnSpec, base::kKnobs> specs_ {};
    mutable std::array<std::array<char, 20>, base::kKnobs> labels_ {};
};
} // namespace gui::screens
