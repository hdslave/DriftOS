// ContextBar (components/frame.md "ContextBar", "ContextItem", "MenuButton", "TrackContextBox", "TrackTypeBypass";
// UID-002, UID-115, UID-305, UI-206/207, UI-343): shared key bounds in layout::contextBar. Slot A =
// PROJECT or BACK, B = BPM | QUANTIZE, C = SCENE | PATTERN, D = BAR:BEAT:STEP over the pattern's bars (BarCounter),
// E = five menu buttons (TRACKS, MIXER, XY FX, ARRANGER, UTILITY) on top-level screens, the selected track's box on
// track screens, or TRACK TYPE + BYPASS on the TRACK MENU, or the PRESET card of a slot with presets (track screens' FX
// and PLUGIN pages, MASTER/SEND FX).
// Hit-testing returns which item a touch lands on; the shell decides what it opens.
#pragma once

#include "gui/core/ScreenSpec.h"
#include "gui/core/Widget.h"
#include "gui/widgets/BarCounter.h"
#include "gui/widgets/NoirNumber.h"

#include <string_view>

namespace gui
{
struct ContextBarModel
{
    ContextBarKind kind = ContextBarKind::Menu;
    bool back = false; // slot A shows BACK (PROJECT pages and track screens, UI-343)
    std::string_view bpm = "120.0", quantize = "1/16", scene = "01", pattern = "01", position = "001:01:01";
    BarCounterModel bars{};
    bool playing = false;
    bool showSources = false;
    int activeSource = 0; // 1 = pad pressure, 2 = track LFO
    bool sceneSelected = false; // SCENE MANAGER open: accent-weak + top bar
    bool sceneDimmed = false;   // SAMPLING/EDIT: SCENE | PATTERN greyed (UI-206)
    int menuSelected = -1;      // 0 TRACKS … 4 UTILITY, -1 none
    int pressed = -1;           // Item pressed (surface-3 for motion.fast)
    // TrackContext
    int track = 1;
    int trackColour = 1; // the track's PAD COLOR 1–16 (track.colour + 1): its chip's colour here and on the PRESET card
    std::string_view trackName{}, typeBadge = "SMPL", stretchBadge{}, loopGlyph{};
    bool missing = false;
    // TrackTypeBypass
    std::string_view trackType = "SAMPLE";
    bool bypass = false;
    // PRESET card (gui/core/Presets.h): set by the shell when the screen's body shows a slot with presets; replaces
    // slot E's track box or menu buttons: the track chip, the caption ("PRESET · DELAY"), the preset's name ("Dub
    // Echo *" while modified: the "*" in warn), its origin badge or a key in its place, and the ‹ › step buttons. A
    // caption too long for its room scrolls there (SCROLL NAMES) or is cut in the middle.
    bool preset = false;
    std::string_view presetCaption{}, presetName{}, presetOrigin{};
    bool presetModified = false, presetNone = false;
    std::string_view presetChip{}; // "" = the selected track's chip; else a neutral chip with this text (SEND, MST)
    std::string_view presetKey{};  // a key in the origin badge's place, left of ‹ › ("" = none; PresetOwner::presetKey)
    // The screen's ScreenSpec::alignToPads: slot A starts at the body's left edge.
    bool alignToPads = false;
    bool evenMenuKeys = false; // NOIR gives the four menu readouts equal width, including their touch regions.
    bool animateNumbers = false;
};

class ContextBar final : public Widget
{
public:
    enum Item : int
    {
        None = -1,
        SlotA = 0,
        Bpm,
        Quantize,
        Scene,
        Pattern,
        Position,
        PressureKey,
        LfoKey,
        Menu0,
        Menu1,
        Menu2,
        Menu3,
        Menu4,
        TrackBox,
        TrackType,
        Bypass,
        PresetCard, // the PRESET card: opens the PRESETS browser
        PresetPrev, // ‹ the previous preset
        PresetNext, // › the next preset
        PresetKey   // the card's key (ContextBarModel::presetKey)
    };
    // The PRESET card's parts in slot E. Its key: the face
    // (in the origin badge's place, which it takes, as tall as ‹ ›) and the touch area (the card's height, clear of ‹).
    static RectF presetPrevRect() noexcept;
    static RectF presetNextRect() noexcept;
    static RectF presetKeyRect() noexcept;
    static RectF presetKeyHit() noexcept;
    void set(const ContextBarModel& m) noexcept { model_ = m; }
    const ContextBarModel& model() const noexcept { return model_; }
    RectF bounds() const noexcept override;
    void build(DrawList&, const UiContext&) const override;
    bool dirty(double) const override;
    // Canvas coordinates use the same key bounds as build().
    Item hit(float x, float y) const noexcept;

private:
    ContextBarModel model_;
    mutable std::array<noir::Number, 2> tempo_, scene_;
    mutable noir::Number position_, track_;
};
} // namespace gui
