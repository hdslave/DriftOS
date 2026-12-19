// The effects' pictures against the effects (gui/screens/effects/visuals/EffectLaws.h and the adapters): the EQs', the
// filter's and AUTO WAH's drawn responses, the compressor's and the limiter's transfer curves and the ducker's shape
// are measured on the running effect, through the knobs and options the panel shows.
#include "fx/FxProcessor.h"
#include "fx/Knobs.h"
#include "fx/effects/Effects.h"
#include "gui/screens/effects/visuals/EffectLaws.h"
#include "gui/screens/effects/visuals/VisualDraw.h"
#include "gui/screens/effects/visuals/VisualModel.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>
#include <span>
#include <string_view>
#include <string>
#include <utility>
#include <vector>

namespace
{
namespace vis = gui::screens::fxvis;
constexpr double kRate = 44100.0, kPi2 = 6.283185307179586;
constexpr int kBlock = base::kBlockFrames;

double decibels(double x) { return 20.0 * std::log10(std::max(x, 1e-9)); }

// One effect in an insert slot, its knobs by their place on the page, as the panel has them.
struct Slot
{
    const fx::EffectDescriptor* types[1];
    fx::FxProcessor fx;
    fx::ProcessContext context {};
    vis::VisualInputs inputs {};

    explicit Slot(const fx::EffectDescriptor& d) : types {&d}
    {
        fx.build(fx::SlotKind::Insert, std::span<const fx::EffectDescriptor* const>(types, 1), fx::Instances::AllTypes);
        fx.prepare(kRate, kBlock);
        context.sampleRate = kRate;
        context.bpm = 120;
        context.triggerOffset.fill(-1);
        const auto* set = fx::effectParams(d.id, fx::kSlotInsert);
        REQUIRE(set != nullptr);
        for (const auto& p : set->params)
            for (int n = 0; n < static_cast<int>(d.params.size()); ++n)
                if (keyOf(n) == p.key)
                    knob(n, p.defInsert);
        fx.requestType(0);
    }
    std::string_view keyOf(int n) const
    {
        const auto name = types[0]->params[static_cast<std::size_t>(n)];
        return name.empty() ? name : name.substr(name.rfind('.') + 1);
    }
    void knob(int n, float value)
    {
        for (const auto& p : fx::effectParams(types[0]->id, fx::kSlotInsert)->params)
            if (keyOf(n) == p.key)
                fx.setParam(0, p.k, value);
        inputs.knob01[static_cast<std::size_t>(n)] = value;
    }
    void option(int which, int value)
    {
        fx.setOption(0, which, value);
        inputs.options[static_cast<std::size_t>(which)] = value;
    }
    vis::VisualModel model() const
    {
        vis::VisualModel m;
        vis::visualAdapter(types[0]->visual, types[0]->id)(inputs, m);
        return m;
    }
    // The level of a sine of `amp` at `hz` after the effect, over its own level (dB), once it has settled.
    double gainDb(double hz, double amp, double settle = 0.4)
    {
        const int skip = static_cast<int>(settle * kRate / kBlock), blocks = 140;
        double re = 0, im = 0;
        int at = 0;
        for (int b = 0; b < skip + blocks; ++b)
        {
            std::array<float, kBlock> l {}, r {};
            for (int i = 0; i < kBlock; ++i)
                l[static_cast<std::size_t>(i)] = r[static_cast<std::size_t>(i)] =
                    static_cast<float>(amp * std::sin(kPi2 * hz * (b * kBlock + i) / kRate));
            fx.process(l.data(), r.data(), context);
            for (int i = 0; b >= skip && i < kBlock; ++i, ++at)
            {
                const double w = 1 - std::cos(kPi2 * at / (blocks * kBlock)), t = kPi2 * hz * (b * kBlock + i) / kRate;
                re += w * static_cast<double>(l[static_cast<std::size_t>(i)]) * std::sin(t);
                im += w * static_cast<double>(l[static_cast<std::size_t>(i)]) * std::cos(t);
            }
        }
        return decibels(2 * std::hypot(re, im) / at / amp);
    }
};

double drawnEq(const vis::VisualModel& m, double hz)
{
    float power = 1;
    for (int b = 0; b < m.bandCount; ++b)
        if (const auto& band = m.band[static_cast<std::size_t>(b)]; band.enabled)
            power *= vis::EqLaw(band).power(vis::warped(static_cast<float>(hz)));
    return static_cast<double>(m.outputGainDb) + 10 * std::log10(static_cast<double>(power));
}
double drawnFilter(const vis::VisualModel& m, double hz)
{
    return static_cast<double>(vis::FilterLaw(m).db(vis::warped(static_cast<float>(hz))));
}
} // namespace

TEST_CASE("effect pictures: the three EQs play the response they draw", "[fx-pictures]")
{
    struct Setting
    {
        const fx::EffectDescriptor* effect;
        std::initializer_list<std::pair<int, float>> knobs;
        int type = -1; // 2 BAND EQ's band 1: HPF, LPF, PEAK, HI-SHELF, LO-SHELF
    };
    const Setting settings[] = {
        // B1 Q, FREQ 1 kHz, GAIN: +12 dB at 0.933, −20 at 0.222
        {&fx::effects::kParametricEqEffect, {{0, 0.06f}, {1, 0.566f}, {2, 0.933f}}, 2},
        {&fx::effects::kParametricEqEffect, {{0, 0.29f}, {1, 0.566f}, {2, 0.4f}}, 2},
        {&fx::effects::kParametricEqEffect, {{0, 0.29f}, {1, 0.566f}, {2, 0.933f}}, 3},
        {&fx::effects::kParametricEqEffect, {{0, 0.06f}, {1, 0.566f}, {2, 0.4f}}, 4},
        {&fx::effects::kParametricEqEffect, {{0, 0.06f}, {1, 0.566f}, {2, 0.222f}}, 1}, // GAIN on an LPF
        {&fx::effects::kParametricEqEffect, {{0, 0.29f}, {1, 0.566f}, {2, 0.933f}}, 0},
        {&fx::effects::kParamEqEffect, {{0, 0.5f}, {1, 0.9f}, {2, 0.19f}}},
        {&fx::effects::kParamEqEffect, {{3, 0.566f}, {4, 0.1f}, {5, 0.3f}}},
        {&fx::effects::kParamEqEffect, {{6, 1.0f}, {7, 0.9f}, {8, 0.05f}}}, // a band at the top of its range
        {&fx::effects::kChannelEqEffect, {{1, 0.9f}, {3, 0.2f}, {4, 0.8f}, {5, 0.6f}}},
        {&fx::effects::kChannelEqEffect, {{0, 0.5f}}},
    };
    for (const auto& s : settings)
    {
        Slot slot(*s.effect);
        for (const auto& [n, v] : s.knobs)
            slot.knob(n, v);
        if (s.type >= 0)
        {
            slot.option(0, s.type);
            slot.option(1, 3);
        }
        const auto m = slot.model();
        for (const double hz : {250.0, 700.0, 997.6, 1500.0, 4000.0, 12000.0})
        {
            CAPTURE(std::string(s.effect->id), s.type, hz);
            CHECK(slot.gainDb(hz, 0.02) == Catch::Approx(drawnEq(m, hz)).margin(0.15));
        }
    }
}

TEST_CASE("effect pictures: FILTER and AUTO WAH play the response they draw", "[fx-pictures]")
{
    for (const float mix : {1.0f, 0.5f, 0.2f}) // the dry signal MIX leaves is heard with the filter's
        for (const int type : {0, 1, 2})
            for (const int slope : {0, 1})
            {
                Slot slot(fx::effects::kMultiModeFilterEffect);
                slot.knob(0, 0.566f);                           // 1 kHz
                slot.knob(1, slope == 0 ? 2.0f / 3 : 0.4f);     // GAIN 0 and −12 dB
                slot.knob(2, 0.3f);                             // RESONANCE 3.1
                slot.knob(3, 0.0f);
                slot.knob(5, mix);
                slot.option(0, type);
                slot.option(1, slope);
                const auto m = slot.model();
                for (const double hz : {25.0, 40.0, 400.0, 900.0, 997.6, 2000.0, 8000.0}) // low: the shell's 10 Hz high-pass
                {
                    if (drawnFilter(m, hz) < -48) // under what the measurement and the graph resolve
                        continue;
                    CAPTURE(mix, type, slope, hz);
                    CHECK(slot.gainDb(hz, 0.05) == Catch::Approx(drawnFilter(m, hz)).margin(0.15));
                }
            }
    for (const float resonance : {0.0f, 0.5f, 1.0f})
        for (const float mix : {1.0f, 0.4f})
        {
            CAPTURE(resonance, mix);
            Slot slot(fx::effects::kAutoWahEffect);
            slot.knob(0, 0.0f);
            slot.knob(1, 0.3f);
            slot.knob(2, 0.0f); // RANGE 0: at rest
            slot.knob(3, resonance);
            slot.knob(5, mix);
            const auto m = slot.model();
            for (const double hz : {static_cast<double>(m.cutoffHz), 100.0, 500.0, 3000.0, 12000.0})
            {
                CAPTURE(hz);
                CHECK(slot.gainDb(hz, 0.02) == Catch::Approx(drawnFilter(m, hz)).margin(0.15));
            }
        }
}

TEST_CASE("effect pictures: COMPRESSOR and LIMITER follow their transfer curve", "[fx-pictures]")
{
    const auto drawn = [](const vis::VisualModel& m, double in)
    {
        const float threshold = (m.threshold - 1) * vis::kDynamicsRangeDb, x = static_cast<float>(in);
        const float wet = vis::dynamicsDb(x, threshold, m.ratio, m.kneeDb) + m.makeupDb;
        return static_cast<double>(x + vis::mixedDb(wet - x, m.mix));
    };
    struct Setting
    {
        float ratio, threshold, gain;
        int knee;
        float mix = 1;
    };
    for (const auto& s : {Setting {3.0f / 29, 32.0f / 52, 0.0f, 0}, Setting {9.0f / 29, 12.0f / 52, 0.0f, 0},
                          Setting {3.0f / 29, 32.0f / 52, 0.24f, 0}, Setting {1.0f, 32.0f / 52, 0.0f, 1},
                          Setting {1.0f, 12.0f / 52, 0.0f, 0, 0.5f}, Setting {9.0f / 29, 22.0f / 52, 0.2f, 0, 0.3f}})
        for (const double in : {-44.0, -30.0, -14.0, -6.0})
        {
            Slot slot(fx::effects::kCompressorEffect);
            slot.knob(0, s.ratio);
            slot.knob(1, 0.1f);
            slot.knob(2, 0.0125f); // RELEASE 60 ms
            slot.knob(3, s.threshold);
            slot.knob(4, s.gain);
            slot.knob(5, s.mix);
            slot.option(0, 0);
            slot.option(1, 0);
            slot.option(2, s.knee);
            CAPTURE(s.ratio, s.threshold, s.gain, s.knee, s.mix, in);
            const double out = in + slot.gainDb(1000.0, std::pow(10.0, in / 20), 1.5);
            CHECK(out == Catch::Approx(drawn(slot.model(), in)).margin(0.3));
        }
    for (const float gain : {0.0f, 0.5f})
        for (const double in : {-30.0, -16.0, -3.0})
        {
            Slot slot(fx::effects::kLimiterEffect);
            slot.knob(0, gain);
            slot.knob(1, 0.5f); // CEILING −6 dB
            slot.knob(2, 0.1f);
            CAPTURE(gain, in);
            const double out = in + slot.gainDb(1000.0, std::pow(10.0, in / 20), 1.5);
            CHECK(out == Catch::Approx(drawn(slot.model(), in)).margin(0.3));
        }
}

namespace
{
// Where a picture's curve passes at `x`: the middle of what is drawn there in the curve's ink.
float drawnY(vis::FxVisual& visual, vis::VisualModel m, float x)
{
    constexpr std::uint32_t kInk = 0xFF123456u;
    m.colour = kInk;
    visual.setModel(m);
    const gui::TextMeasure measure = [](gui::TextStyleId, std::string_view t)
    { return 8.0f * static_cast<float>(t.size()); };
    gui::FocusState focus;
    gui::DrawList dl;
    visual.build(dl, {gui::tokens::dark, measure, 0, focus});
    float top = 1e9f, bottom = -1e9f;
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Fill && c.argb == kInk && c.rect.x <= x && c.rect.right() >= x && c.rect.h < 60)
        {
            top = std::min(top, c.rect.y);
            bottom = std::max(bottom, c.rect.bottom());
        }
    return (top + bottom) / 2;
}
} // namespace

// The top of a picture's curve: the highest of what is drawn in its ink.
float topY(vis::FxVisual& visual, vis::VisualModel m)
{
    constexpr std::uint32_t kInk = 0xFF123456u;
    m.colour = kInk;
    visual.setModel(m);
    const gui::TextMeasure measure = [](gui::TextStyleId, std::string_view t)
    { return 8.0f * static_cast<float>(t.size()); };
    gui::FocusState focus;
    gui::DrawList dl;
    visual.build(dl, {gui::tokens::dark, measure, 0, focus});
    float top = 1e9f;
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Fill && c.argb == kInk)
            top = std::min(top, c.rect.y);
    return top;
}

TEST_CASE("effect pictures: the curves stand where the response is", "[fx-pictures]")
{
    const auto zone = vis::kZone;
    const auto xOf = [&zone](double hz) { return vis::logX(static_cast<float>(hz), zone.x + 24, zone.right() - 24); };
    for (const float mix : {1.0f, 0.5f})
    {
        Slot slot(fx::effects::kMultiModeFilterEffect);
        slot.knob(0, 0.566f);
        slot.knob(1, 2.0f / 3);
        slot.knob(2, 0.3f);
        slot.knob(5, mix);
        slot.option(0, 0);
        slot.option(1, 0);
        const auto m = slot.model();
        const auto visual = vis::makeFxVisual("filterCurve");
        for (const double hz : {100.0, 600.0, 1600.0, 2500.0}) // zone top + 64 is 0 dB, 2.5 lpx a dB
        {
            CAPTURE(mix, hz);
            const double db = static_cast<double>(zone.y + 64 - drawnY(*visual, m, xOf(hz))) / 2.5;
            CHECK(db == Catch::Approx(slot.gainDb(hz, 0.05)).margin(0.6));
        }
    }
    {
        Slot slot(fx::effects::kParamEqEffect);
        slot.knob(3, 0.566f);
        slot.knob(4, 0.9f);
        slot.knob(5, 0.1f);
        const auto m = slot.model();
        const auto visual = vis::makeFxVisual("eqCurve");
        for (const double hz : {200.0, 700.0, 1400.0, 6000.0})
        {
            CAPTURE(hz);
            const double db = static_cast<double>(zone.y + zone.h / 2 - drawnY(*visual, m, xOf(hz))) / 3.2;
            CHECK(db == Catch::Approx(slot.gainDb(hz, 0.02)).margin(0.5));
        }
    }
    for (const float mix : {1.0f, 0.5f}) // TRANSFER: -52 ... 0 dB both ways
    {
        Slot slot(fx::effects::kCompressorEffect);
        slot.knob(0, 9.0f / 29);
        slot.knob(1, 0.1f);
        slot.knob(2, 0.0125f);
        slot.knob(3, 22.0f / 52);
        slot.knob(4, 0.1f);
        slot.knob(5, mix);
        for (int o = 0; o < 3; ++o)
            slot.option(o, 0);
        const auto m = slot.model();
        const auto visual = vis::makeFxVisual("meters");
        for (const double in : {-40.0, -20.0, -8.0})
        {
            CAPTURE(mix, in);
            const float x = zone.x + 16 + static_cast<float>(1 + in / 52) * 0.4f * zone.w;
            const double up = static_cast<double>((zone.bottom() - 12 - drawnY(*visual, m, x)) / (zone.h - 24));
            const double out = 52 * (up - 1);
            CHECK(out == Catch::Approx(in + slot.gainDb(1000.0, std::pow(10.0, in / 20), 1.5)).margin(0.8));
        }
    }
}

TEST_CASE("effect pictures: FILTER's highest peak is drawn, not cut off", "[fx-pictures]")
{
    // LPF, GAIN +15 dB and RESONANCE 10 (+20 dB at the cut-off): +35 dB there.
    Slot slot(fx::effects::kMultiModeFilterEffect);
    slot.knob(0, 0.566f);
    slot.knob(1, 1.0f);
    slot.knob(2, 1.0f);
    slot.knob(5, 1.0f);
    slot.option(0, 0);
    slot.option(1, 0);
    const auto m = slot.model();
    const auto zone = vis::kZone;
    const auto xOf = [&zone](double hz) { return vis::logX(static_cast<float>(hz), zone.x + 24, zone.right() - 24); };
    const auto visual = vis::makeFxVisual("filterCurve");
    const auto cutoff = static_cast<double>(m.cutoffHz);
    REQUIRE(drawnFilter(m, cutoff) > 34.0);
    CHECK(slot.gainDb(cutoff, 0.002) == Catch::Approx(drawnFilter(m, cutoff)).margin(0.3));
    // Its top at the zone's (the line is 2 lpx: a pixel over the curve), and the rest on the same scale under it.
    const float zero = zone.y + 64, peak = topY(*visual, m) + 1.0f;
    CHECK(peak == Catch::Approx(zone.y + 4).margin(1.5));
    const double low = 0.5 * cutoff;
    const double ratio = static_cast<double>(zero - drawnY(*visual, m, xOf(low))) / static_cast<double>(zero - peak);
    CHECK(ratio == Catch::Approx(drawnFilter(m, low) / drawnFilter(m, cutoff)).margin(0.02));
}

TEST_CASE("effect pictures: the GR bar is drawn until the reduction is over", "[fx-pictures]")
{
    const auto visual = vis::makeFxVisual("meters");
    vis::VisualModel m;
    m.gainReduction = 0.4f;
    visual->setModel(m);
    CHECK(visual->dirty(0)); // the transport stands and the signal is gone, the release is not
    m.gainReduction = 0;
    visual->setModel(m);
    CHECK_FALSE(visual->dirty(0));
}

TEST_CASE("effect pictures: the duck's shape is the ducker's", "[fx-pictures]")
{
    for (const float curve : {0.0f, 0.5f, 0.75f, 1.0f})
    {
        CAPTURE(curve);
        Slot slot(fx::effects::kDuckerEffect);
        slot.knob(0, 0.5f);
        slot.knob(1, curve);
        slot.knob(2, 0.5f);
        slot.knob(3, curve);
        slot.knob(5, 1.0f); // DEPTH 100
        slot.option(0, 0);
        slot.option(1, 0);
        const auto m = slot.model();
        std::vector<float> gain; // the effect on a constant, from the trigger on
        for (int b = -40; b < 4000; ++b)
        {
            std::array<float, kBlock> l {}, r {};
            l.fill(0.5f);
            r.fill(0.5f);
            slot.context.triggerMask = b == 0 ? 1u : 0u; // track 1 sounds
            slot.context.triggerOffset[0] = b == 0 ? 0 : -1;
            slot.fx.process(l.data(), r.data(), slot.context);
            if (b >= 0)
                for (const float x : l)
                    gain.push_back(2 * x);
        }
        const auto bottom = std::min_element(gain.begin(), gain.end());
        REQUIRE(*bottom < 0.02f);
        const auto down = bottom - gain.begin();
        // The release starts where the gain leaves the bottom and ends where it is whole again.
        const auto first = [&gain](std::ptrdiff_t after, auto&& passes)
        { return std::find_if(gain.begin() + after, gain.end(), passes) - gain.begin(); };
        const auto from = first(down, [](float g) { return g > 0.004f; });
        const auto to = first(from, [](float g) { return g > 0.999f; });
        REQUIRE(to < static_cast<std::ptrdiff_t>(gain.size()));
        for (const float y : {0.25f, 0.5f, 0.75f}) // where each segment passes a quarter, half and three quarters
        {
            CAPTURE(y);
            const auto falls = first(0, [y](float g) { return g < 1 - y; });
            CHECK(static_cast<float>(falls) / static_cast<float>(down) ==
                  Catch::Approx(vis::duckPhase(y, m.attackCurve)).margin(0.03));
            const auto rises = first(from, [y](float g) { return g > y; });
            const float start = vis::duckPhase(0.004f, m.releaseCurve), end = vis::duckPhase(0.999f, m.releaseCurve);
            const float at = start + (end - start) * static_cast<float>(rises - from) / static_cast<float>(to - from);
            CHECK(at == Catch::Approx(vis::duckPhase(y, m.releaseCurve)).margin(0.03));
            CHECK(vis::duckShape(vis::duckPhase(y, m.releaseCurve), m.releaseCurve) == Catch::Approx(y).margin(1e-3));
        }
    }
}
