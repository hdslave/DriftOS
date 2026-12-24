// Slink's sequencer read through its CLAP parameters (EXPORT TO PIANO ROLL, SlinkExport.cpp). Main thread.
#pragma once

#include "domain/Slink.h"
#include "plugin/clap/Instance.h"

#include <array>
#include <cmath>
#include <string_view>
#include <vector>

namespace app::track::slink
{
constexpr std::string_view kId = "com.hdslave.tb-mpc-3-p-0"; // fixed: saved projects find the plug-in by it
// Slink's parameter ids never change once released. ACCENT FROM came with 0.9.33.
constexpr clap_id kSlide = 8, kScale = 13, kStepCount = 16, kClockDiv = 18, kReset = 19, kMode = 20, kSwing = 22,
                  kGate = 23, kAccentFrom = 36;
constexpr clap_id kFirstStep = 0x1600; // four a step: pitch, gate, accent, slide

// Slink's own values as they are now, the edits on its own screen with them.
class Values
{
public:
    explicit Values(const plugin::clap::Instance& inst) : inst_(inst)
    {
        if (inst.info().id == kId)
            inst.pluginValues(values_);
    }
    bool get(clap_id id, double lo, double hi, double& value) const
    {
        for (std::size_t k = 0; k < values_.size(); ++k)
            if (inst_.params()[k].id == id)
                return (value = values_[k]) >= lo && value <= hi;
        return false;
    }

private:
    const plugin::clap::Instance& inst_;
    std::vector<double> values_;
};

inline bool playsNotes(const plugin::clap::Instance& inst) // Mode: Notes
{
    double mode = 0;
    return Values(inst).get(kMode, 1, 1, mode);
}

// Its scale has keys between the semitones, which the steps' notes round to: all from the 20th on (Pythagorean …) but
// Folk and Japanese. A scale keeps its number, as saved projects hold it.
inline bool roundsKeys(const plugin::clap::Instance& inst)
{
    double scale = 0;
    return Values(inst).get(kScale, 19, 1000, scale) && scale != 87 && scale != 115;
}

inline bool read(const plugin::clap::Instance& inst, domain::slink::Score& out)
{
    const Values values(inst);
    double count = 0, division = 0, reset = 0, slide = 0, from = 0;
    if (! values.get(kStepCount, 1, domain::slink::kMaxSteps, count) ||
        ! values.get(kClockDiv, 0, domain::slink::kDivisions - 1, division) || ! values.get(kReset, 0, 5, reset) ||
        ! values.get(kSlide, 0, 1, slide) || ! values.get(kSwing, 0.4999, 0.7501, out.swing) ||
        ! values.get(kGate, 0.0999, 0.9501, out.gate))
        return false;
    constexpr std::array<int, 6> bars {0, 1, 2, 4, 8, 0}; // Play, 1, 2, 4, 8 bars, Off
    out.count = static_cast<int>(count);
    out.division = static_cast<int>(division);
    out.resetBars = bars[static_cast<std::size_t>(reset)];
    out.upSlidesHold = slide == 0;
    if (values.get(kAccentFrom, 1, 127, from))
        out.accentFrom = static_cast<int>(std::lround(from));
    for (int i = 0; i < out.count; ++i)
    {
        // A pitch's value is an edit on top of the generated line: its text names the note that plays.
        const clap_id id = kFirstStep + 4 * static_cast<clap_id>(i);
        double edit = 0, gate = 0, accent = 0, slides = 0;
        if (! values.get(id, -127, 127, edit) || ! values.get(id + 1, 0, 1, gate) ||
            ! values.get(id + 2, 0, 1, accent) || ! values.get(id + 3, 0, 1, slides))
            return false;
        const int pitch = domain::slink::midiPitch(inst.valueText(id, edit));
        if (pitch < 0)
            return false;
        out.steps[static_cast<std::size_t>(i)] = {pitch, gate != 0, accent != 0, slides != 0};
    }
    return true;
}
} // namespace app::track::slink
