// The boot film in the program (app::GuiHost, gui/film/Player.h): it covers the screens and ends in the user's own
// HOME, an operation ends it and does nothing else, and nothing that wants to be seen gets lost behind it.
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "app/SurfaceHost.h"

#include "edit/CommandBus.h"
#include "gui/core/Layout.h"
#include "gui/core/Shell.h"
#include "gui/film/Player.h"
#include "model/Project.h"
#include "platform/shared/display/MemorySurface.h"

#include <catch_amalgamated.hpp>

#include <chrono>
#include <cstdlib>
#include <memory>
#include <thread>
#include <vector>

namespace
{
using C = hal::Control;
using Kind = hal::ControlEvent::Kind;
constexpr int kPictures = 199; // 6.6 seconds

struct Stage
{
    edit::CommandBus bus;
    app::GuiHost host{bus, nullptr, APP_SOURCE_DIR "/resources/atlas"};
    platform::shared::MemorySurface surface;
    double now = 1e6;

    explicit Stage(hal::Size size = {800, 480}, const char* film = APP_SOURCE_DIR "/resources/film/driftos-boot.film")
        : surface(size)
    {
        host.playFilm(
            std::make_unique<gui::film::Player>(film, base::threads::ThreadMap{}, gui::film::Player::Options{}));
    }
    // One tick; `drawn`: a picture is due, so give the workers the time they need.
    bool tick(bool drawn)
    {
        for (int i = 0; i < 5000; ++i)
        {
            if (host.frame(surface, now))
                return true;
            if (! drawn)
                return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    }
    std::vector<std::uint32_t> screen() const
    {
        std::vector<std::uint32_t> out;
        for (int y = 0; y < 480; ++y)
            for (int x = 0; x < 800; ++x)
                out.push_back(surface.pixel(x, y) & 0xFFFFFFu);
        return out;
    }
};

double unlike(const std::vector<std::uint32_t>& a, const std::vector<std::uint32_t>& b) // the mean over all colours
{
    double sum = 0;
    for (std::size_t i = 0; i < a.size(); ++i)
        for (const int shift : {0, 8, 16})
            sum += std::abs(static_cast<int>(a[i] >> shift & 0xFF) - static_cast<int>(b[i] >> shift & 0xFF));
    return sum / (3.0 * static_cast<double>(a.size()));
}
} // namespace

TEST_CASE("boot film: from static to the user's own HOME, two ticks a picture", "[app][boot-film]")
{
    Stage s;
    s.host.shell().showToast("MISSING SAMPLES");
    int pictures = 0;
    std::vector<std::uint32_t> before;
    for (int k = 0; k < 2 * kPictures; ++k, s.now += 1000.0 / 60)
    {
        CAPTURE(k);
        REQUIRE_FALSE(s.host.canIdle());
        const bool drew = s.tick(k % 2 == 0);
        REQUIRE(drew == (k % 2 == 0));
        pictures += drew;
        if (k == 2 * (kPictures - 1))
            before = s.screen();
    }
    CHECK(pictures == kPictures);
    REQUIRE(s.tick(true)); // the same tick that ends the film draws HOME: no gap
    const auto home = s.screen();
    CHECK(s.host.shell().current().id == "home");
    CHECK(unlike(before, home) < 1.0); // the splash has settled into exactly this HOME, its toast included
    // The toast waited behind the film: it has its two seconds now, and only now.
    s.now += 1500;
    s.host.frame(s.surface, s.now);
    CHECK(unlike(s.screen(), home) < 0.05);
    s.now += 1500;
    s.host.frame(s.surface, s.now);
    CHECK(unlike(s.screen(), home) > 0.05);
}

TEST_CASE("boot film: an operation ends it and does nothing else", "[app][boot-film]")
{
    Stage s;
    for (int k = 0; k < 40; ++k, s.now += 1000.0 / 60)
        s.tick(k % 2 == 0);
    SECTION("a button")
    {
        s.host.control({Kind::Press, C::ExtMixer, 127}, s.now);
        s.host.control({Kind::Release, C::ExtMixer}, s.now);
        REQUIRE(s.host.frame(s.surface, s.now));
        CHECK(s.host.shell().current().id == "home");
        s.host.control({Kind::Press, C::ExtMixer, 127}, s.now += 20);
        s.host.control({Kind::Release, C::ExtMixer}, s.now += 20);
        s.host.frame(s.surface, s.now += 20);
        CHECK(s.host.shell().current().id == "mixer"); // the next one counts
    }
    SECTION("a touch, until it lifts")
    {
        // On HOME's master meter, which opens MASTER METER.
        const auto meter = gui::layout::bodyRects(gui::BodyTemplate::ContentMeter).meter;
        const auto tap = [&](double at)
        {
            const int x = static_cast<int>((meter.x + meter.w / 2) * 0.625f),
                      y = static_cast<int>((meter.y + meter.h / 2) * 0.625f);
            s.host.touch({hal::TouchEvent::Kind::Down, x, y}, at);
            s.host.touch({hal::TouchEvent::Kind::Move, x, y}, at + 20);
            s.host.touch({hal::TouchEvent::Kind::Up, x, y}, at + 40);
        };
        tap(s.now);
        REQUIRE(s.host.frame(s.surface, s.now += 50));
        CHECK(s.host.shell().current().id == "home");
        tap(s.now);
        s.host.frame(s.surface, s.now += 50);
        CHECK(s.host.shell().current().id == "mixer.meter"); // the next one counts
    }
    SECTION("a knob")
    {
        s.host.shell().state().selectedTrack = 1;
        s.host.control({Kind::Turn, C::Knob1, 5}, s.now);
        REQUIRE(s.host.frame(s.surface, s.now));
        CHECK_FALSE(s.bus.canUndo());
        s.host.control({Kind::Turn, C::Knob1, 5}, s.now += 20);
        CHECK(s.bus.canUndo()); // the next one counts
    }
    SECTION("a finger on the strip, until it lifts")
    {
        const auto strip = [&](Kind kind, std::int16_t at)
        { s.host.control({.kind = kind, .control = C::Strip, .value = at, .source = hal::kSourceStrip}, s.now += 5); };
        auto& performer = s.host.surface().performer();
        const auto position = performer.stripPosition();
        for (const std::int16_t from : {std::int16_t{64}, std::int16_t{1}}) // 1 is also a touch code of the screen's
        {
            strip(Kind::Touch, from);
            REQUIRE(s.host.frame(s.surface, s.now));
            CHECK(s.host.shell().current().id == "home");
            if (from == 64)
            {
                strip(Kind::Value, 90);
                CHECK(performer.stripPosition() == position);
            }
            else
                CHECK(performer.stripPosition() == 1); // the next one counts
            strip(Kind::Release, from);
            s.host.frame(s.surface, s.now);
        }
    }
    SECTION("the program itself (POWER)")
    {
        s.host.endFilm(s.now);
        REQUIRE(s.host.frame(s.surface, s.now));
        Stage reference({800, 480}, APP_SOURCE_DIR "/resources/film/none.film");
        REQUIRE(reference.host.frame(reference.surface, reference.now));
        CHECK(s.screen() == reference.screen()); // all of HOME, nothing of the film
    }
    // Its threads end behind the screens, and the display may rest again.
    for (int k = 0; k < 300 && ! s.host.canIdle(); ++k)
        s.host.frame(s.surface, s.now += 1000.0 / 60);
    CHECK(s.host.canIdle());
}

TEST_CASE("boot film: where the knobs stand and a key still down from the start menu do not end it", "[app][boot-film]")
{
    Stage s;
    const auto value = [&](C knob, std::int16_t at) { s.host.control({Kind::Value, knob, at}, s.now); };
    const auto drive = [&] { return s.host.shell().values().get("afs.drive", 0); };
    // What the panel tells at its first reading, before anything is on the screen.
    value(C::AfsDrive, 700);
    value(C::MainVolume, 512);
    value(C::AfsHpCutoff, 0);
    s.host.control({Kind::Press, C::ExtMixer, 127}, s.now);
    s.host.touch({hal::TouchEvent::Kind::Down, 400, 240}, s.now);
    CHECK(drive() == 700);
    REQUIRE(s.tick(true));
    s.host.touch({hal::TouchEvent::Kind::Up, 400, 240}, s.now);
    s.host.control({Kind::Release, C::ExtMixer}, s.now);
    value(C::AfsDrive, 706); // nobody touches it: it trembles
    CHECK(drive() == 706);
    for (int k = 1; k < 20; ++k) // the film goes on, a picture every other tick
    {
        s.now += 1000.0 / 60;
        REQUIRE(s.tick(k % 2 == 0) == (k % 2 == 0));
    }
    CHECK(s.host.shell().current().id == "home");
    value(C::AfsDrive, 640); // turned: the film ends, and the knob counts
    CHECK(drive() == 640);
    s.now += 1000.0 / 60;
    REQUIRE(s.host.frame(s.surface, s.now));
    REQUIRE_FALSE(s.host.frame(s.surface, s.now)); // HOME, at rest
    s.host.control({Kind::Press, C::ExtMixer, 127}, s.now += 20);
    s.host.control({Kind::Release, C::ExtMixer}, s.now += 20);
    s.host.frame(s.surface, s.now += 20);
    CHECK(s.host.shell().current().id == "mixer");
}

TEST_CASE("boot film: a pad that ends it makes no sound", "[app][boot-film]")
{
    edit::CommandBus bus;
    app::EngineHost engine(2, 0, 44100.0);
    app::GuiHost host(bus, &engine, APP_SOURCE_DIR "/resources/atlas");
    platform::shared::MemorySurface surface({800, 480});
    host.playFilm(std::make_unique<gui::film::Player>(APP_SOURCE_DIR "/resources/film/driftos-boot.film",
                                                      base::threads::ThreadMap{}, gui::film::Player::Options{}));
    double now = 1e6;
    for (int i = 0; i < 5000 && ! host.frame(surface, now); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    const auto hits = [&]
    {
        const auto pad = base::PadIndex::fromNumber(1);
        engine.triggers().padHit(pad, 100, 0); // the panel's own thread, straight to the engine
        host.control({.kind = Kind::Press, .control = C::Pad1, .value = 100, .source = hal::kSourcePanel}, now += 20);
        engine.triggers().padRelease(pad, 0);
        host.control({.kind = Kind::Release, .control = C::Pad1, .source = hal::kSourcePanel}, now += 20);
        host.frame(surface, now += 20);
        return engine.triggers().hits();
    };
    CHECK(hits() == 0);
    CHECK(hits() == 1); // the next one counts
}

TEST_CASE("boot film: HOME is in the splash of a machine that has no frame to spare", "[app][boot-film]")
{
    Stage s;
    std::vector<std::uint32_t> last;
    int pictures = 0;
    for (; pictures < kPictures && s.tick(true); ++pictures, s.now += 1000.0 / 30) // a new picture each tick
        if (pictures == kPictures - 1)
            last = s.screen();
    REQUIRE(pictures == kPictures);
    REQUIRE(s.tick(true));
    CHECK(unlike(last, s.screen()) < 1.0);
}

TEST_CASE("boot film: a release from before it goes through, and a second press is not lost", "[app][boot-film]")
{
    Stage s;
    s.tick(true);
    s.host.control({Kind::Press, C::ExtMixer, 127}, s.now);
    s.host.control({Kind::Press, C::ExtUtility, 127}, s.now); // in the same tick, but the film is over
    s.host.control({Kind::Release, C::ExtMixer}, s.now);
    s.host.control({Kind::Release, C::ExtUtility}, s.now);
    s.host.frame(s.surface, s.now += 20);
    CHECK(s.host.shell().current().id == "utility");
}

TEST_CASE("boot film: without a film that fits, HOME is the first picture", "[app][boot-film]")
{
    SECTION("none there")
    {
        Stage s({800, 480}, APP_SOURCE_DIR "/resources/film/none.film");
        REQUIRE(s.host.frame(s.surface, s.now));
        CHECK(s.host.framesDrawn() == 1);
        CHECK(s.host.shell().current().id == "home");
    }
    SECTION("a larger screen")
    {
        Stage s({1280, 768});
        REQUIRE(s.host.frame(s.surface, s.now));
        CHECK(s.host.framesDrawn() == 1);
    }
}
