// Mute latch (freesp16) in engine::seq::ScenePatternSwitcher: tracks armed with armMute land at the end of the playing
// pass — whatever its length — on the exact frame, or at an earlier queued switch (with the new pattern); a stop
// cancels them, the pre-count keeps them; the MuteLatch events tell the message thread.
#include "SceneTestUtil.h"

#include <catch_amalgamated.hpp>

#include <cstdint>
#include <vector>

using engine::EngineEvent;
using engine::seq::kMuteArmCancelAll;
using engine::seq::kMuteArmMute;
using engine::seq::kMuteArmNone;
using engine::seq::kMuteArmUnmute;
using engine::seq::SwitchUnit;
using scenetest::Rig;

namespace
{
std::int64_t frameOf(double q, double bpm, double rate = 44100.0)
{
    return static_cast<std::int64_t>(q / (bpm / (60.0 * rate)) + 1e-6);
}

// Runs blocks until the armed mutes landed (at most `maxBlocks`); the absolute frame, or −1.
std::int64_t runUntilLatch(Rig& r, int maxBlocks = 200000)
{
    for (int i = 0; i < maxBlocks; ++i)
    {
        const auto b = r.clock.block;
        if (r.step().latched)
            return b * engine::kBlockFrames + r.last.frame;
    }
    return -1;
}

std::vector<EngineEvent> latchEvents(const Rig& r)
{
    std::vector<EngineEvent> out;
    for (const auto& e : r.events.events)
        if (e.kind == EngineEvent::Kind::MuteLatch)
            out.push_back(e);
    return out;
}
} // namespace

TEST_CASE("mute latch: armed mutes land on step 1 of the next pass for every pattern length and tempo",
          "[scene][latch]")
{
    for (const int steps : {16, 32, 48, 64, 4, 12})
        for (const double bpm : {120.0, 90.0, 133.0, 300.0})
        {
            INFO("steps " << steps << " bpm " << bpm);
            Rig r;
            r.clock.bpm = bpm;
            r.sw.setPatternLength(0, 0, steps);
            r.clock.play();
            const double passQ = steps * 0.25;
            r.runUntilPpq(passQ + 0.3 * passQ); // inside the second pass, past its start
            r.sw.armMute(2, kMuteArmMute);
            r.sw.armMute(5, kMuteArmMute);
            CHECK(r.sw.armedMute() == ((1u << 2) | (1u << 5)));
            const auto at = runUntilLatch(r);
            CHECK(at == frameOf(2.0 * passQ, bpm)); // ± 0 frames: the end of the second pass
            CHECK(r.last.latchedMute == ((1u << 2) | (1u << 5)));
            CHECK(r.sw.armedMute() == 0);
            CHECK_FALSE(r.last.switched); // a latch is not a pattern switch
        }
}

TEST_CASE("mute latch: unmute and mute in one arm; re-arming a track replaces its action; the events", "[scene][latch]")
{
    Rig r;
    r.clock.play();
    r.runUntilPpq(1.0);
    r.sw.armMute(0, kMuteArmUnmute);
    r.sw.armMute(3, kMuteArmUnmute); // changed below
    r.sw.armMute(3, kMuteArmMute);
    r.sw.armMute(7, kMuteArmMute);
    r.sw.armMute(7, kMuteArmNone); // disarmed again
    CHECK(r.sw.armedMute() == 0b1000);
    CHECK(r.sw.armedUnmute() == 0b0001);
    REQUIRE(runUntilLatch(r) == frameOf(4.0, 120.0));
    const auto ev = latchEvents(r);
    REQUIRE(ev.size() == 1);
    CHECK(ev[0].origin == EngineEvent::kLatchLanded);
    CHECK(static_cast<std::uint16_t>(ev[0].value) == 0b1000);
    CHECK(ev[0].unmuted == 0b0001);
    CHECK(ev[0].scene == 0);
    CHECK(ev[0].pattern == 0);
    CHECK(ev[0].step == static_cast<std::uint8_t>(frameOf(4.0, 120.0) % engine::kBlockFrames));
    // Nothing armed: the following passes change nothing.
    r.events.events.clear();
    r.runUntilPpq(12.5);
    CHECK(latchEvents(r).empty());
}

TEST_CASE("mute latch: track 16's bit survives the int16 event value", "[scene][latch]")
{
    Rig r;
    r.clock.play();
    r.runUntilPpq(0.5);
    r.sw.armMute(15, kMuteArmMute);
    REQUIRE(runUntilLatch(r) >= 0);
    const auto ev = latchEvents(r);
    REQUIRE(ev.size() == 1);
    CHECK(static_cast<std::uint16_t>(ev[0].value) == 0x8000);
}

TEST_CASE("mute latch: a queued switch comes first and the mutes land with the new pattern", "[scene][latch]")
{
    SECTION("PATTERN unit: the same frame as the switch")
    {
        Rig r;
        r.sw.setPatternLength(0, 0, 32);
        r.clock.play();
        r.runUntilPpq(2.0);
        r.sw.request(0, 4);
        r.sw.armMute(1, kMuteArmMute);
        const auto at = runUntilLatch(r);
        CHECK(at == frameOf(8.0, 120.0));
        CHECK(r.last.switched);
        CHECK(at == r.lastSwitchFrame);
        const auto ev = latchEvents(r);
        REQUIRE(ev.size() == 1);
        CHECK(ev[0].pattern == 4);
        // SwitchDone before MuteLatch: the message thread's current pattern is already the new one.
        bool sawSwitch = false;
        for (const auto& e : r.events.events)
        {
            if (e.kind == EngineEvent::Kind::SwitchDone)
                sawSwitch = true;
            if (e.kind == EngineEvent::Kind::MuteLatch)
                CHECK(sawSwitch);
        }
    }
    SECTION("BAR unit: earlier than the pass end")
    {
        Rig r;
        r.sw.setUnit(SwitchUnit::Bar);
        r.sw.setPatternLength(0, 0, 64);
        r.clock.play();
        r.runUntilPpq(1.0);
        r.sw.request(1, 0);
        r.sw.armMute(3, kMuteArmMute);
        CHECK(runUntilLatch(r) == frameOf(4.0, 120.0));
        const auto ev = latchEvents(r);
        REQUIRE(ev.size() == 1);
        CHECK(ev[0].scene == 1);
    }
}

TEST_CASE("mute latch: STOP cancels with an event, the pre-count keeps the arm, CancelAll disarms silently",
          "[scene][latch]")
{
    {
        Rig r;
        r.clock.play();
        r.runUntilPpq(1.0);
        r.sw.armMute(4, kMuteArmMute);
        r.clock.stop();
        r.step();
        CHECK(r.last.latchCanceled);
        CHECK_FALSE(r.last.latched);
        CHECK(r.sw.armedMute() == 0);
        const auto ev = latchEvents(r);
        REQUIRE(ev.size() == 1);
        CHECK(ev[0].origin == EngineEvent::kLatchCanceled);
    }
    {
        Rig r;
        r.clock.play(-4.0); // one bar of pre-count (negative PPQ), the pass starts at 0
        r.clock.preCount = true;
        r.sw.armMute(6, kMuteArmMute);
        r.runUntilPpq(-2.0);
        CHECK(r.sw.armedMute() == (1u << 6));
        r.clock.preCount = false;
        const auto at = runUntilLatch(r);
        CHECK(at >= 0);
        CHECK(latchEvents(r).size() == 1);
    }
    {
        Rig r;
        r.clock.play();
        r.runUntilPpq(1.0);
        r.sw.armMute(4, kMuteArmMute);
        r.sw.armMute(9, kMuteArmUnmute);
        r.sw.armMute(0, kMuteArmCancelAll);
        CHECK(r.sw.armedMute() == 0);
        CHECK(r.sw.armedUnmute() == 0);
        r.runUntilPpq(9.0);
        CHECK(latchEvents(r).empty());
    }
}
