// STEREO IMAGE (mixer.image), MASTER METER's second page: the way between the two, the stereo field's levels and
// directions, the vectorscope, and the page in every skin (written as <artifacts>/stereo-image-<skin>.ppm for a person
// to look at).
#include "gui/screens/mixer/MasterMeterParts.h"
#include "gui/screens/mixer/StereoField.h"
#include "gui/screens/mixer/StereoPainter.h"
#include "snapshot/MasterMeterRig.h"
#include "snapshot/StereoDemo.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <string>

using gui::screens::StereoField;
using gui::screens::StereoImageView;
using gui::screens::StereoPainter;
using meterrig::StereoDemo;

namespace
{
struct ImageRig : meterrig::Rig
{
    StereoDemo demo;
    ImageRig() { views[std::string(gui::screens::kStereoImageView)] = &demo.view; }
    // The page for `seconds` at 60 frames a second, the signal with it.
    const gui::DrawList& play(double seconds)
    {
        for (int f = 0; f < static_cast<int>(seconds * 60); ++f)
        {
            demo.play(1.0 / 60);
            now += 1000.0 / 60;
            dl.clear();
            shell->frame(dl, now, scale);
        }
        return dl;
    }
};
} // namespace

TEST_CASE("snapshot.stereo_image: the page in every skin, measured and empty", "[snapshot][meter][image]")
{
    using gui::theme::Skin;
    const std::pair<Skin, std::string_view> skins[] = {
        {Skin::Dark, "dark"}, {Skin::Light, "light"}, {Skin::DriftOS, "driftos"}, {Skin::Classic, "classic"},
        {Skin::Noir, "noir"}};
    for (const auto& [skin, name] : skins)
    {
        CAPTURE(name);
        for (const float scale : {1.0f, 0.625f})
        {
            ImageRig rig;
            rig.shell->state().skin = skin;
            rig.scale = scale;
            REQUIRE(rig.shell->open("mixer.image"));
            const auto file = std::string(APP_ARTIFACT_DIR) + "/stereo-image-" + std::string(name);
            const int w = scale < 1 ? 800 : 1280, h = scale < 1 ? 480 : 768;
            const auto& dl = rig.play(3.0);
            CHECK(rig.drewText("CORRELATION"));
            CHECK(rig.drewText("STEREO FIELD"));
            snapshot::writePpm(snapshot::render(dl, w, h), file + (scale < 1 ? "-panel.ppm" : ".ppm"));
            if (scale < 1)
                continue;
            rig.demo.view = StereoImageView {};
            rig.demo.view.serial = 1000000;
            const auto& empty = rig.settle();
            CHECK(rig.drewText("STARTING"));
            snapshot::writePpm(snapshot::render(empty), file + "-empty.ppm");
        }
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
    rig.tap(1000, 610); // STEREO
    CHECK(rig.shell->current().id == "mixer.image");
    CHECK(rig.count("meter.keepImage") > 0);
    rig.tap(1000, 610); // STEREO again: stays
    CHECK(rig.shell->current().id == "mixer.image");
    rig.tap(1107, 610);
    CHECK(rig.count("meter.reset") == 1);
    rig.tap(1215, 610);
    CHECK(rig.count("meter.pause") == 1);
    rig.tap(300, 450); // the field: nothing
    CHECK(rig.shell->current().id == "mixer.image");
    rig.tap(890, 610); // LEVELS
    CHECK(rig.shell->current().id == "mixer.meter");
    rig.tap(640, 450); // PHASE
    CHECK(rig.shell->current().id == "mixer.image");
    rig.shell->back();
    rig.settle();
    CHECK(rig.shell->current().id == "mixer");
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

TEST_CASE("snapshot.stereo_image.painter: the vectorscope puts LEFT up the left, glows and fades",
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
    CHECK(p.scopeImage().width == 256);
    for (int i = 0; i < 30; ++i)
    {
        d.tone(1.0 / 60, 1.0f, 0.0f); // only left
        f.step(d.view, 1000.0 * i / 60, 2.0f);
        p.scope(f, d.view.pointFull, 1.0f, 1.0f / 60, 0.5f);
    }
    CHECK(f.reach() == Catch::Approx(0.5f).margin(0.01)); // half way out: the middle of the diamond's edge
    CHECK(lit(p, 128 - 50, 128 - 50) > 200);
    CHECK(lit(p, 128 + 50, 128 + 50) > 200); // the negative half
    CHECK(lit(p, 128 + 50, 128 - 50) < 70);  // the line of LEFT, not of RIGHT (the grid there)
    CHECK(p.glowing());
    for (int i = 0; i < 300; ++i) // no more points: it fades out
        p.scope(StereoField {}, d.view.pointFull, 1.0f, 1.0f / 60, 0.5f);
    CHECK_FALSE(p.glowing());
    CHECK(lit(p, 128 - 50, 128 - 50) < 70);
}
