// STEREO IMAGE (mixer.image), MASTER METER's second page: the way between the two, the stereo field's levels and
// directions, the goniometer and the way between them, OSCILLOSCOPE's small picture, and the page in every skin
// (written as <artifacts>/stereo-image-<skin>.ppm and …-goniometer.ppm for a person to look at).
#include "gui/screens/mixer/MasterMeterParts.h"
#include "gui/screens/mixer/ScopeView.h"
#include "gui/screens/mixer/StereoField.h"
#include "gui/screens/mixer/StereoPainter.h"
#include "snapshot/MasterMeterRig.h"
#include "snapshot/StereoDemo.h"
#include "snapshot/TextAudit.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

using gui::screens::MeterSignal;
using gui::screens::ScopeView;
using gui::screens::StereoField;
using gui::screens::StereoImageView;
using gui::screens::StereoPainter;
using meterrig::StereoDemo;

namespace
{
struct ImageRig : meterrig::Rig
{
    static constexpr std::size_t kRing = 65536;
    StereoDemo demo;
    ScopeView scope; // OSCILLOSCOPE's samples: a tone, so high in its two traces
    float first = 0.5f, second = 0.25f;
    std::array<std::vector<float>, 2> samples {std::vector<float>(kRing), std::vector<float>(kRing)};
    ImageRig()
    {
        views[std::string(gui::screens::kStereoImageView)] = &demo.view;
        views[std::string(gui::screens::kScopeView)] = &scope;
        scope.live = true;
        scope.capacity = static_cast<int>(kRing);
        for (std::size_t t = 0; t < samples.size(); ++t)
            scope.traces[t].samples = samples[t].data();
    }
    // The page for `seconds` at 60 frames a second, the signal with it.
    const gui::DrawList& play(double seconds)
    {
        for (int f = 0; f < static_cast<int>(seconds * 60); ++f)
        {
            demo.play(1.0 / 60);
            hear();
            step();
        }
        return dl;
    }
    // A sixtieth of a second for the oscilloscope.
    void hear()
    {
        for (int i = 0; i < 735; ++i, ++scope.total)
        {
            const auto tone = static_cast<float>(std::sin(0.0157 * static_cast<double>(scope.total)));
            samples[0][scope.total % kRing] = first * tone;
            samples[1][scope.total % kRing] = second * tone;
        }
        ++scope.serial;
    }
    // … and for `seconds` with nothing new from the engine.
    void silence(double seconds)
    {
        for (int f = 0; f < static_cast<int>(seconds * 60); ++f)
            step();
    }
    void step()
    {
        now += 1000.0 / 60;
        dl.clear();
        shell->frame(dl, now, scale);
    }
    // The pictures in the large panel.
    std::vector<const gui::DrawCmd*> pictures() const
    {
        std::vector<const gui::DrawCmd*> out;
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Image && c.rect.x >= 16 && c.rect.right() <= 676 && c.rect.y >= 246 &&
                c.rect.bottom() <= 632)
                out.push_back(&c);
        return out;
    }
    // The small picture's rectangles in `ink`: a trace's.
    std::vector<gui::RectF> traceIn(std::uint32_t ink) const
    {
        std::vector<gui::RectF> out;
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Fills)
                for (const auto& bar : dl.barsOf(c))
                    if (bar.argb == ink && bar.rect.x > 700 && bar.rect.x < 990 && bar.rect.y > 280 &&
                        bar.rect.bottom() < 550)
                        out.push_back(bar.rect);
        return out;
    }
    // How far a trace goes from the middle of its lane.
    float reach(std::uint32_t ink, float middle) const
    {
        float most = 0.0f;
        for (const auto& r : traceIn(ink))
            if (r.y > middle - 66 && r.bottom() < middle + 66)
                most = std::max({most, middle - r.y, r.bottom() - middle});
        return most;
    }
    std::uint32_t inkOf(std::string_view t) const
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == t)
                return c.argb;
        return 0;
    }
    // The strip's columns are these, from left to right.
    bool knobs(const std::array<std::string_view, 6>& names) const
    {
        float x = 0;
        for (const auto name : names)
        {
            const auto& all = dl.commands();
            const auto c = std::find_if(all.begin(), all.end(), [&](const gui::DrawCmd& d)
                                        { return d.op == gui::DrawCmd::Op::Text && d.rect.y > 640 && d.rect.x > x &&
                                                 dl.textOf(d) == name; });
            if (c == all.end())
                return false;
            x = c->rect.x;
        }
        return true;
    }
};
} // namespace

TEST_CASE("snapshot.stereo_image: the page in every skin, measured and empty", "[snapshot][meter][image]")
{
    using gui::theme::Skin;
    const std::pair<Skin, std::string_view> skins[] = {
        {Skin::Dark, "dark"}, {Skin::Light, "light"}, {Skin::DriftOS, "driftos"}, {Skin::Classic, "classic"},
        {Skin::Noir, "noir"}};
    gui::GlyphAtlas atlas;
    std::string error;
    REQUIRE(atlas.loadFrom(std::string(APP_SOURCE_DIR) + "/resources/atlas", snapshot::textaudit::kScale, error));
    for (const auto& [skin, name] : skins)
        for (const bool goniometer : {false, true})
            for (const float scale : {1.0f, 0.625f})
            {
                CAPTURE(name, goniometer, scale);
                ImageRig rig;
                rig.shell->state().skin = skin;
                rig.scale = scale;
                rig.values.set("meter.fieldView", 0, goniometer ? 1.0f : 0.0f);
                REQUIRE(rig.shell->open("mixer.image"));
                const auto file = std::string(APP_ARTIFACT_DIR) + "/stereo-image-" + std::string(name) +
                                  (goniometer ? "-goniometer" : "");
                const int w = scale < 1 ? 800 : 1280, h = scale < 1 ? 480 : 768;
                const auto& dl = rig.play(3.0);
                for (const char* t : {"CORRELATION", "STEREO FIELD", "GONIOMETER", "OSCILLOSCOPE"})
                    CHECK(rig.drewText(t));
                snapshot::writePpm(snapshot::render(dl, w, h), file + (scale < 1 ? "-panel.ppm" : ".ppm"));
                if (scale < 1)
                {
                    std::string meeting;
                    CHECK(snapshot::textaudit::pairs(nullptr, atlas, name, dl, {}, nullptr, &meeting) == 0);
                    CHECK(meeting.empty());
                    continue;
                }
                rig.demo.view = StereoImageView {};
                rig.demo.view.serial = 1000000;
                rig.scope = ScopeView {};
                const auto& empty = rig.settle();
                CHECK(rig.drewText("STARTING"));
                snapshot::writePpm(snapshot::render(empty), file + "-empty.ppm");
            }
}

TEST_CASE("snapshot.stereo_image: LEVELS | STEREO and PHASE lead from page to page, BACK to MIXER",
          "[snapshot][meter][image]")
{
    ImageRig rig;
    REQUIRE(rig.shell->open("mixer"));
    REQUIRE(rig.shell->open("mixer.meter"));
    rig.settle();
    CHECK(rig.count("meter.keepImage") == 0); // MASTER METER does not measure the image
    CHECK(rig.count("meter.keepScope") == 0); // … nor take the oscilloscope's samples
    rig.tap(906, 610); // STEREO
    CHECK(rig.shell->current().id == "mixer.image");
    CHECK(rig.count("meter.keepImage") > 0);
    rig.tap(906, 610); // STEREO again: stays
    CHECK(rig.shell->current().id == "mixer.image");
    rig.tap(1152, 610);
    CHECK(rig.count("meter.reset") == 1);
    rig.tap(1215, 610);
    CHECK(rig.count("meter.pause") == 1);
    rig.tap(300, 450); // the field: its other picture, on this page
    CHECK(rig.shell->current().id == "mixer.image");
    rig.tap(825, 610); // LEVELS
    CHECK(rig.shell->current().id == "mixer.meter");
    rig.tap(640, 450); // PHASE
    CHECK(rig.shell->current().id == "mixer.image");
    rig.shell->back();
    rig.settle();
    CHECK(rig.shell->current().id == "mixer");
}

TEST_CASE("snapshot.stereo_image: the small panel shows OSCILLOSCOPE's wave and opens the page",
          "[snapshot][meter][image]")
{
    ImageRig rig;
    rig.second = 0.0f;
    rig.values.set("meter.scopeView", 0, 2); // PHASE there: here it stays the wave
    REQUIRE(rig.shell->open("mixer.image"));
    // The first of the grid's upright lines.
    const auto division = [&rig]
    {
        float x = 1280.0f;
        for (const auto& c : rig.dl.commands())
            if (c.op == gui::DrawCmd::Op::Fill && c.rect.h == 256 && c.rect.x > 700)
                x = std::min(x, c.rect.x);
        return x;
    };
    const auto& p = gui::theme::palette(rig.shell->state().skin);
    struct Look
    {
        float time;
        const char* name;
        int division; // the page names every other one: from the trigger on, or back from NOW
    };
    for (const auto& [time, name, first] : {Look {2, "20 ms", 1}, {7, "1000 ms", 2}}) // standing, rolling
    {
        CAPTURE(name);
        rig.values.set("meter.scopeTime", 0, time);
        rig.play(1.5);
        CHECK(rig.last["meter.keepScope"] == 1);
        CHECK(rig.drewText("OSCILLOSCOPE"));
        CHECK_FALSE(rig.drewText("VECTORSCOPE"));
        CHECK(rig.drewText("MAIN OUT"));
        CHECK(rig.drewText(name));
        CHECK(division() == Catch::Approx(702.4 + 26.4 * first).margin(1));
        CHECK(rig.reach(p.accent, 352) == Catch::Approx(0.85 * 64).margin(2.5)); // AUTO; a line has its own width
        CHECK(rig.reach(p.text1, 480) < 2.0f);                                    // the silent one lies in its middle
    }
    // GAIN is the page's own.
    rig.values.set("meter.scopeGain", 0, 1); // 0 dB: half way
    rig.play(1.5);
    CHECK(rig.reach(p.accent, 352) == Catch::Approx(0.5 * 64).margin(2.5));
    // No samples yet, or no engine: only the grid.
    rig.scope = ScopeView {};
    rig.settle();
    CHECK(rig.reach(p.accent, 352) == 0.0f);
    rig.views[std::string(gui::screens::kScopeView)] = nullptr;
    rig.settle();
    CHECK(rig.drewText("OSCILLOSCOPE"));
    rig.tap(830, 420);
    CHECK(rig.shell->current().id == "mixer.scope");
}

TEST_CASE("snapshot.stereo_image: the small picture's standing wave is new on every second picture at most",
          "[snapshot][meter][image]")
{
    ImageRig rig;
    rig.values.set("meter.scopeGain", 0, 1); // 0 dB
    REQUIRE(rig.shell->open("mixer.image"));
    const auto ink = gui::theme::palette(rig.shell->state().skin).accent;
    std::vector<gui::RectF> was;
    const auto changed = [&] // the wave, since the last look
    {
        const auto now = rig.traceIn(ink);
        const bool same = std::equal(now.begin(), now.end(), was.begin(), was.end(), [](gui::RectF a, gui::RectF b)
                                     { return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h; });
        was = now;
        return ! same;
    };
    const auto next = [&] // … on the next picture, of a louder signal
    {
        rig.first += 0.002f;
        rig.play(1.5 / 60);
        return changed();
    };
    for (const auto& [time, most] : {std::pair {2, 1}, {4, 1}, {7, 2}}) // 20 and 100 ms stand; 1 s rolls on evenly
    {
        CAPTURE(time);
        rig.first = 0.2f;
        rig.values.set("meter.scopeTime", 0, static_cast<float>(time));
        rig.play(1.5);
        changed();
        for (int i = 0; i < 30; ++i)
            CHECK(int {next()} + int {next()} == most);
    }
    // A knob is followed at once.
    for (const float time : {2.0f, 3.0f, 4.0f, 3.0f})
    {
        CAPTURE(time);
        rig.values.set("meter.scopeTime", 0, time);
        CHECK(next());
    }
    // So is another signal: samples of a new take.
    for (int i = 0; i < 4; ++i)
    {
        rig.scope.first = rig.scope.total;
        CHECK(next());
    }
    // So is another size of the screen: the wave stays inside its lanes.
    for (const float scale : {0.625f, 1.0f, 0.625f})
    {
        CAPTURE(scale);
        rig.scale = scale;
        next();
        REQUIRE_FALSE(was.empty());
        CHECK(was.back().right() == Catch::Approx(966.4).margin(1.7));
    }
}

TEST_CASE("snapshot.stereo_image: the small picture ends with the last samples and with the gain GAIN asks for",
          "[snapshot][meter][image]")
{
    ImageRig rig;
    rig.values.set("meter.hold", 0, 0);      // 1 S
    rig.values.set("meter.scopeGain", 0, 1); // 0 dB
    REQUIRE(rig.shell->open("mixer.image"));
    const auto ink = gui::theme::palette(rig.shell->state().skin).accent;
    rig.first = 0.25f;
    rig.play(0.5);
    rig.silence(15.0);
    REQUIRE_FALSE(rig.shell->dirty(rig.now));
    rig.settle(); // after a pause the wave is new at once
    CHECK(rig.reach(ink, 352) == Catch::Approx(0.25 * 64).margin(2.5));
    const auto hear = [&rig](float level) // … for longer than the wave looks back
    {
        rig.first = level;
        for (int i = 0; i < 6; ++i)
            rig.hear();
    };
    hear(0.75f);
    rig.step(); // the picture between: still the last wave
    CHECK(rig.reach(ink, 352) == Catch::Approx(0.25 * 64).margin(2.5));
    CHECK(rig.shell->dirty(rig.now));
    rig.step();
    CHECK(rig.reach(ink, 352) == Catch::Approx(0.75 * 64).margin(2.5));
    CHECK_FALSE(rig.shell->dirty(rig.now));
    rig.values.set("meter.scopeGain", 0, 2);
    const float db = gui::screens::scopeGainDb(2);
    REQUIRE(db > 0.0f);
    hear(0.25f);
    int pictures = 0;
    while (rig.shell->dirty(rig.now) && ++pictures < 600)
        rig.step();
    CHECK(pictures < 600);
    CHECK(rig.reach(ink, 352) == Catch::Approx(0.25f * std::pow(10.0f, db / 20.0f) * 64).margin(2.5));
}

TEST_CASE("snapshot.stereo_image: the longest names and TIME fit under the small picture", "[snapshot][meter][image]")
{
    using gui::theme::Skin;
    gui::GlyphAtlas atlas;
    std::string error;
    REQUIRE(atlas.loadFrom(std::string(APP_SOURCE_DIR) + "/resources/atlas", snapshot::textaudit::kScale, error));
    for (const auto skin : {Skin::Dark, Skin::Light, Skin::DriftOS, Skin::Classic, Skin::Noir})
        for (const auto second : {MeterSignal::ExtIn, MeterSignal::Track, MeterSignal::DriftNet})
        {
            const bool paired = second != MeterSignal::ExtIn;
            CAPTURE(static_cast<int>(skin), static_cast<int>(second));
            ImageRig rig;
            rig.shell->state().skin = skin;
            rig.scale = 0.625f;
            rig.scope.paired = paired;
            rig.scope.traces[0].signal = MeterSignal::ExtIn;
            rig.scope.traces[1].signal = second;
            rig.scope.traces[1].track = 16;
            rig.values.set("meter.scopeTime", 0, 7);
            REQUIRE(rig.shell->open("mixer.image"));
            const auto& dl = rig.play(0.5);
            CHECK(rig.drewText("EXT IN 1-2"));
            CHECK(rig.drewText(paired ? gui::screens::meterSignalName(second, 16) : "R"));
            std::string meeting;
            CHECK(snapshot::textaudit::pairs(nullptr, atlas, "mixer.image", dl, {}, nullptr, &meeting) == 0);
            CHECK(meeting.empty());
        }
}

TEST_CASE("snapshot.stereo_image: a touch on the field shows the goniometer, another the field again",
          "[snapshot][meter][image]")
{
    ImageRig rig;
    REQUIRE(rig.shell->open("mixer.image"));
    rig.play(1.0);
    const auto& p = gui::theme::palette(rig.shell->state().skin);
    for (int round = 0; round < 2; ++round)
    {
        CAPTURE(round);
        REQUIRE(rig.pictures().size() == 1); // the one shown is the one drawn
        CHECK(rig.pictures()[0]->rect.w == StereoPainter::kFieldW);
        CHECK(rig.inkOf("STEREO FIELD") == p.text1);
        CHECK(rig.inkOf("GONIOMETER") == p.text3);
        CHECK(rig.knobs({"SOURCE", "RANGE", "PEAK HOLD", "TIME", "GAIN", "MEASURE"}));
        rig.tap(300, 450);
        CHECK(rig.shell->current().id == "mixer.image");
        CHECK(rig.values.get("meter.fieldView", 0) == 1);
        rig.play(0.5);
        REQUIRE(rig.pictures().size() == 1);
        CHECK(rig.pictures()[0]->rect.w == 304);
        CHECK(rig.pictures()[0]->rect.h == 304);
        CHECK(rig.inkOf("STEREO FIELD") == p.text3);
        CHECK(rig.inkOf("GONIOMETER") == p.text1);
        CHECK(rig.knobs({"SOURCE", "ZOOM", "TRAIL", "TIME", "GAIN", "MEASURE"}));
        rig.tap(640, 620); // anywhere on the panel
        CHECK(rig.values.get("meter.fieldView", 0) == 0);
        rig.play(0.5);
    }
}

TEST_CASE("snapshot.stereo_image: the goniometer starts dark, and a page left silent stops drawing",
          "[snapshot][meter][image]")
{
    ImageRig rig;
    rig.values.set("meter.hold", 0, 0); // 1 S
    rig.values.set("meter.fieldView", 0, 1);
    REQUIRE(rig.shell->open("mixer.image"));
    const auto shown = [&rig]
    {
        REQUIRE(rig.pictures().size() == 1);
        const auto& im = *rig.pictures()[0]->image;
        return std::vector<std::uint32_t>(im.pixels, im.pixels + im.stride * im.height);
    };
    rig.play(0.5);
    rig.silence(15.0);
    CHECK_FALSE(rig.shell->dirty(rig.now));
    ++rig.scope.serial; // samples for the small picture alone
    CHECK(rig.shell->dirty(rig.now));
    const auto dark = shown();
    rig.play(0.5);
    CHECK(shown() != dark);
    rig.tap(300, 450); // the field, while the goniometer glows
    rig.silence(15.0);
    CHECK_FALSE(rig.shell->dirty(rig.now));
    rig.tap(300, 450);
    CHECK(shown() == dark);
    CHECK_FALSE(rig.shell->dirty(rig.now));
}

TEST_CASE("snapshot.stereo_image: a correlation of nothing is 0.00, on either side of it", "[snapshot][meter][image]")
{
    for (const float c : {0.0f, 0.004f, -0.004f, -0.0f})
    {
        char t[24];
        gui::screens::metering::correlationText(t, sizeof t, c);
        CHECK(std::string(t) == "0.00");
        gui::screens::metering::number(t, sizeof t, 10 * c, true);
        CHECK(std::string(t) == "0.0");
    }
}

TEST_CASE("snapshot.stereo_image: the headline says what was measured", "[snapshot][meter][image]")
{
    ImageRig rig;
    REQUIRE(rig.shell->open("mixer.image"));
    auto& v = rig.demo.view;
    v.valid[0] = v.levelValid = v.programValid = true;
    v.correlation[0] = 0.5f;
    v.correlationMin = -0.12f;
    v.width = 64.4f;
    v.widthMax = 88.0f;
    v.leftDb = -14.0f;
    v.rightDb = -15.5f;
    v.balanceDb = -1.5f;
    v.midDb = -12.0f;
    v.sideDb = -18.2f;
    v.monoDb = -1.2f;
    v.monoWorstDb = -4.1f;
    v.tap = 1;
    rig.settle();
    for (const char* t : {"+0.50", "MIN \xE2\x88\x92" "0.12  IN PHASE", "64", "MAX 88 %", "1.5", "LEFT",
                          "L \xE2\x88\x92" "14.0  R \xE2\x88\x92" "15.5", "\xE2\x88\x92" "6.2",
                          "M \xE2\x88\x92" "12.0  S \xE2\x88\x92" "18.2", "\xE2\x88\x92" "1.2",
                          "WORST \xE2\x88\x92" "4.1 dB", "POST FILTER"})
    {
        CAPTURE(t);
        CHECK(rig.drewText(t));
    }
    v.correlation[0] = 0.1f;
    ++v.serial;
    rig.settle();
    CHECK(rig.drewText("MIN \xE2\x88\x92" "0.12  WIDE"));
    v.correlation[0] = -0.6f;
    v.correlationMin = -0.6f;
    ++v.serial;
    rig.settle();
    CHECK(rig.drewText("MIN \xE2\x88\x92" "0.60  OUT OF PHASE"));
}

namespace
{
StereoField measured(StereoDemo& d, float left, float right, double turn = 0.0, double frameMs = 1000.0 / 60)
{
    StereoField f;
    double now = 0.0;
    for (int i = 0; i < static_cast<int>(3000.0 / frameMs); ++i)
    {
        d.tone(frameMs * 0.001, left, right, turn);
        f.step(d.view, now += frameMs, 2.0f);
    }
    return f;
}
float loudest(const StereoField& f)
{
    float best = -90.0f;
    for (float d = -90.0f; d <= 90.0f; d += 0.5f)
        if (f.levelDb(d) > f.levelDb(best))
            best = d;
    return best;
}
} // namespace

TEST_CASE("snapshot.stereo_image.field: a sound stands at its direction, as loud as it is", "[snapshot][meter][image]")
{
    struct Case
    {
        float left, right, degrees;
    };
    for (const auto& c : {Case {0.5f, 0.5f, 0.0f}, Case {0.5f, 0.0f, -45.0f}, Case {0.0f, 0.5f, 45.0f},
                          Case {0.5f, -0.5f, 90.0f}, Case {0.5f, 0.25f, -18.435f}})
    {
        CAPTURE(c.left, c.right);
        StereoDemo d;
        const auto f = measured(d, c.left, c.right);
        const float rms = 10.0f * std::log10((c.left * c.left + c.right * c.right) / 4.0f); // of both channels
        CHECK(std::abs(std::abs(loudest(f)) - std::abs(c.degrees)) <= 0.5f);
        if (std::abs(c.degrees) < 89.0f)
            CHECK(std::abs(loudest(f) - c.degrees) <= 0.5f);
        CHECK(f.levelDb(c.degrees) == Catch::Approx(rms).margin(0.15));
        CHECK(f.heldDb(c.degrees) == Catch::Approx(rms).margin(0.15));
        CHECK(f.levelDb(c.degrees > 0 ? c.degrees - 25.0f : c.degrees + 25.0f) < rms - 60.0f); // and nowhere else
    }
    // The two ends of the field are one direction.
    StereoDemo d;
    const auto f = measured(d, 0.5f, -0.5f);
    CHECK(f.levelDb(-90.0f) == f.levelDb(90.0f));
}

TEST_CASE("snapshot.stereo_image.field: the same signal, the same field at any frame rate", "[snapshot][meter][image]")
{
    StereoDemo a, b;
    const auto fast = measured(a, 0.5f, 0.3f, 0.1, 1000.0 / 120), slow = measured(b, 0.5f, 0.3f, 0.1, 1000.0 / 30);
    for (float d = -90.0f; d <= 90.0f; d += 5.0f)
        if (fast.levelDb(d) > -60.0f)
            CHECK(std::abs(fast.levelDb(d) - slow.levelDb(d)) < 0.2f);
    // On the way down too: 300 ms after the sound has all but gone, a factor e of its energy.
    for (const double frameMs : {1000.0 / 120, 1000.0 / 60, 1000.0 / 30})
    {
        CAPTURE(frameMs);
        StereoDemo d;
        StereoField f;
        double now = 0.0;
        for (double t = 0.0; t < 3000.0 - 1e-6; t += frameMs)
        {
            d.tone(frameMs * 0.001, 0.5f, 0.5f);
            f.step(d.view, now += frameMs, 2.0f);
        }
        const float top = f.levelDb(0.0f);
        for (double t = 0.0; t < 300.0 - 1e-6; t += frameMs)
        {
            d.tone(frameMs * 0.001, 0.001f, 0.001f);
            f.step(d.view, now += frameMs, 2.0f);
        }
        CHECK(f.levelDb(0.0f) == Catch::Approx(top - 4.34f).margin(0.1));
    }
}

TEST_CASE("snapshot.stereo_image.field: PEAK HOLD, then 20 dB a second; HOLD stays; silence empties it",
          "[snapshot][meter][image]")
{
    for (const float hold : {1.0f, 0.0f})
    {
        StereoDemo d;
        StereoField f;
        double now = 0.0;
        const auto run = [&](double seconds, float level)
        {
            for (int i = 0; i < static_cast<int>(seconds * 60 + 0.5); ++i)
            {
                d.tone(1.0 / 60, level, level);
                f.step(d.view, now += 1000.0 / 60, hold);
            }
        };
        run(2.0, 0.5f);
        const float top = f.heldDb(0.0f);
        run(0.9, 0.01f);
        CHECK(f.heldDb(0.0f) == Catch::Approx(top).margin(0.05));
        CHECK(f.levelDb(0.0f) < top - 10.0f);
        run(1.1, 0.01f);
        CHECK(f.heldDb(0.0f) == Catch::Approx(hold > 0.0f ? top - 20.0f : top).margin(1.0));
        if (hold > 0.0f)
            continue;
        f.clear(); // RESET
        run(0.1, 0.01f);
        CHECK(f.heldDb(0.0f) < top - 20.0f);
        for (int i = 0; i < 300; ++i) // the signal stops: no more points
            f.step(d.view, now += 1000.0 / 60, hold);
        CHECK(f.levelDb(0.0f) < -90.0f);
    }
}

namespace
{
constexpr StereoPainter::Inks kInks {0xFF000000u, 0xFF404040u, 0xFFFFFFFFu, 0xFF0080FFu,
                                     0xFFFFA000u, 0xFFFF2020u, false};
int blue(const gui::Image& im, int x, int y) { return static_cast<int>(im.pixels[y * im.stride + x] & 255u); }
int redOf(const gui::Image& im, int x, int y) { return static_cast<int>(im.pixels[y * im.stride + x] >> 16 & 255u); }
} // namespace

TEST_CASE("snapshot.stereo_image.painter: the field's fill ends at the level's radius", "[snapshot][meter][image]")
{
    StereoDemo d;
    const auto f = measured(d, 0.2f, 0.2f); // -17 dBFS in the middle
    for (const float scale : {1.0f, 0.625f})
    {
        CAPTURE(scale);
        StereoPainter p;
        p.setup(kInks, scale, 36.0f);
        p.field(f);
        const auto& im = p.fieldImage();
        CHECK(im.width == std::lround(552 * scale));
        CHECK(im.height == std::lround(280 * scale));
        // Up the middle: the fill, then the held line right at its edge, then only the ground.
        const float db = f.levelDb(0.0f), radius = 272 * scale * (1.0f + (db + 10.0f) / 36.0f);
        const int x = im.width / 2, edge = im.height - static_cast<int>(std::lround(radius));
        CHECK(blue(im, x, edge + 8) > 120);
        CHECK(redOf(im, x, edge + 8) < 40);
        int line = 0;
        for (int y = edge - 3; y <= edge + 3; ++y)
            line = std::max(line, redOf(im, x, y));
        CHECK(line > 150);
        CHECK(blue(im, x, edge - 6) < 70);
        // Beyond the disc, nothing.
        CHECK(im.pixels[0] == 0xFF000000u);
        // A quieter field leaves nothing of the louder one behind.
        StereoDemo quiet;
        const auto small = measured(quiet, 0.03f, 0.02f);
        p.field(small);
        StereoPainter fresh;
        fresh.setup(kInks, scale, 36.0f);
        fresh.field(small);
        const auto& other = fresh.fieldImage();
        int differ = 0;
        for (int i = 0; i < im.width * im.height; ++i)
            differ += im.pixels[i] != other.pixels[i] ? 1 : 0;
        CHECK(differ == 0);
    }
}

TEST_CASE("snapshot.stereo_image.painter: the goniometer puts LEFT up the left, glows and fades",
          "[snapshot][meter][image]")
{
    const auto lit = [](const StereoPainter& p, int x, int y)
    {
        const auto& im = p.scopeImage();
        int most = 0;
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx)
                most = std::max(most, blue(im, x + dx, y + dy));
        return most;
    };
    StereoDemo d;
    StereoField f;
    StereoPainter p;
    p.setup(kInks, 1.0f, 36.0f);
    CHECK(p.scopeImage().width == 304);
    for (int i = 0; i < 30; ++i)
    {
        d.tone(1.0 / 60, 1.0f, 0.0f); // only left
        f.step(d.view, 1000.0 * i / 60, 2.0f);
        p.scope(f, d.view.pointFull, 1.0f, 1.0f / 60, 0.5f);
    }
    CHECK(f.reach() == Catch::Approx(0.5f).margin(0.01)); // half way out: the middle of the diamond's edge
    CHECK(lit(p, 152 - 50, 152 - 50) > 200);
    CHECK(lit(p, 152 + 50, 152 + 50) > 200); // the negative half
    CHECK(lit(p, 152 + 50, 152 - 50) < 70);  // the line of LEFT, not of RIGHT (the grid there)
    CHECK(p.glowing());
    for (int i = 0; i < 300; ++i) // no more points: it fades out
        p.scope(StereoField {}, d.view.pointFull, 1.0f, 1.0f / 60, 0.5f);
    CHECK_FALSE(p.glowing());
    CHECK(lit(p, 152 - 50, 152 - 50) < 70);
}
