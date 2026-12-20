#include "gui/screens/mixer/AnalysisView.h"
#include "gui/screens/mixer/TunerStrobe.h"
#include "snapshot/MasterMeterRig.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <string>

namespace
{
struct AnalysisRig : meterrig::Rig
{
    gui::screens::AnalysisView analysis;

    AnalysisRig()
    {
        views[std::string(gui::screens::kAnalysisView)] = &analysis;
        scale = 0.625f;
        shell->state().skin = gui::theme::Skin::Classic;
    }
    void frame()
    {
        ++analysis.serial;
        dl.clear();
        shell->frame(dl, now += 48, scale);
    }
    void capture(const char* name)
    {
        snapshot::writePpm(snapshot::render(dl, 800, 480), std::string(APP_ARTIFACT_DIR) + "/" + name + ".ppm");
    }
};
} // namespace

TEST_CASE("Master tabs open TUNER and SPECTRUM in one touch and share the return to HOME", "[snapshot][meter]")
{
    AnalysisRig r;
    r.tap(1220, 400);
    REQUIRE(r.shell->current().id == "mixer.meter");
    CHECK(r.drewText("TUNER"));
    CHECK(r.drewText("SPECTRUM"));
    CHECK(r.drewText("RESET"));
    CHECK(r.drewText("PAUSE"));
    r.tap(985, 610);
    REQUIRE(r.shell->current().id == "mixer.tuner");
    CHECK(r.count("meter.keepAnalysis") > 0);
    CHECK(r.drewText("LISTENING"));
    CHECK(r.drewText("440 Hz"));
    r.analysis.ready = true;
    r.analysis.pitchHz = 440;
    r.frame();
    CHECK(r.drewText("A4"));
    CHECK(r.drewText("IN TUNE"));
    CHECK(r.drewText("0.0"));
    r.shell->dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Knob3, 1}, r.now += 10);
    r.settle();
    CHECK(r.drewText("441.00 Hz"));
    CHECK(r.drewText("\xE2\x88\x92" "3.9"));
    r.tap(1190, 610);
    CHECK(r.count("meter.holdScope") == 1);
    r.analysis.held = true;
    r.analysis.peakDb = -6;
    r.analysis.peakHz = 440;
    r.analysis.spectrum.fill(-60);
    r.tap(1068, 610);
    REQUIRE(r.shell->current().id == "mixer.spectrum");
    CHECK(r.drewText("440.00 Hz"));
    CHECK(r.drewText("RESUME"));
    r.tap(648, 300);
    CHECK(r.drewText("CURSOR"));
    CHECK(r.drewText("632.46 Hz"));
    CHECK(r.drewText("\xE2\x88\x92" "60.0 dBFS"));
    r.shell->dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Knob6, 1}, r.now += 10);
    r.settle();
    CHECK(r.values.get("meter.cursor", 0) == 182);
    r.tap(520, 610);
    CHECK(r.drewText("PEAK"));
    CHECK(r.values.get("meter.cursor", 0) == 0);
    r.tap(648, 300);
    r.tap(704, 610);
    CHECK(r.drewText("PEAK"));
    CHECK(r.values.get("meter.cursor", 0) == 0);
    CHECK(r.count("meter.reset") == 0);
    r.tap(906, 610);
    CHECK(r.shell->current().id == "mixer.image");
    r.tap(1068, 610);
    CHECK(r.shell->current().id == "mixer.spectrum");
    r.shell->back();
    CHECK(r.shell->current().id == "home");
}

TEST_CASE("Master analysis renders at panel scale and clears the last pitch on a gap", "[snapshot][meter]")
{
    AnalysisRig r;
    auto& a = r.analysis;
    REQUIRE(r.shell->open("mixer.tuner"));
    r.settle();
    a.ready = true;
    for (int i = 0; i < 100; ++i)
    {
        const float t = static_cast<float>(i);
        a.pitchHz = 440.0f + 7 * std::sin(t * 0.15f) * std::exp(-t / 42) + 1.3f;
        r.frame();
    }
    CHECK(r.drewText("SHARP"));
    r.capture("tuner-classic");
    a.pitchHz = 0;
    ++a.take;
    r.frame();
    CHECK(r.drewText("LISTENING"));
    CHECK_FALSE(r.drewText("IN TUNE"));
    REQUIRE(r.shell->open("mixer.spectrum"));
    a.spectrum.fill(-120);
    r.settle();
    for (int i = 0; i < 32; ++i)
    {
        for (std::size_t k = 0; k < a.spectrum.size(); ++k)
        {
            const float x = static_cast<float>(k), t = static_cast<float>(i) / 6;
            const auto bell = [&](float centre, float width) {
                const float d = (x - centre) / width;
                return std::exp(-d * d);
            };
            a.spectrum[k] = -60 - x / 14 + 12 * std::sin(x / 13 + t) + 8 * std::sin(x / 4 + t) +
                            6 * std::sin(1.2f * x - t) + 31 * bell(60, 22) + 26 * bell(135, 36) + 20 * bell(234, 16);
        }
        a.peakHz = 63.27f;
        a.peakDb = -8.4f;
        a.spectrum[60] = a.peakDb;
        r.frame();
    }
    CHECK(r.drewText("63.27 Hz"));
    CHECK(r.drewText("20k"));
    CHECK(r.drewText("B1"));
    r.capture("spectrum-classic");
}

TEST_CASE("Strobe follows phase through wraps, overtones, missed frames and HOLD", "[snapshot][meter]")
{
    gui::screens::TunerStrobe strobe;
    gui::screens::AnalysisView v;
    v.pitchHz = 440;
    v.peakHz = 880;
    v.phase = 0.94f;
    strobe.step(v, 440);
    for (const double error : {0.0, 0.13, -0.27, 0.04})
    {
        const float before = strobe.turns();
        const double dt = 0.073;
        v.seconds += dt;
        v.phase = static_cast<float>(std::fmod(static_cast<double>(v.phase) + dt * (440 + error) * 2, 1.0));
        strobe.step(v, 440);
        CHECK(strobe.turns() - before == Catch::Approx(dt * error).margin(1e-6));
        const auto at = strobe.turns();
        strobe.step(v, 440); // same window repeated
        CHECK(strobe.turns() == at);
    }
    ++v.take;
    strobe.step(v, 440);
    CHECK(strobe.turns() == 0);
}

TEST_CASE("Tuner switches between needle and strobe with a touch or VIEW", "[snapshot][meter]")
{
    AnalysisRig r;
    auto& v = r.analysis;
    v.ready = true;
    v.peakHz = v.pitchHz = 440.1f;
    REQUIRE(r.shell->open("mixer.tuner"));
    r.settle();
    CHECK(r.drewText("NEEDLE"));
    r.tap(536, 610);
    CHECK(r.values.get("meter.tunerView", 0) == 1);
    for (int i = 0; i < 12; ++i)
    {
        v.seconds += 0.05;
        v.phase += 0.005f;
        r.frame();
    }
    CHECK(r.drewText("STROBE"));
    CHECK(r.drewText("440.10 Hz"));
    CHECK(r.drewText("IN TUNE"));
    r.capture("strobe-classic");
    r.shell->dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Knob6, -2}, r.now += 10);
    r.settle();
    CHECK(r.drewText("0.1 ct"));
    CHECK(r.drewText("SHARP"));
    r.shell->dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Knob5, -1}, r.now += 10);
    r.settle();
    CHECK(r.values.get("meter.tunerView", 0) == 0);
    // A turn and a tap can arrive before the next repaint.
    r.shell->dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Knob5, 1}, r.now += 10);
    REQUIRE(r.values.get("meter.tunerView", 0) == 1);
    r.tap(536, 610);
    CHECK(r.values.get("meter.tunerView", 0) == 0);
}

TEST_CASE("Spectrum HOLD inspects the frozen levels even during a live release", "[snapshot][meter]")
{
    AnalysisRig r;
    auto& a = r.analysis;
    REQUIRE(r.shell->open("mixer.spectrum"));
    a.spectrum.fill(-6);
    a.ready = true;
    r.settle();
    r.tap(648, 300);
    r.frame(); // the tap fixture settles for two seconds, start with a fresh live reading
    a.spectrum.fill(-63);
    r.frame();
    CHECK(r.drewText("\xE2\x88\x92" "10.3 dBFS"));
    a.held = true;
    r.frame();
    CHECK(r.drewText("\xE2\x88\x92" "63.0 dBFS"));
    r.tap(520, 610);
    CHECK(r.drewText("RESUME"));
    CHECK(r.values.get("meter.cursor", 0) == 0);
}

TEST_CASE("Idle analysis keeps listening without redraws and wakes for a note or a held window", "[snapshot][meter]")
{
    for (const auto page : {"mixer.tuner", "mixer.spectrum"})
    {
        CAPTURE(page);
        AnalysisRig r;
        auto& a = r.analysis;
        a.spectrum.fill(gui::screens::AnalysisView::kFloor);
        a.ready = true;
        REQUIRE(r.shell->open(page));
        r.settle();
        const auto sent = r.count("meter.keepAnalysis");
        for (int i = 0; i < 40; ++i)
        {
            ++a.serial;
            CHECK_FALSE(r.shell->dirty(r.now += 48));
        }
        CHECK(r.count("meter.keepAnalysis") > sent);
        a.held = true;
        ++a.serial;
        CHECK(r.shell->dirty(r.now += 48));
        r.frame();
        CHECK(r.drewText("RESUME"));
        a.held = false;
        r.frame();
        a.peakHz = a.pitchHz = 440;
        a.spectrum[161] = -12;
        ++a.serial;
        CHECK(r.shell->dirty(r.now += 48));
        r.frame();
        CHECK(r.drewText("A4"));
        a.peakHz = a.pitchHz = 0;
        a.spectrum.fill(gui::screens::AnalysisView::kFloor);
        r.frame();
        ++a.serial;
        CHECK(r.shell->dirty(r.now += 48)); // still drawing history or a falling peak
        for (int i = 0; i < 150; ++i)
            r.frame();
        ++a.serial;
        CHECK_FALSE(r.shell->dirty(r.now += 48));
    }
}
