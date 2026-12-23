// Meter (components/visuals.md "Meter"; home.md, mixer.md; UI-216, UID-503): the stereo level column of HOME, TRACK
// SETTING and MIXER — two 8 lpx bars on a dB-linear scale (+3 dB at the top, −50 dB 12 lpx above the bottom, −∞ at
// the bottom), meter-low / -mid / -high zones, a 2 lpx peak line held 500 ms (motion.peak-hold), a 2 s clip latch and
// the left-pointing fader marker. The same scale draws the small ChannelStrip meters (ChannelStrip.h).
//
// The engine feeds (levels with UI-side decay, peak hold, clip latch, play positions) are the Shell's EngineFeeds
// (gui/core/Feeds.h), polled once per frame and reached through WidgetArgs::feeds / ShellApi::feeds().
#pragma once

#include "gui/core/Feeds.h"
#include "gui/core/Widget.h"

#include <array>
#include <cstdint>
#include <string_view>

namespace gui
{
struct UiState;

// dB ↔ y on a meter column whose bars span [top, bottom]: topDb (+3 dB by default) at top, −50 dB at bottom − 12, −∞
// at bottom.
constexpr float kMeterTopDb = 3.0f;
float meterY(float db, float top, float bottom, float topDb = kMeterTopDb) noexcept;

struct MeterModel
{
    std::string_view caption = "MASTER";
    float db[2] = {-120.0f, -120.0f}, peakDb[2] = {-120.0f, -120.0f};
    bool clip[2] = {false, false};
    float faderDb = 0.0f; // fader marker position; < −119 = no marker
    float volume01 = 0; // Classic Mixer position on the volume control scale
    bool scale = true;    // dB labels right of the bars
    bool dim = false;     // 40 % (muted strip, non-soloed strip while a solo is on)
    bool markerOver = false; // fader marker as a cap across the bars instead of a triangle right of them
    float topDb = kMeterTopDb; // the dB at the top of the bars (meterY)
    bool trackColours = false; // track signal zones use restrained green, orange, and red
    bool showHold = false;     // drawBusPair: the peak readout under the caption (holdDb; freesp16, MIXER)
    float holdDb = -120.0f;    // the recent held peak (EngineFeeds::Level::holdDb)
    bool armed = false;        // drawClassicMixerBars: the selected strip, whose fader a touch and drag moves (MIXER)
};

class MeterRedraw
{
public:
    void record(const MeterModel& model) noexcept { drawnClip_ = {model.clip[0], model.clip[1]}; }
    bool dirty(const EngineFeeds::Level& level, double nowMs) const noexcept;

private:
    std::array<bool, 2> drawnClip_ {};
};

class Meter final : public Widget
{
public:
    static constexpr float kOrangeDb = -6.0f, kRedDb = -1.0f;
    static std::uint32_t trackLevelColour(const tokens::Palette&, float db) noexcept;
    // MIXER's peak readout (freesp16): the held peak in dB, one decimal, about (cx, cy) in caption, each figure in a
    // place of its own so a changing value does not move sideways — text-2, warn
    // above −3 dB, at 0 dBFS or over "+x.x" on a rec-filled 16 lpx box (w wide), "-∞" in text-3 while nothing was
    // heard (≤ −60 dB); `dim` (a muted strip) draws the value in text-3.
    static void peakReadout(DrawList&, const UiContext&, float cx, float cy, float w, float holdDb, bool dim);
    // The bus pair's readout row, column 0 = left, 1 = right; with readouts the bars start at kBusTopHold.
    static RectF busReadoutRect(int column) noexcept;
    static constexpr float kBusTopHold = 206;
    Meter(RectF column, std::string_view binds, const UiState* state, const EngineFeeds* feeds) noexcept
        : column_(column), binds_(binds), state_(state), feeds_(feeds)
    {
    }
    RectF bounds() const noexcept override { return column_; }
    void build(DrawList&, const UiContext&) const override;
    bool dirty(double nowMs) const override;

    static constexpr float kClassicPadding = 3.2f, kClassicFaderInset = kClassicPadding + 5.6f;
    // Centre the two lanes on the track number. Six panel pixels on either side leave room for the fader arrow.
    static constexpr RectF classicTrackBars(RectF well) noexcept
    {
        constexpr float margin = 9.6f;
        return {well.x + margin, well.y + kClassicPadding, well.w - 2 * margin, well.h - 2 * kClassicPadding};
    }
    static void drawMidiActivity(DrawList&, const UiContext&, RectF, MidiMeter, bool vertical);
    static void drawClassicMixerBars(DrawList&, const UiContext&, RectF well, RectF bars, const MeterModel&,
                                     std::uint32_t washedColour = 0);
    static void drawClassicBusPair(DrawList&, const UiContext&, const MeterModel& send, const MeterModel& master);

    // A full 88-wide meter column at x, y 152–608: caption and bars centred at x + centre (two 8 lpx bars on a
    // 10 lpx pitch, the fader marker a cap across them), the dB scale right-aligned at x + kColScaleR — the same
    // look as the MIXER's bus meters (drawBusPair). The template's meter column (HOME, TRACK SETTING, ARRANGER)
    // centres them in the column (kColMid: the caption clears the content's tiles on its left).
    static constexpr float kColCentre = 28, kColMid = 44, kColScaleR = 86;
    static void drawColumn(DrawList&, const UiContext&, float x, const MeterModel&, float centre = kColCentre, float bottom = kBusBottom);
    // Two bars of width 8 at x and x + pitch over [top, bottom] (+ peak lines, clip caps); the fader marker right of
    // the last bar.
    static void drawBars(DrawList&, const UiContext&, float x, float top, float bottom, float pitch, const MeterModel&,
                         bool endMarks = false);
    // The compact bus pair right of the MIXER / OUTPUT SETTING strips (template rail+content+meters2, its meter and
    // meter2 columns): two 48-wide columns at kBusX and kBusX + kBusPitch, captions at y 160 (156 / 174 when too wide
    // for one line) and the bars centred under them over y 184–600 with the fader marker across the bars — bars only,
    // no dB scale (hardware feedback: the room goes to the strips).
    static constexpr float kBusX = 1168, kBusPitch = 48, kBusW = 48;
    static constexpr float kBusTop = 184, kBusBottom = 600;
    static void drawBusPair(DrawList&, const UiContext&, std::string_view leftCaption, const MeterModel& left,
                            std::string_view rightCaption, const MeterModel& right);
    // The model of the MASTER (binds "master"), SEND ("send") or headphones ("phones") meter at nowMs (feeds null =
    // silent).
    static MeterModel bus(std::string_view binds, const EngineFeeds* feeds, const UiState* state,
                          double nowMs) noexcept;

private:
    RectF column_;
    std::string_view binds_;
    const UiState* state_;
    const EngineFeeds* feeds_;
    mutable MeterRedraw redraw_;
    mutable std::uint8_t drawnXyOutput_ = 0;
    mutable bool drawnXyAvailable_ = true;
};
} // namespace gui
