// The FX knob model of Knobs.h (ported from v1 core/params/catalogue/fx.cpp): families, the step law, SYNC conversion,
// value text, the knob sets of the framework's test effects (None, GainTest, behind the feature flag "fx.test") and
// the list of every effect's set. The effects define theirs in knobs/<name>.cpp.
#include "fx/Knobs.h"

#include <cmath>
#include <cstdio>
#include <iterator>

#if defined(__clang__)
#pragma clang fp contract(off) // float32 step law and SYNC conversion: every operation rounded (sync_convert.py)
#endif

namespace fx
{
namespace
{
// ------------------------------------------------------------------------------------------------ families (FX-072)

struct Frac
{
    std::int16_t num, den;
};
constexpr Frac kChorusFracs[] = {{16, 1}, {8, 1}, {4, 1}, {2, 1}, {1, 1}, {3, 4}, {1, 2}, {1, 4}, {1, 8}, {1, 16}};
constexpr Frac kFlangerFracs[] = {{64, 1}, {32, 1}, {16, 1}, {8, 1}, {4, 1}, {2, 1}, {1, 1}};
constexpr Frac kPhaserFracs[] = {{64, 1}, {32, 1}, {16, 1}, {8, 1}, {4, 1}, {2, 1},
                                 {1, 1},  {3, 4},  {1, 2},  {1, 4}, {1, 8}, {1, 16}};
constexpr Frac kInsertDelayFracs[] = {{1, 8}, {1, 4}, {1, 2}, {3, 4}, {1, 1}, {2, 1}};
constexpr Frac kSendDelayFracs[] = {{1, 8}, {1, 4}, {1, 2}, {3, 4}, {1, 1}, {2, 1}, {4, 1}, {8, 1}};
// TREMOLO / AUTO PAN / RING MOD (tristantinus's SP-16 APP): 8 BAR … 1/16 note per cycle, descending like the others
constexpr Frac kTremoloFracs[] = {{32, 1}, {16, 1}, {8, 1}, {4, 1}, {2, 1}, {1, 1}, {1, 2}, {1, 4}};
// TAPE ECHO (tristantinus's SP-16 APP): 14 note values, ascending as in the original, in beats, with its own labels
constexpr Frac kTapeEchoFracs[] = {{1, 8}, {1, 6}, {1, 4}, {1, 3}, {3, 8}, {1, 2}, {2, 3},
                                   {3, 4}, {1, 1}, {4, 3}, {3, 2}, {2, 1}, {3, 1}, {4, 1}};
constexpr const char* kTapeEchoNames[] = {"1/32", "1/16T", "1/16", "1/8T", "1/16D", "1/8",  "1/4T",
                                          "1/8D", "1/4",   "1/2T", "1/4D", "1/2",   "1/2D", "1BAR"};
static_assert(std::size(kTapeEchoFracs) == std::size(kTapeEchoNames));

enum class Kind : std::uint8_t
{
    None,
    Rate,
    Delay,
    Ducker
};
enum class FreeMap : std::uint8_t
{
    Identity,
    Scale,
    Exp // value = scale·ratio^(index/back)
}; // index → value
enum class FreeBack : std::uint8_t
{
    Round,
    RoundScale,
    TruncScale,
    Log // index = round(back·log(value/scale)/log(ratio)), the inverse of FreeMap::Exp
}; // value → index

struct FamilySpec
{
    Kind kind;
    Grid free, sync;
    FreeMap i2v;
    FreeBack v2i;
    float scale, back;           // i2v scale, v2i scale
    std::span<const Frac> fracs; // empty for the Ducker (table)
    bool descending;             // fraction order
    int defaultIndex;            // indexToFraction fallback for an out-of-range index
    float ratio = 1.0f;          // FreeMap::Exp / FreeBack::Log only
};

const FamilySpec& spec(Family f) noexcept
{
    static const FamilySpec kPlain{Kind::None, {0, 2}, {0, 2}, FreeMap::Identity, FreeBack::Round, 1, 1, {}, false, 0};
    static const FamilySpec kChorus{Kind::Rate, {1, 101}, {0, 10},      FreeMap::Scale, FreeBack::RoundScale,
                                    0.1f,       10.0f,    kChorusFracs, true,           2};
    static const FamilySpec kFlanger{Kind::Rate, {1, 101}, {0, 7},        FreeMap::Scale, FreeBack::RoundScale,
                                     0.01f,      100.0f,   kFlangerFracs, true,           4};
    static const FamilySpec kPhaser{Kind::Rate, {1, 1001}, {0, 12},      FreeMap::Scale, FreeBack::RoundScale,
                                    0.01f,      100.0f,    kPhaserFracs, true,           4};
    static const FamilySpec kInsertDelay{
        Kind::Delay, {10, 1001}, {0, 6}, FreeMap::Identity, FreeBack::Round, 1.0f, 1.0f, kInsertDelayFracs, false, 2};
    static const FamilySpec kSendDelay{
        Kind::Delay, {10, 4001}, {0, 8}, FreeMap::Identity, FreeBack::Round, 1.0f, 1.0f, kSendDelayFracs, false, 6};
    static const FamilySpec kDuckA{Kind::Ducker, {0, 10001}, {0, 128}, FreeMap::Scale, FreeBack::TruncScale,
                                   0.1f,         10.0f,      {},       false,          0};
    static const FamilySpec kDuckR{Kind::Ducker, {1, 80001}, {0, 128}, FreeMap::Scale, FreeBack::TruncScale,
                                   0.1f,         10.0f,      {},       false,          0};
    static const FamilySpec kTremolo{Kind::Rate,    {0, 101}, {0, 8}, FreeMap::Exp, FreeBack::Log, 0.05f, 100.0f,
                                     kTremoloFracs, true,     5,      400.0f};
    static const FamilySpec kTapeEcho{Kind::Delay,    {0, 101}, {0, 14}, FreeMap::Exp, FreeBack::Log, 10.0f, 100.0f,
                                      kTapeEchoFracs, false,    7,       295.0f};
    switch (f)
    {
    case Family::Chorus:
        return kChorus;
    case Family::Flanger:
        return kFlanger;
    case Family::Phaser:
        return kPhaser;
    case Family::InsertDelay:
        return kInsertDelay;
    case Family::SendDelay:
        return kSendDelay;
    case Family::DuckerAttack:
        return kDuckA;
    case Family::DuckerRelease:
        return kDuckR;
    case Family::Tremolo:
        return kTremolo;
    case Family::TapeEcho:
        return kTapeEcho;
    case Family::Plain:
        break;
    }
    return kPlain;
}

// FX-1210: T_A[k] = 4·(k/127)², T_R[k] = 0.25·128^(k/127), rounded to 0.001 sixteenth.
struct DuckerTables
{
    float a[128], r[128];
    DuckerTables() noexcept
    {
        for (int k = 0; k < 128; ++k)
        {
            const double x = k / 127.0;
            a[k] = static_cast<float>(std::round(4.0 * x * x * 1000.0) / 1000.0);
            r[k] = static_cast<float>(std::round(0.25 * std::pow(128.0, x) * 1000.0) / 1000.0);
        }
    }
};
const DuckerTables& duckerTables() noexcept
{
    static const DuckerTables t;
    return t;
}

int roundToInt(float x) noexcept // JUCE roundToInt: double + 1.5·2^52 = round half to even
{
    if (! (x == x) || std::isinf(x))
        return 0;
    return static_cast<int>(std::nearbyint(static_cast<double>(x)));
}

int truncS32(float x) noexcept // vcvt.s32.f32
{
    if (! (x == x))
        return 0;
    if (x >= 2147483647.0f)
        return 2147483647;
    if (x <= -2147483648.0f)
        return -2147483647 - 1;
    return static_cast<int>(x);
}

float clamp01(float v) noexcept // bmi → 0, vmovgt → 1 (NaN passes)
{
    if (v < 0.0f)
        return 0.0f;
    if (v > 1.0f)
        return 1.0f;
    return v;
}

float fracValue(Family f, int i) noexcept
{
    const auto& s = spec(f);
    if (s.kind == Kind::Ducker)
    {
        i = i < 0 ? 0 : (i > 127 ? 127 : i);
        return duckerSixteenths(f, i);
    }
    const int n = static_cast<int>(s.fracs.size());
    if (i < 0 || i >= n)
        i = s.defaultIndex;
    return static_cast<float>(s.fracs[static_cast<std::size_t>(i)].num) /
           static_cast<float>(s.fracs[static_cast<std::size_t>(i)].den);
}

int fracIndex(Family f, float x) noexcept
{
    const auto& s = spec(f);
    if (s.kind == Kind::Ducker)
    {
        int lo = 0, hi = 127;
        while (hi > lo)
        {
            const int mid = lo + (hi - lo) / 2;
            const float t = duckerSixteenths(f, mid) + 1e-4f;
            if (t > x)
                hi = mid;
            else
                lo = mid + 1;
        }
        return hi;
    }
    const int n = static_cast<int>(s.fracs.size());
    for (int k = 0; k + 1 < n; ++k)
    {
        const float a = fracValue(f, k), b = fracValue(f, k + 1);
        const float sum = a + b;
        const float m = sum * 0.5f;
        if (s.descending ? x > m : x < m)
            return k;
    }
    return n - 1;
}

float freeValue(Family f, int i) noexcept
{
    const auto& s = spec(f);
    if (s.i2v == FreeMap::Exp)
        return static_cast<float>(
            static_cast<double>(s.scale) *
            std::pow(static_cast<double>(s.ratio), static_cast<double>(i) / static_cast<double>(s.back)));
    return s.i2v == FreeMap::Scale ? static_cast<float>(i) * s.scale : static_cast<float>(i);
}

int freeIndex(Family f, float x) noexcept
{
    const auto& s = spec(f);
    switch (s.v2i)
    {
    case FreeBack::RoundScale:
        return roundToInt(x * s.back);
    case FreeBack::TruncScale:
        return truncS32(x * s.back);
    case FreeBack::Log:
        if (! (x > 0.0f))
            return s.free.lo;
        return roundToInt(static_cast<float>(static_cast<double>(s.back) *
                                             std::log(static_cast<double>(x) / static_cast<double>(s.scale)) /
                                             std::log(static_cast<double>(s.ratio))));
    case FreeBack::Round:
        break;
    }
    return roundToInt(x);
}

} // namespace

// ------------------------------------------------------------------------------------------------ public API

namespace
{
template <Family F> int formatFree(float v, char* buf, int n) noexcept
{
    return format(F, v, false, buf, n);
}
} // namespace
KnobFormatter freeFormatter(Family f) noexcept
{
    switch (f)
    {
    case Family::Chorus:
        return &formatFree<Family::Chorus>;
    case Family::Flanger:
        return &formatFree<Family::Flanger>;
    case Family::Phaser:
        return &formatFree<Family::Phaser>;
    case Family::InsertDelay:
        return &formatFree<Family::InsertDelay>;
    case Family::SendDelay:
        return &formatFree<Family::SendDelay>;
    case Family::DuckerAttack:
        return &formatFree<Family::DuckerAttack>;
    case Family::DuckerRelease:
        return &formatFree<Family::DuckerRelease>;
    case Family::Tremolo:
        return &formatFree<Family::Tremolo>;
    case Family::TapeEcho:
        return &formatFree<Family::TapeEcho>;
    case Family::Plain:
        break;
    }
    return nullptr;
}
namespace
{
template <Family F> int formatSync(float v, char* buf, int n) noexcept
{
    return format(F, v, true, buf, n);
}
} // namespace
KnobFormatter syncFormatter(Family f) noexcept
{
    switch (f)
    {
    case Family::Chorus:
        return &formatSync<Family::Chorus>;
    case Family::Flanger:
        return &formatSync<Family::Flanger>;
    case Family::Phaser:
        return &formatSync<Family::Phaser>;
    case Family::InsertDelay:
        return &formatSync<Family::InsertDelay>;
    case Family::SendDelay:
        return &formatSync<Family::SendDelay>;
    case Family::DuckerAttack:
        return &formatSync<Family::DuckerAttack>;
    case Family::DuckerRelease:
        return &formatSync<Family::DuckerRelease>;
    case Family::Tremolo:
        return &formatSync<Family::Tremolo>;
    case Family::TapeEcho:
        return &formatSync<Family::TapeEcho>;
    case Family::Plain:
        break;
    }
    return nullptr;
}


Grid freeGrid(Family f) noexcept
{
    return spec(f).free;
}
Grid syncGrid(Family f) noexcept
{
    return spec(f).sync;
}
bool hasSync(Family f) noexcept
{
    return spec(f).kind != Kind::None;
}

float duckerSixteenths(Family f, int k) noexcept
{
    k = k < 0 ? 0 : (k > 127 ? 127 : k);
    const auto& t = duckerTables();
    return f == Family::DuckerRelease ? t.r[k] : t.a[k];
}

float syncBeats(Family f, int i) noexcept
{
    return fracValue(f, i);
}

int stepIndex(float v, Grid g) noexcept
{
    const float p = v * static_cast<float>(g.span());
    const float x = static_cast<float>(g.lo) + p;
    return roundToInt(x);
}

float valueOfStep(int i, Grid g) noexcept
{
    const int d = g.span();
    if (d == 0)
        return 0.0f;
    return static_cast<float>(i - g.lo) / static_cast<float>(d);
}

float step(float v, Grid g, int delta, int multiplier) noexcept
{
    int i = stepIndex(v, g) + multiplier * delta;
    i = i < g.lo ? g.lo : (i > g.hi - 1 ? g.hi - 1 : i);
    return valueOfStep(i, g);
}

int coarseMultiplier(Grid g, Family f, float v, bool sync, bool shift) noexcept
{
    if (sync || shift)
        return 1;
    const auto kind = spec(f).kind;
    // Time parameters on a millisecond grid, stepped by magnitude so the step stays a usable fraction of the
    // current value (TAPE ECHO's exponential 0…100 grid: 1). Evaluated at the CURRENT value v: a Ducker attack
    // at its 30 ms default takes 1 ms detents, not the old flat 10 ms (a third of the value per click).
    // Ducker (0.1 ms per index): 0.5 / 1 / 10 / 50 ms. Delays on a 1 ms grid keep the old 10 / 50 / 100 law.
    if ((kind == Kind::Delay && spec(f).i2v == FreeMap::Identity) || kind == Kind::Ducker)
    {
        const int i = stepIndex(v, g);
        if (kind == Kind::Ducker)
        {
            const float ms = static_cast<float>(i) * 0.1f;
            const int idx = ms < 10.0f ? 5 : (ms < 100.0f ? 10 : (ms < 1000.0f ? 100 : 500));
            return idx;
        }
        const float ms = static_cast<float>(i);
        return ms < 100.0f ? 10 : (ms < 1000.0f ? 50 : 100);
    }
    const int steps = g.hi - g.lo;
    if (steps <= 101)
        return 1;
    const int m = static_cast<int>(std::lround(steps / 100.0));
    return m > 1 ? m : 1;
}

// True when the coarse step must be re-sized from the current value on every turn (the time families above),
// rather than frozen in the column at the parameter's default. The FX knob layer wires its live step from this.
bool coarseIsLive(Family f) noexcept
{
    const auto& s = spec(f);
    return s.kind == Kind::Ducker || (s.kind == Kind::Delay && s.i2v == FreeMap::Identity);
}

float convertSync(float v, Family f, bool toSync, double bpm) noexcept
{
    const auto& s = spec(f);
    if (s.kind == Kind::None)
        return v;
    float T = static_cast<float>(bpm); // FxProcessorBase 0x112a48: max(f32(tempo), 0.5)
    if (! (T >= 0.5f))
        T = 0.5f;
    if (s.kind != Kind::Ducker)
        v = clamp01(v);
    float y = 0.0f;
    if (toSync)
    {
        const float x = freeValue(f, stepIndex(v, s.free));
        if (s.kind == Kind::Rate)
        {
            const float a = T / 60.0f, b = 1.0f / x;
            y = a * b;
        }
        else if (s.kind == Kind::Delay)
        {
            const float a = T / 60.0f;
            const float b = x * a;
            y = b * 0.001f;
        }
        else
        {
            const float a = T * 0.004f;
            const float b = a / 60.0f;
            y = x * b;
        }
        return clamp01(valueOfStep(fracIndex(f, y), s.sync));
    }
    const float x = fracValue(f, stepIndex(v, s.sync));
    if (s.kind == Kind::Rate)
    {
        const float a = T / 60.0f, b = 1.0f / x;
        y = a * b;
    }
    else if (s.kind == Kind::Delay)
    {
        const float a = 60.0f / T;
        const float b = x * a;
        y = b * 1000.0f;
    }
    else
    {
        const float a = 60000.0f / T;
        const float b = x * a;
        y = b * 0.25f;
    }
    return clamp01(valueOfStep(freeIndex(f, y), s.free));
}

float ccToValue(int cc, Grid g) noexcept
{
    cc = cc < 0 ? 0 : (cc > 127 ? 127 : cc);
    const double x = static_cast<double>(cc) * static_cast<double>(g.span()) / 127.0;
    const int i = g.lo + static_cast<int>(std::nearbyint(x)); // half to even (MID-031)
    return valueOfStep(i, g);
}

int format(Family f, float v, bool sync, char* buf, int n) noexcept
{
    if (buf == nullptr || n <= 0)
        return 0;
    const auto& s = spec(f);
    int len = 0;
    if (sync && s.kind != Kind::None)
    {
        const int i = stepIndex(v, s.sync);
        if (s.kind == Kind::Ducker)
            len = std::snprintf(buf, static_cast<std::size_t>(n), "%.2f", static_cast<double>(fracValue(f, i)));
        else
        {
            const int k = i < 0 || i >= static_cast<int>(s.fracs.size()) ? s.defaultIndex : i;
            const auto fr = s.fracs[static_cast<std::size_t>(k)];
            if (f == Family::TapeEcho)
                len = std::snprintf(buf, static_cast<std::size_t>(n), "%s", kTapeEchoNames[k]);
            else
                len = std::snprintf(buf, static_cast<std::size_t>(n), "%d/%d", fr.num, fr.den);
        }
    }
    else
    {
        const int i = stepIndex(v, s.free);
        switch (f)
        {
        case Family::Chorus:
            len = std::snprintf(buf, static_cast<std::size_t>(n), "%.1f Hz", static_cast<double>(freeValue(f, i)));
            break;
        case Family::Flanger:
        case Family::Phaser:
            len = std::snprintf(buf, static_cast<std::size_t>(n), "%.2f Hz", static_cast<double>(freeValue(f, i)));
            break;
        case Family::InsertDelay:
        case Family::SendDelay:
            len = std::snprintf(buf, static_cast<std::size_t>(n), "%d ms", i);
            break;
        case Family::DuckerAttack:
        case Family::DuckerRelease:
            len = std::snprintf(buf, static_cast<std::size_t>(n), "%.1f ms", static_cast<double>(freeValue(f, i)));
            break;
        case Family::TapeEcho: // 10 … 2950 ms, whole milliseconds as the original's readout
            len = std::snprintf(buf, static_cast<std::size_t>(n), "%d ms",
                                static_cast<int>(static_cast<double>(freeValue(f, i)) + 0.5));
            break;
        case Family::Tremolo: // 0.05 … 20 Hz: two decimals below 10 Hz, one below 100
        {
            const double hz = static_cast<double>(freeValue(f, i));
            len = std::snprintf(buf, static_cast<std::size_t>(n), hz < 10.0 ? "%.2f Hz" : "%.1f Hz", hz);
            break;
        }
        case Family::Plain:
            len = std::snprintf(buf, static_cast<std::size_t>(n), "%d", roundToInt(v * 100.0f));
            break;
        }
    }
    return len < 0 ? 0 : (len < n ? len : n - 1);
}

float defaultFor(const EffectParamDef& d, std::uint8_t slot) noexcept
{
    return slot == kSlotSend ? d.defSend : (slot == kSlotMaster ? d.defMaster : d.defInsert);
}

const EffectParamDef* paramByK(const EffectParamSet& set, int k) noexcept
{
    for (const auto& d : set.params)
        if (d.k == k)
            return &d;
    return nullptr;
}

// ------------------------------------------------------------------------------------------------ the catalogue

namespace
{

// The framework's test effects (engine/fx/effects/None, GainTest): behind "fx.test", never shown.
constexpr EffectParamDef kNoneParams[] = {{.key = "mix",
                                           .label = "MIX",
                                           .shortLabel = "MIX",
                                           .k = 5,
                                           .free = {0, 101},
                                           .defInsert = 0.5f,
                                           .defSend = 0.5f,
                                           .defMaster = 0.5f}};
constexpr EffectParamDef kGainTestParams[] = {{.key = "gain",
                                               .label = "GAIN",
                                               .shortLabel = "GAIN",
                                               .k = 0,
                                               .free = {0, 128},
                                               .defInsert = 100.0f / 127.0f,
                                               .defSend = 100.0f / 127.0f,
                                               .defMaster = 100.0f / 127.0f}};

constexpr std::uint8_t kAllSlots = kSlotInsert | kSlotSend | kSlotMaster;
} // namespace

const EffectParamSet kNoneParamSet {"none", kNoneParams, {}, kAllSlots, "fx.test"};
const EffectParamSet kGainTestParamSet {"gainTest", kGainTestParams, {}, kAllSlots, "fx.test"};

std::span<const EffectParamSet* const> effectParamSets() noexcept
{
    static constexpr const EffectParamSet* kSets[] = {&kNoneParamSet,
                                                      &kGainTestParamSet,
                                                      &kChorusParamSet,
                                                      &kFlangerParamSet,
                                                      &kEq2ParamSet,
                                                      &kFilterParamSet,
                                                      &kDelayParamSet,
                                                      &kDelayBusParamSet,
                                                      &kReverbParamSet,
                                                      &kLofiParamSet,
                                                      &kDistortionParamSet,
                                                      &kCompressorBusParamSet,
                                                      &kCompressorInsertParamSet,
                                                      &kDuckerParamSet,
                                                      &kPhaserParamSet,
                                                      &kVpitchParamSet,
                                                      &kPluginParamSet,
                                                      &kRingModParamSet,
                                                      &kTremoloParamSet,
                                                      &kAutoPanParamSet,
                                                      &kAutoWahParamSet,
                                                      &kLimiterParamSet,
                                                      &kChannelEqParamSet,
                                                      &kTransientParamSet,
                                                      &kTapeEchoParamSet,
                                                      &kParamEqParamSet,
                                                      &kAnalogFilterControlParamSet,
                                                      &kPlateReverbParamSet,
                                                      &kImagerParamSet,
                                                      &kFreqShifterParamSet,
                                                      &kResonatorParamSet,
                                                      &kPingpongParamSet,
                                                      &kReverseReverbParamSet,
                                                      &kTranceGateParamSet,
                                                      &kDynamicEqParamSet};
    return kSets;
}

const EffectParamSet* effectParams(std::string_view effect, std::uint8_t slot) noexcept
{
    for (const auto* e : effectParamSets())
        if (e->effect == effect && (slot == 0 || (e->slotMask & slot) != 0))
            return e;
    return nullptr;
}
} // namespace fx
