// WaveformEditor (07-ui-design/screens/playback.md; UI-235…239, UI-344, UID-700…710): the PLAYBACK / SET SLICE editor
// 224, 152, 1040 × 360 — min/max columns every 3 lpx (exact per column when the overview carries its samples, see
// WaveOverview::data; otherwise from the pyramid level whose bin is ≤ one column), the START / LOOP START / END flags
// (48 × 44 touch objects) with their lines, the loop band (track colour 12 %), the slice grid (play 18 %, with GRID
// SNAP beats 35 % / bars 70 %), slice boxes (SET SLICE), the 2 lpx playhead, `mod` ghost flags for locked positions
// while a step is held, and the chosen flag (the one the rotary zooms on) filled in text-1. Plus the OverviewStrip (the
// whole sample, the part outside START … END dimmed, zoom window frame, loop band) and the ZoomGauge (LIVE SAMPLING).
// Budget: ≤ 341 editor + 456 overview column rects per redraw (≤ 960), no allocation; the exact columns read
// < 2 finest bins of raw samples each (< 128 frames × channels with the pool's 64-frame bins).
#pragma once

#include "gui/core/Widget.h"

#include <array>
#include <cstdint>
#include <span>

namespace gui
{
// The sample's min/max pyramid as the waveform widgets read it. Local view of services::library::Overview
// (SamplePool::overview), so ui does not depend on the library: the composition root adapts one to the other; level k
// holds `bins` min/max pairs of `framesPerBin` frames each (values −1 … +1, mono or the channel max).
struct WaveOverview
{
    struct Level
    {
        const float* min = nullptr;
        const float* max = nullptr;
        std::int64_t bins = 0;
        double framesPerBin = 1;
        // The mean square of each bin's samples over every channel (`bins` values; the last bin may be short): the
        // loudness band of WAVEFORM STYLE TWO TONE. Null = the level carries none (TWO TONE draws the envelope only).
        const float* power = nullptr;
    };
    std::span<const Level> levels;
    std::int64_t frames = 0;
    // The samples behind the levels (planar, `channels` × `frames`; null = levels only). With them, and levels that
    // form a pyramid (whole-frame finest bin, whole-number steps up), every column is the exact min / max of its own
    // frames: whole bins inside it, the raw samples at its ragged edges and the straight line between samples where
    // it is narrower than a frame — not the bins it touches (a column narrower than the finest bin drew that bin's
    // block, and a transient bled into its neighbours).
    // Planar channel storage as the sample buffer holds it: float, int16 (value v reads as v / 32768, exactly) or
    // packed 24-bit, three bytes little-endian (value v reads as v / 8388608, exactly; at most one of the two flags).
    const void* const* data = nullptr;
    bool int16 = false;
    bool int24 = false;
    int channels = 0;

    // A packed 24-bit value as float: moved to the top of an int32, times 2^−31 (the decode's own conversion).
    static float int24At(const void* channel, std::int64_t i) noexcept
    {
        const auto* p = static_cast<const std::uint8_t*>(channel) + i * 3;
        const auto top = static_cast<std::int32_t>(static_cast<std::uint32_t>(p[2]) << 24 |
                                                   static_cast<std::uint32_t>(p[1]) << 16 |
                                                   static_cast<std::uint32_t>(p[0]) << 8);
        return static_cast<float>(top) * (1.0f / 2147483648.0f);
    }
    float sample(int c, std::int64_t i) const noexcept
    {
        if (int24)
            return int24At(data[c], i);
        return int16 ? static_cast<float>(static_cast<const std::int16_t*>(data[c])[i]) * (1.0f / 32768.0f)
                     : static_cast<const float*>(data[c])[i];
    }
};

// WAVEFORM STYLE (UTILITY › DISPLAY; ported from tristantinus's SP-16 APP's TWO TONE, its own look) as drawColumns
// applies it. STANDARD: the columns as before. TWO TONE: each column is pitch wide (the shape reads as one area): the
// peak envelope (min … max) in the muted tone and the loudness band ± RMS about the centre line, clipped to the
// envelope, in the strong tone; the band fades in from 4 to 16 frames a column, and below 4 frames a column (deep
// zoom) the whole column is the curve itself in the strong tone; no column is thinner than ± minHalf of the half
// height. Edges are anti-aliased by the renderer (fractional rectangle edges).
struct WaveLook
{
    WaveStyle style = WaveStyle::Standard;
    float minHalf = 0;      // TWO TONE: the thinnest half height, a fraction of the half lane
    bool lightPlot = false; // TWO TONE: the plot is light, so the tones mirror (muted = towards white)
    // The context's style on its palette's plot; minHalf 0.012 for an editor, 0.03 for an overview strip, 0.04 for a
    // thumbnail.
    static WaveLook of(const UiContext&, float minHalf) noexcept;
};
// TWO TONE's tones of `colour` (its alpha kept). On a dark plot: muted = colour × 0.55, strong = colour × 1.25 + 0.12
// (per channel, clipped); on a light plot the same towards white (muted) and away from it (strong).
void waveTones(std::uint32_t colour, bool lightPlot, std::uint32_t& muted, std::uint32_t& strong) noexcept;

struct WaveformModel
{
    const WaveOverview* overview = nullptr; // null = empty track (editor and overview surface-1 only)
    // A stereo sample's channels apart (L, R; both set): drawEditor draws two lanes, L over R, each with its own
    // centre line. Null = one lane of `overview` (a mono sample, or the channels not built yet).
    std::array<const WaveOverview*, 2> channels {};
    std::int64_t frames = 0, start = 0, loopStart = 0, end = 0, play = -1; // play < 0 = idle
    bool loop = false, reverse = false, gridSnap = false;
    int gridCount = 16;
    double zoomCentre = 0.5, zoomX = 1, zoomY = 1; // window = centre ± 0.5 / zoomX of the sample
    int activeCursor = -1;                         // the chosen flag: 0 S, 1 L, 2 E, −1 none
    std::int64_t positionBar = -1;                 // CHOP: the POSITION bar's frame, −1 none
    std::array<std::int64_t, 3> lockGhosts{};      // S, L, E positions locked on the held step
    std::uint8_t ghostMask = 0;                    // bit k = ghost k shown
    int slices = 0, currentSlice = 0;              // SET SLICE: slice boxes instead of flags
    // The slice starts in frames plus the sample end (slices + 1 entries; empty = `slices` equal slices /
    // the equal `gridCount` grid). With points, PLAYBACK draws its grid at them (SLC-011) and SET SLICE draws its lines
    // at them and numbered boxes for the AREA's 16 slices from `firstBox` (0-based); bit k of `slicesEdited` = point k
    // was moved or added (its top box gets a 2 lpx outline).
    std::span<const std::int64_t> slicePoints{};
    std::uint64_t slicesEdited = 0;
    int firstBox = 0;
    // 2000 MODE's 30 ms rule (screens/ampenvelope/Mode2000View.h): notes that play nothing. Bit k of `slicesSilent` =
    // slice k (SET SLICE: its boxes in the warning ink); `regionSilent` = the region (PLAYBACK: a TOO SHORT caption).
    std::uint64_t slicesSilent = 0;
    bool regionSilent = false;
    std::string_view silentText{}; // the caption's words
    std::uint32_t colour = 0;
    // TIME STRETCH GRAIN (PLAYBACK): the sounding note's grains (frames; their window 0–1 sets the line's strength)
    // and the cloud's position (frames, < 0 = none).
    std::span<const std::int64_t> grainFrames{};
    std::span<const float> grainLevels{};
    std::int64_t cloudHead = -1;
    // TIME STRETCH WAVE (PLAYBACK): the frame the note plays nearest its position (frames, < 0 = none); cloudHead is
    // the table position.
    std::int64_t waveFrom = -1, waveTo = -1;
};

class WaveformEditor
{
public:
    static constexpr RectF kEditor{224, 152, 1040, 360}, kOverview{224, 528, 1040, 64}; // the row of a WaveNav
    static constexpr float kFlagW = 48, kFlagH = 44;
    // Height y is on the row where flag k (0 S, 1 L, 2 E) stands: S's at the top of the editor, L's and E's at the bottom.
    static bool onFlagRow(RectF editor, int k, float y) noexcept
    {
        return k == 0 ? y < editor.y + kFlagH + 12 : y > editor.bottom() - kFlagH - 12;
    }
    static constexpr float kGaugeX = 1200, kGaugeY = 268;

    static void drawEditor(DrawList&, const UiContext&, RectF r, const WaveformModel&);
    static void drawOverview(DrawList&, const UiContext&, RectF r, const WaveformModel&);
    static void drawZoomGauge(DrawList&, const UiContext&, float x, float y, float level01);
    // Min/max columns of the frames [f0, f1) over `columns` columns of `pitch` lpx starting at x, centred on cy with
    // half-height h; columns whose frames lie outside [in0, in1) are drawn at 35 %. `look`: WAVEFORM STYLE.
    static void drawColumns(DrawList&, const WaveOverview&, double f0, double f1, int columns, float x, float pitch,
                            float width, float cy, float h, std::int64_t in0, std::int64_t in1, std::uint32_t colour,
                            const WaveLook& look = {});
    // The x of frame f in the editor's plot for the model's zoom window.
    static float xOf(const WaveformModel&, RectF plot, std::int64_t f) noexcept;
    static std::int64_t frameAt(const WaveformModel&, RectF plot, float x) noexcept;
    static double windowStart(const WaveformModel&) noexcept;
    static double windowLength(const WaveformModel&) noexcept;
    // The zoomCentre that keeps frame f on screen: the model's own while f is in its window, else centred on f.
    static double keepInView(const WaveformModel&, std::int64_t f) noexcept;
    // A marker flag kFlagW × kFlagH with its pointer (right or left), top-left at (x, y).
    static void flag(DrawList&, const UiContext&, float x, float y, std::string_view letter, std::uint32_t fill,
                     std::uint32_t ink, bool pointRight, bool outlineOnly = false);
};
} // namespace gui
