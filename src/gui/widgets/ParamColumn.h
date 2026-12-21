// ParamColumn (components/frame.md "ParamColumn"; UID-003, UID-160…166, UID-315, UI-003, UI-203): one of the six
// knob-strip columns, x = 16 + 208·(n−1), 208 wide, its readout spread toward the first and last encoders
// (readoutCentre). Lockable captions use the modulation colour. Continuous values have a graduated scale and
// round index below the readout. Discrete choices use the readout alone.
// States: recently touched (accent underline 600 ms), locked (1.5 lpx mod outline, lock glyph, value in mod), disabled,
// read-only, inactive, sub-readout, FINE while SHIFT is held, empty (nothing drawn, UID-311), MOTION RECORD's M badge
// (a recorded lane under the column in the current pattern; MotionBadge.h) at the right end of the value row.
#pragma once

#include "gui/core/ColumnSpec.h"
#include "gui/core/Widget.h"

#include <cstdint>
#include <string_view>

namespace gui
{
namespace noir
{
class Number;
}

struct ParamColumnModel
{
    const ColumnSpec* spec = nullptr; // null = empty column
    float value = 0;
    bool disabled = false;         // caption + value text-3, encoder ignored (UI-003)
    bool locked = false;           // value locked on the held step (UID-166)
    bool touched = false;          // within 600 ms of the last change (UID-160)
    bool readOnly = false;         // no value track, encoder does nothing
    bool inactive = false;         // dimmed value, still editable
    bool fine = false;             // SHIFT held: FINE caption (UID-161)
    std::string_view subReadout{}; // second line below the value track
    std::string_view valueText{};  // replaces the ParamSpec's format (StripOwner, e.g. LFO SPEED in SYNC)
    bool stepped = false;          // discrete list walked by its owner
    bool compactReadout = false;   // Classic Home: the caption in text-2
    // The value the engine applies now (ParamSource::liveOf: a modulation or a step lock moving the knob), drawn as a
    // mod tick on the value track while it differs from `value`; the readout stays the set value.
    bool hasLive = false;
    float live = 0;
    std::uint8_t motion = 0;       // MOTION RECORD's M badge (MotionMark: 0 none, 1 ON, 2 OFF, 3 recording, 4 taken over)
    int motionLane = -1;           // the badge's lane (UiCommand motion.open's b)
    bool mappedName = false;       // named MIDI assignment, shown at full caption size
    bool pinned = false;           // keep this parameter on its HOME encoder
    bool mutedCaption = false;     // use the muted label ink regardless of whether the parameter can be locked
};

class ParamColumn final : public Widget
{
public:
    explicit ParamColumn(int index0 = 0) noexcept : index_(index0) {}
    void set(const ParamColumnModel& m) noexcept { model_ = m; }
    const ParamColumnModel& model() const noexcept { return model_; }
    RectF bounds() const noexcept override;
    void build(DrawList&, const UiContext&) const override;
    // Whether turning encoder n should change this column.
    bool editable() const noexcept { return model_.spec != nullptr && ! model_.disabled && ! model_.readOnly; }

    static void draw(DrawList&, const UiContext&, int index0, const ParamColumnModel&, noir::Number* = nullptr);
    // Where column index0's M badge is (the right end of its value row): drawn there and tapped there.
    static RectF motionBadge(int index0, const tokens::Palette&) noexcept;
    // The centre x of column index0's readout, the same in every theme: the six are spread toward the first and last
    // hardware encoders (92 + 219·index0).
    static float readoutCentre(int index0, const tokens::Palette&) noexcept;

private:
    int index_;
    ParamColumnModel model_;
};
} // namespace gui
