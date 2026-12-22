// The display-only visual kinds of the EffectPanel's visual zone (screens/effects.md "Visual kinds", UID-834/835; v1
// ui/screens/effects/VisualModel.h): lfoCurve, eqCurve, filterCurve, delayTaps, decayCurve, meters, duckEnvelope,
// pitchSplice. Each kind is a renderer (makeFxVisual) drawn from a VisualModel in engineering units; the kind's
// VisualAdapter maps the six knob fractions (the descriptor's page order) to those units. Renderers recompute curves
// only when the model changes and append cached rectangles afterwards; live parts (meters, the duck dot) are cheap.
#pragma once

#include "base/DynamicEq.h"
#include "base/TranceGatePattern.h"
#include "gui/core/Widget.h"
#include "gui/theme/Skin.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string_view>

namespace gui::screens::fxvis
{
struct VisualModel
{
    std::uint32_t colour = 0; // ink: the track colour (insert) or accent (bus); 0 = accent
    float opacity = 1;        // 0.4 while the insert is bypassed (screens/effects.md "States")
    bool sync = false, bus = false, playing = false;
    float mix = 1; // filterCurve, meters: the wet share, 0–1

    // lfoCurve: cycles across the zone (free: 4 s window, sync: 4 bars), WIDTH as amplitude 0–1, R's PHASE offset 0–1
    float cycles = 4, depth = 0.8f, phase = 0.25f;
    double lfoStartMs = 0; // animation origin while playing

    // eqCurve: bandCount bands (2 for 2 BAND EQ, 4 for PARAMETRIC EQ, 5 for CHANNEL EQ); type = the FX-069 internal
    // value (LowShelving 0, HighShelving 1, Peaking 2, LowPass 3, HighPass 4)
    struct EqBand
    {
        std::uint8_t type = 2;
        float freqHz = 1000, gainDb = 0, q = 0.7f;
        float freqNorm = 0.566323f; // 20 Hz … 20 kHz log [0..1] (CHANNEL EQ OFF cuts sit 1 step beyond edge)
        bool enabled = true;        // contributes to the response curve (false for CHANNEL EQ cuts when OFF)
        bool hasGain = true;        // Y-draggable gain (false for LPF / HPF / cuts)
        bool active = true;         // visual emphasis (dimmed for off-layer PARAM EQ or OFF cuts)
        std::string_view tag{};     // short badge inside handle ("1".."4", "LC","L","M","H","HC"); empty = "1"+idx
        float passDb = 0;           // the level of an LPF / HPF (2 BAND EQ applies GAIN to them as well)
        bool ownShelves = false;    // 2 BAND EQ's shelf and bell forms (EffectLaws.h)
    };
    static constexpr int kMaxBands = 5;
    std::array<EqBand, kMaxBands> band {{{0, 120, -4.5f, 0.7f, 0.259384f}, {1, 5000, 6, 0.7f, 0.799313f}}};
    int bandCount = 2;
    int dynamicBand = -1; // selected band, -1 for static EQs
    std::array<float, kMaxBands> rangeDb{}, changeDb{};
    std::array<float, kMaxBands> detectorDb{}, bandThreshold{};
    std::array<float, base::deq::kBins> spectrum{};
    float outputGainDb = 0;            // CHANNEL EQ OUTPUT GAIN offset in dB (shifts curve & handles vertically)
    int dragBand = -1;                 // active dragged EQ band (0..bandCount-1), -1 = none
    bool filterDrag = false;           // MULTI MODE FILTER's cut-off handle is being dragged
    std::array<char, 32> dragReadout{}; // opposite-corner live readout pill while dragging

    // filterCurve: type 0 LPF, 1 HPF, 2 BPF, 3 OFF (FX-069 UI values); slope 12 or 24 dB/Oct
    std::uint8_t filterType = 0, slopeDb = 12;
    float cutoffHz = 1000, filterGainDb = 0, resonance = 0.7f;
    bool wah = false; // AUTO WAH's own band-pass (EffectLaws.h)
    float wetHighPassHz = 0; // the shell's first-order high-pass on the wet signal (0 = none)

    // delayTaps: tap spacing as a fraction of the window (free 2 s, sync 1 bar), feedback 0–1, beat lines in the
    // window (sixteenths of a bar while synced, 0 = none), SPREAD 0–1 (bus: L/R taps alternate up/down)
    float tapFraction = 0.125f, feedback = 0.45f, spread = 0;
    int beatLines = 0;

    // decayCurve: PRE DELAY and TIME as fractions of the zone, DAMPING 0–1 (dims the tail)
    float preDelayFraction = 0.02f, lengthFraction = 0.75f, damping = 0.3f;
    float rise = 0.0f; // reverseCurve: the steepness of the swell

    // meters: TRANSFER (threshold 0–1 of the graph, ratio ≥ 1, the soft knee's half width, the gain after it), IN/OUT
    // (stereo, linear peaks) and GR 0–1
    float threshold = 0.66f, ratio = 4, kneeDb = 0, makeupDb = 0;
    std::array<float, 2> in {}, out {};
    float gainReduction = 0;

    // duckEnvelope: ATTACK/RELEASE as fractions of the graph width, curves −1…+1, DEPTH 0–1, the source track (1–16),
    // the live envelope 0–1 (dot position) and the last source trigger (chip flash)
    float attackFraction = 0.02f, releaseFraction = 0.2f, attackCurve = 0, releaseCurve = 0, duckDepth = 1;
    int sourceTrack = 1;
    float envelope = 0;
    bool sourceFlash = false;
    std::uint32_t sourceColour = 0; // the source track's colour (0 = the slot ink)

    base::trance::Pattern gatePattern {};
    int gateLength = 0, gateLeft = -1, gateRight = -1;

    // pitchSplice (VINTAGE PITCH): the read clock's ratio (0.5 … 2) and its knob values, the added read delay, the
    // feedback −1 … +1 (negative = inverted phase), AGE 0 … 1, and live: the A/D LIMIT activity 0 … 1
    float pitchRatio = 1.4983071f, pitchDelayMs = 0, pitchFeedback = 0, pitchAge = 0.35f, limit = 0;
    int pitchSemis = 7, pitchCents = 0;
};

// What a VisualAdapter gets (v1 EffectVisualInputs): the six knob positions (normalised 0–1 of the bound column, the
// step lock while a step is held; 0 for an empty column), up to four option values (descriptor option order, as the
// enum index; −1 = not registered), SYNC, the tempo, the live telemetry and the slot ink.
struct VisualInputs
{
    std::array<float, base::kEffectKnobs> knob01 {};
    std::array<int, 4> options {-1, -1, -1, -1};
    bool sync = false, bus = false, shiftHeld = false;
    double bpm = 120;
    std::uint32_t slotColour = 0;
    theme::Skin skin = theme::Skin::Dark; // the THEME (a track marker's ink: theme::trackIndicator)
    int sourcePadColour = 0;              // DUCKER: its SOURCE track's PAD COLOR 1–16 (0 = the track's own number)
    // Live (FxLiveView; all 0 when the slot is not metered).
    std::array<float, 2> in {}, out {};
    std::array<float, base::kEffectTelemetry> telemetry {};
    bool sourceFlash = false;
    bool metered = false;
    std::array<float, base::deq::kBins> spectrum{};
};
using VisualAdapter = void (*)(const VisualInputs&, VisualModel& out) noexcept; // 0–1 → units, per kind

// A visual renderer: a widget whose model the EffectPanel sets before each build.
class FxVisual : public Widget
{
public:
    explicit FxVisual(RectF zone) noexcept : zone_(zone) {}
    RectF bounds() const noexcept override { return zone_; }
    // Applies a new model; returns true when the cached geometry was rebuilt (parameter change).
    virtual bool setModel(const VisualModel& m) = 0;
    const VisualModel& model() const noexcept { return model_; }
    virtual std::string_view kind() const noexcept = 0;

protected:
    RectF zone_;
    VisualModel model_ {};
};

// Visual zone geometry (screens/effects.md "EffectPanel geometry": 32, 336, 1216 × 152).
inline constexpr RectF kZone {32, 336, 1216, 152};

// The renderer of a visual kind ("lfoCurve" …), null for "none", an empty kind or one without a renderer.
std::unique_ptr<FxVisual> makeFxVisual(std::string_view kind, RectF zone = kZone);
// The kind's adapter (the reference effects' page order); never null.
VisualAdapter visualAdapter(std::string_view kind) noexcept;
// The adapter of `effect` on visual kind `kind`: the effect's own (an effect whose page order differs from the kind's
// reference effect: the SP-16 APP effects) or else the kind's; never null.
VisualAdapter visualAdapter(std::string_view kind, std::string_view effect) noexcept;

// Per-kind factories (one file each, as v1's visuals/).
std::unique_ptr<FxVisual> makeLfoCurve(RectF);
std::unique_ptr<FxVisual> makeGateGrid(RectF);
std::unique_ptr<FxVisual> makeEqCurve(RectF);
std::unique_ptr<FxVisual> makeFilterCurve(RectF);
std::unique_ptr<FxVisual> makeDelayTaps(RectF);
std::unique_ptr<FxVisual> makePingPongTaps(RectF);
std::unique_ptr<FxVisual> makeDecayCurve(RectF, bool reverse = false);
std::unique_ptr<FxVisual> makeMeters(RectF);
std::unique_ptr<FxVisual> makeDuckEnvelope(RectF);
std::unique_ptr<FxVisual> makePitchSplice(RectF);
} // namespace gui::screens::fxvis
