// ChannelStrip (07-ui-design/screens/mixer.md "ChannelStrip"; UI-270…274, UID-550…563): one track's strip on MIXER /
// OUTPUT SETTING, 58 wide on a 62 pitch at x = 168 + 62·(n−1), y 152–608: OUT ASSIGN text (badge in the output
// variant), SEND and PAN MiniRings (r 12, 3 lpx arc over 270° in the track colour), MUTE / SOLO toggles 52 × 44
// (LED accent / warn), a two-bar meter centred in the strip over y 356–560 with the fader marker drawn across the
// bars (hardware feedback: wider strips — the rail and the bus pair are compacted for them — meters aligned under
// the toggles and chip), and the track chip 44 × 32 at
// y 572. States: selected (one 1.6 lpx track-colour outline inside the strip), muted (rings, meter, chip
// 40 %, ✕ glyph on the chip), soloed, dimmed by another strip's solo, empty (chip dim), MIDI (no send ring).
// MIXER adds a peak readout above the bars. A recorded VOLUME / PAN / SEND lane in the current pattern puts MOTION
// RECORD's M badge (MotionBadge.h) over the meter's foot.
#pragma once

#include "gui/core/Layout.h"
#include "gui/core/Widget.h"
#include "gui/core/Feeds.h"

#include <cstdint>
#include <string_view>

namespace gui
{
struct ChannelStripModel
{
    enum class Variant : std::uint8_t
    {
        Mixer,
        Output
    };
    int track = 1;
    float levelDb[2] = {-120.0f, -120.0f}, peakDb[2] = {-120.0f, -120.0f};
    float faderDb = 0; // track volume in dB (fader marker)
    float volume01 = 0; // Classic fader position on its linear control scale
    float pan = 0;     // −1 … +1
    bool showMidiSend = false;
    float send01 = 0;  // 0 … 1
    bool mute = false, solo = false, selected = false;
    bool hasContent = true, otherSolo = false, midi = false;
    std::uint32_t colour = 0; // pad colour (0xAARRGGBB)
    std::uint32_t colourDim = 0;
    std::string_view outAssign = "--";
    bool usbOut = false, usbAbsent = false;
    bool showHold = false; // the peak readout above the meter (freesp16, MIXER): holdDb
    MidiMeter activity {};
    float holdDb = -120.0f;
    Variant variant = Variant::Mixer;
    // The values heard now where the host has them (ParamSource::liveOf: a modulation, a step lock, a motion lane):
    // accent marks on the fader and the S / P rings beside the set values (gui/widgets/LiveMarks.h).
    bool hasLive = false;
    float liveFaderDb = 0, liveVolume01 = 0, livePan = 0, liveSend01 = 0;
    std::uint8_t motion = 0; // MOTION RECORD's M badge over the meter's foot (MotionMark) for VOLUME / PAN / SEND lanes
    int motionLane = -1;     // the lane it opens (VOLUME's, else PAN's, else SEND's)
};

class ChannelStrip
{
public:
    static constexpr float kX0 = 168, kPitch = 62, kW = 58;
    static constexpr float kBarsW = 18; // two 8 lpx bars on a 10 lpx pitch, centred in the strip
    static constexpr float kMeterTop = 356, kMeterBottom = 560;
    static constexpr float kReadoutY = 348, kReadoutH = 20;
    static constexpr float kMeterTopHold = kReadoutY + kReadoutH + 4;
    // The strip meter's top: the fader's full travel, volume 127 = ×2 (+6.02 dB), so every 0–127 step has its own y.
    static constexpr float kMeterTopDb = 6.0206f;
    static constexpr RectF rect(int track1Based) noexcept
    {
        return {kX0 + kPitch * static_cast<float>(track1Based - 1), 152, kW, 456};
    }
    static constexpr RectF muteRect(int t) noexcept { return {rect(t).x, 252, kW, 44}; }
    static constexpr RectF soloRect(int t) noexcept { return {rect(t).x, 300, kW, 44}; }
    static constexpr RectF meterRect(int t, bool hold = false) noexcept
    {
        const float top = hold ? kMeterTopHold : kMeterTop;
        return {rect(t).x, top, kW, kMeterBottom - top};
    }
    // The peak readout row between SOLO and the meter (freesp16).
    static constexpr RectF readoutRect(int t) noexcept { return {rect(t).x, kReadoutY, kW, kReadoutH}; }

    struct MixerLayout
    {
        RectF strip, mute, solo, meter;
    };
    static constexpr MixerLayout mixerLayout(int t, bool classic, bool hold = false) noexcept
    {
        if (! classic)
            return {rect(t), muteRect(t), soloRect(t), meterRect(t, hold)};
        constexpr float pitch = 57.6f, w = pitch - 1.6f;
        const float x = 219.2f + pitch * (t - 1);
        constexpr float bottom = layout::stripY - 3.2f, muteTop = bottom - 46.4f;
        const float meterTop = hold ? 284.8f : 262.4f;
        return {{x, 168, w, bottom - 168}, {x, muteTop, w, 46.4f}, {}, {x, meterTop, w, muteTop - 3.2f - meterTop}};
    }
    // The Classic strip's meter well (Meter::drawClassicMixerBars): 28 pixels of the strip's 35 on the 800-wide panel,
    // so it cannot stand in the strip's middle and keep sharp edges. Its middle is the strip's axis: the rings, the
    // readout and the number chip (as wide as the well, under it) stand on it.
    static constexpr RectF classicWell(int t, bool hold = false) noexcept
    {
        const auto layout = mixerLayout(t, true, hold);
        return {layout.strip.x + 4.8f, layout.meter.y, 44.8f, layout.meter.h};
    }
    // The M badge over the meter's foot (the lowest, almost always lit stretch), centred in the strip.
    static constexpr RectF motionBadge(int t, bool classic, bool hold) noexcept
    {
        const auto meter = mixerLayout(t, classic, hold).meter;
        return {meter.x + meter.w / 2 - 18, meter.y + meter.h - 32, 36, 28};
    }
    static void drawClassic(DrawList&, const UiContext&, const ChannelStripModel&);
    static void draw(DrawList&, const UiContext&, const ChannelStripModel&);
    // Read-only position ring (MiniRing): 24 lpx surface-3 disc, 3 lpx arc from 135° over 270° (bipolar: from 12
    // o'clock), a caption letter in the centre.
    static void miniRing(DrawList&, const UiContext&, float cx, float cy, float value01, bool bipolar,
                         std::uint32_t colour, std::string_view letter, bool dim);
    // A circular arc stroke from angle a0 to a1 (radians, SVG orientation: 0 = +x, clockwise), as overlapping dots.
    static void arc(DrawList&, float cx, float cy, float r, float a0, float a1, float width, std::uint32_t argb);
};
} // namespace gui
