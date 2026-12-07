// The component contract (v1 ui/widgets/Widget.h, 07-ui-design/components/): a component appends to a DrawList in
// canvas lpx, handles logical control events and reports when it must be redrawn. Components receive plain models
// (props) and callbacks, never feature objects (plan §12.2: no ShellApi*, UiState* or EngineFeeds* in a widget); every
// colour, size and duration comes from the theme tokens (UID-050).
#pragma once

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

// A little extra air in short control legends (up to a quarter pixel per gap on the panel).
// Keep the fitted word and its adjacent icons inside the available width.
struct LabelSpacing
{
    float width = 0, tracking = 0;
};
inline LabelSpacing labelSpacing(const TextMeasure& measure, TextStyleId style, std::string_view text, float room)
{
    if (! measure || text.empty())
        return {};
    const float width = measure(style, text);
    int characters = 0;
    for (std::size_t i = 0; i < text.size(); ++characters)
        nextCodepoint(text, i);
    if (characters < 2 || width >= room)
        return {width, 0};
    const float gaps = static_cast<float>(characters - 1);
    const float tracking = std::min(0.4f, (room - width) / gaps);
    return {width + gaps * tracking, tracking};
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
    // acts on the touch; true = ON RELEASE, it lights on the touch and acts on the lift inside it (the header, the rail
    // and Message's buttons; screen bodies, lists, tiles and drags act on the touch either way).
    bool touchOnRelease = false;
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
