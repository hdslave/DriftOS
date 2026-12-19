// The visual kinds' adapters and the renderer factory (v1 visuals/DefaultAdapters.cpp and the "fxvisual.<kind>"
// widget registrations). Each adapter reads the knob fractions in the page order of the effect that introduced the
// kind (screens/effects.md "The 12 effects") and maps them to plausible units for the drawing; the effects from
// tristantinus's SP-16 APP read their own page orders (visualAdapter(kind, effect)).
#include "base/Limits.h"
#include "gui/screens/effects/visuals/EqTouch.h"
#include "gui/screens/effects/visuals/GateGrid.h"
#include "gui/screens/effects/visuals/VisualModel.h"
#include "gui/theme/Theme.h"

#include <algorithm>
#include <cmath>

namespace gui::screens::fxvis
{
namespace
{
float expMap(float v01, float lo, float hi) noexcept
{
    return lo * std::pow(hi / lo, std::clamp(v01, 0.0f, 1.0f));
}

void common(const VisualInputs& in, VisualModel& m) noexcept
{
    m.colour = in.slotColour;
    m.sync = in.sync;
    m.bus = in.bus;
    m.in = in.in;
    m.out = in.out;
    m.gainReduction = in.telemetry[0]; // Compressor::kTelGainReduction
    m.envelope = in.telemetry[0];      // Ducker::kTelEnvelope
}

void gateGrid(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
    using namespace base::trance;
    for (int i = 0; i < kGroups; ++i)
        m.gatePattern[i] = word(in.knob01[base::kKnobs + i]);
    const auto heads = playheads(in.telemetry[1]);
    m.gateLeft = heads.left;
    m.gateRight = heads.right;
    const float length = in.knob01[1];
    if (length > 0)
        m.gateLength = static_cast<int>(std::nearbyint(1.0f + std::min(length, 1.0f) * (kSteps - 1)));
    else
        m.gateLength = 1;
}

// RATE · WIDTH · PHASE · DELAY · (FEEDBACK) · MIX
void lfo(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
    const float k = in.knob01[0];
    // free: 0.1…10 Hz over a 4 s window; sync: 16 … 1/16 beats per cycle over 4 bars (16 beats)
    m.cycles = in.sync ? 16.0f / expMap(1 - k, 1.0f / 16, 16) : 4 * expMap(k, 0.1f, 10);
    m.cycles = std::clamp(m.cycles, 0.25f, 48.0f);
    m.depth = in.knob01[1];
    m.phase = in.knob01[2] * 0.5f;
}

// CHANNEL EQ's and PARAM EQ's bands go no higher (dsp::strip::Svf::design).
constexpr float kHighestBand = 0.45f * static_cast<float>(base::kEngineRate);

// B1 Q · B1 FREQ · B1 GAIN · B2 Q · B2 FREQ · B2 GAIN; options BAND1 TYPE, BAND2 TYPE
// UI option order (fx/knobs/eq2.cpp): 0 HPF, 1 LPF, 2 PEAK, 3 HI-SHELF, 4 LO-SHELF → internal type = 4 − o.
void eq(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
    m.bandCount = 2;
    m.outputGainDb = 0.0f;
    for (int b = 0; b < 2; ++b)
    {
        auto& band = m.band[static_cast<std::size_t>(b)];
        const int o = in.options[static_cast<std::size_t>(b)];
        const bool hg = eqBandHasGain("eq2", b, in.options);
        band.type = static_cast<std::uint8_t>(o >= 0 && o <= 4 ? 4 - o : 2);
        band.q = 0.1f + 9.9f * std::clamp(in.knob01[static_cast<std::size_t>(3 * b)], 0.0f, 1.0f);
        band.freqNorm = eqFreqToNorm("eq2", b, in.knob01[static_cast<std::size_t>(3 * b + 1)]);
        band.freqHz = expMap(in.knob01[static_cast<std::size_t>(3 * b + 1)], 20, 20000);
        const float gain = eqGainDb("eq2", b, in.knob01[static_cast<std::size_t>(3 * b + 2)]);
        band.gainDb = hg ? gain : 0.0f;
        band.passDb = hg ? 0.0f : gain; // HPF and LPF play at GAIN too
        band.ownShelves = true;
        band.enabled = true;
        band.hasGain = hg;
        band.active = true;
        band.tag = eqBandTag("eq2", b);
    }
}

// CUT OFF · GAIN · RESONANCE · GLIDE · — · MIX; options TYPE (LPF HPF BPF OFF), SLOPE (12, 24)
void filter(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
    m.cutoffHz = expMap(in.knob01[0], 20, 20000);
    m.filterGainDb = in.knob01[1] * 45 - 30; // GAIN −30 … +15 dB, RESONANCE 0.2 … 10 (fx/effects/MultiModeFilter)
    m.resonance = 0.2f + in.knob01[2] * 9.8f;
    m.filterType = static_cast<std::uint8_t>(in.options[0] >= 0 && in.options[0] <= 3 ? in.options[0] : 0);
    m.slopeDb = in.options[1] == 1 ? 24 : 12;
    m.mix = in.knob01[5];
    m.wetHighPassHz = 10; // its shell's (FX-524)
}

// TIME · FEEDBACK · HI CUT · (LO CUT) · (SPREAD) · MIX
void delay(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
    m.beatLines = in.sync ? 16 : 0;
    m.tapFraction = in.sync ? std::max(1.0f / 32, in.knob01[0] * 0.5f) : std::max(0.005f, in.knob01[0] * 0.5f);
    m.feedback = in.knob01[1];
    m.spread = in.bus ? in.knob01[4] : 0;
}

// TIME · FEEDBACK · HI CUT · LO CUT · WIDTH · MIX (PING PONG)
void pingPong(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
    m.beatLines = in.sync ? 16 : 0;
    m.tapFraction = in.sync ? std::max(1.0f / 32, in.knob01[0] * 0.5f) : std::max(0.005f, in.knob01[0] * 0.5f);
    m.feedback = in.knob01[1];
    m.spread = in.knob01[4];
}

// PRE DELAY · ROOM SIZE · TIME · DAMPING · SPREAD · MIX
void decay(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
    m.preDelayFraction = in.knob01[0] * 0.2f;
    m.lengthFraction = 0.1f + 0.9f * in.knob01[2];
    m.damping = in.knob01[3];
}

// TIME · SHAPE · TONE · — · WIDTH · MIX
void reverseCurve(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
    m.lengthFraction = (80.0f + 1120.0f * in.knob01[0]) / 1200.0f;
    m.rise = 1.7f + 4.9f * in.knob01[1];
    m.damping = 1.0f - in.knob01[2];
}

// RATIO · ATTACK · RELEASE · THRESHOLD · GAIN · MIX; options LOOK AHEAD, PEAK|RMS, SOFT KNEE
void meters(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
    m.ratio = 1 + 29 * in.knob01[0]; // 1 … 30; THRESHOLD −52 … 0 dB, GAIN 0 … 50 dB, the knee 18 dB either side
    m.threshold = in.knob01[3];
    m.makeupDb = 50 * in.knob01[4];
    m.kneeDb = in.options[2] == 1 ? 18.0f : 0.0f;
    m.mix = in.knob01[5];
}

// ATTACK · CURVE · RELEASE · CURVE · — · DEPTH; options SYNC, SOURCE (track 1–16 → 0–15)
void duck(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
    m.attackFraction = 0.2f * in.knob01[0];
    m.attackCurve = 2 * in.knob01[1] - 1;
    m.releaseFraction = 0.05f + 0.6f * in.knob01[2];
    m.releaseCurve = 2 * in.knob01[3] - 1;
    m.duckDepth = in.knob01[5];
    m.sourceFlash = in.sourceFlash;
    m.sourceTrack = in.options[1] >= 0 ? in.options[1] + 1 : 1;
    m.sourceColour =
        theme::trackIndicator(theme::palette(in.skin), in.sourcePadColour > 0 ? in.sourcePadColour : m.sourceTrack);
}

// PITCH · FINE · DELAY · FEEDBACK · AGE · MIX (VINTAGE PITCH; the grids of fx/effects/VintagePitch)
void pitch(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
    m.pitchSemis = static_cast<int>(std::lround(in.knob01[0] * 24)) - 12;
    m.pitchCents = static_cast<int>(std::lround(in.knob01[1] * 100)) - 50;
    m.pitchRatio = std::clamp(std::exp2(static_cast<float>(100 * m.pitchSemis + m.pitchCents) / 1200.0f), 0.5f, 2.0f);
    m.pitchDelayMs = static_cast<float>(std::lround(in.knob01[2] * 120));
    m.pitchFeedback = static_cast<float>(std::lround(in.knob01[3] * 200) - 100) / 100.0f;
    m.pitchAge = static_cast<float>(std::lround(in.knob01[4] * 100)) / 100.0f;
    m.limit = in.telemetry[0]; // VintagePitch::kTelLimit
}

// ---- the effects from tristantinus's SP-16 APP (their own page orders, in the grids of fx/knobs/<id>.cpp)

// lfoCurve cycles over its window (free: 4 s; sync: 4 bars = 16 beats) for a Family::Tremolo RATE knob position.
float tremoloCycles(float k, bool sync) noexcept
{
    static constexpr float kBeats[] = {32, 16, 8, 4, 2, 1, 0.5f, 0.25f};
    const float c = sync ? 16.0f / kBeats[std::clamp(static_cast<int>(std::lround(k * 7)), 0, 7)]
                         : 4.0f * 0.05f * std::pow(400.0f, std::clamp(k, 0.0f, 1.0f));
    return std::clamp(c, 0.25f, 48.0f);
}

// TREMOLO: RATE · DEPTH · SHAPE · PHASE (R half a cycle behind at 100)
void tremolo(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
    m.cycles = tremoloCycles(in.knob01[0], in.sync);
    m.depth = in.knob01[1];
    m.phase = in.knob01[3] * 0.5f;
}
// AUTO PAN: RATE · DEPTH · SHAPE (L and R in opposition)
void autopan(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
    m.cycles = tremoloCycles(in.knob01[0], in.sync);
    m.depth = in.knob01[1];
    m.phase = 0.5f;
}
// RING MOD: FREQUENCY · DEPTH · RATE · — · — · MIX (the curve is the carrier's pitch wobble)
void ringmod(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
    m.cycles = tremoloCycles(in.knob01[2], in.sync);
    m.depth = in.knob01[1];
    m.phase = 0;
}
// AUTO WAH: SENS · FREQUENCY · RANGE · RESONANCE · — · MIX (the band-pass at rest, at the bottom of its sweep)
void autowah(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
    m.wah = true; // a band-pass whose peak rises with RESONANCE
    m.filterType = 2;
    m.slopeDb = 12;
    m.cutoffHz = 100.0f * std::pow(10.0f, std::clamp(in.knob01[1], 0.0f, 1.0f));
    m.resonance = 0.7f + 9.3f * std::clamp(in.knob01[3], 0.0f, 1.0f);
    m.mix = in.knob01[5];
}
// LIMITER: GAIN · CEILING · RELEASE. The transfer graph spans −52 … 0 dB of input (the Compressor's THRESHOLD
// range); limiting starts where the input plus GAIN reaches CEILING, and is flat above it.
void limiter(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
    const float gainDb = 24.0f * std::clamp(in.knob01[0], 0.0f, 1.0f);
    const float ceilingDb = -12.0f + 12.0f * std::clamp(in.knob01[1], 0.0f, 1.0f);
    m.threshold = std::clamp((ceilingDb - gainDb + 52.0f) / 52.0f, 0.0f, 1.0f);
    m.ratio = 100;
    m.makeupDb = gainDb;
}
// CHANNEL EQ shows all five handles (LC, L, M, H, HC) across both knob pages plus OUTPUT GAIN offset.
// Inactive cuts (LO CUT = 0, HI CUT = 100) stay dimmed at the plot edges and do not bend the curve until engaged.
void channeleq(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
    auto k = in.knob01;
    constexpr float defaults[] = {0.0f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 1.0f, 0.5f, 0.5f, 0.75f};
    for (std::size_t i = 0; i < std::size(defaults); ++i)
        if (! std::isfinite(k[i]))
            k[i] = defaults[i];
    m.bandCount = 5;
    m.outputGainDb = eqOutputGainDb("channeleq", k[5]);
    const float kLo = std::clamp(k[0], 0.0f, 1.0f);
    const float kHi = std::clamp(k[base::kKnobs], 0.0f, 1.0f);
    const int lowCut = static_cast<int>(std::nearbyint(kLo * 100.0f));
    const int highCut = static_cast<int>(std::nearbyint(kHi * 100.0f));
    const float loGain = eqGainDb("channeleq", 1, k[1]);
    const float midGain = eqGainDb("channeleq", 2, k[3]);
    const float hiGain = eqGainDb("channeleq", 3, k[4]);

    m.band[0] = {4, lowCut > 0 ? expMap((100.0f * kLo - 1.0f) / 99.0f, 20, 600) : 20.0f, 0.0f, 0.7071f,
                 eqFreqToNorm("channeleq", 0, kLo), lowCut > 0, false, lowCut > 0, eqBandTag("channeleq", 0)};
    m.band[1] = {0, expMap(k[base::kKnobs + 1], 25, 400), loGain, 0.7071f,
                 eqFreqToNorm("channeleq", 1, k[base::kKnobs + 1]), loGain != 0.0f, true, true,
                 eqBandTag("channeleq", 1)};
    m.band[2] = {2, expMap(k[2], 100, 10000), midGain, expMap(k[base::kKnobs + 2], 0.1f, 10),
                 eqFreqToNorm("channeleq", 2, k[2]), midGain != 0.0f, true, true, eqBandTag("channeleq", 2)};
    m.band[3] = {1, expMap(k[base::kKnobs + 3], 1000, 16000), hiGain, 0.7071f,
                 eqFreqToNorm("channeleq", 3, k[base::kKnobs + 3]), hiGain != 0.0f, true, true,
                 eqBandTag("channeleq", 3)};
    const float high = highCut < 100 ? std::min(expMap(100.0f * kHi / 99.0f, 1000, 20000), kHighestBand) : 20000.0f;
    m.band[4] = {3, high, 0.0f, 0.7071f, eqFreqToNorm("channeleq", 4, kHi), highCut < 100, false, highCut < 100,
                 eqBandTag("channeleq", 4)};
}

void parameq(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
    constexpr std::uint8_t shapes[] = {0, 2, 2, 1};
    m.bandCount = 4;
    m.outputGainDb = 0.0f;
    for (int band = 0; band < 4; ++band)
    {
        const auto b = static_cast<std::size_t>(band);
        const std::size_t k = b * 3;
        const float gain = eqGainDb("parameq", band, in.knob01[k + 1]);
        const float q = 0.1f + 9.9f * std::clamp(in.knob01[k + 2], 0.0f, 1.0f);
        m.band[b] = {shapes[b], std::min(expMap(in.knob01[k], 20, 20000), kHighestBand), gain,
                     shapes[b] == 2 ? q : std::min(q, 2.0f), eqFreqToNorm("parameq", band, in.knob01[k]),
                     gain != 0.0f, true, (band < 2) != in.shiftHeld,
                     eqBandTag("parameq", band)};
    }
}
void dynamicEq(const VisualInputs& in, VisualModel& m) noexcept
{
    namespace deq = base::deq;
    common(in, m);
    m.dynamicBand = std::clamp(in.options[0], 0, deq::kBands - 1);
    m.bandCount = deq::kBands;
    m.spectrum = in.spectrum;
    for (int b = 0; b < deq::kBands; ++b)
    {
        const auto read = [&](deq::Control c) { return in.knob01[deq::index(b, c)]; };
        const float freq = read(deq::Frequency);
        const bool on = deq::choice(read(deq::Mode)) != deq::Off;
        constexpr std::uint8_t shapes[] = {0, 2, 1};
        const auto type = shapes[deq::choice(read(deq::Shape))];
        const float q = deq::q(read(deq::Q));
        m.band[b] = {type, deq::frequency(freq), deq::gain(read(deq::Gain)), type == 2 ? q : std::min(q, 2.0f),
                     freq, on, true, b == m.dynamicBand, eqBandTag("dynamiceq", b)};
        m.rangeDb[b] = on ? deq::range(in.knob01[b]) : 0;
        m.changeDb[b] = on && in.metered ? in.telemetry[b] : 0;
        m.detectorDb[b] = in.metered ? in.telemetry[b + deq::kBands] : -120;
        m.bandThreshold[b] = deq::threshold(read(deq::Threshold));
    }
}
// TAPE ECHO: TIME · FEEDBACK · TONE · DRIVE · FLUTTER · MIX. delayTaps' window is 2 s free and 1 bar synced; FREE TIME
// is 10·295^k ms, SYNC one of the 14 note values (fx/knobs/tapeecho.cpp); FEEDBACK reaches 110 %.
void tapeecho(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
    static constexpr float kBeats[] = {0.125f, 1.0f / 6, 0.25f,    1.0f / 3, 0.375f, 0.5f, 2.0f / 3,
                                       0.75f,  1.0f,     4.0f / 3, 1.5f,     2.0f,   3.0f, 4.0f};
    const float k = std::clamp(in.knob01[0], 0.0f, 1.0f);
    m.beatLines = in.sync ? 16 : 0;
    m.tapFraction = in.sync ? kBeats[std::clamp(static_cast<int>(std::lround(k * 13)), 0, 13)] / 4.0f
                            : std::max(0.005f, 10.0f * std::pow(295.0f, k) / 2000.0f);
    m.feedback = std::min(1.0f, 1.1f * in.knob01[1]);
    m.spread = 0;
}
// PLATE REVERB: PRE DELAY · ROOM SIZE · DECAY · DAMPING · TONE · MIX. PRE DELAY is 0 … 80 ms (decayCurve's REVERB
// draws 100 ms as 0.2 of the zone). The tail's length is a display estimate of the plate's T60: the tank's two
// branches loop through 0.725 s × (0.4 + 0.8·ROOM SIZE) of delay, losing the feedback 0.25 … 0.95 (DECAY) twice per
// branch, drawn on a log scale from 0.3 to 30 s.
void platereverb(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
    m.preDelayFraction = std::clamp(in.knob01[0], 0.0f, 1.0f) * 0.16f;
    const float loop = 0.7254f * (0.4f + 0.8f * std::clamp(in.knob01[1], 0.0f, 1.0f));
    const float fb = 0.25f + 0.70f * std::clamp(in.knob01[2], 0.0f, 1.0f);
    const float t60 = 3.0f * loop / (-4.0f * std::log10(fb));
    m.lengthFraction = 0.1f + 0.9f * std::clamp(std::log10(t60 / 0.3f) / 2.0f, 0.0f, 1.0f);
    m.damping = in.knob01[3];
}
} // namespace

VisualAdapter visualAdapter(std::string_view kind) noexcept
{
    if (kind == "lfoCurve")
        return &lfo;
    if (kind == "gateGrid")
        return &gateGrid;
    if (kind == "eqCurve")
        return &eq;
    if (kind == "filterCurve")
        return &filter;
    if (kind == "delayTaps")
        return &delay;
    if (kind == "pingPongTaps")
        return &pingPong;
    if (kind == "decayCurve")
        return &decay;
    if (kind == "reverseCurve")
        return &reverseCurve;
    if (kind == "meters")
        return &meters;
    if (kind == "duckEnvelope")
        return &duck;
    if (kind == "pitchSplice")
        return &pitch;
    return &common;
}

VisualAdapter visualAdapter(std::string_view kind, std::string_view effect) noexcept
{
    struct Own
    {
        std::string_view effect, kind;
        VisualAdapter adapter;
    };
    static constexpr Own kOwn[] = {{"tremolo", "lfoCurve", &tremolo},   {"autopan", "lfoCurve", &autopan},
                                   {"ringmod", "lfoCurve", &ringmod},   {"autowah", "filterCurve", &autowah},
                                   {"limiter", "meters", &limiter},     {"channeleq", "eqCurve", &channeleq},
                                   {"dynamiceq", "eqCurve", &dynamicEq},
                                   {"parameq", "eqCurve", &parameq},     {"tapeecho", "delayTaps", &tapeecho},
                                   {"platereverb", "decayCurve", &platereverb}};
    for (const auto& o : kOwn)
        if (o.effect == effect && o.kind == kind)
            return o.adapter;
    return visualAdapter(kind);
}

std::unique_ptr<FxVisual> makeFxVisual(std::string_view kind, RectF zone)
{
    if (kind == "lfoCurve")
        return makeLfoCurve(zone);
    if (kind == "gateGrid")
        return makeGateGrid(zone);
    if (kind == "eqCurve")
        return makeEqCurve(zone);
    if (kind == "filterCurve")
        return makeFilterCurve(zone);
    if (kind == "delayTaps")
        return makeDelayTaps(zone);
    if (kind == "pingPongTaps")
        return makePingPongTaps(zone);
    if (kind == "decayCurve")
        return makeDecayCurve(zone);
    if (kind == "reverseCurve")
        return makeDecayCurve(zone, true);
    if (kind == "meters")
        return makeMeters(zone);
    if (kind == "duckEnvelope")
        return makeDuckEnvelope(zone);
    if (kind == "pitchSplice")
        return makePitchSplice(zone);
    return nullptr; // "none" (DISTORTION, LO-FI), or a kind without a renderer
}
} // namespace gui::screens::fxvis
