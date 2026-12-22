// OSCILLOSCOPE (mixer.scope): the way in and back, HOME's way to MASTER METER, the traces' columns (a standing picture
// on the trigger, a rolling one), what the page writes, and the page in every skin (written as
// <artifacts>/oscilloscope-<skin>.ppm for a person to look at).
#include "gui/screens/mixer/GlowPicture.h"
#include "gui/screens/mixer/ScopeRing.h"
#include "gui/screens/mixer/ScopeTrace.h"
#include "gui/screens/mixer/ScopeView.h"
#include "snapshot/MasterMeterRig.h"
#include "snapshot/StereoDemo.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <string>
#include <vector>

using gui::screens::MeterSignal;
using gui::screens::ScopeRing;
using gui::screens::ScopeTrace;
using gui::screens::ScopeView;

namespace
{
constexpr double kRate = 44100.0, kPi2 = 6.283185307179586;

// Two signals as the app hands them over.
struct Signal
{
    static constexpr int kRing = 65536;
    ScopeView view;
    std::array<std::vector<float>, 2> ring {std::vector<float>(kRing), std::vector<float>(kRing)};
    std::function<float(double)> a, b; // of the time in samples

    Signal()
    {
        view.live = true;
        view.capacity = kRing;
        for (std::size_t t = 0; t < 2; ++t)
            view.traces[t].samples = ring[t].data();
        view.traces[1].side = ScopeView::Side::Right;
        a = [](double n) { return static_cast<float>(0.5 * std::sin(kPi2 * 110.0 * n / kRate)); };
        b = [](double n) { return static_cast<float>(0.25 * std::sin(kPi2 * 110.0 * n / kRate + 1.0)); };
    }
    void play(int samples)
    {
        for (int i = 0; i < samples; ++i, ++view.total)
        {
            ring[0][view.total % kRing] = a(static_cast<double>(view.total));
            ring[1][view.total % kRing] = b(static_cast<double>(view.total));
        }
        view.traces[0].peakDb = -6.0f;
        view.traces[1].peakDb = -12.0f;
        ++view.serial;
    }
};

struct ScopeRig : meterrig::Rig
{
    Signal signal;
    meterrig::StereoDemo demo;
    ScopeRig()
    {
        views[std::string(gui::screens::kScopeView)] = &signal.view;
        views[std::string(gui::screens::kStereoImageView)] = &demo.view;
    }
    const gui::DrawList& play(double seconds)
    {
        for (int f = 0; f < static_cast<int>(seconds * 60); ++f)
        {
            signal.play(735);
            demo.play(1.0 / 60);
            now += 1000.0 / 60;
            dl.clear();
            shell->frame(dl, now, scale);
        }
        return dl;
    }
};
} // namespace

TEST_CASE("snapshot.oscilloscope: a touch on its small picture opens it, its back arrow goes back", "[snapshot][scope]")
{
    ScopeRig rig;
    REQUIRE(rig.shell->open("mixer.image"));
    rig.settle();
    rig.tap(830, 420);
    CHECK(rig.shell->current().id == "mixer.scope");
    rig.settle();
    CHECK(rig.count("meter.keepScope") > 0);
    rig.tap(600, 400); // the picture: hold
    CHECK(rig.count("meter.holdScope") == 1);
    rig.tap(60, 96); // the header's arrow
    CHECK(rig.shell->current().id == "mixer.image");
    rig.settle();
    rig.tap(400, 420); // the field beside it opens no page
    CHECK(rig.shell->current().id == "mixer.image");
}

TEST_CASE("snapshot.oscilloscope: HOME's MASTER meter opens MASTER METER and the arrow comes back", "[snapshot][scope]")
{
    ScopeRig rig;
    REQUIRE(rig.shell->current().id == "home");
    const int track = rig.shell->state().selectedTrack;
    rig.tap(1220, 400);
    CHECK(rig.shell->current().id == "mixer.meter");
    rig.settle();
    rig.tap(60, 96);
    CHECK(rig.shell->current().id == "home");
    CHECK(rig.shell->state().selectedTrack == track);
    rig.settle();
    rig.tap(1163, 400); // between the tiles and the meter
    CHECK(rig.shell->current().id == "home");
    REQUIRE(rig.shell->open("trackSetting")); // the same meter there stays a meter
    rig.settle();
    rig.tap(1220, 400);
    CHECK(rig.shell->current().id == "trackSetting");
    // From MIXER the meter's way back is MIXER, as before.
    REQUIRE(rig.shell->open("mixer"));
    rig.settle();
    rig.tap(1235, 400);
    REQUIRE(rig.shell->current().id == "mixer.meter");
    rig.shell->back();
    CHECK(rig.shell->current().id == "mixer");
}

TEST_CASE("snapshot.oscilloscope: from TRACK MENU's MIXER, back through the pages leads to TRACK MENU", "[snapshot][scope]")
{
    ScopeRig rig;
    REQUIRE(rig.shell->open("track.menu"));
    for (const char* page : {"mixer", "mixer.meter", "mixer.image", "mixer.scope"})
        REQUIRE(rig.shell->open(page));
    rig.settle();
    rig.tap(60, 96); // the header's arrow is there
    CHECK(rig.shell->current().id == "mixer.image");
    for (const char* page : {"mixer", "track.menu"})
    {
        rig.shell->back();
        CHECK(rig.shell->current().id == page);
    }
}

TEST_CASE("snapshot.oscilloscope.trace: a tone stands still on its rise, whatever the frame", "[snapshot][scope]")
{
    for (const double seconds : {0.005, 0.01, 0.02, 0.05, 0.1})
        for (const int trigger : {0, 1})
        {
            CAPTURE(seconds, trigger);
            Signal s;
            ScopeTrace t;
            s.play(20000);
            const ScopeTrace::Ask ask {seconds, 760, trigger};
            const double per = seconds * kRate / 760;
            float worst = 0.0f;
            for (int f = 0; f < 40; ++f)
            {
                s.play(700 + 37 * (f % 3));
                t.step(s.view, ask);
                REQUIRE(t.triggered());
                REQUIRE(t.begin() == 0);
                // The trigger's trace rises through zero at a tenth of the width; the other keeps its distance to it.
                const double turn = kPi2 * 110.0 / kRate, shift = trigger == 0 ? 0.0 : -1.0;
                for (int c = 0; c < 760; c += 7)
                {
                    const double n = (c - 76) * per;
                    worst = std::max(worst, std::abs(t.at(0, c).from -
                                                     static_cast<float>(0.5 * std::sin(turn * n + shift))));
                    worst = std::max(worst, std::abs(t.at(1, c).from -
                                                     static_cast<float>(0.25 * std::sin(turn * n + shift + 1.0))));
                }
                CHECK(t.peak() > 0.2f);
            }
            CHECK(worst < 2e-3f);
        }
}

TEST_CASE("snapshot.oscilloscope.trace: between its samples a high tone is round", "[snapshot][scope]")
{
    // 4 kHz is 11 samples a turn: straight lines between them would be 0.02 off.
    Signal s;
    s.a = [](double n) { return static_cast<float>(0.5 * std::sin(kPi2 * 4000.0 * n / kRate)); };
    ScopeTrace t;
    s.play(20000);
    t.step(s.view, {0.005, 760, -1});
    const double per = 0.005 * kRate / 760, left = t.triggerSample() - 76 * per;
    float worst = 0.0f;
    for (int c = 0; c < 760; ++c)
        worst = std::max(worst, std::abs(t.at(0, c).from - s.a(left + c * per)));
    CHECK(worst < 0.01f);
}

TEST_CASE("snapshot.oscilloscope: two tracks of neighbouring colours are told apart", "[snapshot][scope]")
{
    ScopeRig rig;
    auto& v = rig.signal.view;
    v.paired = true;
    v.traces[0].signal = v.traces[1].signal = MeterSignal::Track;
    REQUIRE(rig.shell->open("mixer.scope"));
    const auto inkOf = [&rig](std::string_view text)
    {
        for (const auto& c : rig.dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && rig.dl.textOf(c).substr(0, text.size()) == text)
                return c.argb & 0x00FFFFFFu;
        return 0u;
    };
    const auto show = [&](int first, int second)
    {
        v.traces[0].track = first;
        v.traces[1].track = second;
        rig.play(0.1);
    };
    const auto white = gui::theme::palette(rig.shell->state().skin).text1 & 0x00FFFFFFu;
    show(1, 11); // red and blue
    CHECK(inkOf("1  TRACK 1") != white);
    CHECK(inkOf("2  TRACK 11") != white);
    show(1, 2); // red and orange
    CHECK(inkOf("1  TRACK 1") != white);
    CHECK(inkOf("2  TRACK 2") == white);
}

TEST_CASE("snapshot.oscilloscope.trace: the picture moves on with the signal, a rise every frame", "[snapshot][scope]")
{
    // It stands on the newest rise that looks like the last picture: at most a turn behind the newest it could.
    for (const double rate : {44100.0, 48000.0})
        for (const double hz : {70.3, 997.0, 1234.567})
            for (const double seconds : {0.005, 0.02, 0.1})
            {
                CAPTURE(rate, hz, seconds);
                Signal s;
                s.view.rate = rate;
                s.a = [=](double n) { return static_cast<float>(0.5 * std::sin(kPi2 * hz * n / rate)); };
                ScopeTrace t;
                double behind = 0.0;
                for (int f = 0; f < 40; ++f)
                {
                    s.play(735);
                    t.step(s.view, {seconds, 750, 0});
                    if (f >= 2)
                        behind = std::max(behind, static_cast<double>(s.view.total) - 3 - 0.9 * seconds * rate -
                                                      t.triggerSample());
                }
                CHECK(behind < rate / hz + 1);
            }
}

TEST_CASE("snapshot.oscilloscope.trace: of the rises it takes the one that looks like the last picture",
          "[snapshot][scope]")
{
    // Two rises a period, of different height: the picture must not jump between them.
    Signal s;
    s.a = [](double n)
    {
        const double w = kPi2 * 70.0 * n / kRate;
        return static_cast<float>(0.4 * std::sin(w) + 0.45 * std::sin(2 * w + 0.9));
    };
    ScopeTrace t;
    s.play(20000);
    const ScopeTrace::Ask ask {0.02, 760, 0};
    t.step(s.view, ask);
    std::vector<float> first;
    for (int c = 0; c < 760; ++c)
        first.push_back(t.at(0, c).from);
    float worst = 0.0f;
    for (int f = 0; f < 120; ++f)
    {
        s.play(735);
        t.step(s.view, ask);
        for (int c = 0; c < 760; ++c)
            worst = std::max(worst, std::abs(t.at(0, c).from - first[static_cast<std::size_t>(c)]));
    }
    CHECK(worst < 0.01f);
}

TEST_CASE("snapshot.oscilloscope.trace: no peak is lost in a column, free or without a trigger", "[snapshot][scope]")
{
    Signal s;
    s.a = [](double n) { return static_cast<std::int64_t>(n) % 1000 == 500 ? 0.9f : 0.0f; }; // a click
    s.b = [](double) { return 0.0f; };
    ScopeTrace t;
    s.play(30000);
    t.step(s.view, {0.1, 760, 0}); // 5.8 samples a column
    int clicks = 0;
    for (int c = 0; c < 760; ++c)
        clicks += t.at(0, c).high == 0.9f ? 1 : 0;
    CHECK(clicks >= 4);
    CHECK(clicks <= 10); // at an edge it may be in two
    CHECK_FALSE(t.triggered()); // it never goes under zero
    t.step(s.view, {0.1, 760, 1});
    CHECK_FALSE(t.triggered()); // silence
    t.step(s.view, {0.02, 760, -1});
    CHECK_FALSE(t.triggered());
    CHECK(t.triggerSample() == Catch::Approx(30000 - 3 - 0.9 * 882));
}

TEST_CASE("snapshot.oscilloscope.trace: rolling, a column keeps what it holds and moves left whole", "[snapshot][scope]")
{
    Signal s;
    std::uint32_t seed = 3u;
    std::vector<float> noise(200000);
    for (auto& v : noise)
    {
        seed = seed * 1664525u + 1013904223u;
        v = static_cast<float>(seed >> 8) / 8388608.0f - 1.0f;
    }
    s.a = [&noise](double n) { return noise[static_cast<std::size_t>(n)]; };
    s.b = [&noise](double n) { return -noise[static_cast<std::size_t>(n)]; };
    const ScopeTrace::Ask ask {1.0, 760, 0};
    const double per = kRate / 760;
    ScopeTrace rolled;
    s.play(5000);
    rolled.step(s.view, ask);
    CHECK(rolled.rolling());
    CHECK(rolled.begin() > 600); // a tenth of a second so far
    for (int f = 0; f < 150; ++f)
    {
        s.play(735);
        rolled.step(s.view, ask);
        if (f % 10 != 0)
            continue;
        // As worked out from the samples themselves, from the last whole column back.
        auto last = static_cast<std::int64_t>(std::floor(static_cast<double>(s.view.total) / per));
        while (std::floor(static_cast<double>(last + 1) * per) >= static_cast<double>(s.view.total))
            --last;
        bool same = true;
        for (int c = rolled.begin(); c < 760; ++c)
        {
            const auto k = last - 759 + c;
            const auto from = static_cast<std::size_t>(std::floor(static_cast<double>(k) * per)),
                       to = static_cast<std::size_t>(std::floor(static_cast<double>(k + 1) * per));
            const auto [low, high] = std::minmax_element(noise.begin() + static_cast<std::ptrdiff_t>(from),
                                                         noise.begin() + static_cast<std::ptrdiff_t>(to) + 1);
            same = same && rolled.at(0, c).low == *low && rolled.at(0, c).high == *high &&
                   rolled.at(1, c).low == -*high && rolled.at(0, c).from == noise[from];
        }
        REQUIRE(same);
        // Worked out anew it is the same picture.
        ScopeTrace anew;
        anew.step(s.view, ask);
        REQUIRE(anew.begin() == rolled.begin());
        REQUIRE(anew.at(0, 700).high == rolled.at(0, 700).high);
    }
    CHECK(rolled.begin() == 0);
    // Another input: nothing of the old one.
    s.view.first = s.view.total;
    s.play(1000);
    rolled.step(s.view, ask);
    CHECK(rolled.begin() >= 740);
}

TEST_CASE("snapshot.oscilloscope: the readings stand at the edges", "[snapshot][scope]")
{
    ScopeRig rig;
    REQUIRE(rig.shell->open("mixer.scope"));
    rig.play(1.0);
    CHECK(rig.drewText("MAIN OUT \xC2\xB7 L"));
    CHECK(rig.drewText("MAIN OUT \xC2\xB7 R"));
    CHECK(rig.drewText("\xE2\x88\x92" "6.0"));
    CHECK(rig.drewText("\xE2\x88\x92" "12.0"));
    CHECK(rig.drewText("4 ms")); // 20 MS: 2 ms a division, every other one named
    CHECK(rig.drewText("16 ms"));
    CHECK(rig.drewText("+5 dB")); // AUTO: 0.5 to 85 % of the lane
    // Louder than that, AUTO turns it down: 0.95 to 85 % is −1 dB.
    rig.signal.a = [](double n) { return static_cast<float>(0.95 * std::sin(kPi2 * 110.0 * n / kRate)); };
    rig.play(1.0);
    CHECK(rig.drewText("\xE2\x88\x92" "1 dB"));
    rig.signal.a = [](double n) { return static_cast<float>(0.5 * std::sin(kPi2 * 110.0 * n / kRate)); };
    rig.play(1.0);
    for (const char* knob : {"INPUT 1", "INPUT 2", "OFF", "VIEW", "WAVE", "TIME", "20 MS", "GAIN", "AUTO", "TRIGGER"})
    {
        CAPTURE(knob);
        CHECK(rig.drewText(knob));
    }
    auto& v = rig.signal.view;
    v.paired = true;
    v.traces[1].signal = MeterSignal::Track;
    v.traces[1].track = 3;
    v.traces[0].side = v.traces[1].side = ScopeView::Side::Sum;
    rig.values.set("meter.scopeTime", 0, 7);
    rig.values.set("meter.scopeGain", 0, 3);
    rig.play(1.0);
    CHECK(rig.drewText("1  MAIN OUT"));
    CHECK(rig.drewText("2  TRACK 3"));
    CHECK(rig.drewText("ROLLING"));
    CHECK(rig.drewText("NOW"));
    CHECK(rig.drewText("\xE2\x88\x92" "800 ms"));
    CHECK(rig.drewText("+12 dB"));
    CHECK(rig.drewText("\xE2\x88\x92" "18")); // the line at half the lane
    v.held = true;
    rig.settle();
    CHECK(rig.drewText("HOLD"));
    CHECK_FALSE(rig.drewText("ROLLING"));
}

TEST_CASE("snapshot.oscilloscope: PHASE says how the two relate", "[snapshot][scope]")
{
    ScopeRig rig;
    REQUIRE(rig.shell->open("mixer.scope"));
    rig.values.set("meter.scopeView", 0, 2);
    auto& v = rig.signal.view;
    v.paired = true;
    v.traces[1].signal = MeterSignal::ExtIn;
    const auto show = [&](float correlation, float sum, float offset, bool inverted, float degrees)
    {
        v.correlated.fill(true);
        v.correlation.fill(correlation);
        v.sumValid = v.offsetValid = v.phaseValid = true;
        v.sumDb = sum;
        v.offsetMs = offset;
        v.inverted = inverted;
        v.phaseDegrees = degrees;
        v.phaseHz = 110.2f;
        rig.play(0.5);
    };
    show(0.9f, 2.8f, 1.36f, false, 53.8f);
    CHECK(rig.drewText("+0.90"));
    CHECK(rig.drewText("1.36 ms"));
    CHECK(rig.drewText("2 LATER"));
    CHECK(rig.drewText("+2.8 dB"));
    CHECK(rig.drewText("ADDS UP"));
    CHECK(rig.drewText("PHASE AT 110 Hz"));
    CHECK(rig.drewText("54\xC2\xB0"));
    CHECK(rig.drewText("2 BEHIND"));
    CHECK(rig.drewText("2  EXT IN 1-2 \xC2\xB7 R"));
    // Its knobs: no TIME and no TRIGGER, whose turns would do nothing.
    CHECK(rig.drewText("TRAIL"));
    CHECK(rig.drewText("CHANNEL"));
    CHECK_FALSE(rig.drewText("TIME"));
    CHECK_FALSE(rig.drewText("TRIGGER"));
    show(-0.8f, -6.0f, -0.5f, true, -90.0f);
    CHECK(rig.drewText("INVERTED, 2 EARLIER"));
    CHECK(rig.drewText("CANCELS"));
    CHECK(rig.drewText("90\xC2\xB0"));
    CHECK(rig.drewText("2 AHEAD"));
    show(0.1f, 0.2f, 0.0f, false, -179.8f);
    CHECK(rig.drewText("TOGETHER"));
    CHECK(rig.drewText("0.00 ms"));
    CHECK(rig.drewText("OPPOSITE"));
    show(0.1f, 0.2f, 0.0f, false, 0.2f);
    CHECK(rig.drewText("IN PHASE"));
    v.paired = false;
    show(0.1f, 0.2f, 0.3f, false, 12.0f);
    CHECK(rig.drewText("R BEHIND"));
    CHECK(rig.drewText("R LATER"));
    v.correlated.fill(false);
    v.sumValid = v.offsetValid = v.phaseValid = false;
    rig.play(0.5);
    CHECK_FALSE(rig.drewText("R BEHIND"));
    CHECK_FALSE(rig.drewText("R LATER"));
    CHECK_FALSE(rig.drewText("NEUTRAL"));
    CHECK(rig.drewText("PHASE"));
}

namespace
{
// The beam after `seconds` of the signal at 60 pictures a second, each trace brought to the circle.
struct Beam
{
    ScopeRing ring;
    float x = 1.0f, y = 1.0f;
    Beam() { ring.setup({0xFF000000u, 0xFF000000u, 0xFF0000FFu, false}, 1.0f); }
    void play(Signal& s, double seconds)
    {
        for (int f = 0; f < static_cast<int>(seconds * 60); ++f)
        {
            s.play(735);
            ring.take(s.view);
            ring.draw(s.view, {x, y}, 1.0f / 60, 0.5f);
        }
    }
    // How bright it is at (x, y), −1 … +1 across and up: the brightest of the pixels there.
    int at(double across, double up) const
    {
        const auto& im = ring.image();
        const double c = 0.5 * im.width;
        const int px = static_cast<int>(c + across * c), py = static_cast<int>(c - up * c);
        int most = 0;
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx)
                most = std::max(most, static_cast<int>(im.pixels[(py + dy) * im.stride + px + dx] & 255u));
        return most;
    }
};
std::function<float(double)> sine(double hz, double amp, double degrees)
{
    return [=](double n) { return static_cast<float>(amp * std::sin(kPi2 * (hz * n / kRate - degrees / 360.0))); };
}
} // namespace

TEST_CASE("snapshot.oscilloscope.ring: a line in phase, a ring at 90 degrees, the other line when opposite",
          "[snapshot][scope]")
{
    constexpr double k = 0.70710678;
    for (const double hz : {55.0, 440.0, 5000.0}) // 5 kHz is 9 samples a turn: a ring, not a nonagon
        for (const double degrees : {0.0, 90.0, -90.0, 180.0})
        {
            CAPTURE(hz, degrees);
            Signal s;
            s.a = sine(hz, 0.5, 0.0);
            s.b = sine(hz, 0.05, degrees); // ten times lower: its own gain
            Beam beam;
            beam.x = 1.6f;
            beam.y = 16.0f;
            beam.play(s, 0.6);
            const bool ring = std::abs(degrees) == 90.0;
            CHECK((beam.at(0.0, 0.0) > 150) == ! ring);
            CHECK((beam.at(0.8 * k, 0.8 * k) > 150) == (ring || degrees == 0.0));
            CHECK((beam.at(-0.8 * k, 0.8 * k) > 150) == (ring || degrees == 180.0));
            CHECK((beam.at(0.8, 0.0) > 150) == ring);
            CHECK((beam.at(0.0, -0.8) > 150) == ring);
            if (! ring)
                continue;
            // All the way round, and nowhere else.
            int dark = 0;
            for (int d = 0; d < 360; d += 5)
                dark += beam.at(0.8 * std::cos(d * kPi2 / 360), 0.8 * std::sin(d * kPi2 / 360)) < 120 ? 1 : 0;
            CHECK(dark == 0);
            int stray = 0;
            for (int d = 0; d < 360; d += 5)
                for (const double r : {0.70, 0.765, 0.835, 0.90}) // straight from sample to sample it would cut to 0.75
                    stray += beam.at(r * std::cos(d * kPi2 / 360), r * std::sin(d * kPi2 / 360)) > 40 ? 1 : 0;
            CHECK(stray == 0);
        }
}

TEST_CASE("snapshot.oscilloscope.ring: the first is across, the second up; silence burns no spot", "[snapshot][scope]")
{
    Signal s;
    s.b = [](double) { return 0.0f; };
    s.a = sine(110.0, 0.8, 0.0);
    Beam across;
    across.play(s, 0.5);
    CHECK(across.at(0.6, 0.0) > 150);
    CHECK(across.at(0.0, 0.6) < 40);
    std::swap(s.a, s.b);
    Beam up;
    s.view.first = s.view.total;
    up.play(s, 0.5);
    CHECK(up.at(0.0, 0.6) > 150);
    CHECK(up.at(0.6, 0.0) < 40);
    // A rise on the first goes right, on the second up.
    Beam corner;
    s.view.first = s.view.total;
    const double from = static_cast<double>(s.view.total);
    s.a = [from](double n) { return static_cast<float>(std::min((n - from) / 2000.0, 1.0) * 0.6); };
    s.b = s.a;
    corner.play(s, 0.1);
    CHECK(corner.at(0.3, 0.3) > 60);
    CHECK(corner.at(-0.3, -0.3) < 40);
    s.a = s.b = [](double) { return 0.0f; };
    Beam silent;
    s.view.first = s.view.total;
    silent.play(s, 0.5);
    CHECK_FALSE(silent.ring.glowing());
    // It dies away when nothing comes.
    for (int f = 0; f < 400; ++f)
        across.ring.draw(s.view, {1, 1}, 1.0f / 60, 0.5f);
    CHECK_FALSE(across.ring.glowing());
}

TEST_CASE("snapshot.oscilloscope: XY keeps the two channels in proportion with no grid or readings", "[snapshot][scope]")
{
    ScopeRig rig;
    rig.scale = 0.625f;
    REQUIRE(rig.shell->open("mixer.scope"));
    rig.values.set("meter.scopeView", 0, 3);
    rig.signal.a = sine(120, 0.8, 0);
    rig.signal.b = sine(120, 0.4, 90);
    rig.play(0.25);
    CHECK(rig.drewText("TRAIL"));
    CHECK(rig.drewText("80 MS"));
    CHECK_FALSE(rig.drewText("OFFSET"));
    bool found = false;
    for (const auto& cmd : rig.dl.commands())
    {
        if (cmd.op != gui::DrawCmd::Op::Image || ! cmd.image || cmd.image->width != 300)
            continue;
        const auto& im = *cmd.image;
        REQUIRE(im.height == im.width);
        const auto face = im.pixels[0];
        int w = 0, h = 0;
        for (int y = 0; y < im.height; ++y)
            for (int x = 0; x < im.width; ++x)
                if (im.pixels[y * im.stride + x] != face)
                {
                    w = std::max(w, std::abs(x - 150));
                    h = std::max(h, std::abs(y - 150));
                }
        CHECK(w > 125);
        CHECK(std::abs(w - 2 * h) <= 4);
        CHECK(im.pixels[150 * im.stride + 150] == face);
        found = true;
    }
    REQUIRE(found);
    rig.tap(600, 400);
    CHECK(rig.count("meter.holdScope") == 1);
}

TEST_CASE("snapshot.oscilloscope: XY flips the live beam and the held trail on each axis", "[snapshot][scope]")
{
    using hal::Control;
    using Kind = hal::ControlEvent::Kind;
    ScopeRig rig;
    rig.scale = 0.625f;
    REQUIRE(rig.shell->open("mixer.scope"));
    rig.values.set("meter.scopeView", 0, 3);
    rig.values.set("meter.scopeGain", 0, 1); // 0 dB
    // A moving stroke entirely above and to the right of centre.
    rig.signal.a = [](double n) { return static_cast<float>(0.5 + 0.2 * std::sin(0.01 * n)); };
    rig.signal.b = [](double n) { return static_cast<float>(0.3 + 0.1 * std::cos(0.03 * n)); };
    rig.play(0.25);
    CHECK(rig.drewText("FLIP X"));
    CHECK(rig.drewText("FLIP Y"));
    const auto pixels = [&](bool flipX, bool flipY) {
        std::vector<std::uint32_t> out;
        for (const auto& cmd : rig.dl.commands())
        {
            if (cmd.op != gui::DrawCmd::Op::Image || ! cmd.image || cmd.image->width != 300)
                continue;
            const auto& im = *cmd.image;
            for (int y = 0; y < im.height; ++y)
                for (int x = 0; x < im.width; ++x)
                {
                    const int i = flipX ? im.width - 1 - x : x, j = flipY ? im.height - 1 - y : y;
                    out.push_back(im.pixels[j * im.stride + i]);
                }
        }
        REQUIRE(out.size() == 300 * 300);
        return out;
    };
    const auto upright = [](const auto& image) {
        bool lit = false;
        for (int y = 0; y < 300; ++y)
            for (int x = 0; x < 300; ++x)
                if (image[static_cast<std::size_t>(y * 300 + x)] != image.front())
                {
                    if (x < 150 || y >= 150)
                        return false;
                    lit = true;
                }
        return lit;
    };
    const auto original = pixels(false, false);
    REQUIRE(upright(original));
    rig.signal.view.held = true;
    ++rig.signal.view.serial;
    rig.tap(1176, 582);
    CHECK(rig.values.get("meter.scopeFlipY", 0) == 1);
    CHECK(rig.drewText("HOLD"));
    CHECK((pixels(false, true) == original));
    rig.tap(1016, 582);
    CHECK((pixels(true, true) == original));
    CHECK(rig.count("meter.holdScope") == 0);

    rig.shell->dispatch({Kind::Press, Control::Shift, 1}, ++rig.now);
    rig.settle();
    rig.shell->dispatch({Kind::Turn, Control::Knob2, -1}, ++rig.now);
    rig.settle();
    CHECK((pixels(true, false) == original));
    rig.shell->dispatch({Kind::Turn, Control::Knob1, -1}, ++rig.now);
    rig.shell->dispatch({Kind::Release, Control::Shift, 0}, ++rig.now);
    rig.settle();
    CHECK((pixels(false, false) == original));

    rig.signal.view.held = false;
    rig.signal.view.first = rig.signal.view.total;
    rig.tap(1176, 582);
    rig.play(0.25);
    CHECK(upright(pixels(false, true)));
    rig.tap(1016, 582);
    rig.play(0.25);
    CHECK(upright(pixels(true, true)));
    rig.values.set("meter.scopeView", 0, 2);
    rig.play(0.25);
    CHECK_FALSE(rig.drewText("FLIP X"));
    CHECK_FALSE(rig.drewText("FLIP Y"));
}

TEST_CASE("snapshot.oscilloscope.ring: a 5 kHz PHASE ring keeps its radius", "[snapshot][scope]")
{
    Signal s;
    s.a = sine(5000.0, 0.8, 0.0);
    s.b = sine(5000.0, 0.8, 90.0);
    ScopeRing ring;
    ring.setup({0xFF000000u, 0xFF000000u, 0xFF0000FFu, false, false}, 1.0f);
    for (int f = 0; f < 20; ++f)
    {
        s.play(735);
        ring.take(s.view, 0.5f);
        ring.draw(s.view, {1.0f, 1.0f}, 1.0f / 60, 0.5f);
    }
    REQUIRE(ring.glowing());
    const auto& im = ring.image();
    const double c = 0.5 * static_cast<double>(im.width);
    const double target = 0.8 * c;
    int lit = 0, outside = 0;
    double sum = 0.0;
    for (int y = 0; y < im.height; ++y)
        for (int x = 0; x < im.width; ++x)
            if ((im.pixels[y * im.stride + x] & 255u) > 40u)
            {
                const double dx = x + 0.5 - c, dy = y + 0.5 - c, r = std::sqrt(dx * dx + dy * dy);
                ++lit;
                sum += r;
                if (std::abs(r - target) > 3.0)
                    ++outside;
            }
    CHECK(lit > 1800);
    CHECK(outside == 0);
    CHECK(static_cast<double>(sum / std::max(1, lit)) == Catch::Approx(target).margin(0.25));
}

TEST_CASE("snapshot.oscilloscope.ring: XY follows a 5 kHz ring round its radius, not chords across it",
          "[snapshot][scope]")
{
    for (const float scale : {0.625f, 1.0f})
    {
        CAPTURE(scale);
        Signal s;
        s.a = sine(5000.0, 0.8, 0.0);
        s.b = sine(5000.0, 0.8, 90.0);
        ScopeRing ring;
        ring.setup({0xFF000000u, 0xFF000000u, 0xFF0000FFu, false, true}, scale);
        for (int f = 0; f < 10; ++f)
        {
            s.play(735);
            ring.take(s.view, 0.08f);
            ring.draw(s.view, {1.0f, 1.0f}, 1.0f / 60, 0.08f);
        }
        REQUIRE(ring.glowing());
        const auto& im = ring.image();
        const double c = 0.5 * static_cast<double>(im.width - 1);
        const double target = 0.8 * (c - 0.5); // 0.8 at full scale inside the tent margin
        const auto face = im.pixels[0];
        int litPixels = 0, outside = 0, dark = 0;
        bool sectors[36] = {};
        double sum = 0.0;
        for (int y = 0; y < im.height; ++y)
            for (int x = 0; x < im.width; ++x)
                if ((im.pixels[y * im.stride + x] & 0xFFFFFFu) != (face & 0xFFFFFFu))
                {
                    const double dx = x - c, dy = y - c, r = std::sqrt(dx * dx + dy * dy);
                    ++litPixels;
                    sum += r;
                    if (std::abs(r - target) > 3.0) // straight chords would dip to 0.94 of the radius
                        ++outside;
                    double a = std::atan2(-dy, dx) / kPi2;
                    a -= std::floor(a);
                    sectors[std::min(35, static_cast<int>(a * 36.0))] = true;
                }
        for (const bool hit : sectors)
            dark += hit ? 0 : 1;
        CHECK(litPixels > 800);
        CHECK(outside == 0);
        CHECK(dark == 0);
        CHECK(static_cast<double>(sum / std::max(1, litPixels)) == Catch::Approx(target).margin(1.0));
    }
}

TEST_CASE("snapshot.oscilloscope.ring: XY keeps a 110 Hz ring round when tiny steps merge", "[snapshot][scope]")
{
    Signal s;
    s.a = sine(110.0, 0.8, 0.0);
    s.b = sine(110.0, 0.8, 90.0);
    ScopeRing ring;
    ring.setup({0xFF000000u, 0xFF000000u, 0xFF0000FFu, false, true}, 0.625f);
    for (int f = 0; f < 10; ++f)
    {
        s.play(735);
        ring.take(s.view, 0.08f);
        ring.draw(s.view, {1.0f, 1.0f}, 1.0f / 60, 0.08f);
    }
    REQUIRE(ring.glowing());
    const auto& im = ring.image();
    const double c = 0.5 * static_cast<double>(im.width - 1);
    const double target = 0.8 * (c - 0.5);
    const auto face = im.pixels[0];
    int litPixels = 0, outside = 0;
    double sum = 0.0;
    for (int y = 0; y < im.height; ++y)
        for (int x = 0; x < im.width; ++x)
            if ((im.pixels[y * im.stride + x] & 0xFFFFFFu) != (face & 0xFFFFFFu))
            {
                const double dx = x - c, dy = y - c, r = std::sqrt(dx * dx + dy * dy);
                ++litPixels;
                sum += r;
                if (std::abs(r - target) > 2.5)
                    ++outside;
            }
    CHECK(litPixels > 1000);
    CHECK(outside == 0);
    CHECK(static_cast<double>(sum / std::max(1, litPixels)) == Catch::Approx(target).margin(0.5));
}

TEST_CASE("snapshot.oscilloscope.ring: XY keeps a square's corners sharp and its edges straight", "[snapshot][scope]")
{
    constexpr int period = 400;
    Signal s;
    s.a = [](double n) {
        const int k = static_cast<int>(n) % period;
        return static_cast<float>(k < 200 ? 0.8 : -0.8);
    };
    s.b = [](double n) {
        const int k = static_cast<int>(n) % period;
        return static_cast<float>(k < 100 || k >= 300 ? 0.8 : -0.8);
    };
    ScopeRing ring;
    ring.setup({0xFF000000u, 0xFF000000u, 0xFF0000FFu, false, true}, 0.625f);
    for (int f = 0; f < 10; ++f)
    {
        s.play(735);
        ring.take(s.view, 0.08f);
        ring.draw(s.view, {1.0f, 1.0f}, 1.0f / 60, 0.08f);
    }
    REQUIRE(ring.glowing());
    const auto& im = ring.image();
    const float c = 0.5f * static_cast<float>(im.width - 1);
    const float target = 0.8f * (c - 0.5f);
    const auto face = im.pixels[0];
    int outside = 0;
    bool edges[4] = {};
    for (int y = 0; y < im.height; ++y)
        for (int x = 0; x < im.width; ++x)
            if ((im.pixels[y * im.stride + x] & 0xFFFFFFu) != (face & 0xFFFFFFu))
            {
                const float dx = std::abs(static_cast<float>(x) - c), dy = std::abs(static_cast<float>(y) - c);
                if (dx > target + 3.0f || dy > target + 3.0f)
                    ++outside;
                edges[0] = edges[0] || (std::abs(static_cast<float>(x) - (c + target)) <= 2.0f && dy < target - 4.0f);
                edges[1] = edges[1] || (std::abs(static_cast<float>(x) - (c - target)) <= 2.0f && dy < target - 4.0f);
                edges[2] = edges[2] || (std::abs(static_cast<float>(y) - (c + target)) <= 2.0f && dx < target - 4.0f);
                edges[3] = edges[3] || (std::abs(static_cast<float>(y) - (c - target)) <= 2.0f && dx < target - 4.0f);
            }
    CHECK(outside == 0);
    CHECK(edges[0]);
    CHECK(edges[1]);
    CHECK(edges[2]);
    CHECK(edges[3]);
    CHECK(im.pixels[static_cast<int>(c) * im.stride + static_cast<int>(c)] == face);
}

TEST_CASE("snapshot.oscilloscope: 1 FRAME clears the last frame before the next is drawn", "[snapshot][scope]")
{
    const auto imageOf = [](const ScopeRig& r) -> const gui::Image* {
        for (const auto& cmd : r.dl.commands())
            if (cmd.op == gui::DrawCmd::Op::Image && cmd.image && cmd.image->width == 300)
                return cmd.image;
        return nullptr;
    };
    // Two frames of a horizontal line in XY (0.4 up) at 0 dB: the first reaches 0.8 across, the second only 0.2.
    const auto run = [&imageOf](double firstFps, double secondFps, float trail) {
        ScopeRig rig;
        rig.scale = 0.625f;
        REQUIRE(rig.shell->open("mixer.scope"));
        rig.values.set("meter.scopeView", 0, 3);
        rig.values.set("meter.scopeGain", 0, 1); // 0 dB
        rig.values.set("meter.scopeTrail", 0, trail);
        rig.settle();
        const int firstSamples = static_cast<int>(std::lround(kRate / firstFps));
        const int secondSamples = static_cast<int>(std::lround(kRate / secondFps));
        rig.signal.a = [firstSamples, secondSamples](double n) {
            const double amp = n < firstSamples ? 0.8 : 0.2;
            const double period = n < firstSamples ? firstSamples : secondSamples;
            const double at = n < firstSamples ? n : n - firstSamples;
            return static_cast<float>(amp * std::sin(kPi2 * at / period));
        };
        rig.signal.b = [](double) { return 0.4f; };
        const auto step = [&](double fps, int samples) {
            rig.signal.play(samples);
            rig.now += 1000.0 / fps;
            rig.dl.clear();
            rig.shell->frame(rig.dl, rig.now, rig.scale);
        };
        step(firstFps, firstSamples);
        CHECK(rig.drewText(trail == 0.0f ? "1 FRAME" : "80 MS"));
        const auto* first = imageOf(rig);
        REQUIRE(first != nullptr);
        const auto face = first->pixels[0];
        const auto lit = [face](const gui::Image* im, int x, int y) {
            return (im->pixels[y * im->stride + x] & 0xFFFFFFu) != (face & 0xFFFFFFu);
        };
        const auto litAny = [&lit](const gui::Image* im, int from, int to) {
            for (int y = 88; y <= 91; ++y)
                for (int x = from; x <= to; ++x)
                    if (lit(im, x, y))
                        return true;
            return false;
        };
        CHECK(litAny(first, 220, 250)); // the 0.8 stroke is out there
        step(secondFps, secondSamples);
        const auto* second = imageOf(rig);
        REQUIRE(second != nullptr);
        CHECK(litAny(second, 150, 170)); // the 0.2 stroke is drawn
        return litAny(second, 220, 250); // the 0.8 stroke is still lit?
    };
    for (const double fps : {59.5, 60.0, 120.0})
    {
        CAPTURE(fps);
        CHECK_FALSE(run(fps, fps, 0)); // 1 FRAME, one display refresh
    }
    // A display rate change between frames: 1 FRAME follows the new interval, 80 ms does not clear in one.
    CHECK_FALSE(run(60.0, 120.0, 0));
    CHECK_FALSE(run(120.0, 60.0, 0));
    CHECK(run(60.0, 60.0, 3)); // 80 ms keeps the previous frame
}

TEST_CASE("snapshot.oscilloscope.glow: a plain ground renders the same as per-pixel ground", "[snapshot][scope]")
{
    gui::screens::GlowPicture plain, checked;
    plain.resize(40, true);
    checked.resize(40, true);
    constexpr std::uint32_t face = 0xFF102030u, beam = 0xFF51CFE3u;
    for (int y = 0; y < 40; ++y)
        for (int x = 0; x < 40; ++x)
            plain.ground(x, y) = checked.ground(x, y) = face;
    plain.settle(false, face, beam, true);
    checked.settle(false, face, beam, false);
    for (auto* p : {&plain, &checked})
    {
        p->strokeLine(4.5f, 6.5f, 35.5f, 28.5f);
        p->strokeLine(12.25f, 30.75f, 20.25f, 8.25f);
        p->render();
    }
    REQUIRE(plain.glowing());
    for (int i = 0; i < 40 * 40; ++i)
        CHECK(plain.image().pixels[i] == checked.image().pixels[i]);
}

TEST_CASE("snapshot.oscilloscope.glow: strokeLine covers a diagonal's columns and clips to the panel",
          "[snapshot][scope]")
{
    gui::screens::GlowPicture p;
    p.resize(64, true);
    for (int y = 0; y < 64; ++y)
        for (int x = 0; x < 64; ++x)
            p.ground(x, y) = 0xFF000000u;
    p.settle(false, 0xFF000000u, 0xFF0000FFu, true);
    p.strokeLine(4.5f, 6.5f, 60.5f, 40.5f);
    p.render();
    int gaps = 0;
    for (int x = 5; x <= 60; ++x)
    {
        int most = 0;
        for (int y = 0; y < 64; ++y)
            most = std::max(most, static_cast<int>(p.image().pixels[y * p.image().stride + x] & 255u));
        gaps += most < 150 ? 1 : 0;
    }
    CHECK(gaps == 0);
    p.clear();
    p.strokeLine(-80.0f, -20.0f, 140.0f, 90.0f); // clipped, stays inside the panel
    p.strokeLine(std::numeric_limits<float>::quiet_NaN(), 0.0f, 10.0f, 10.0f);
    p.render();
    CHECK(p.glowing());
}

TEST_CASE("snapshot.oscilloscope.glow: a one-frame trail clears saturated light at 120 Hz", "[snapshot][scope]")
{
    gui::screens::GlowPicture p;
    p.resize(20);
    for (int y = 0; y < 20; ++y)
        for (int x = 0; x < 20; ++x)
        {
            p.ground(x, y) = 0xFF000000u;
            p.ink(x, y) = 0xFFFFFFFFu;
        }
    p.settle(false);
    p.add(10.0f, 10.0f, 65535.0f);
    p.render();
    REQUIRE(p.glowing());
    // The fade floor must not clamp a 120 Hz frame period (8.3 ms) to a longer trail: 1/256 leaves no display level.
    p.fade(1.0f / 120.0f * 5.545177f, 1.0f / 120.0f);
    p.render();
    CHECK_FALSE(p.glowing());
    CHECK(p.image().pixels[10 * p.image().stride + 10] == 0xFF000000u);
}

TEST_CASE("snapshot.oscilloscope.ring: a one-frame window keeps samples from a full audio-block burst", "[snapshot][scope]")
{
    // 59.5 Hz: one frame gets 11 or 12 blocks of 64 samples. A spike in the oldest part of a 12-block burst
    // must still be drawn, not skipped by the trail window.
    constexpr int capacity = 2048;
    std::array<float, capacity> x {}, y {};
    ScopeView v;
    v.capacity = capacity;
    v.rate = 44100.0;
    v.traces[0].samples = x.data();
    v.traces[1].samples = y.data();
    ScopeRing ring;
    ring.setup({0xFF000000u, 0xFF000000u, 0xFF0000FFu, false, true}, 0.625f);
    constexpr float trail = 1.0f / 59.5f;
    v.total = 704; // 11 blocks
    ring.take(v, trail);
    ring.draw(v, {1.0f, 1.0f}, trail, trail);
    x[710] = 1.0f; // the 27th sample of the next frame's burst
    v.total += 768; // 12 blocks
    ring.take(v, trail);
    ring.draw(v, {1.0f, 1.0f}, trail, trail);
    CHECK(ring.glowing());
}

TEST_CASE("snapshot.oscilloscope: sharp strokes do not thicken and clear within TRAIL", "[snapshot][scope]")
{
    for (bool xy : {false, true})
    {
        Signal s;
        s.a = sine(120, 0.8, 0);
        s.b = [](double) { return 0.25f; };
        ScopeRing ring;
        ring.setup({0xFF000000u, 0xFF000000u, 0xFF0000FFu, false, xy}, 0.625f);
        for (int i = 0; i < 10; ++i)
        {
            s.play(735);
            ring.take(s.view, 0.08f);
            ring.draw(s.view, {1, 1}, 1.0f / 60, 0.08f);
        }
        REQUIRE(ring.glowing());
        const auto& im = ring.image();
        int rows = 0;
        for (int y = 0; y < im.height; ++y)
            if (im.pixels[y * im.stride + im.width / 2] & 255u)
                ++rows;
        CHECK(rows >= 1);
        CHECK(rows <= 2);
        ring.draw(s.view, {1, 1}, 0.081f, 0.08f);
        CHECK_FALSE(ring.glowing());
        ring.clear();
        ring.take(s.view, 0.02f);
        CHECK(ring.fresh()); // changing views on HOLD can draw the held samples again
    }
}

TEST_CASE("snapshot.oscilloscope.glow: light shows on every pixel it falls on, and only there", "[snapshot][scope]")
{
    gui::screens::GlowPicture p;
    p.resize(20); // two tiles and a half
    for (int y = 0; y < 20; ++y)
        for (int x = 0; x < 20; ++x)
        {
            p.ground(x, y) = 0xFF000000u;
            p.ink(x, y) = 0xFFFFFFFFu;
        }
    p.settle(false);
    const auto lit = [&p](int x, int y) { return (p.image().pixels[y * p.image().stride + x] & 255u) != 0; };
    int wrong = 0;
    for (int y = 0; y < 19; ++y)
        for (int x = 0; x < 19; ++x)
        {
            p.clear();
            p.add(static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f, 20000.0f);
            p.render();
            for (int py = 0; py < 20; ++py)
                for (int px = 0; px < 20; ++px)
                    wrong += lit(px, py) != (px - x >= 0 && px - x < 2 && py - y >= 0 && py - y < 2) ? 1 : 0;
        }
    CHECK(wrong == 0);
    CHECK(p.glowing());
    for (int i = 0; i < 200; ++i) // it dies away to the ground
    {
        p.fade(1.0f / 60, 0.2f);
        p.render();
    }
    CHECK_FALSE(p.glowing());
    CHECK_FALSE(lit(18, 18));
    p.add(19.5f, 3.0f, 20000.0f); // beside the picture: nothing
    p.add(-0.5f, 3.0f, 20000.0f);
    p.render();
    CHECK_FALSE(p.glowing());
}

TEST_CASE("snapshot.oscilloscope.ring: AUTO brings both to the circle, and they are drawn once", "[snapshot][scope]")
{
    // Taken at any rate of pictures, the samples are each drawn once: the same light.
    const auto lightOf = [](int samples)
    {
        Signal s;
        s.a = sine(110.0, 0.6, 0.0); // (a faster one at once would be more dots than a picture draws)
        s.b = sine(110.0, 0.6, 90.0);
        ScopeRing ring;
        ring.setup({0xFF000000u, 0xFF000000u, 0xFF0000FFu, false}, 1.0f);
        ScopeRing::Peaks most;
        for (int n = 0; n < 1260; n += samples)
        {
            s.play(samples);
            const auto p = ring.take(s.view);
            most = {std::max(most.x, p.x), std::max(most.y, p.y)};
            ring.draw(s.view, {1, 1}, 0.0f, 0.5f); // nothing dies away
        }
        CHECK(most.x == Catch::Approx(0.6f).margin(0.002f));
        CHECK(most.y == Catch::Approx(0.6f).margin(0.002f));
        std::uint64_t sum = 0;
        const auto& im = ring.image();
        for (int i = 0; i < im.width * im.height; ++i)
            sum += im.pixels[i] & 255u;
        return static_cast<double>(sum);
    };
    const double whole = lightOf(1260);
    CHECK(whole > 1000.0);
    CHECK(lightOf(60) == Catch::Approx(whole).epsilon(0.01));
    CHECK(lightOf(7) == Catch::Approx(whole).epsilon(0.02)); // 180 pictures round down a little each
}

TEST_CASE("snapshot.oscilloscope: the page in every skin, in every view, and empty", "[snapshot][scope]")
{
    using gui::theme::Skin;
    const std::pair<Skin, std::string_view> skins[] = {
        {Skin::Dark, "dark"}, {Skin::Light, "light"}, {Skin::DriftOS, "driftos"}, {Skin::Classic, "classic"},
        {Skin::Noir, "noir"}};
    for (const auto& [skin, name] : skins)
        for (const int mode : {0, 1, 2, 3})
        {
            CAPTURE(name, mode);
            ScopeRig rig;
            rig.shell->state().skin = skin;
            rig.scale = 0.625f;
            auto& s = rig.signal;
            const auto kick = [](double n)
            {
                const double t = std::fmod(n / kRate, 0.5);
                const double turns = 46 * t + 5 * (1 - std::exp(-t / 0.03));
                return static_cast<float>(0.8 * std::exp(-t / 0.12) * std::sin(kPi2 * turns));
            };
            const auto bass = [](double n)
            {
                const double w = kPi2 * 55.0 * n / kRate;
                return static_cast<float>(0.32 * std::sin(w) + 0.14 * std::sin(2 * w + 0.4) + 0.08 * std::sin(3 * w));
            };
            s.a = bass;
            s.b = [=](double n) { return 0.6f * kick(n) + 0.5f * bass(n - 90); };
            s.view.paired = true;
            s.view.traces[0].signal = s.view.traces[1].signal = MeterSignal::Track;
            s.view.traces[0].track = 2;
            s.view.traces[1].track = 11;
            s.view.traces[0].side = s.view.traces[1].side = ScopeView::Side::Sum;
            REQUIRE(rig.shell->open("mixer.scope"));
            rig.values.set("meter.scope1", 0, 3.0f); // TRACK 2
            rig.values.set("meter.scope2", 0, 13.0f); // TRACK 11; this menu starts with OFF
            rig.values.set("meter.scopeView", 0, static_cast<float>(mode));
            rig.values.set("meter.scopeTime", 0, mode == 1 ? 6.0f : 3.0f);
            s.view.sumValid = s.view.offsetValid = true;
            s.view.sumDb = 1.6f;
            s.view.offsetMs = 2.04f;
            s.view.phaseValid = true;
            s.view.phaseDegrees = 40.4f;
            s.view.phaseHz = 55.0f;
            if (mode == 2) // what it is for: two tones of one frequency, nearly a quarter turn apart
            {
                s.a = sine(55.0, 0.5, 0.0);
                s.b = [=](double n) { return 0.2f * (sine(55.0, 1.0, 75.0)(n) + sine(110.0, 0.12, 0.0)(n)); };
                s.view.phaseDegrees = 75.0f;
                s.view.offsetMs = 1000.0f * 75.0f / (360.0f * 55.0f);
            }
            if (mode == 3)
            {
                s.a = sine(180.0, 0.75, 0);
                s.b = sine(240.0, 0.5, 45);
            }
            for (int f = 0; f < 90; ++f)
            {
                s.view.correlation = {0.62f, 0.81f, 0.34f, -0.27f, 0.05f};
                s.view.correlated = {true, true, true, true, false};
                s.play(735);
                rig.now += 1000.0 / 60;
                rig.dl.clear();
                rig.shell->frame(rig.dl, rig.now, rig.scale);
            }
            CHECK(rig.dl.commands().size() < 6000);
            snapshot::writePpm(snapshot::render(rig.dl, 800, 480), std::string(APP_ARTIFACT_DIR) + "/oscilloscope-" +
                                                                       std::string(name) + "-" + std::to_string(mode) +
                                                                       ".ppm");
            rig.views[std::string(gui::screens::kScopeView)] = nullptr; // no engine
            rig.settle();
            CHECK(rig.drewText("OSCILLOSCOPE"));
        }
}

TEST_CASE("snapshot.oscilloscope.trace: rolling peak survives wraps, dropouts and a new take", "[snapshot][scope]")
{
    Signal s;
    s.a = [](double n) { return n == 4500.0 ? -1.25f : 0.125f; };
    s.b = [](double n) { return n == 8500.0 ? 0.875f : 0.25f; };
    ScopeTrace trace;
    const auto compare = [&](int frames, double seconds, int columns) {
        s.play(frames);
        trace.step(s.view, {seconds, columns, -1});
        float peak = 0.0f;
        for (int c = trace.begin(); c < trace.end(); ++c)
            for (int t = 0; t < ScopeView::kTraces; ++t)
                peak = std::max({peak, trace.at(t, c).high, -trace.at(t, c).low});
        REQUIRE(trace.peak() == peak);
    };
    compare(10000, 0.2, 400);
    CHECK(trace.peak() == 1.25f);
    compare(4000, 0.2, 400);
    CHECK(trace.peak() == 0.875f);
    compare(0, 0.2, 400);
    compare(5500, 0.2, 400);
    CHECK(trace.peak() == 0.25f);
    compare(0, 0.5, 760);
    CHECK(trace.peak() == 1.25f);
    s.view.first = s.view.total;
    compare(0, 0.5, 760);
    compare(400, 0.5, 760);
    compare(80000, 0.5, 760);
    CHECK(trace.peak() == 0.25f);
}

TEST_CASE("snapshot.oscilloscope.glow: uniform beam matches per-pixel ink through fades and theme changes",
          "[snapshot][scope]")
{
    gui::screens::GlowPicture beam, reference;
    constexpr int side = 37;
    beam.resize(side, true);
    reference.resize(side);
    for (bool light : {false, true})
    {
        const auto face = light ? 0xFFE7E8EDu : 0xFF112233u;
        const auto ink = light ? 0xFF327276u : 0xFF51CFE3u;
        for (int y = 0; y < side; ++y)
            for (int x = 0; x < side; ++x)
            {
                beam.ground(x, y) = reference.ground(x, y) = x == y ? 0xFF898989u : face;
                reference.ink(x, y) = ink;
            }
        beam.settle(light, face, ink);
        reference.settle(light);
        for (int frame = 0; frame < 35; ++frame)
        {
            for (auto* p : {&beam, &reference})
            {
                p->fade(1.0f / 30, 0.15f);
                if (frame == 0)
                    for (int g = 0; g < 256; ++g)
                        p->add(static_cast<float>(g % 16), static_cast<float>(g / 16), static_cast<float>(g * 256));
                if (frame < 4)
                    p->add(31.5f, 31.75f, 38000.0f);
                p->render();
            }
            REQUIRE(beam.glowing() == reference.glowing());
            REQUIRE(std::equal(beam.image().pixels, beam.image().pixels + side * side, reference.image().pixels));
        }
    }
}

TEST_CASE("snapshot.oscilloscope.ring: peaks stop at the last fresh sample across a wrap", "[snapshot][scope]")
{
    constexpr int capacity = 32;
    std::array<float, capacity> x {}, y {};
    ScopeView view;
    view.capacity = capacity;
    view.traces[0].samples = x.data();
    view.traces[1].samples = y.data();
    for (int start = 0; start < capacity; ++start)
        for (int n = 1; n <= 13; ++n)
        {
            ScopeRing ring;
            view.first = (std::uint64_t {1} << 32) + static_cast<std::uint64_t>(start) - 1;
            view.total = view.first + static_cast<std::uint64_t>(n) + 3;
            x.fill(2.0f); // interpolation neighbours and old samples must not affect AUTO
            y.fill(2.0f);
            for (int i = 0; i < n; ++i)
            {
                const auto at = static_cast<std::size_t>((start + i) % capacity);
                x[at] = i == 0 ? -0.5f : 0.0f;
                y[at] = i == n - 1 ? 0.75f : 0.0f;
            }
            if (n >= 8)
                x[static_cast<std::size_t>((start + 4) % capacity)] = std::numeric_limits<float>::quiet_NaN();
            const auto peaks = ring.take(view);
            CHECK(peaks.x == 0.5f);
            CHECK(peaks.y == 0.75f);
        }
}
