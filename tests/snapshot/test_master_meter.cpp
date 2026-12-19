// MASTER METER (mixer.meter): a touch on MIXER's MASTER meter opens it; the page draws a measured view in every skin
// (written as <artifacts>/master-meter-<skin>.ppm for a person to look at), keeps the engine measuring with
// meter.keepAlive, and its keys send their commands.
#include "gui/popups/InputSourcesView.h"
#include "gui/screens/mixer/MasterMeterGraph.h"
#include "gui/screens/mixer/MasterMeterMotion.h"
#include "gui/screens/mixer/MasterMeterRamp.h"
#include "snapshot/MasterMeterRig.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

using meterrig::Rig;
using gui::screens::MasterMeterView;

TEST_CASE("snapshot.master_meter: a touch on MIXER's MASTER meter opens MASTER METER", "[snapshot][meter]")
{
    Rig rig;
    REQUIRE(rig.shell->open("mixer"));
    rig.settle();
    rig.tap(1235, 400); // the MASTER bus meter
    CHECK(rig.shell->current().id == "mixer.meter");
    rig.settle();
    CHECK(rig.count("meter.keepAlive") > 0);
    CHECK(rig.drewText("\xE2\x88\x92" "0.2 LU  ON TARGET"));
    CHECK(rig.drewText("\xE2\x88\x92" "14.2"));
    CHECK(rig.drewText("ANALOG"));
    CHECK(rig.drewText("\xE2\x88\x92" "1.8 dB")); // what the analog filter does
    CHECK(rig.drewText("STAGE"));
    CHECK(rig.drewText("0.0 dB")); // what MAIN OUT's stage does
    CHECK(rig.drewText("HEADROOM 0.3 dB"));
}

TEST_CASE("snapshot.master_meter: a touch beside it (SEND, a strip) does not", "[snapshot][meter]")
{
    Rig rig;
    REQUIRE(rig.shell->open("mixer"));
    rig.settle();
    rig.tap(1165, 400); // the SEND bus meter
    CHECK(rig.shell->current().id == "mixer");
}

TEST_CASE("snapshot.master_meter: the keys send their commands", "[snapshot][meter]")
{
    Rig rig;
    REQUIRE(rig.shell->open("mixer.meter"));
    rig.settle();
    rig.tap(1075, 610); // RESET
    CHECK(rig.count("meter.reset") == 1);
    rig.tap(1205, 610); // PAUSE
    CHECK(rig.count("meter.pause") == 1);
    rig.tap(800, 400); // the graph: nothing
    CHECK(rig.count("meter.reset") == 1);
    CHECK(rig.count("meter.pause") == 1);
}

TEST_CASE("snapshot.master_meter: the knobs set TARGET, TP CEILING and RANGE on the page", "[snapshot][meter]")
{
    Rig rig;
    REQUIRE(rig.shell->open("mixer.meter"));
    rig.settle();
    CHECK(rig.drewText("TARGET \xE2\x88\x92" "14"));
    CHECK(rig.drewText("TP CEILING"));
    CHECK(rig.drewText("\xE2\x88\x92" "1.0 dBTP"));
    CHECK_FALSE(rig.drewText("\xE2\x88\x92" "21")); // RANGE 60 dB: a label every 6 dB
    rig.values.set("meter.target", 0, -23);
    rig.values.set("meter.ceiling", 0, -20); // tenths: −2.0 dBTP
    rig.values.set("meter.range", 0, 3);     // 24 dB: a label every 3 dB
    rig.settle();
    CHECK(rig.drewText("TARGET \xE2\x88\x92" "23"));
    CHECK(rig.drewText("+8.8 LU  ABOVE TARGET"));
    CHECK(rig.drewText("OVER BY 0.7 dB"));
    CHECK(rig.drewText("\xE2\x88\x92" "21"));
    CHECK(rig.drewText("\xE2\x88\x92" "23")); // the graph's TARGET line label
}

namespace
{
// OUTPUT's and PRE FILTER's left RMS bars and OUTPUT's left peak bar on RANGE 60 dB's scale: +3 dB at y 320, -60 dB at
// y 568.
constexpr int kPreL = 100, kOutL = 516, kOutPeakL = 494;
int barY(float db)
{
    return static_cast<int>(std::lround(568.0f - (db + 60.0f) / 63.0f * 248.0f));
}
std::array<int, 3> pixel(const snapshot::Image& im, int x, int y)
{
    const auto c = im.px[static_cast<std::size_t>(y * im.w + x)];
    return {static_cast<int>(c >> 16 & 255u), static_cast<int>(c >> 8 & 255u), static_cast<int>(c & 255u)};
}
bool green(std::array<int, 3> c) { return c[1] > c[0] + 60 && c[1] > c[2] + 40; }
bool yellow(std::array<int, 3> c) { return std::abs(c[0] - c[1]) < 50 && c[0] > c[2] + 60 && c[1] > c[2] + 60; }
bool red(std::array<int, 3> c) { return c[0] > c[1] + 140 && c[0] > c[2] + 140; }
int step(std::array<int, 3> a, std::array<int, 3> b)
{
    return std::max({std::abs(a[0] - b[0]), std::abs(a[1] - b[1]), std::abs(a[2] - b[2])});
}
} // namespace

TEST_CASE("snapshot.master_meter: the bars run green, yellow, red, red from TP CEILING", "[snapshot][meter]")
{
    Rig rig;
    rig.shell->state().skin = gui::theme::Skin::Classic;
    REQUIRE(rig.shell->open("mixer.meter"));
    for (auto& tap : rig.view.taps) // a full bar: the whole gradient
        for (int c = 0; c < 2; ++c)
            tap.peakDb[c] = tap.rmsDb[c] = tap.holdDb[c] = 3.0f;
    auto im = snapshot::render(rig.settle());
    CHECK(green(pixel(im, kPreL, barY(-40))));
    CHECK(green(pixel(im, kPreL, barY(-22))));
    CHECK(yellow(pixel(im, kPreL, barY(-8.3f))));
    CHECK_FALSE(red(pixel(im, kPreL, barY(-4.5f))));
    CHECK(red(pixel(im, kPreL, barY(-0.7f))));
    rig.values.set("meter.ceiling", 0, -60); // -6.0 dBTP: red from there, yellow 7 dB under it
    im = snapshot::render(rig.settle());
    CHECK(red(pixel(im, kPreL, barY(-4.5f))));
    CHECK(yellow(pixel(im, kPreL, barY(-13.3f))));
    CHECK(green(pixel(im, kPreL, barY(-40))));
}

TEST_CASE("snapshot.master_meter: a bar is one gradient, the scale see-through over it", "[snapshot][meter]")
{
    using gui::theme::Skin;
    for (const auto skin : {Skin::Dark, Skin::Light, Skin::DriftOS, Skin::Classic, Skin::Noir})
    {
        Rig rig;
        rig.shell->state().skin = skin;
        REQUIRE(rig.shell->open("mixer.meter"));
        for (auto& tap : rig.view.taps)
            for (int c = 0; c < 2; ++c)
                tap.peakDb[c] = tap.rmsDb[c] = tap.holdDb[c] = 3.0f;
        const auto im = snapshot::render(rig.settle());
        for (const int x : {kOutL, kOutPeakL})
        {
            // Down the bar no row differs from the next by a step of colour, but at the scale's labelled lines (every
            // 12 dB), and there the bar shows through: the line is nearer to the bar's colour than to the panel's.
            int largest = 0, largestY = 0, lines = 0;
            for (int y = 324; y < 564; ++y)
            {
                const auto a = pixel(im, x, y), b = pixel(im, x, y + 1), c = pixel(im, x, y + 2);
                if (step(a, b) > 6 && step(a, c) < step(a, b)) // one row unlike both its neighbours: a line
                {
                    ++lines;
                    CHECK(step(a, b) < step(a, pixel(im, 20, y)) / 2);
                    ++y;
                }
                else if (step(a, b) > largest)
                {
                    largest = step(a, b);
                    largestY = y;
                }
            }
            CAPTURE(static_cast<int>(skin), x, largestY, lines);
            CHECK(largest <= 16);
            CHECK(lines == 5);
        }
    }
}

TEST_CASE("snapshot.master_meter: peak and RMS each have a bar; an empty lane has no colour", "[snapshot][meter]")
{
    Rig rig;
    rig.shell->state().skin = gui::theme::Skin::Classic;
    REQUIRE(rig.shell->open("mixer.meter"));
    for (int c = 0; c < 2; ++c)
    {
        auto& tap = rig.view.taps[2];
        tap.peakDb[c] = -6.0f;
        tap.holdDb[c] = -3.0f;
        tap.rmsDb[c] = -18.0f;
    }
    const auto im = snapshot::render(rig.settle());
    const auto grey = [](std::array<int, 3> c) { return *std::max_element(c.begin(), c.end()) < 60; };
    CHECK(yellow(pixel(im, kOutPeakL, barY(-8.3f)))); // the peak's bar, up to -6
    CHECK(grey(pixel(im, kOutL, barY(-8.3f))));       // RMS's stands at -18
    CHECK(green(pixel(im, kOutL, barY(-22))));
    CHECK(grey(pixel(im, kOutL, barY(-16.5f))));
    CHECK(grey(pixel(im, kOutPeakL, barY(-5.2f))));
    CHECK_FALSE(grey(pixel(im, kOutPeakL, barY(-3.0f)))); // the held peak
    CHECK(grey(pixel(im, kOutL, barY(-3.0f))));
    CHECK(red(pixel(im, kOutPeakL, barY(-1.0f) - 1))); // TP CEILING: the row above its middle
    CHECK(grey(pixel(im, kOutPeakL, barY(1.5f))));
}

TEST_CASE("snapshot.master_meter.graph: the average line is the mean of the 3 s around each moment",
          "[snapshot][meter]")
{
    using gui::screens::MasterMeterGraph;
    Rig rig;
    rig.history(Rig::loop(300));
    MasterMeterGraph g;
    // 30 s, a column a step: every edge is a whole step, its average that of the 15 steps before it and the 15 after.
    g.set(rig.view, 300.0, 300.0, 300);
    REQUIRE(g.columns() == 300);
    CHECK(g.begin() == 0);
    for (int i = 0; i <= 285; ++i)
        CHECK(std::abs(g.average(i) - rig.mean(i - 15, i + 15)) < 0.01f);
    for (int i = 286; i <= 300; ++i) // no 3 s around these yet: the SHORT TERM readout
        CHECK(g.average(i) == rig.view.shortTerm);
    // The break is 12 s to 17 s: 8 LU down around its middle, and as far down the slope on either side.
    CHECK(g.average(145) < -21.5f);
    CHECK(std::abs(g.average(120) - g.average(170)) < 1.0f);
    // At a HISTORY of 5 minutes a column is 11 steps: still the mean, not the loudest of them.
    rig.history(Rig::loop(3000));
    g.set(rig.view, 3000.0, 3000.0, 275);
    for (int i = 0; i <= 273; ++i)
    {
        const double at = 3000.0 * i / 275;
        const int step = static_cast<int>(at);
        const float a = rig.mean(step - 15, step + 15), b = rig.mean(step - 14, step + 16);
        CHECK(std::abs(g.average(i) - (a + (b - a) * static_cast<float>(at - step))) < 0.01f);
    }
}

TEST_CASE("snapshot.master_meter.graph: MOMENTARY's range holds every step, and wraps with the ring",
          "[snapshot][meter]")
{
    using gui::screens::MasterMeterGraph;
    Rig rig;
    rig.history(Rig::loop(900));
    // The same 900 steps as a ring of 700 holds them: the oldest 200 are gone.
    std::vector<float> m(700), s(700);
    for (std::size_t i = 200; i < 900; ++i)
    {
        m[i % 700] = rig.momentary[i];
        s[i % 700] = rig.shortTerm[i];
    }
    auto v = rig.view;
    v.historyMomentary = m.data();
    v.historyShortTerm = s.data();
    v.historyCapacity = v.historyCount = 700;
    v.historyHead = 900 % 700;
    for (const int columns : {275, 550})
        for (const double now : {900.0, 899.3})
        {
            CAPTURE(columns, now);
            MasterMeterGraph g;
            g.set(v, now, 1200.0, columns);
            const double per = 1200.0 / columns, from = now - 1200.0;
            CHECK(g.begin() == static_cast<int>(std::floor((200.0 - from) / per)));
            float high = -100.0f, low = 100.0f;
            for (int c = g.begin(); c < g.columns(); ++c)
            {
                // Step i's MOMENTARY covers i - 3 to i + 1: it is drawn at i - 1.
                const double left = from + per * c + 1.0, right = std::min(from + per * (c + 1) + 1.0, now - 1.0);
                for (auto i = static_cast<int>(std::ceil(left)); i <= right; ++i)
                    if (i >= 200)
                    {
                        const float l = rig.momentary[static_cast<std::size_t>(i)];
                        CHECK(g.high(c) >= l);
                        CHECK(g.low(c) <= l);
                    }
                high = std::max(high, g.high(c));
                low = std::min(low, g.low(c));
                CHECK(g.high(c) >= g.low(c));
            }
            // ... and nothing that was not there.
            CHECK(high <= *std::max_element(rig.momentary.begin() + 200, rig.momentary.end()));
            CHECK(low >= *std::min_element(rig.momentary.begin() + 200, rig.momentary.end()));
        }
    // Nothing measured: no column.
    MasterMeterGraph g;
    g.set(MasterMeterView {}, 0.0, 600.0, 275);
    CHECK(g.begin() == g.columns());
}

TEST_CASE("snapshot.master_meter: the average line is drawn where it was measured", "[snapshot][meter]")
{
    Rig rig;
    rig.shell->state().skin = gui::theme::Skin::Classic;
    rig.values.set("meter.time", 0, 1); // 30 s: the break at 12 s to 17 s stays in view
    REQUIRE(rig.shell->open("mixer.meter"));
    const auto im = snapshot::render(rig.settle());
    // The graph: x 744 to 1184, -14 LUFS + 9 LU at y 280, 36 LU in 256. The line is the only thing this bright in it.
    int columns = 0;
    float worst = 0.0f;
    for (int x = 748; x < 1180; ++x)
    {
        float sum = 0.0f, weight = 0.0f;
        for (int y = 282; y < 534; ++y)
        {
            const auto c = pixel(im, x, y);
            const int strength = *std::max_element(c.begin(), c.end()) - *std::min_element(c.begin(), c.end()) - 110;
            if (strength <= 0)
                continue;
            sum += static_cast<float>(strength) * (static_cast<float>(y) + 0.5f);
            weight += static_cast<float>(strength);
        }
        REQUIRE(weight > 0.0f);
        const double step = (x + 0.5 - 744.0) / 440.0 * 300.0;
        const int whole = static_cast<int>(step);
        if (whole > 283)
            break;
        const float a = rig.mean(whole - 15, whole + 15), b = rig.mean(whole - 14, whole + 16);
        const float lufs = a + (b - a) * static_cast<float>(step - whole);
        worst = std::max(worst, std::abs(sum / weight - (280.0f + (-5.0f - lufs) / 36.0f * 256.0f)));
        ++columns;
    }
    CHECK(columns > 400);
    CHECK(worst < 1.0f); // a pixel: 0.14 LU
}

TEST_CASE("snapshot.master_meter: a bar's edge moves by less than a pixel", "[snapshot][meter]")
{
    Rig rig;
    rig.scale = 0.625f; // the panel
    REQUIRE(rig.shell->open("mixer.meter"));
    // RMS from -30.0 up 0.4 dB (a panel pixel) in eight parts, the peak with it: the row at the edge fills up evenly.
    std::vector<int> greens;
    for (int i = 0; i <= 8; ++i)
    {
        for (auto& tap : rig.view.taps)
            for (int c = 0; c < 2; ++c)
            {
                tap.rmsDb[c] = tap.peakDb[c] = -30.0f + 0.05f * static_cast<float>(i);
                tap.holdDb[c] = -10.0f;
            }
        const auto im = snapshot::render(rig.settle(), 800, 480);
        int sum = 0;
        for (int y = 260; y < 300; ++y)
            sum += pixel(im, 63, y)[1];
        greens.push_back(sum);
    }
    for (std::size_t i = 1; i < greens.size(); ++i)
        CHECK(greens[i] > greens[i - 1]); // every 0.05 dB shows
}

TEST_CASE("snapshot.master_meter.motion: a jump is a glide that ends on the reading", "[snapshot][meter]")
{
    using gui::screens::MasterMeterMotion;
    const auto run = [](double frameMs, std::vector<float>& path)
    {
        MasterMeterMotion m;
        MasterMeterView v;
        v.live = true;
        const auto set = [&](float db)
        {
            for (int c = 0; c < 2; ++c)
                v.taps[0].peakDb[c] = v.taps[0].holdDb[c] = v.taps[0].rmsDb[c] = db;
        };
        set(-40.0f);
        m.step(v, 1000.0);
        CHECK(m.tap(0).peakDb[0] == -40.0f); // the first frame: as it is
        set(-4.0f);
        for (double t = frameMs; t <= 400.01; t += frameMs)
        {
            m.step(v, 1000.0 + t);
            path.push_back(m.tap(0).peakDb[0]);
            CHECK(m.tap(0).holdDb[0] >= m.tap(0).peakDb[0]);
        }
        CHECK(std::abs(m.tap(0).rmsDb[0] + 4.0f) < 0.02f);
        CHECK_FALSE(m.moving());
    };
    std::vector<float> at60, at120;
    run(1000.0 / 60.0, at60);
    run(1000.0 / 120.0, at120);
    float before = -40.0f, largest = 0.0f;
    for (const float db : at60)
    {
        CHECK(db >= before); // never back
        CHECK(db <= -4.0f + 1e-3f); // never over
        largest = std::max(largest, db - before);
        before = db;
    }
    CHECK(largest < 18.0f);        // half the jump at most in one frame
    CHECK(at60[4] > -4.0f - 1.8f); // 95 % within 83 ms
    CHECK(std::abs(at60.back() + 4.0f) < 0.02f);
    for (std::size_t i = 0; i < at60.size() && 2 * i + 1 < at120.size(); ++i)
        CHECK(std::abs(at60[i] - at120[2 * i + 1]) < 0.01f); // the same path at any frame rate
    // After a stall: where the reading is.
    MasterMeterMotion m;
    MasterMeterView v;
    m.step(v, 0.0);
    v.momentary = -14.0f;
    m.step(v, 300.0);
    CHECK(m.momentary() == -14.0f);
}

TEST_CASE("snapshot.master_meter.motion: a drum hit's bar reaches its top, then follows the fall", "[snapshot][meter]")
{
    gui::screens::MasterMeterMotion m;
    MasterMeterView v;
    v.live = true;
    v.taps[0].peakDb[0] = v.taps[0].holdDb[0] = -30.0f;
    m.step(v, 0.0);
    const double frame = 1000.0 / 60.0;
    float top = -100.0f;
    for (int i = 1; i <= 60; ++i)
    {
        const double t = i * frame;
        // The engine's peak: -2 dBFS at once, then down 20 dB a second.
        v.taps[0].peakDb[0] = -2.0f - 0.02f * static_cast<float>(t - frame);
        v.taps[0].holdDb[0] = -2.0f;
        m.step(v, t);
        top = std::max(top, m.tap(0).peakDb[0]);
        if (t > 350.0) // back on the reading: a glide's lag behind a fall
            CHECK(std::abs(m.tap(0).peakDb[0] - v.taps[0].peakDb[0]) < 0.7f);
    }
    CHECK(top > -2.5f);
    CHECK(top <= -2.0f + 1e-3f);
    CHECK(std::abs(m.tap(0).holdDb[0] + 2.0f) < 0.02f); // the held line stands on it exactly
}

TEST_CASE("snapshot.master_meter.motion: the graph scrolls evenly while steps arrive, and rests", "[snapshot][meter]")
{
    gui::screens::MasterMeterMotion m;
    MasterMeterView v;
    v.live = true;
    v.historyTotal = 50;
    double now = 0.0;
    m.step(v, now);
    CHECK(m.scroll() == 50.0);
    const double frame = 1000.0 / 60.0;
    double before = m.scroll(), least = 1e9, most = 0.0;
    for (int i = 1; i <= 600; ++i)
    {
        now = i * frame;
        v.historyTotal = 50 + static_cast<std::uint32_t>(now / 100.0); // ten a second, seen at frame times
        m.step(v, now);
        CHECK(m.scroll() <= v.historyTotal);
        if (i > 240) // steered in
        {
            least = std::min(least, m.scroll() - before);
            most = std::max(most, m.scroll() - before);
        }
        before = m.scroll();
    }
    const double even = frame / 100.0;
    CHECK(least > 0.8 * even);
    CHECK(most < 1.2 * even);
    CHECK(m.scroll() > v.historyTotal - 2.0);
    for (int i = 0; i < 90; ++i) // PAUSE
        m.step(v, now += frame);
    CHECK(std::abs(m.scroll() - v.historyTotal) < 0.01);
    CHECK_FALSE(m.moving());
    v.historyTotal = 0; // RESET
    m.step(v, now += frame);
    CHECK(m.scroll() == 0.0);
}

TEST_CASE("snapshot.master_meter: the pairs and arrows stand as the measured signal runs", "[snapshot][meter]")
{
    using gui::screens::MeterSignal;
    Rig rig;
    rig.shell->state().skin = gui::theme::Skin::Classic;
    REQUIRE(rig.shell->open("mixer.meter"));
    const auto x = [&rig](std::string_view text) // where a text stands (its centre), −1 = nowhere
    {
        for (const auto& c : rig.dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && rig.dl.textOf(c) == text && c.rect.y > 250)
                return c.rect.x;
        return -1.0f;
    };
    const auto named = [&rig](std::string_view text)
    {
        int n = 0;
        for (const auto& c : rig.dl.commands())
            n += c.op == gui::DrawCmd::Op::Text && rig.dl.textOf(c) == text && c.align != gui::Align::Left &&
                         (c.rect.y < 200 || std::abs(c.rect.y - 289) < 6)
                     ? 1
                     : 0;
        return n;
    };
    const auto show = [&rig](MeterSignal signal, int track, bool pre)
    {
        rig.view.output = signal;
        rig.view.outputTrack = track;
        rig.view.outputPre = pre;
        ++rig.view.serial;
        rig.settle();
    };
    // Every choice draws its three pairs, the left one's bars beside the scale.
    const auto bars = [&rig](int left)
    {
        const auto im = snapshot::render(rig.dl);
        return green(pixel(im, left, barY(-22)));
    };
    show(MeterSignal::MainOut, 0, false);
    CHECK(x("PRE FILTER") < x("ANALOG"));
    CHECK(x("ANALOG") < x("POST FILTER"));
    CHECK(x("POST FILTER") < x("MAIN OUT"));
    CHECK(x("MAIN OUT") < x("OUTPUT"));
    CHECK(rig.drewText("TARGET \xE2\x88\x92" "14"));
    show(MeterSignal::DriftNet, 0, false);
    CHECK(x("OUTPUT") == -1.0f);
    CHECK(x("POST FILTER") < x("POST DSI"));
    CHECK(named("DRIFTNET") == 2); // the headline, and its pair
    CHECK(bars(100));
    // PRE DSI: it leaves the master before the filter, which stands on the other side.
    show(MeterSignal::DriftNet, 0, true);
    CHECK(x("POST FILTER") < x("ANALOG"));
    CHECK(x("ANALOG") < x("PRE FILTER"));
    CHECK(x("PRE FILTER") < x("PRE DSI"));
    CHECK(bars(100));
    // A track runs into the master.
    show(MeterSignal::Track, 3, false);
    CHECK(x("TRACK 3") < x("TO"));
    CHECK(x("TO") < x("PRE FILTER"));
    CHECK(x("PRE FILTER") < x("ANALOG"));
    CHECK(x("ANALOG") < x("POST FILTER"));
    CHECK(named("TRACK 3") == 2);
    CHECK(bars(100));
    snapshot::writePpm(snapshot::render(rig.dl), std::string(APP_ARTIFACT_DIR) + "/master-meter-track.ppm");
    // Where it plays: in M + 6CH in the master, whatever output it has besides; in 8CH and on USB OUT there only.
    const auto routed = [&](float assign, float output, float usb)
    {
        rig.values.set("routing.assign", rig.shell->state().trackScope(3), assign);
        rig.values.set("track.output", rig.shell->state().trackScope(3), output);
        rig.values.set("track.directOut", rig.shell->state().trackScope(3), usb);
        show(MeterSignal::Track, 3, false);
    };
    const auto level = [&rig] // the level against the master stands between the pairs
    {
        for (const auto& c : rig.dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && std::abs(c.rect.y - 454) < 3 && c.rect.x > 196 && c.rect.x < 276)
                return rig.dl.textOf(c) != "--";
        return false;
    };
    routed(0, 0, 0);
    CHECK(x("TO") > 0);
    CHECK(x("MASTER") > 0);
    CHECK(level());
    routed(0, 1, 0); // OUT1-2 is the master
    CHECK(x("MASTER") > 0);
    routed(0, 2, 0);
    CHECK(x("MASTER +") > 0);
    CHECK(x("OUT3-4") > 0);
    CHECK(level());
    routed(0, 11, 0);
    CHECK(x("OUT7") > 0);
    CHECK(level());
    routed(1, 0, 0);
    CHECK(x("TO") > 0);
    CHECK(x("OUT1-2") > 0);
    CHECK_FALSE(level());
    routed(1, 3, 0);
    CHECK(x("OUT5-6") > 0);
    CHECK_FALSE(level());
    // USB OUT, where the interface plays those channels; with none, or too few, the track plays on its OUT ASSIGN.
    routed(0, 2, 2);
    CHECK(x("USB3-4") == -1.0f);
    CHECK(x("MASTER +") > 0);
    CHECK(x("OUT3-4") > 0);
    CHECK(level());
    gui::popups::InputSourcesView usb;
    usb.state = gui::popups::InputSourcesView::State::Running;
    usb.usbOutputs = 2;
    rig.views[std::string(gui::popups::kInputSourcesView)] = &usb;
    routed(0, 2, 2);
    CHECK(x("USB3-4") == -1.0f); // 3-4 of two channels
    usb.usbOutputs = 8;
    routed(0, 2, 2);
    CHECK(x("TO") > 0);
    CHECK(x("USB3-4") > 0);
    CHECK(x("OUT3-4") == -1.0f);
    CHECK_FALSE(level());
    routed(0, 0, 0);
    show(MeterSignal::ExtIn, 0, false);
    CHECK(x("EXT IN") < x("INPUT"));
    CHECK(rig.drewText("DRY"));
    CHECK(named("EXT IN") == 2);
    snapshot::writePpm(snapshot::render(rig.dl), std::string(APP_ARTIFACT_DIR) + "/master-meter-extin.ppm");
    show(MeterSignal::DriftNet, 0, true);
    snapshot::writePpm(snapshot::render(rig.dl), std::string(APP_ARTIFACT_DIR) + "/master-meter-driftnet-pre.ppm");
    show(MeterSignal::DriftNet, 0, false);
    snapshot::writePpm(snapshot::render(rig.dl), std::string(APP_ARTIFACT_DIR) + "/master-meter-driftnet.ppm");
}

TEST_CASE("snapshot.master_meter: METER is the fifth knob of both pages' SHIFT strip", "[snapshot][meter]")
{
    for (const char* page : {"mixer.meter", "mixer.image"})
    {
        CAPTURE(page);
        Rig rig;
        REQUIRE(rig.shell->open(page));
        rig.shell->state().shift = true;
        rig.settle();
        CHECK(rig.drewText("METER"));
        CHECK(rig.drewText("MAIN OUT"));
        rig.shell->dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Knob5, 1}, rig.now += 10);
        rig.settle();
        CHECK(rig.values.get("meter.output", 0) == 1.0f);
        CHECK(rig.drewText("DRIFTNET"));
        snapshot::writePpm(snapshot::render(rig.dl), std::string(APP_ARTIFACT_DIR) + "/master-meter-shift.ppm");
    }
}

TEST_CASE("snapshot.master_meter: the page in every skin, measured and empty", "[snapshot][meter]")
{
    using gui::theme::Skin;
    const std::pair<Skin, std::string_view> skins[] = {
        {Skin::Dark, "dark"}, {Skin::Light, "light"}, {Skin::DriftOS, "driftos"}, {Skin::Classic, "classic"},
        {Skin::Noir, "noir"}};
    for (const auto& [skin, name] : skins)
    {
        CAPTURE(name);
        Rig rig;
        rig.shell->state().skin = skin;
        REQUIRE(rig.shell->open("mixer.meter"));
        const auto& dl = rig.settle();
        CHECK(rig.drewText("LOUDNESS RANGE"));
        snapshot::writePpm(snapshot::render(dl),
                           std::string(APP_ARTIFACT_DIR) + "/master-meter-" + std::string(name) + ".ppm");
        rig.scale = 0.625f; // the panel
        snapshot::writePpm(snapshot::render(rig.settle(), 800, 480),
                           std::string(APP_ARTIFACT_DIR) + "/master-meter-" + std::string(name) + "-panel.ppm");
        rig.scale = 1.0f;
        rig.view = MasterMeterView {}; // nothing measured yet
        rig.view.serial = 1000;
        const auto& empty = rig.settle();
        CHECK(rig.drewText("STARTING"));
        CHECK(rig.drewText("00:00"));
        snapshot::writePpm(snapshot::render(empty),
                           std::string(APP_ARTIFACT_DIR) + "/master-meter-" + std::string(name) + "-empty.ppm");
    }
}
