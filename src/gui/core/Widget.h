// The component contract (v1 ui/widgets/Widget.h, 07-ui-design/components/): a component appends to a DrawList in
// canvas lpx, handles logical control events and reports when it must be redrawn. Components receive plain models
// (props) and callbacks, never feature objects (plan §12.2: no ShellApi*, UiState* or EngineFeeds* in a widget); every
// colour, size and duration comes from the theme tokens (UID-050).
#pragma once

#include "gui/core/TextScroll.h"
#include "gui/render/DrawList.h"
#include "gui/theme/Theme.h"
#include "hal/Controls.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <string_view>

namespace gui
{
// Measures text in canvas lpx (backed by the glyph atlas).
using TextMeasure = std::function<float(TextStyleId, std::string_view)>;

// The first of `styles` (largest first) in which `text` fits `maxW` lpx; the last one when none does (or without a
// measure). Large text where there is room, the smaller style before it would leave its box.
inline TextStyleId fitStyle(const TextMeasure& m, std::initializer_list<TextStyleId> styles, std::string_view text,
                            float maxW)
{
    if (m)
        for (const auto s : styles)
            if (m(s, text) <= maxW)
                return s;
    return *(styles.end() - 1);
}

inline float textGaps(std::string_view text) noexcept
{
    int characters = 0;
    for (std::size_t i = 0; i < text.size(); ++characters)
        nextCodepoint(text, i);
    return static_cast<float>(std::max(0, characters - 1));
}

inline float spacedTextWidth(const TextMeasure& measure, TextStyleId style, std::string_view text, float tracking = 0)
{
    return measure ? measure(style, text) + (tracking != 0 ? tracking * textGaps(text) : 0) : 0;
}

// Focus and two-tap state of the current screen (UID-150…181).
struct FocusState
{
    std::string_view screen {};
    int focused = -1;        // focus ring index, −1 = none
    bool stripBound = false; // first tap bound the knob strip (two-tap model)
};

// UTILITY › DISPLAY › WAVEFORM STYLE: how sample waveforms are drawn (gui/widgets/WaveformEditor.h WaveLook).
enum class WaveStyle : std::uint8_t
{
    Standard, // one-colour min / max columns in the theme's geometry
    TwoTone   // the peak envelope in a muted tone, the loudness (RMS) band in a strong one
};

struct UiContext
{
    const tokens::Palette& palette;
    const TextMeasure& measure;
    double nowMs;
    FocusState& focus;
    std::uint64_t trackTextStep = 0;
    unsigned trackTextHoldSteps = 0;
    float textScale = 0.625f;
    std::uint64_t* trackTextWakeStep = nullptr; // next step requested by a visible marquee
    WaveStyle waveStyle = WaveStyle::Standard;   // the shell sets it from the setting ui.waveStyle every frame
    // SCROLL NAMES (ui.scrollNames), in every theme: a name wider than its room is clipped there and scrolls
    // (TrackTile::drawName; still while trackTextWakeStep is null); otherwise it is shortened in the middle.
    bool scrollNames = false;
    // TOUCH BUTTON RESPONSE (ui.touchRelease; the setting after tristantinus's SP-16 APP): false = ON TOUCH, a button
    // acts on the touch; true = ON RELEASE, it lights on the touch and acts on the lift inside it (the header, the rail,
    // Message's buttons, CUE's keys and MIXER's numbers; other bodies, lists, tiles and drags act on the touch).
    bool touchOnRelease = false;
    bool sharedTextScroll = false; // resolve offsets after the visible names have been drawn
    // When the display's refresh that this frame is for begins, on nowMs's clock; 0 where the display does not tell.
    // From one frame to the next it goes by whole refreshes, whenever the frames themselves begin.
    double refreshMs = 0.0;
    // The top popup's own scroll clock: the names behind a popup sit still, the text in it does not have to. Steps
    // count on across popups, so a popup keeps the one it starts from. popupTextWake takes the step at which its text
    // next moves; null: nothing scrolls (SCROLL NAMES off, REDUCE MOTION, a popup under another or closing).
    TextScrollTick popupText {};
    std::uint64_t* popupTextWake = nullptr;
};

class Widget
{
public:
    virtual ~Widget() = default;
    virtual RectF bounds() const noexcept = 0;
    virtual void build(DrawList&, const UiContext&) const = 0; // append only; no allocation after warm-up
    virtual bool handle(const hal::ControlEvent&, UiContext&) { return false; } // encoder, push, touch
    virtual bool dirty(double nowMs) const
    {
        (void) nowMs;
        return false;
    }
};
} // namespace gui
