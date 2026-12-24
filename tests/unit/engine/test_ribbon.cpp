// engine::mod::Ribbon (RIB-001…007/010; ported from v1 test_ribbon_engine): the laws, PITCH / USER through the
// matrix's set / clear, HOLD, the pad rule, REPEAT on the transport grid and free-running, pressure (through the
// router and the whole engine too), the LED mask.
#include "base/rt/RealtimeContract.h"
#include "dsp/SampleBuffer.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/mod/ModMatrix.h"
#include "engine/mod/Ribbon.h"
#include "engine/notes/NoteRouter.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <memory>
#include <string_view>
#include <tuple>
#include <vector>

using engine::mod::ModKind;
using engine::mod::ModSource;
using engine::mod::Ribbon;
using Mode = engine::mod::RibbonMode;
using ApplyTo = engine::mod::RibbonApplyTo;
using params::ParamId;
using engine::notes::NoteEvent;
using engine::notes::NoteKind;
using engine::notes::NoteSource;

namespace
{
// A ModMatrix stand-in with the set / clear signatures Ribbon::publish uses.
struct FakeMatrix
{
    struct Entry
    {
        ModKind kind;
        float value;
    };
    std::map<std::tuple<int, int, int>, Entry> live; // (track, dest, source)
    int sets = 0, clears = 0;
    int capacity = 1000; // set() refuses beyond this many live entries
    bool set(int track, ParamId dest, ModSource src, ModKind kind, float value) noexcept
    {
        const auto key = std::make_tuple(track, static_cast<int>(dest), static_cast<int>(src));
        if (! live.count(key) && static_cast<int>(live.size()) >= capacity)
            return false;
        live[key] = {kind, value};
        ++sets;
        return true;
    }
    void clear(int track, ParamId dest, ModSource src) noexcept
    {
        live.erase(std::make_tuple(track, static_cast<int>(dest), static_cast<int>(src)));
        ++clears;
    }
    const Entry* at(int track, ParamId dest, ModSource src = ModSource::Ribbon) const
    {
        const auto it = live.find(std::make_tuple(track, static_cast<int>(dest), static_cast<int>(src)));
        return it == live.end() ? nullptr : &it->second;
    }
    int count(ModSource src = ModSource::Ribbon) const
    {
        int n = 0;
        for (const auto& [k, v] : live)
            n += std::get<2>(k) == static_cast<int>(src) ? 1 : 0;
        return n;
    }
};

struct Hits
{
    std::vector<NoteEvent> events;
    bool push(const NoteEvent& e) noexcept
    {
        events.push_back(e);
        return true;
    }
};

Ribbon makeRibbon(double rate = 44100.0)
{
    Ribbon r;
    r.prepare(rate);
    return r;
}

// A pad event as the router applies it (source Pad; a lift is the Off of the press).
NoteEvent padEvent(int track, bool press, int velocity = 100, int frame = 0)
{
    NoteEvent e {};
    e.track = static_cast<std::uint8_t>(track);
    e.velocity = static_cast<std::uint8_t>(press ? velocity : 0);
    e.kind = press ? NoteKind::On : NoteKind::Off;
    e.source = NoteSource::Pad;
    e.frame = static_cast<std::uint8_t>(frame);
    return e;
}

void press(Ribbon& r, int track, bool down, int velocity = 100)
{
    const auto e = padEvent(track, down, velocity);
    r.observe(std::span<const NoteEvent>(&e, 1), {});
}

void idle(Ribbon& r) { r.observe({}, {}); }

// Block n of a transport running from PPQ 0 at `bpm` (stopped: ppq stays put).
engine::BlockContext block(long n, double bpm, bool playing, double rate = 44100.0)
{
    engine::BlockContext c {};
    c.sampleRate = rate;
    c.frames = engine::kBlockFrames;
    c.bpm = bpm;
    c.playing = playing;
    const double ppf = bpm / (60.0 * rate);
    c.ppqStart = playing ? static_cast<double>(n) * engine::kBlockFrames * ppf : 0.0;
    c.ppqEnd = playing ? static_cast<double>(n + 1) * engine::kBlockFrames * ppf : 0.0;
    return c;
}

// The router's pending events as Ribbon::quantizePadHits sees them (NoteRouter::takePending).
struct Pending
{
    std::vector<NoteEvent> events;
    template <class Take>
    int takePending(Take&& take)
    {
        std::vector<NoteEvent> kept;
        for (const auto& e : events)
            if (! take(e))
                kept.push_back(e);
        const int n = static_cast<int>(events.size() - kept.size());
        events.swap(kept);
        return n;
    }
};

// A hit's absolute frame (block n of the run).
long at(long n, const NoteEvent& e) { return n * engine::kBlockFrames + e.frame; }

// Compile check against the real ModMatrix.
[[maybe_unused]] void publishesToTheRealMatrix(Ribbon& r, engine::mod::ModMatrix& m) { r.publish(m); }

float cents(const FakeMatrix& m, int track)
{
    const auto* e = m.at(track, ParamId::PlaybackPitch);
    return e == nullptr ? 0.0f : engine::mod::pitchOffsetCents(e->value);
}

void assign(Ribbon& r, int set, int item, ParamId target, float bottom, float top)
{
    r.setItem(set, item, {target, bottom, top});
}
} // namespace

TEST_CASE("ribbon.laws: PITCH, REPEAT zones, USER interpolation and the LED mask", "[ribbon]")
{
    namespace rb = model::ribbon;
    CHECK(rb::pitchCents(127, -200, 200) == 200.0f); // exactly +200 cents at the top (RIB-002)
    CHECK(rb::pitchCents(0, -200, 200) == -200.0f);
    CHECK(rb::pitchCents(64, -200, 200) == 0.0f);
    CHECK(rb::pitchCents(96, -200, 200) == Catch::Approx(200.0 * 32 / 63));
    CHECK(rb::pitchCents(127, -200, 200, rb::PitchMode::Up) == 200.0f); // UP: 0 at the bottom, +RANGE at the top
    CHECK(rb::pitchCents(0, -200, 200, rb::PitchMode::Up) == 0.0f);
    CHECK(rb::pitchCents(64, -200, 200, rb::PitchMode::Up) == Catch::Approx(200.0 * 64 / 127));
    CHECK(rb::pitchModeOf(0) == rb::PitchMode::Bipolar);
    CHECK(rb::pitchModeOf(1) == rb::PitchMode::Up);
    CHECK(rb::bendCents(16383, -200, 200) == 200.0f);
    CHECK(rb::bendCents(0, -200, 200) == -200.0f);
    CHECK(rb::bendCents(8192, -200, 200) == 0.0f);
    for (int p = 0; p < 128; ++p)
    {
        CHECK(rb::repeatZone(p) == p / 32);
        CHECK(rb::userValue(p, 0.25f, 0.75f) == Catch::Approx(0.25 + 0.5 * p / 127.0));
        // PITCH / USER: lit up to the segment (UI-157); REPEAT: the zone's two LEDs (RIB-006)
        CHECK(rb::ledMask(Mode::Pitch, p, true) == static_cast<std::uint8_t>((2u << (p / 16)) - 1u));
        CHECK(rb::ledMask(Mode::Repeat, p, true) == static_cast<std::uint8_t>(3u << (2 * (p / 32))));
        CHECK(rb::ledMask(Mode::User1, p, false) == 0);
    }
    CHECK(rb::repeatQuarters(0) == 1.0);
    CHECK(rb::repeatQuarters(3) == 0.125);
    CHECK(rb::nextMode(Mode::User2) == Mode::Pitch);
}

TEST_CASE("ribbon.pitch: the held pad's track bends to exactly +200 cents at the top and springs back", "[ribbon]")
{
    auto r = makeRibbon();
    FakeMatrix m;
    press(r, 2, true);
    r.onStrip(127, true);
    idle(r);
    r.publish(m);
    CHECK(cents(m, 2) == Catch::Approx(200.0).margin(1e-3)); // ± 1 cent required; float exact to 1e-3
    CHECK(m.at(2, ParamId::PlaybackPitch)->kind == ModKind::Offset);
    CHECK(m.count() == 1); // only the held pad's track
    r.onStrip(0, true);
    idle(r);
    r.publish(m);
    CHECK(cents(m, 2) == Catch::Approx(-200.0).margin(1e-3));
    r.onStrip(64, true);
    idle(r);
    r.publish(m);
    CHECK(cents(m, 2) == 0.0f);
    r.onStrip(100, false); // release: spring back (RIB-002), the contribution is cleared
    idle(r);
    r.publish(m);
    CHECK(m.count() == 0);
    CHECK(r.ledMask() == 0);
}

TEST_CASE("ribbon.pitch: the range follows ribbon.pitchTop / pitchBottom; nothing without a held pad", "[ribbon]")
{
    auto r = makeRibbon();
    FakeMatrix m;
    r.setPitchRange(-700, 1200);
    r.onStrip(127, true);
    idle(r);
    r.publish(m);
    CHECK(m.count() == 0); // RIB-010: no pad held
    press(r, 0, true);     // strip first, then the pad: applies too
    r.publish(m);
    CHECK(cents(m, 0) == Catch::Approx(1200.0).margin(1e-2));
    r.onStrip(0, true);
    idle(r);
    r.publish(m);
    CHECK(cents(m, 0) == Catch::Approx(-700.0).margin(1e-2));
    press(r, 0, false); // the pad released while the strip is touched: its track returns to base
    r.publish(m);
    CHECK(m.count() == 0);
}

TEST_CASE("ribbon.pitch: PITCH MODE UP bends from 0 at the bottom to the top range", "[ribbon]")
{
    auto r = makeRibbon();
    FakeMatrix m;
    CHECK(r.pitchMode() == Ribbon::PitchMode::Bipolar); // the default
    r.setPitchMode(Ribbon::PitchMode::Up);
    CHECK(r.pitchMode() == Ribbon::PitchMode::Up);
    press(r, 1, true);
    r.onStrip(0, true);
    idle(r);
    r.publish(m);
    CHECK(cents(m, 1) == 0.0f);
    r.onStrip(127, true);
    idle(r);
    r.publish(m);
    CHECK(cents(m, 1) == Catch::Approx(200.0).margin(1e-3));
    r.setPitchMode(Ribbon::PitchMode::Bipolar); // a mode change re-sends the value
    r.publish(m);
    CHECK(cents(m, 1) == Catch::Approx(200.0).margin(1e-3)); // the top is +RANGE in both modes
    r.onStrip(0, true);
    idle(r);
    r.publish(m);
    CHECK(cents(m, 1) == Catch::Approx(-200.0).margin(1e-3));
}

TEST_CASE("ribbon.hold: HOLD keeps the last value and LED, a second press releases, MODE cancels it", "[ribbon]")
{
    auto r = makeRibbon();
    FakeMatrix m;
    press(r, 5, true);
    r.setHold(true);
    r.onStrip(110, true);
    idle(r);
    r.onStrip(110, false);
    press(r, 5, false); // the pad released too: the held value stays on its track (holdParameters)
    r.publish(m);
    const float held = model::ribbon::pitchCents(110, -200, 200);
    CHECK(cents(m, 5) == Catch::Approx(held).margin(1e-3));
    CHECK(r.ledMask() == model::ribbon::ledMask(Mode::Pitch, 110, true)); // the LED stays (RIB-005)
    press(r, 7, true); // a pad pressed later receives the held value too
    r.publish(m);
    CHECK(cents(m, 7) == Catch::Approx(held).margin(1e-3));
    r.setHold(false); // second press: releaseParameters
    idle(r);
    r.publish(m);
    CHECK(cents(m, 5) == 0.0f);
    CHECK(cents(m, 7) == Catch::Approx(0.0)); // still held but the strip is not touched: base
    CHECK(m.count() == 0);
    CHECK(r.ledMask() == 0);

    // MODE change cancels HOLD (RIB-005)
    r.setHold(true);
    r.onStrip(30, true);
    idle(r);
    r.onStrip(30, false);
    idle(r);
    r.publish(m);
    CHECK(m.count() == 1);
    CHECK(r.hold());
    r.setMode(Mode::Repeat);
    CHECK_FALSE(r.hold());
    CHECK(r.effectivePosition() == -1);
    idle(r);
    r.publish(m);
    CHECK(m.count() == 0);
    CHECK(r.ledMask() == 0);
}

TEST_CASE("ribbon.user: up to 8 items move together bottom → top as Overrides and release to base", "[ribbon]")
{
    auto r = makeRibbon();
    FakeMatrix m;
    assign(r, 0, 0, ParamId::EnvVelocity, 0.0f, 1.0f);
    assign(r, 0, 1, ParamId::Fx1P1, 0.8f, 0.2f); // a falling item
    assign(r, 1, 0, ParamId::TrackPan, 0.5f, 0.5f);         // USER2: not used in USER1
    r.setMode(Mode::User1);
    press(r, 3, true);
    press(r, 9, true);
    for (int p : {0, 31, 64, 100, 127})
    {
        r.onStrip(p, true);
        idle(r);
        r.publish(m);
        for (int t : {3, 9})
        {
            const auto* a = m.at(t, ParamId::EnvVelocity);
            const auto* c = m.at(t, ParamId::Fx1P1);
            REQUIRE(a != nullptr);
            REQUIRE(c != nullptr);
            CHECK(a->kind == ModKind::Override);
            CHECK(a->value == Catch::Approx(p / 127.0).margin(1e-6));
            CHECK(c->value == Catch::Approx(0.8 - 0.6 * p / 127.0).margin(1e-6));
        }
        CHECK(m.at(3, ParamId::TrackPan) == nullptr);
        CHECK(m.count() == 4);
    }
    r.onStrip(127, false);
    idle(r);
    r.publish(m);
    CHECK(m.count() == 0); // released: every target back to its base
    // An item deleted while touched is cleared, the others stay.
    r.onStrip(64, true);
    idle(r);
    r.publish(m);
    r.setItem(0, 1, {engine::mod::kNoDest, 0.0f, 1.0f});
    r.publish(m);
    CHECK(m.at(3, ParamId::Fx1P1) == nullptr);
    CHECK(m.at(3, ParamId::EnvVelocity) != nullptr);
}

TEST_CASE("ribbon.apply: the preference picks the selected track or every track", "[ribbon]")
{
    auto r = makeRibbon();
    FakeMatrix m;
    r.setApplyTo(ApplyTo::SelectedTrack);
    r.onStrip(127, true);
    engine::notes::PadState pads;
    pads.selected = 11;
    r.observe({}, pads);
    r.publish(m);
    CHECK(m.count() == 1);
    CHECK(cents(m, 11) == Catch::Approx(200.0).margin(1e-3));
    r.setApplyTo(ApplyTo::AllTracks);
    r.observe({}, pads);
    r.publish(m);
    CHECK(m.count() == engine::kTracks);
}

TEST_CASE("ribbon.bend: incoming pitch bend drives PITCH mode only (RIB-007)", "[ribbon]")
{
    auto r = makeRibbon();
    FakeMatrix m;
    r.onPitchBend(4, 16383);
    r.publish(m);
    const auto* e = m.at(4, ParamId::PlaybackPitch, ModSource::PitchBend);
    REQUIRE(e != nullptr);
    CHECK(engine::mod::pitchOffsetCents(e->value) == Catch::Approx(200.0).margin(1e-3));
    r.setMode(Mode::Repeat);
    r.publish(m);
    CHECK(m.at(4, ParamId::PlaybackPitch, ModSource::PitchBend) == nullptr); // leaving PITCH releases the bend
    r.onPitchBend(4, 0);
    r.publish(m);
    CHECK(m.count(ModSource::PitchBend) == 0); // ignored outside PITCH
}

TEST_CASE("ribbon.publish: unchanged output costs no matrix call; a refused set is retried", "[ribbon]")
{
    auto r = makeRibbon();
    FakeMatrix m;
    press(r, 1, true);
    r.onStrip(90, true);
    idle(r);
    r.publish(m);
    const int sets = m.sets;
    for (int i = 0; i < 10; ++i)
    {
        idle(r);
        r.publish(m);
    }
    CHECK(m.sets == sets);
    m.capacity = 1;
    press(r, 2, true);
    r.publish(m);
    CHECK(r.matrixRefusals() >= 1);
    m.capacity = 100;
    idle(r);
    r.publish(m);
    CHECK(m.count() == 2);
}

TEST_CASE("ribbon.repeat: expanded layouts map each boundary to the rate and LEDs", "[ribbon]")
{
    namespace rb = model::ribbon;
    using Zones = rb::RepeatZones;
    struct Zone
    {
        int start;
        const char* name;
        double quarters;
        std::uint8_t leds;
    };
    constexpr Zone six[] {{0, "1/4", 1.0, 0x01}, {22, "1/8", 0.5, 0x02}, {43, "1/8T", 1.0 / 3.0, 0x0c},
                          {64, "1/16", 0.25, 0x30}, {86, "1/16T", 1.0 / 6.0, 0x40}, {107, "1/32", 0.125, 0x80}};
    constexpr Zone eight[] {{0, "1/2", 2.0, 0x01}, {16, "1/4", 1.0, 0x02}, {32, "1/8", 0.5, 0x04},
                            {48, "1/8T", 1.0 / 3.0, 0x08}, {64, "1/16", 0.25, 0x10}, {80, "1/16T", 1.0 / 6.0, 0x20},
                            {96, "1/32", 0.125, 0x40}, {112, "1/64", 0.0625, 0x80}};
    auto check = [](Zones layout, std::span<const Zone> zones) {
        auto r = makeRibbon();
        r.setMode(Mode::Repeat);
        r.setRepeatZones(layout);
        for (int i = 0; i < static_cast<int>(zones.size()); ++i)
        {
            const auto& zone = zones[static_cast<std::size_t>(i)];
            CAPTURE(i, zone.start, zone.name);
            CHECK(rb::repeatZone(zone.start, layout) == i);
            if (i > 0)
                CHECK(rb::repeatZone(zone.start - 1, layout) == i - 1);
            CHECK(std::string_view(rb::repeatName(i, layout)) == zone.name);
            r.onStrip(zone.start, true);
            CHECK(r.repeatIntervalFrames(120.0) == Catch::Approx(22050.0 * zone.quarters));
            CHECK(r.ledMask() == zone.leds);
        }
    };
    check(Zones::Six, six);
    check(Zones::Eight, eight);
}

TEST_CASE("ribbon.repeat: expanded rates quantize the first pad hit and later repeats to the same grid", "[ribbon]")
{
    const bool triplet = GENERATE(false, true);
    constexpr double rate = 48000.0;
    const long interval = triplet ? 8000 : 1500;
    auto r = makeRibbon(rate);
    r.setMode(Mode::Repeat);
    r.setRepeatZones(triplet ? Ribbon::RepeatZones::Six : Ribbon::RepeatZones::Eight);
    r.onStrip(triplet ? 43 : 127, true);
    std::vector<long> hits;
    for (long n = 0; n <= 2 * interval / engine::kBlockFrames; ++n)
    {
        auto ctx = block(n, 120.0, true, rate);
        Pending router;
        if (n == 20) // after the late-press window and before either layout's first line
            router.events.push_back(padEvent(4, true));
        r.quantizePadHits(ctx, router);
        REQUIRE(router.events.empty());
        Hits h;
        r.collect(ctx, h);
        for (const auto& e : h.events)
            hits.push_back(at(n, e));
    }
    CHECK(hits == std::vector<long> {interval, 2 * interval});
}

TEST_CASE("ribbon.repeat: hits sit on the 1/4 … 1/32 transport grid sample-accurately", "[ribbon]")
{
    for (double bpm : {120.0, 133.37, 87.5})
        for (int zone = 0; zone < 4; ++zone)
        {
            INFO("bpm " << bpm << " zone " << zone);
            auto r = makeRibbon();
            r.setMode(Mode::Repeat);
            r.onStrip(zone * 32 + 10, true);
            press(r, 6, true, 90);
            const double q = model::ribbon::repeatQuarters(zone);
            const double ppf = bpm / (60.0 * 44100.0);
            int hits = 0, expected = 0;
            for (long n = 0; n < 4000; ++n) // ≈ 5.8 s
            {
                const auto ctx = block(n, bpm, true);
                Hits h;
                r.collect(ctx, h);
                idle(r);
                // the grid lines in [p0, p1) and their frames (the sequencer's rounding)
                const long k0 = static_cast<long>(std::ceil((ctx.ppqStart - 1e-9) / q));
                for (long k = k0; k * q < ctx.ppqEnd - 1e-9; ++k)
                {
                    if (n == 0)
                        continue; // the pad's own hit is that note (pressed in block 0)
                    ++expected;
                    const double f = (k * q - ctx.ppqStart) / ppf + 1e-6;
                    REQUIRE(h.events.size() == 1);
                    CHECK(h.events[0].frame == static_cast<int>(f));
                    CHECK(h.events[0].track == 6);
                    CHECK(h.events[0].velocity == 90);
                    CHECK(h.events[0].source == NoteSource::Repeat);
                    CHECK(h.events[0].kind == NoteKind::On);
                }
                hits += static_cast<int>(h.events.size());
            }
            CHECK(hits == expected);
            CHECK(expected >= static_cast<int>(5.8 * bpm / 60.0 / q) - 2);
        }
}

TEST_CASE("ribbon.repeat: stopped, it free-runs from the touch; pressure sets the volume; release stops", "[ribbon]")
{
    auto r = makeRibbon();
    r.setMode(Mode::Repeat);
    press(r, 0, true, 100);
    for (int i = 0; i < 100; ++i) // the pad held long before the touch
    {
        Hits h;
        r.collect(block(i, 120.0, false), h);
        idle(r);
        CHECK(h.events.empty());
    }
    r.onStrip(40, true); // 1/8 at 120 BPM = 11025 frames
    std::vector<double> at;
    for (long n = 0; n < 2000; ++n)
    {
        if (n == 700)
            r.onPressure(0, 30); // the repeat volume follows the pad's pressure (RIB-003)
        Hits h;
        r.collect(block(n, 120.0, false), h);
        idle(r);
        for (const auto& e : h.events)
        {
            at.push_back(static_cast<double>(n * engine::kBlockFrames + e.frame));
            CHECK(e.velocity == (n > 700 ? 30 : 100));
        }
    }
    REQUIRE(at.size() >= 10);
    CHECK(at[0] == 11025.0); // one interval after the touch
    for (std::size_t i = 1; i < at.size(); ++i)
        CHECK(std::fabs(at[i] - at[i - 1] - 11025.0) <= 1.0);
    // a tempo with a fractional interval does not drift (the phase keeps the fraction)
    auto s = makeRibbon();
    s.setMode(Mode::Repeat);
    press(s, 0, true);
    s.onStrip(127, true); // 1/32
    const double interval = 0.125 * 60.0 / 133.37 * 44100.0;
    std::vector<double> t2;
    for (long n = 0; n < 20000; ++n)
    {
        Hits h;
        s.collect(block(n, 133.37, false), h);
        idle(s);
        for (const auto& e : h.events)
            t2.push_back(static_cast<double>(n * engine::kBlockFrames + e.frame));
    }
    REQUIRE(t2.size() > 100);
    for (std::size_t i = 0; i < t2.size(); ++i)
        CHECK(std::fabs(t2[i] - std::floor(interval * static_cast<double>(i + 1))) <= 1.0);
    // release: nothing more (no HOLD)
    s.onStrip(127, false);
    Hits h;
    for (long n = 0; n < 1000; ++n)
        s.collect(block(n, 133.37, false), h);
    CHECK(h.events.empty());
    CHECK_FALSE(s.repeating());
}

TEST_CASE("ribbon.repeat: HOLD keeps the rate after the release while a pad is held; pad release stops", "[ribbon]")
{
    auto r = makeRibbon();
    r.setMode(Mode::Repeat);
    r.setHold(true);
    press(r, 4, true);
    r.onStrip(80, true); // 1/16
    Hits h;
    r.collect(block(0, 120.0, false), h);
    r.onStrip(80, false);
    for (long n = 1; n < 1000; ++n)
    {
        r.collect(block(n, 120.0, false), h);
        idle(r);
    }
    CHECK(h.events.size() >= 10);
    CHECK(r.ledMask() == 0x30); // the 1/16 zone's two LEDs stay lit (RIB-005/006)
    press(r, 4, false);
    const auto before = h.events.size();
    for (long n = 0; n < 1000; ++n)
        r.collect(block(n, 120.0, false), h);
    CHECK(h.events.size() == before); // RIB-003: only while a pad is held
}

TEST_CASE("ribbon.repeat: HOLD cannot repeat unheld tracks", "[ribbon]")
{
    const auto target = GENERATE(ApplyTo::SelectedTrack, ApplyTo::AllTracks);
    const bool playing = GENERATE(false, true);
    auto r = makeRibbon();
    r.setMode(Mode::Repeat);
    r.setApplyTo(target);
    r.setHold(true);
    r.onStrip(112, true); // 1/32
    r.onStrip(112, false);
    engine::notes::PadState pads;
    pads.selected = 4;
    long n = 0;
    auto advance = [&] {
        Hits h;
        for (long end = n + 150; n < end; ++n)
            r.collect(block(n, 120.0, playing), h);
        std::uint16_t mask = 0;
        for (const auto& e : h.events)
            mask = static_cast<std::uint16_t>(mask | (1u << e.track));
        return mask;
    };
    auto pad = [&](int track, bool down) {
        const auto e = padEvent(track, down);
        r.observe(std::span<const NoteEvent>(&e, 1), pads);
    };
    auto navigate = [&](engine::notes::PadMode mode) {
        pads.mode = mode;
        ++pads.selected;
        r.observe({}, pads);
        CHECK(advance() == 0);
    };

    pad(0, true);
    pad(1, true);
    CHECK(advance() == 0x3);
    pad(0, false);
    CHECK(advance() == 0x2);
    pad(1, false);
    for (const auto mode : {engine::notes::PadMode::Track, engine::notes::PadMode::Mute,
                           engine::notes::PadMode::Slice, engine::notes::PadMode::Scale})
        navigate(mode);
    CHECK(r.ledMask() != 0);
    pad(1, true);
    CHECK(advance() == 0x2);
    pad(1, false);
    r.setHold(false);
    CHECK(r.ledMask() == 0);
    CHECK(advance() == 0);
    r.setHold(true);
    CHECK(advance() == 0);
    pad(1, true);
    CHECK(advance() == 0);
}

TEST_CASE("ribbon.repeat: HOLD respects releases at the repeat frame", "[ribbon]")
{
    auto r = makeRibbon(40976.0); // 1/32 is 2561 frames at 120 BPM, frame 1 of block 40
    r.setMode(Mode::Repeat);
    r.setHold(true);
    r.setApplyTo(ApplyTo::AllTracks);
    r.onStrip(112, true);
    r.onStrip(112, false);
    press(r, 0, true);
    press(r, 1, true);
    Hits h;
    for (long n = 0; n < 40; ++n)
        r.collect(block(n, 120.0, false), h);
    REQUIRE(h.events.empty());

    const auto releases = std::array {padEvent(0, false, 0, 1), padEvent(1, false, 0, 2)};
    r.collect(block(40, 120.0, false), h, releases);
    REQUIRE(h.events.size() == 1);
    CHECK(h.events[0].track == 1);
    CHECK(h.events[0].frame == 1);
    r.observe(releases, {});

    h.events.clear();
    for (long n = 41; n < 130; ++n)
        r.collect(block(n, 120.0, false), h);
    CHECK(h.events.empty());
}

TEST_CASE("ribbon.repeat: disabling HOLD cancels its queued grid hit after the strip is released", "[ribbon]")
{
    auto r = makeRibbon();
    r.setMode(Mode::Repeat);
    r.setHold(true);
    r.onStrip(112, true);
    r.onStrip(112, false);
    Pending pending;
    pending.events.push_back(padEvent(5, true)); // after the catch-up window, before the next 1/32 line
    r.quantizePadHits(block(30, 120.0, true), pending);
    REQUIRE(pending.events.empty());
    REQUIRE(r.heldTracks() == (1u << 5));
    r.setHold(false);
    r.setHold(true);
    Hits h;
    for (long n = 30; n < 95; ++n)
        r.collect(block(n, 120.0, true), h);
    CHECK(h.events.empty());
}

TEST_CASE("ribbon.repeat: a repeat replays the held pad's scale note (SCALE pad mode)", "[ribbon]")
{
    auto r = makeRibbon();
    r.setMode(Mode::Repeat);
    r.onStrip(80, true); // 1/16
    auto e = padEvent(2, true, 100);
    e.semitones = 7; // SCALE: the pad's note, a fifth up
    r.observe(std::span<const NoteEvent>(&e, 1), {});
    Hits h;
    for (long n = 0; n < 1000; ++n) // ≈ 11 16ths
    {
        r.collect(block(n, 120.0, true), h);
        idle(r);
    }
    REQUIRE(h.events.size() >= 5);
    for (const auto& ev : h.events)
        CHECK(ev.semitones == 7);
    // Another hit of the same track (PLAY: no offset) → the repeats follow it.
    e.semitones = 0;
    r.observe(std::span<const NoteEvent>(&e, 1), {});
    Hits after;
    for (long n = 1000; n < 2000; ++n)
    {
        r.collect(block(n, 120.0, true), after);
        idle(r);
    }
    REQUIRE_FALSE(after.events.empty());
    CHECK(after.events.back().semitones == 0);
}

TEST_CASE("ribbon.input: the strip stream and pad pressure, routed like a press", "[ribbon]")
{
    auto r = makeRibbon();
    engine::notes::PadState pads;
    r.onStrip(100, true);
    CHECK(r.contact());
    CHECK(r.position() == 100);
    CHECK(r.ledMask() == model::ribbon::ledMask(Mode::Pitch, 100, true));
    r.onStrip(0, false);
    CHECK_FALSE(r.contact());
    CHECK(r.position() == 100); // a release keeps the last position
    r.onStrip(300, true);
    CHECK(r.position() == 127); // clamped
    // Pressure: PLAY and TRACK use the pad's track; SCALE uses the selected track.
    r.setMode(Mode::Repeat);
    press(r, 3, true, 100);
    press(r, 9, true, 100);
    r.onPadPressure(3, 50, pads);
    pads.mode = engine::notes::PadMode::Scale;
    pads.selected = 9;
    r.onPadPressure(0, 20, pads);
    pads.mode = engine::notes::PadMode::Track;
    r.onPadPressure(3, 61, pads);
    pads.mode = engine::notes::PadMode::Mute;
    r.onPadPressure(9, 70, pads);
    Hits h;
    for (long n = 1; n < 200; ++n)
        r.collect(block(n, 120.0, true), h);
    REQUIRE_FALSE(h.events.empty());
    for (const auto& e : h.events)
        CHECK(e.velocity == (e.track == 3 ? 61 : 20));
}

TEST_CASE("ribbon.repeat: STOP silences held repeats and a fresh pad can still repeat", "[ribbon][stop-audio]")
{
    auto r = makeRibbon();
    r.setMode(Mode::Repeat);
    r.onStrip(127, true);
    press(r, 0, true);
    Hits before;
    for (int i = 0; i < 100; ++i)
        r.collect(block(i, 120.0, true), before);
    REQUIRE_FALSE(before.events.empty());
    r.stopRepeats();
    Hits after;
    for (int i = 100; i < 200; ++i)
        r.collect(block(i, 120.0, false), after);
    REQUIRE(after.events.empty());
    press(r, 1, true);
    for (int i = 200; i < 300; ++i)
        r.collect(block(i, 120.0, false), after);
    REQUIRE_FALSE(after.events.empty());
    for (const auto& event : after.events)
        CHECK(event.track == 1);
}

TEST_CASE("ribbon.repeat: running, a pad press plays on the next grid line, not at once", "[ribbon]")
{
    auto r = makeRibbon();
    r.setMode(Mode::Repeat);
    r.onStrip(10, true); // 1/4 = 22050 frames at 120 BPM
    std::vector<std::pair<long, NoteEvent>> hits;
    for (long n = 0; n < 1100; ++n)
    {
        const auto ctx = block(n, 120.0, true);
        Pending router;
        if (n == 100) // pressed 0.145 s into the bar
            router.events.push_back(padEvent(4, true, 90));
        if (n == 101)
            router.events.push_back(padEvent(4, true, 70)); // pressed again before its line: still one note
        r.quantizePadHits(ctx, router);
        if (n == 100)
            CHECK(router.events.empty()); // the press does not sound itself
        Hits h;
        r.collect(ctx, h);
        idle(r);
        for (const auto& e : h.events)
            hits.emplace_back(n, e);
    }
    REQUIRE(hits.size() == 3); // PPQ 1, 2, 3
    for (std::size_t i = 0; i < hits.size(); ++i)
    {
        CHECK(at(hits[i].first, hits[i].second) == 22050 * static_cast<long>(i + 1));
        CHECK(hits[i].second.track == 4);
        CHECK(hits[i].second.source == NoteSource::Repeat);
        CHECK(hits[i].second.recordFrames == 0);
    }
    CHECK(hits[0].second.velocity == 70); // the last press's velocity
}

TEST_CASE("ribbon.repeat: a press heard just after a line plays at once, recorded on that line", "[ribbon]")
{
    for (const int lateFrames : {441, 4410}) // 10 ms: that line's; 100 ms: the next one's
    {
        INFO("late " << lateFrames);
        auto r = makeRibbon();
        r.setMode(Mode::Repeat);
        r.onStrip(10, true); // 1/4
        std::vector<std::pair<long, NoteEvent>> hits;
        const long heard = 22050 + lateFrames;
        const long taken = heard / engine::kBlockFrames + 2; // the engine takes it a little later
        for (long n = 0; n < 1100; ++n)
        {
            const auto ctx = block(n, 120.0, true);
            Pending router;
            if (n == taken)
            {
                auto e = padEvent(2, true, 100);
                e.recordFrames = static_cast<std::int32_t>(heard - n * engine::kBlockFrames); // < 0: heard earlier
                router.events.push_back(e);
            }
            r.quantizePadHits(ctx, router);
            Hits h;
            r.collect(ctx, h);
            idle(r);
            for (const auto& e : h.events)
                hits.emplace_back(n, e);
        }
        REQUIRE(hits.size() >= 2);
        if (lateFrames == 441)
        {
            CHECK(hits[0].first == taken);
            CHECK(hits[0].second.frame == 0);
            CHECK(at(hits[0].first, hits[0].second) + hits[0].second.recordFrames == 22050);
            CHECK(at(hits[1].first, hits[1].second) == 44100); // the next line is not taken for a flam
        }
        else
        {
            CHECK(at(hits[0].first, hits[0].second) == 44100);
            CHECK(hits[0].second.recordFrames == 0);
        }
    }
}

TEST_CASE("ribbon.repeat: the grid follows the pattern's passes (odd length)", "[ribbon]")
{
    auto r = makeRibbon();
    r.setMode(Mode::Repeat);
    r.onStrip(10, true); // 1/4
    press(r, 0, true);
    const double len = 13 * 0.25; // a 13-step pattern: every pass starts off the beat
    std::vector<double> ppq;
    for (long n = 1; n < 3000; ++n) // ≈ 8.7 quarters
    {
        const auto ctx = block(n, 120.0, true);
        r.setGrid(std::floor(ctx.ppqStart / len + 1e-9) * len, len, false, 0.0, false);
        Hits h;
        r.collect(ctx, h);
        idle(r);
        for (const auto& e : h.events)
            ppq.push_back(static_cast<double>(at(n, e)) / 22050.0);
    }
    const std::vector<double> want {1, 2, 3, 3.25, 4.25, 5.25, 6.25, 6.5, 7.5, 8.5};
    REQUIRE(ppq.size() == want.size());
    for (std::size_t i = 0; i < want.size(); ++i)
        CHECK(ppq[i] == Catch::Approx(want[i]).margin(1.0 / 22050.0));
}

TEST_CASE("ribbon.repeat: a quantised tap lifted before its line still plays once; stopped, pads play at once",
          "[ribbon]")
{
    auto r = makeRibbon();
    r.setMode(Mode::Repeat);
    r.onStrip(10, true);
    int count = 0;
    for (long n = 0; n < 1100; ++n)
    {
        const auto ctx = block(n, 120.0, true);
        Pending router;
        if (n == 100)
            router.events.push_back(padEvent(5, true));
        r.quantizePadHits(ctx, router);
        Hits h;
        r.collect(ctx, h);
        if (n == 102)
            press(r, 5, false); // lifted 2 blocks later
        else
            idle(r);
        for (const auto& e : h.events)
        {
            CHECK(at(n, e) == 22050);
            ++count;
        }
    }
    CHECK(count == 1);

    Pending router; // stopped: the press stays the router's (it sounds at once)
    router.events.push_back(padEvent(5, true));
    r.quantizePadHits(block(0, 120.0, false), router);
    CHECK(router.events.size() == 1);
}

TEST_CASE("ribbon.repeat: a quantised SLICE press carries its slice to its repeats", "[ribbon]")
{
    auto r = makeRibbon();
    r.setMode(Mode::Repeat);
    r.onStrip(80, true); // 1/16
    constexpr int slot = static_cast<int>(model::LockSlot::Slice);
    std::array<float, model::kLockSlotCount> values {};
    const engine::notes::LockSet lock {std::uint64_t {1} << slot, values.data(), nullptr};
    std::vector<NoteEvent> hits;
    for (long n = 0; n < 500; ++n)
    {
        const auto ctx = block(n, 120.0, true);
        Pending router;
        if (n == 100)
        {
            values[slot] = 9;
            auto e = padEvent(1, true);
            e.locks = &lock;
            router.events.push_back(e);
        }
        r.quantizePadHits(ctx, router);
        values[slot] = 0; // the slice-pad bank is reused: the ribbon kept its own copy
        Hits h;
        r.collect(ctx, h);
        idle(r);
        hits.insert(hits.end(), h.events.begin(), h.events.end());
    }
    REQUIRE(hits.size() >= 3);
    for (const auto& e : hits)
    {
        float v = -1;
        REQUIRE(e.locks != nullptr);
        CHECK(e.locks->get(slot, v));
        CHECK(v == 9.0f);
    }
}

TEST_CASE("ribbon.repeat: a press whose slice went to a held step marks its repeats, the next press does not",
          "[ribbon]")
{
    const bool playing = GENERATE(false, true); // stopped the press sounds at once, running it waits for its line
    CAPTURE(playing);
    auto r = makeRibbon();
    r.setMode(Mode::Repeat);
    r.setApplyTo(ApplyTo::SelectedTrack);
    engine::notes::PadState pads;
    pads.selected = 1;
    r.onStrip(80, true); // 1/16
    long n = 0;
    const auto run = [&](std::vector<NoteEvent> events) {
        std::vector<NoteEvent> hits;
        for (const long end = n + 300; n < end; ++n)
        {
            const auto ctx = block(n, 120.0, playing);
            Pending router;
            router.events.swap(events);
            r.quantizePadHits(ctx, router);
            Hits h;
            r.collect(ctx, h);
            r.observe(router.events, pads);
            hits.insert(hits.end(), h.events.begin(), h.events.end());
        }
        return hits;
    };
    const auto all = [](const std::vector<NoteEvent>& hits, bool toStep) {
        return hits.size() >= 2 && std::ranges::all_of(hits, [&](const auto& e) { return e.toStep == toStep; });
    };
    auto e = padEvent(1, true);
    e.toStep = true;
    CHECK(all(run({e}), true));
    run({padEvent(1, false)});
    CHECK(all(run({}), false)); // no pad is held: the strip plays the track by itself
    CHECK(all(run({padEvent(1, true)}), false));
}

TEST_CASE("ribbon.repeat: ApplyTo::SelectedTrack with no pad held fires nominal 100 and re-arms after stopRepeats",
          "[ribbon]")
{
    // Running (transport grid).
    {
        auto r = makeRibbon();
        r.setMode(Mode::Repeat);
        r.setApplyTo(ApplyTo::SelectedTrack);
        engine::notes::PadState pads;
        pads.selected = 7;
        r.observe({}, pads);
        r.onStrip(80, true); // 1/16

        Hits running;
        for (long n = 0; n < 500; ++n)
        {
            r.collect(block(n, 120.0, true), running);
            r.observe({}, pads);
        }
        REQUIRE(r.heldTracks() == 0);
        REQUIRE(running.events.size() >= 4);
        for (const auto& e : running.events)
        {
            CHECK(e.track == 7);
            CHECK(e.velocity == 100);
            CHECK(e.semitones == 0);
            CHECK(e.locks == nullptr);
            CHECK(e.source == NoteSource::Repeat);
            CHECK(e.kind == NoteKind::On);
        }

        // stopRepeats() silences while finger remains on strip.
        r.stopRepeats();
        CHECK(r.contact());
        Hits silenced;
        for (long n = 500; n < 700; ++n)
        {
            r.collect(block(n, 120.0, true), silenced);
            r.observe({}, pads);
        }
        CHECK(silenced.events.empty());

        // Releasing contact and touching again re-arms REPEAT.
        r.onStrip(80, false);
        r.onStrip(80, true);
        Hits rearmed;
        for (long n = 700; n < 1200; ++n)
        {
            r.collect(block(n, 120.0, true), rearmed);
            r.observe({}, pads);
        }
        REQUIRE(rearmed.events.size() >= 4);
        for (const auto& e : rearmed.events)
        {
            CHECK(e.track == 7);
            CHECK(e.velocity == 100);
            CHECK(e.semitones == 0);
            CHECK(e.locks == nullptr);
        }
    }

    // Stopped (free-running).
    {
        auto r = makeRibbon();
        r.setMode(Mode::Repeat);
        r.setApplyTo(ApplyTo::SelectedTrack);
        engine::notes::PadState pads;
        pads.selected = 13;
        r.observe({}, pads);
        r.onStrip(40, true); // 1/8 at 120 BPM = 11025 frames

        std::vector<double> hitFrames;
        Hits freeRun;
        for (long n = 0; n < 1000; ++n)
        {
            Hits h;
            r.collect(block(n, 120.0, false), h);
            r.observe({}, pads);
            for (const auto& e : h.events)
            {
                hitFrames.push_back(static_cast<double>(at(n, e)));
                freeRun.events.push_back(e);
            }
        }
        REQUIRE(freeRun.events.size() >= 5);
        CHECK(hitFrames[0] == 11025.0);
        for (std::size_t i = 1; i < hitFrames.size(); ++i)
            CHECK(std::fabs(hitFrames[i] - hitFrames[i - 1] - 11025.0) <= 1.0);
        for (const auto& e : freeRun.events)
        {
            CHECK(e.track == 13);
            CHECK(e.velocity == 100);
            CHECK(e.semitones == 0);
            CHECK(e.locks == nullptr);
            CHECK(e.source == NoteSource::Repeat);
            CHECK(e.kind == NoteKind::On);
        }

        // stopRepeats() silences while finger remains on strip; release + re-touch re-arms.
        r.stopRepeats();
        CHECK(r.contact());
        Hits silenced;
        for (long n = 1000; n < 1500; ++n)
        {
            r.collect(block(n, 120.0, false), silenced);
            r.observe({}, pads);
        }
        CHECK(silenced.events.empty());

        r.onStrip(40, false);
        r.onStrip(40, true);
        Hits rearmed;
        for (long n = 1500; n < 2500; ++n)
        {
            r.collect(block(n, 120.0, false), rearmed);
            r.observe({}, pads);
        }
        REQUIRE(rearmed.events.size() >= 5);
        for (const auto& e : rearmed.events)
        {
            CHECK(e.track == 13);
            CHECK(e.velocity == 100);
            CHECK(e.semitones == 0);
            CHECK(e.locks == nullptr);
        }
    }
}

TEST_CASE("ribbon.repeat: ApplyTo::SelectedTrack gives priority to held pad over unheld selected track", "[ribbon]")
{
    auto r = makeRibbon();
    r.setMode(Mode::Repeat);
    r.setApplyTo(ApplyTo::SelectedTrack);
    engine::notes::PadState pads;
    pads.selected = 12;

    auto on = padEvent(3, true, 85);
    on.semitones = 7; // SCALE pad mode note
    r.observe(std::span<const NoteEvent>(&on, 1), pads);
    r.onPadPressure(3, 64, pads);
    REQUIRE(r.heldTracks() == (1u << 3));

    r.onStrip(80, true); // 1/16
    Hits heldHits;
    for (long n = 0; n < 500; ++n)
    {
        r.collect(block(n, 120.0, true), heldHits);
        r.observe({}, pads);
    }
    REQUIRE(heldHits.events.size() >= 4);
    for (const auto& e : heldHits.events)
    {
        CHECK(e.track == 3);
        CHECK(e.velocity == 64);
        CHECK(e.semitones == 7);
        CHECK(e.track != 12);
    }

    // Releasing the held pad falls back to the unheld selected track at nominal velocity 100.
    const auto off = padEvent(3, false);
    r.observe(std::span<const NoteEvent>(&off, 1), pads);
    REQUIRE(r.heldTracks() == 0);
    Hits fallbackHits;
    for (long n = 500; n < 1000; ++n)
    {
        r.collect(block(n, 120.0, true), fallbackHits);
        r.observe({}, pads);
    }
    REQUIRE(fallbackHits.events.size() >= 4);
    for (const auto& e : fallbackHits.events)
    {
        CHECK(e.track == 12);
        CHECK(e.velocity == 100);
        CHECK(e.semitones == 0);
        CHECK(e.locks == nullptr);
    }
}

TEST_CASE("ribbon.repeat: configured priority uses STRIP ACTS ON despite a held pad", "[ribbon]")
{
    const auto scope = GENERATE(ApplyTo::HeldPads, ApplyTo::SelectedTrack, ApplyTo::AllTracks);
    const bool hold = GENERATE(false, true);
    auto r = makeRibbon();
    r.setMode(Mode::Repeat);
    r.setApplyTo(scope);
    r.setRepeatPriority(Ribbon::RepeatPriority::ModeOnly);
    r.setHold(hold);
    r.onStrip(127, true);
    if (hold)
        r.onStrip(127, false);
    engine::notes::PadState pads;
    pads.selected = 12;
    const auto on = padEvent(3, true);
    r.observe(std::span<const NoteEvent>(&on, 1), pads);

    Hits hits;
    for (long n = 0; n < 100; ++n)
        r.collect(block(n, 120.0, false), hits);
    std::uint16_t mask = 0;
    for (const auto& e : hits.events)
        mask = static_cast<std::uint16_t>(mask | (1u << e.track));
    switch (scope)
    {
        case ApplyTo::HeldPads: CHECK(mask == (1u << 3)); break;
        case ApplyTo::SelectedTrack: CHECK(mask == (hold ? 0 : 1u << 12)); break;
        case ApplyTo::AllTracks: CHECK(mask == (hold ? 1u << 3 : 0xffffu)); break;
    }
}

TEST_CASE("ribbon.repeat: STRIP ACTS ON priority leaves unrelated pad presses unquantized", "[ribbon]")
{
    auto r = makeRibbon();
    r.setMode(Mode::Repeat);
    r.setApplyTo(ApplyTo::SelectedTrack);
    r.setRepeatPriority(Ribbon::RepeatPriority::ModeOnly);
    r.onStrip(40, true);
    engine::notes::PadState pads;
    pads.selected = 12;
    r.observe({}, pads);
    Pending router;
    router.events = {padEvent(3, true), padEvent(12, true)};
    r.quantizePadHits(block(100, 120.0, true), router);
    REQUIRE(router.events.size() == 1);
    CHECK(router.events.front().track == 3);
    CHECK(r.heldTracks() == (1u << 12));
}

TEST_CASE("ribbon.repeat: ApplyTo::AllTracks with no pad held fires across all 16 tracks at velocity 100", "[ribbon]")
{
    auto r = makeRibbon();
    r.setMode(Mode::Repeat);
    r.setApplyTo(ApplyTo::AllTracks);
    r.observe({}, {});
    r.onStrip(80, true); // 1/16

    int bursts = 0;
    for (long n = 0; n < 500; ++n)
    {
        Hits h;
        r.collect(block(n, 120.0, true), h);
        idle(r);
        if (h.events.empty())
            continue;
        ++bursts;
        REQUIRE(h.events.size() == engine::kTracks);
        std::uint16_t mask = 0;
        for (const auto& e : h.events)
        {
            mask = static_cast<std::uint16_t>(mask | (1u << e.track));
            CHECK(e.velocity == 100);
            CHECK(e.semitones == 0);
            CHECK(e.locks == nullptr);
            CHECK(e.source == NoteSource::Repeat);
            CHECK(e.kind == NoteKind::On);
        }
        CHECK(mask == 0xFFFFu);
    }
    CHECK(bursts >= 4);
    CHECK(r.droppedHits() == 0);
}

TEST_CASE("ribbon: pad mappings combine offsets and glide back to the active base", "[ribbon]")
{
    Ribbon ribbon;
    engine::mod::ModMatrix matrix;
    constexpr auto bank = model::kAftertouchMappings;
    constexpr auto source = ModSource::AftertouchMappings;
    ribbon.setItem(bank, 0, {ParamId::TrackVolume, 0.8f, 0.2f});
    ribbon.prepare(base::kEngineRate);
    ribbon.setItem(bank, 6, {ParamId::EnvAttack, 0.0f, 0.25f});
    ribbon.setItem(bank, 7, {ParamId::EnvAttack, 0.25f, 0.75f});
    std::array<std::uint8_t, engine::kTracks> pressure {};
    pressure[0] = 127;
    pressure[1] = 127;
    ribbon.publishPadMappings(matrix, pressure, 1);
    CHECK(matrix.value(0, ParamId::TrackVolume).apply(1.0f) == Catch::Approx(0.65f));
    CHECK(matrix.contribution(0, ParamId::EnvAttack, source) == Catch::Approx(0.75f));
    for (int i = 0; i < 40; ++i)
        ribbon.publishPadMappings(matrix, pressure, 1);
    CHECK(matrix.value(0, ParamId::TrackVolume).apply(1.0f) == Catch::Approx(0.2f).margin(0.0001f));
    CHECK_FALSE(matrix.modulated(1, ParamId::TrackVolume));
    ribbon.setItem(bank, 0, {ParamId::TrackPan, 0.5f, 0.0f});
    ribbon.publishPadMappings(matrix, pressure, 1);
    CHECK_FALSE(matrix.modulated(0, ParamId::TrackVolume));
    CHECK(matrix.value(0, ParamId::TrackPan).hasOverride);
    REQUIRE(matrix.set(0, ParamId::TrackPan, ModSource::Ribbon, ModKind::Override, 0.75f));
    pressure[0] = 0;
    for (int i = 0; i < 20; ++i)
        ribbon.publishPadMappings(matrix, pressure, 1);
    const auto halfway = matrix.value(0, ParamId::TrackPan);
    CHECK(halfway.apply(0.0f) == Catch::Approx(0.75 * 20 * engine::kBlockFrames / (0.06 * base::kEngineRate)).margin(0.001));
    for (int i = 0; i < 23; ++i)
        ribbon.publishPadMappings(matrix, pressure, 1);
    CHECK(matrix.value(0, ParamId::TrackPan).apply(0.0f) == Catch::Approx(0.75f));
    CHECK_FALSE(matrix.modulated(0, ParamId::EnvAttack));
}

// Follow the engine's order, including the router's real SCALE keys, pressure and release IDs.
namespace
{
struct PluginRoll
{
    engine::notes::NoteRouter router;
    Ribbon ribbon = makeRibbon();

    PluginRoll()
    {
        using namespace engine::notes;
        router.prepare();
        router.setTrackParam(0, 2, TrackField::Type, static_cast<float>(TrackType::Plugin));
        router.setTrackParam(0, 2, TrackField::MidiScaleRoot, 36);
        router.setSelected(2);
        router.setPadMode(PadMode::Scale);
        ribbon.setMode(Mode::Repeat);
    }

    void pad(int index, int velocity, bool pressure = false)
    {
        engine::notes::LiveNote e;
        e.pad = static_cast<std::int8_t>(index);
        e.velocity = static_cast<std::uint8_t>(velocity);
        e.pressure = pressure;
        REQUIRE(router.pushLive(e));
    }

    std::span<const NoteEvent> step(long n, bool playing = true)
    {
        const auto ctx = block(n, 120.0, playing);
        ribbon.quantizePadHits(ctx, router);
        ribbon.collect(ctx, router, router.pendingEvents());
        router.process();
        ribbon.observe(router.blockEvents(), router.padState());
        return router.blockEvents();
    }
};
} // namespace

TEST_CASE("ribbon.repeat: independent plug-in SCALE pads retain their notes across a rate change", "[ribbon][plugin-roll]")
{
    PluginRoll kit;
    kit.ribbon.onStrip(70, true); // 1/16
    kit.pad(1, 103);
    kit.pad(3, 77);
    const auto first = kit.step(0);
    REQUIRE(first.size() == 2);
    CHECK(first[0].semitones == 37 - 60);
    CHECK(first[1].semitones == 39 - 60);
    CHECK(first[0].noteId != first[1].noteId);
    const auto snare = first[0].noteId;
    const auto hat = first[1].noteId;
    kit.pad(1, 65, true);
    for (long n = 1; n < 86; ++n)
        kit.step(n);
    auto hits = kit.step(86);
    REQUIRE(hits.size() == 4);
    CHECK(hits[0].kind == NoteKind::Off);
    CHECK(hits[0].noteId == snare);
    CHECK(hits[1].noteId == hat);
    CHECK(at(86, hits[2]) == 5512);
    CHECK(hits[2].velocity == 65);
    CHECK(hits[3].velocity == 77);
    const auto newHat = hits[3].noteId;
    kit.ribbon.onStrip(127, true); // 1/32
    kit.pad(3, 0);
    hits = kit.step(87);
    REQUIRE(hits.size() == 2);
    CHECK(hits.back().kind == NoteKind::Off);
    CHECK(hits.back().noteId == newHat);
    for (long n = 88; n < 129; ++n)
        REQUIRE(kit.step(n).empty());
    hits = kit.step(129);
    REQUIRE(hits.size() == 2);
    CHECK(at(129, hits.back()) == 8268);
    CHECK(hits.back().semitones == 37 - 60);
    kit.pad(1, 0);
    kit.step(130);
    CHECK(kit.ribbon.heldTracks() == 0);
    for (long n = 131; n <= 173; ++n)
        CHECK(kit.step(n).empty());
}

TEST_CASE("ribbon.repeat: SCALE rolls start after a strike, latch the rate and stop on a lift", "[ribbon][plugin-roll]")
{
    PluginRoll kit;
    kit.pad(0, 96);
    kit.pad(15, 90);
    REQUIRE(kit.step(0, false).size() == 2);
    kit.ribbon.setHold(true);
    kit.ribbon.onStrip(127, true);
    for (long n = 1; n < 44; ++n)
        REQUIRE(kit.step(n, false).empty());
    const auto pair = kit.step(44, false);
    REQUIRE(pair.size() == 2);
    CHECK(pair.front().semitones == -24);
    CHECK(pair.back().semitones == -9);
    const auto last = pair.back().noteId;
    kit.ribbon.onStrip(0, false);
    for (long n = 45; n < 87; ++n)
        REQUIRE(kit.step(n, false).empty());
    kit.pad(15, 0); // lift on the very block that repeats, underneath HOLD
    const auto next = kit.step(87, false);
    REQUIRE(next.size() == 4); // physical lift, two note ends and one fresh hit
    CHECK(next[1].kind == NoteKind::Off);
    CHECK(next[1].noteId == last);
    CHECK(next[1].frame == 0); // the lift precedes the remaining key's grid line
    CHECK(next[2].kind == NoteKind::Off);
    CHECK(next[2].frame == next[3].frame);
    CHECK(next[3].kind == NoteKind::On);
    CHECK(next[3].semitones == -24);
    kit.ribbon.setHold(false);
    const auto ends = kit.step(88, false);
    REQUIRE(ends.size() == 1);
    CHECK(ends.front().kind == NoteKind::Off);
    for (long n = 89; n < 140; ++n)
        REQUIRE(kit.step(n, false).empty());
}

TEST_CASE("ribbon.repeat: rapid SCALE taps in DRUM MAP survive until their first line only", "[ribbon][plugin-roll]")
{
    PluginRoll kit;
    kit.router.setTrackParam(0, 2, engine::notes::TrackField::MidiScaleType, model::scales::kDrumMap);
    kit.router.setDrumNote(0, 2, 1, 60);
    kit.router.setDrumNote(0, 2, 3, 44);
    kit.ribbon.onStrip(80, true);
    kit.pad(1, 104);
    kit.pad(3, 52);
    REQUIRE(kit.step(40).empty());
    kit.pad(1, 0);
    kit.pad(3, 0);
    kit.step(41);
    for (long n = 42; n < 86; ++n)
        REQUIRE(kit.step(n).empty());
    auto hits = kit.step(86);
    REQUIRE(hits.size() == 2);
    CHECK(hits[0].absoluteNote == 60);
    CHECK(hits[1].absoluteNote == 44);
    auto ends = kit.step(87);
    REQUIRE(ends.size() == 2);
    CHECK(ends[0].kind == NoteKind::Off);
    CHECK(ends[1].kind == NoteKind::Off);
    for (long n = 88; n <= 173; ++n)
        REQUIRE(kit.step(n).empty());
}

TEST_CASE("ribbon.repeat: all sixteen plug-in pads repeat without exhausting the router", "[ribbon][plugin-roll]")
{
    PluginRoll kit;
    kit.ribbon.setRepeatZones(Ribbon::RepeatZones::Eight);
    kit.ribbon.onStrip(127, true);
    for (int i = 0; i < base::kPads; ++i)
        kit.pad(i, 75 + i);
    int strikes = 0, lifts = 0;
    for (long n = 0; n < 345; ++n)
        for (const auto& e : kit.step(n))
        {
            REQUIRE(e.source == NoteSource::Repeat);
            if (e.kind == NoteKind::On)
            {
                CHECK(e.semitones == e.pad - 24);
                CHECK(e.velocity == e.pad + 75);
                ++strikes;
            }
            else
                ++lifts;
        }
    kit.ribbon.stopRepeats();
    lifts += static_cast<int>(kit.step(345).size());
    CHECK(strikes == 17 * base::kPads); // 16 divisions plus the next downbeat
    CHECK(lifts == strikes);
    CHECK(kit.ribbon.droppedHits() == 0);
    CHECK(kit.router.dropped() == 0);
    for (long n = 346; n < 395; ++n)
        REQUIRE(kit.step(n).empty());
}

TEST_CASE("ribbon.repeat: a full router retries the note end after leaving REPEAT", "[ribbon][plugin-roll]")
{
    PluginRoll kit;
    kit.ribbon.onStrip(127, true);
    kit.pad(0, 112);
    const auto first = kit.step(0);
    REQUIRE(first.size() == 1);
    const auto id = first.front().noteId;
    kit.ribbon.setMode(Mode::Pitch);
    for (int i = 0; i < engine::notes::NoteRouter::kMaxEvents; ++i)
        REQUIRE(kit.router.push(NoteEvent {.kind = NoteKind::LockOnly, .source = NoteSource::Sequencer}));
    kit.step(1);
    auto end = kit.step(2);
    REQUIRE(end.size() == 1);
    CHECK(end.front().kind == NoteKind::Off);
    CHECK(end.front().noteId == id);
    CHECK(kit.step(3).empty());
}

TEST_CASE("ribbon.repeat: striking a SCALE pad twice before its lift leaves no track repeating", "[ribbon][plugin-roll]")
{
    PluginRoll kit;
    kit.ribbon.onStrip(70, true);
    kit.pad(2, 95);
    kit.step(0);
    kit.pad(2, 115); // another down for the same physical pad, with only one lift to come
    kit.step(40);
    const auto hits = kit.step(86);
    REQUIRE_FALSE(hits.empty());
    CHECK(hits.back().velocity == 115);
    kit.pad(2, 0);
    kit.step(87);
    CHECK(kit.ribbon.heldTracks() == 0);
    for (long n = 88; n <= 173; ++n)
        REQUIRE(kit.step(n).empty());
}

TEST_CASE("ribbon.repeat: a direct re-strike after lifting the strip supersedes a queued hit", "[ribbon][plugin-roll]")
{
    PluginRoll kit;
    kit.ribbon.onStrip(70, true);
    kit.pad(2, 95);
    REQUIRE(kit.step(40).empty());
    kit.pad(2, 0);
    kit.step(41);
    kit.ribbon.onStrip(0, false);
    kit.pad(2, 110);
    const auto direct = kit.step(42);
    REQUIRE(direct.size() == 1);
    CHECK(direct.front().source == NoteSource::Pad);
    for (long n = 43; n <= 87; ++n)
        REQUIRE(kit.step(n).empty());
    kit.pad(2, 0);
    kit.step(88);
    CHECK(kit.ribbon.heldTracks() == 0);
}

TEST_CASE("ribbon.repeat: a direct hit on the grid leaves the other queued tap intact", "[ribbon][plugin-roll]")
{
    PluginRoll kit;
    kit.ribbon.onStrip(70, true);
    kit.pad(1, 90);
    kit.pad(3, 80);
    kit.step(40);
    kit.pad(1, 0);
    kit.pad(3, 0);
    kit.step(41);
    kit.ribbon.onStrip(0, false);
    for (long n = 42; n < 86; ++n)
        REQUIRE(kit.step(n).empty());
    kit.pad(1, 110);
    const auto hits = kit.step(86);
    REQUIRE(hits.size() == 2);
    CHECK(hits[0].source == NoteSource::Pad);
    CHECK(hits[0].pad == 1);
    CHECK(hits[1].source == NoteSource::Repeat);
    CHECK(hits[1].pad == 3);
    CHECK(hits[1].velocity == 80);
}

TEST_CASE("ribbon.repeat: a full live queue retries both halves of a SCALE re-strike", "[ribbon][plugin-roll]")
{
    using namespace engine::notes;
    PluginRoll kit;
    kit.pad(1, 95);
    const auto start = kit.step(0);
    REQUIRE(start.size() == 1);
    const auto original = start.front().noteId;
    for (int i = 0; i < NoteRouter::kMaxLiveEvents - 1; ++i)
        REQUIRE(kit.router.push(NoteEvent {.kind = NoteKind::LockOnly, .source = NoteSource::Sequencer}));
    CHECK_FALSE(kit.router.pushLive(LiveNote {.pad = 1, .velocity = 100}));
    CHECK(kit.router.pending() == NoteRouter::kMaxLiveEvents - 1);
    kit.step(1);
    kit.pad(1, 100);
    const auto pair = kit.step(2);
    REQUIRE(pair.size() == 2);
    CHECK(pair[0].kind == NoteKind::Off);
    CHECK(pair[0].noteId == original);
    CHECK(pair[1].kind == NoteKind::On);
    CHECK(pair[1].noteId != original);
    kit.pad(1, 0);
    kit.step(3);
    CHECK(kit.ribbon.heldTracks() == 0);
    CHECK(kit.router.dropped() == 0);
}

TEST_CASE("ribbon.repeat: a lift and fresh press in one block keep the new pad's route", "[ribbon][plugin-roll]")
{
    PluginRoll kit;
    kit.ribbon.onStrip(70, true);
    kit.pad(2, 91);
    kit.step(0);
    kit.pad(2, 0);
    kit.router.setTrackParam(0, 5, engine::notes::TrackField::Type, static_cast<float>(engine::notes::TrackType::Plugin));
    kit.router.setSelected(5);
    kit.pad(2, 109);
    kit.step(40);
    CHECK(kit.ribbon.heldTracks() == (1u << 5));
    const auto hits = kit.step(86);
    REQUIRE(hits.size() == 1);
    CHECK(hits[0].track == 5);
    CHECK(hits[0].velocity == 109);
    kit.pad(2, 0);
    kit.step(87);
    CHECK(kit.ribbon.heldTracks() == 0);
}

namespace
{
// A track's REPEAT through a real NoteRouter (pad presses and pressure as the surface posts them), PLAY mode.
struct TrackRoll
{
    engine::notes::NoteRouter router;
    Ribbon ribbon = makeRibbon();

    explicit TrackRoll(engine::notes::TrackType type = engine::notes::TrackType::Sample)
    {
        using namespace engine::notes;
        router.prepare();
        for (int t = 0; t < engine::kTracks; ++t)
            router.setTrackParam(0, t, TrackField::Type, static_cast<float>(type));
        ribbon.setMode(Mode::Repeat);
    }

    void pad(int index, int velocity, bool pressure = false)
    {
        engine::notes::LiveNote e;
        e.pad = static_cast<std::int8_t>(index);
        e.track = static_cast<std::uint8_t>(index);
        e.velocity = static_cast<std::uint8_t>(velocity);
        e.pressure = pressure;
        REQUIRE(router.pushLive(e));
    }

    std::vector<NoteEvent> step(long n, bool playing)
    {
        const auto ctx = block(n, 120.0, playing);
        ribbon.setGatedTracks(router.gatedTracks());
        ribbon.quantizePadHits(ctx, router);
        ribbon.collect(ctx, router, router.pendingEvents());
        router.process();
        ribbon.observe(router.blockEvents(), router.padState());
        std::vector<NoteEvent> repeats;
        for (const auto& e : router.blockEvents())
            if (e.source == NoteSource::Repeat && e.kind == NoteKind::On)
                repeats.push_back(e);
        return repeats;
    }
};
} // namespace

TEST_CASE("ribbon.repeat: each repeat of a held pad takes the pad's current pressure", "[ribbon][repeat-pressure]")
{
    using engine::notes::TrackType;
    const auto type = GENERATE(TrackType::Sample, TrackType::Midi, TrackType::Plugin);
    CAPTURE(static_cast<int>(type));
    TrackRoll kit(type);
    kit.pad(0, 100);
    kit.ribbon.onStrip(127, true); // 1/32: one hit every 2756.25 frames (43 blocks), stopped transport
    CHECK(kit.step(0, false).empty()); // the pad itself is the first note
    std::vector<std::pair<long, int>> hits;
    for (long n = 1; n < 800; ++n)
    {
        if (n == 200)
            kit.pad(0, 30, true); // pressing softer
        if (n == 400)
            kit.pad(0, 120, true); // then harder
        if (n == 600)
            kit.pad(0, 64, true);
        for (const auto& e : kit.step(n, false))
        {
            CHECK(e.track == 0);
            hits.emplace_back(n, e.velocity);
        }
    }
    REQUIRE(hits.size() >= 16);
    int phases = 0;
    for (const auto& [n, velocity] : hits)
    {
        // A pressure applies from the next block's hits (observe runs after collect).
        const int want = n <= 200 ? 100 : n <= 400 ? 30 : n <= 600 ? 120 : 64;
        CAPTURE(n);
        CHECK(velocity == want);
        phases |= 1 << (want == 100 ? 0 : want == 30 ? 1 : want == 120 ? 2 : 3);
    }
    CHECK(phases == 0xf); // every phase had repeats
}

TEST_CASE("ribbon.repeat: REPEAT VELOCITY FIXED keeps every repeat at the strike velocity; PRESSURE follows again",
          "[ribbon][repeat-pressure][repeat-velocity]")
{
    using engine::notes::TrackType;
    const auto type = GENERATE(TrackType::Sample, TrackType::Midi, TrackType::Plugin);
    CAPTURE(static_cast<int>(type));
    TrackRoll kit(type);
    CHECK_FALSE(kit.ribbon.repeatFixedVelocity()); // PRESSURE is the default
    kit.ribbon.setRepeatFixedVelocity(true);
    kit.pad(0, 100);
    kit.ribbon.onStrip(127, true); // 1/32, stopped transport
    CHECK(kit.step(0, false).empty());
    int fixed = 0, followed = 0;
    for (long n = 1; n < 800; ++n)
    {
        if (n == 200)
            kit.pad(0, 30, true); // pressing softer: FIXED ignores it
        if (n == 400)
        {
            kit.pad(0, 120, true);
            kit.ribbon.setRepeatFixedVelocity(false); // back to PRESSURE while the pad is held
        }
        for (const auto& e : kit.step(n, false))
        {
            CAPTURE(n);
            CHECK(e.velocity == (n <= 400 ? 100 : 120));
            ++(n <= 400 ? fixed : followed);
        }
    }
    CHECK(fixed >= 8);
    CHECK(followed >= 8);
}

TEST_CASE("ribbon.repeat: only the replayed press's pressure counts; a quantised first note keeps its strike",
          "[ribbon][repeat-pressure]")
{
    SECTION("SLICE: two pads on the selected track, the last press is replayed")
    {
        TrackRoll kit;
        kit.router.setSelected(2);
        kit.router.setPadMode(engine::notes::PadMode::Slice);
        kit.pad(3, 90);
        kit.step(0, false);
        kit.pad(5, 80);
        kit.step(1, false);
        kit.ribbon.onStrip(127, true);
        kit.pad(3, 20, true); // the older pad: its pressure does not move the replayed press
        int before = 0, after = 0;
        for (long n = 2; n < 300; ++n)
        {
            if (n == 150)
                kit.pad(5, 45, true);
            for (const auto& e : kit.step(n, false))
            {
                CAPTURE(n);
                CHECK(e.track == 2);
                CHECK(e.velocity == (n <= 150 ? 80 : 45));
                ++(n <= 150 ? before : after);
            }
        }
        CHECK(before >= 2);
        CHECK(after >= 2);
    }
    SECTION("running: the press waits for its line at the strike velocity, later repeats follow the pressure")
    {
        TrackRoll kit;
        kit.ribbon.onStrip(10, true); // 1/4 = 22050 frames at 120 BPM
        std::vector<std::pair<long, NoteEvent>> hits;
        for (long n = 0; n < 1400; ++n)
        {
            if (n == 100)
                kit.pad(4, 100);
            if (n == 120)
                kit.pad(4, 40, true); // before its first line (PPQ 1, block 344)
            if (n == 700)
                kit.pad(4, 110, true);
            for (const auto& e : kit.step(n, true))
                hits.emplace_back(n, e);
        }
        REQUIRE(hits.size() == 4); // PPQ 1, 2, 3, 4
        CHECK(at(hits[0].first, hits[0].second) == 22050);
        CHECK(hits[0].second.velocity == 100); // the strike
        CHECK(hits[1].second.velocity == 40);
        CHECK(hits[2].second.velocity == 110);
        CHECK(hits[3].second.velocity == 110);
    }
}

namespace
{
// The whole engine: a looping 441 Hz sine at 0.25 on track 1, the strip's REPEAT at 1/32, stopped transport.
struct RepeatEngine
{
    dsp::SampleBuffer* buf = nullptr;
    std::unique_ptr<engine::Engine> e;
    std::unique_ptr<engine::bridge::EngineBridge> b;
    std::vector<std::vector<float>> bufs =
        std::vector<std::vector<float>>(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, engine::Engine::kOutputs> out {};

    explicit RepeatEngine(bool velocitySensitive)
    {
        buf = dsp::allocateSampleBuffer(44100, 2, 44100.0);
        for (int c = 0; c < 2; ++c)
        {
            float* x = dsp::writableChannel(buf, c);
            for (int i = 0; i < 44100; ++i)
                x[i] = 0.25f * std::sin(2.0f * 3.14159265f * 441.0f * static_cast<float>(i) / 44100.0f);
        }
        e = std::make_unique<engine::Engine>();
        e->prepare(engine::EngineConfig {});
        b = std::make_unique<engine::bridge::EngineBridge>(*e);
        for (int c = 0; c < engine::Engine::kOutputs; ++c)
            out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
        const auto scope = base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0});
        b->installSample(0, 0, buf);
        REQUIRE(b->setParam(ParamId::PlaybackLoop, scope, 1.0f));
        REQUIRE(b->setParam(ParamId::EnvVelocitySensitive, scope, velocitySensitive ? 1.0f : 0.0f));
        REQUIRE(b->control(engine::bridge::ControlId::RibbonMode, 1));
        REQUIRE(b->control(engine::bridge::ControlId::RibbonStrip, 127.0f, true));
        run(4096);
    }
    ~RepeatEngine()
    {
        b.reset();
        e.reset();
        dsp::freeSampleBuffer(buf);
    }
    void pad(int velocity, bool pressure)
    {
        engine::notes::LiveNote n;
        n.pad = 0;
        n.track = 0;
        n.velocity = static_cast<std::uint8_t>(velocity);
        n.pressure = pressure;
        REQUIRE(b->postNote(n));
    }
    // Runs `frames`; returns the output's peak and counts the REPEAT notes on track 1.
    float run(int frames, int* repeats = nullptr)
    {
        float p = 0.0f;
        for (int k = 0; k < frames / engine::kBlockFrames; ++k)
        {
            engine::AudioIO io;
            io.out = out.data();
            io.numOut = engine::Engine::kOutputs;
            io.frames = engine::kBlockFrames;
            {
                base::rt::ScopedRealtimeThread rt;
                e->process(io);
            }
            for (const auto& ev : e->router().blockEvents())
                if (repeats != nullptr && ev.track == 0 && ev.source == NoteSource::Repeat && ev.kind == NoteKind::On)
                    ++*repeats;
            for (const float v : bufs[0])
            {
                REQUIRE(std::isfinite(v));
                p = std::max(p, std::fabs(v));
            }
        }
        return p;
    }
};
} // namespace

TEST_CASE("ribbon.repeat: in the engine, VELOCITY ON repeats follow the pad's pressure, OFF stays fixed",
          "[ribbon][repeat-pressure]")
{
    const bool sensitive = GENERATE(true, false);
    CAPTURE(sensitive);
    RepeatEngine r(sensitive);
    r.pad(100, false);
    r.run(8192);
    int repeats = 0;
    const float strike = r.run(11025, &repeats); // four repeats at the strike's velocity
    CHECK(repeats >= 3);
    REQUIRE(strike > 0.01f);
    r.pad(30, true); // pressing softer while REPEAT runs
    r.run(8192);
    repeats = 0;
    const float soft = r.run(11025, &repeats);
    CHECK(repeats >= 3);
    r.pad(120, true); // then harder
    r.run(8192);
    const float hard = r.run(11025);
    if (sensitive) // the ceiling scales by (vel/127)²: 0.09 of the strike at 30, 1.44 at 120
    {
        CHECK(soft / strike == Catch::Approx(0.09).epsilon(0.25));
        CHECK(hard / strike > 1.2f);
    }
    else
    {
        CHECK(soft == Catch::Approx(strike).epsilon(0.02));
        CHECK(hard == Catch::Approx(strike).epsilon(0.02));
    }
}

namespace
{
void setTrigger(TrackRoll& kit, model::TriggerMode mode)
{
    for (int t = 0; t < engine::kTracks; ++t)
        kit.router.setTrackParam(0, t, engine::notes::TrackField::TriggerMode, static_cast<float>(mode));
}
// The Offs REPEAT sent for `id` in the block just processed.
int repeatOffs(const TrackRoll& kit, int id)
{
    return static_cast<int>(std::ranges::count_if(kit.router.blockEvents(), [id](const NoteEvent& e) {
        return e.kind == NoteKind::Off && e.source == NoteSource::Repeat && e.noteId == id;
    }));
}
} // namespace

TEST_CASE("ribbon.repeat: on a GATE track lifting the pad ends the last repeat", "[ribbon][repeat-gate]")
{
    TrackRoll kit;
    setTrigger(kit, model::TriggerMode::Gate);
    kit.pad(0, 100);
    kit.ribbon.onStrip(127, true); // 1/32: a hit each 43 blocks
    int id = 0, hits = 0, ended = 0;
    for (long n = 0; n < 100; ++n)
    {
        const auto repeats = kit.step(n, false);
        if (id != 0)
            ended += repeatOffs(kit, id);
        for (const auto& e : repeats)
        {
            CHECK(e.gate);
            id = e.noteId;
            ++hits;
        }
    }
    REQUIRE(hits >= 2);
    CHECK(ended == hits - 1); // each repeat ends the one before it

    SECTION("the pad is lifted first")
    {
        kit.pad(0, 0);
        CHECK(kit.step(100, false).empty());
        CHECK(repeatOffs(kit, id) == 1);
    }
    SECTION("the strip is let go first: the note sounds on until the pad is lifted")
    {
        kit.ribbon.onStrip(127, false);
        for (long n = 100; n < 200; ++n)
        {
            CHECK(kit.step(n, false).empty());
            CHECK(repeatOffs(kit, id) == 0);
        }
        kit.pad(0, 0);
        kit.step(200, false);
        CHECK(repeatOffs(kit, id) == 1);
    }
    for (long n = 201; n < 330; ++n)
        CHECK(kit.step(n, false).empty());
}

TEST_CASE("ribbon.repeat: on a ONE SHOT track the last repeat rings out", "[ribbon][repeat-gate]")
{
    TrackRoll kit;
    setTrigger(kit, model::TriggerMode::OneShot);
    kit.pad(0, 100);
    kit.ribbon.onStrip(127, true);
    int id = 0;
    for (long n = 0; n < 100; ++n)
        for (const auto& e : kit.step(n, false))
        {
            CHECK_FALSE(e.gate);
            id = e.noteId;
        }
    REQUIRE(id != 0);
    kit.pad(0, 0);
    for (long n = 100; n < 230; ++n)
    {
        CHECK(kit.step(n, false).empty());
        CHECK(repeatOffs(kit, id) == 0);
    }
}

TEST_CASE("ribbon.repeat: a GATE press lifted before its line plays for one repeat", "[ribbon][repeat-gate]")
{
    TrackRoll kit;
    setTrigger(kit, model::TriggerMode::Gate);
    kit.ribbon.onStrip(127, true);
    for (long n = 0; n < 20; ++n)
        kit.step(n, true);
    kit.pad(0, 100); // block 20 of 43: past the quarter of the grid in which a late press plays at once
    CHECK(kit.step(20, true).empty());
    kit.pad(0, 0);
    int id = 0;
    long on = -1, off = -1;
    for (long n = 21; n < 200; ++n)
    {
        for (const auto& e : kit.step(n, true))
        {
            CHECK(on < 0); // once
            on = n;
            id = e.noteId;
        }
        if (id != 0 && repeatOffs(kit, id) != 0)
        {
            CHECK(off < 0);
            off = n;
        }
    }
    REQUIRE(on >= 0);
    REQUIRE(off >= 0);
    CHECK(on == 43); // the line at 1/32, 120 BPM: frame 2756
    CHECK(off - on >= 43);
    CHECK(off - on <= 45);
}

TEST_CASE("ribbon.repeat: a late GATE press plays at once and ends with its pad", "[ribbon][repeat-gate]")
{
    TrackRoll kit;
    setTrigger(kit, model::TriggerMode::Gate);
    kit.ribbon.onStrip(127, true);
    for (long n = 0; n < 5; ++n)
        kit.step(n, true);
    kit.pad(0, 100); // five blocks after the line
    const auto hit = kit.step(5, true);
    REQUIRE(hit.size() == 1);
    CHECK(hit[0].gate);
    for (long n = 6; n < 20; ++n)
    {
        CHECK(kit.step(n, true).empty());
        CHECK(repeatOffs(kit, hit[0].noteId) == 0);
    }
    kit.pad(0, 0);
    CHECK(kit.step(20, true).empty());
    CHECK(repeatOffs(kit, hit[0].noteId) == 1);
    for (long n = 21; n < 100; ++n)
        CHECK(kit.step(n, true).empty());
}

TEST_CASE("ribbon.repeat: a TOGGLE pad stays latched until its first repeat takes the note over",
          "[ribbon][repeat-gate]")
{
    TrackRoll kit;
    setTrigger(kit, model::TriggerMode::Toggle);
    kit.ribbon.onStrip(127, true);
    kit.pad(0, 100);
    kit.step(0, false);
    CHECK(kit.router.latched(0) != engine::notes::kNoNote);

    SECTION("lifted before the first repeat: a plain TOGGLE press, which the next press ends")
    {
        kit.pad(0, 0);
        for (long n = 1; n < 100; ++n)
            CHECK(kit.step(n, false).empty());
        CHECK(kit.router.latched(0) != engine::notes::kNoNote);
        kit.pad(0, 100);
        kit.step(100, false);
        CHECK(kit.router.latched(0) == engine::notes::kNoNote);
    }
    SECTION("held into the repeats: the lift ends the note and the next press latches a new one")
    {
        int id = 0;
        for (long n = 1; n < 100; ++n)
            for (const auto& e : kit.step(n, false))
                id = e.noteId;
        REQUIRE(id != 0);
        CHECK(kit.router.latched(0) == engine::notes::kNoNote);
        kit.pad(0, 0);
        CHECK(kit.step(100, false).empty());
        CHECK(repeatOffs(kit, id) == 1);
        kit.pad(0, 100);
        kit.step(101, false);
        CHECK(kit.router.latched(0) != engine::notes::kNoNote);
    }
}

TEST_CASE("ribbon.repeat: STRIP ACTS ON keeps repeating its track after a GATE pad is lifted", "[ribbon][repeat-gate]")
{
    TrackRoll kit;
    setTrigger(kit, model::TriggerMode::Gate);
    kit.ribbon.setApplyTo(ApplyTo::AllTracks);
    kit.pad(0, 100);
    kit.ribbon.onStrip(127, true);
    for (long n = 0; n < 60; ++n)
        kit.step(n, false);
    kit.pad(0, 0);
    int hits = 0;
    for (long n = 60; n < 150; ++n)
        for (const auto& e : kit.step(n, false))
            hits += e.track == 0 ? 1 : 0;
    CHECK(hits >= 1);
}

TEST_CASE("ribbon.repeat: in the engine, a looped GATE or TOGGLE sample stops with its pad after a repeat",
          "[ribbon][repeat-gate]")
{
    const int mode = GENERATE(0, 1, 2); // ONE SHOT, GATE, TOGGLE
    CAPTURE(mode);
    RepeatEngine r(false); // LOOP is on
    REQUIRE(r.b->setParam(ParamId::TrackTriggerMode, base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0}),
                          static_cast<float>(mode)));
    r.run(1024);
    r.pad(100, false);
    int repeats = 0;
    REQUIRE(r.run(16384, &repeats) > 0.01f);
    REQUIRE(repeats >= 3);
    r.pad(0, false);
    r.run(44100); // past the release
    repeats = 0;
    const float after = r.run(22050, &repeats);
    CHECK(repeats == 0);
    if (mode == 0) // ONE SHOT with LOOP plays on until STOP, as a plain press does
        CHECK(after > 0.01f);
    else
    {
        CHECK(after < 1e-4f);
        r.pad(100, false); // TOGGLE: no latch is left over, so the next press plays
        CHECK(r.run(4096) > 0.01f);
    }
}

TEST_CASE("ribbon.repeat: two GATE tracks that share a pad each end their own repeats", "[ribbon][repeat-gate]")
{
    TrackRoll kit;
    setTrigger(kit, model::TriggerMode::Gate);
    kit.router.setPadMode(engine::notes::PadMode::Slice);
    std::map<int, int> on; // note ID to Ons minus Offs
    std::array<int, 2> hits {};
    const auto run = [&](long from, long to) {
        for (long n = from; n < to; ++n)
        {
            for (const auto& e : kit.step(n, false))
            {
                ++on[e.noteId];
                ++hits[e.track == 5 ? 0 : 1];
            }
            for (const auto& e : kit.router.blockEvents())
                if (e.kind == NoteKind::Off && e.source == NoteSource::Repeat)
                    --on[e.noteId];
        }
    };
    const auto pad = [&](int track, int index, int velocity) {
        kit.router.setSelected(track);
        kit.pad(index, velocity);
    };
    pad(5, 0, 100);
    run(0, 1);
    pad(5, 1, 100); // a tap: the last pad that track 6 remembers
    run(1, 2);
    pad(5, 1, 0);
    run(2, 3);
    pad(6, 1, 100);
    run(3, 4);
    kit.ribbon.onStrip(127, true); // 1/32: a hit each 43 blocks
    run(4, 200);
    REQUIRE(hits[0] >= 3);
    REQUIRE(hits[1] >= 3);
    CHECK(std::ranges::count_if(on, [](const auto& n) { return n.second != 0; }) == 2); // one sounds on each
    const auto before = hits;
    pad(6, 1, 0);
    run(200, 300);
    CHECK(hits[1] == before[1]);
    CHECK(hits[0] > before[0]);
    CHECK(std::ranges::count_if(on, [](const auto& n) { return n.second != 0; }) == 1);
    pad(5, 0, 0);
    run(300, 400);
    for (const auto& [id, count] : on)
        CHECK(count == 0);
}

TEST_CASE("ribbon.repeat: lifting a GATE track's other pad leaves the repeating one sounding", "[ribbon][repeat-gate]")
{
    TrackRoll kit;
    setTrigger(kit, model::TriggerMode::Gate);
    kit.router.setSelected(2);
    kit.router.setPadMode(engine::notes::PadMode::Slice);
    kit.pad(3, 100);
    kit.step(0, false);
    kit.pad(5, 100); // the last press is the one that repeats
    kit.step(1, false);
    kit.ribbon.onStrip(127, true); // 1/32: a hit each 43 blocks
    int id = 0;
    long n = 2;
    for (long last = 0; n < 200 && (id == 0 || n < last + 10); ++n) // between two hits
        for (const auto& e : kit.step(n, false))
            id = e.noteId, last = n;
    REQUIRE(id != 0);
    int ended = 0;
    kit.pad(3, 0);
    for (int i = 0; i < 5; ++i)
    {
        CHECK(kit.step(n++, false).empty());
        ended += repeatOffs(kit, id);
    }
    CHECK(ended == 0);
    kit.pad(5, 0);
    for (int i = 0; i < 5; ++i)
    {
        CHECK(kit.step(n++, false).empty());
        ended += repeatOffs(kit, id);
    }
    CHECK(ended == 1);
}

TEST_CASE("ribbon.repeat: a GATE pad lifted around a repeat's line leaves no note on", "[ribbon][repeat-gate]")
{
    for (long lift = 80; lift < 92; ++lift) // the second repeat's line is in block 86
    {
        CAPTURE(lift);
        TrackRoll kit;
        setTrigger(kit, model::TriggerMode::Gate);
        kit.pad(0, 100);
        kit.ribbon.onStrip(127, true);
        std::map<int, int> on; // note ID to Ons minus Offs
        for (long n = 0; n < 200; ++n)
        {
            if (n == lift)
                kit.pad(0, 0);
            const auto repeats = kit.step(n, false);
            for (const auto& e : repeats)
                ++on[e.noteId];
            CHECK((n < lift || repeats.empty()));
            for (const auto& e : kit.router.blockEvents())
                if (e.kind == NoteKind::Off && e.source == NoteSource::Repeat)
                    --on[e.noteId];
        }
        CHECK_FALSE(on.empty());
        for (const auto& [id, count] : on)
            CHECK(count == 0);
    }
}
