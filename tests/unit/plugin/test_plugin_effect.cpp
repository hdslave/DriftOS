// A CLAP effect in an FX slot (plugin/adapters/PluginEffect): the plug-in's latency padded to the slot's target,
// the dry path (bypass, a plug-in that did not run) delayed by the same target so switching keeps the audio in
// place, the one-block bypass crossfade; one the slot stopped running starts clean when it runs again; one the second
// STOP silences plays nothing from before, whatever it held, and runs on.
#include "PluginTestUtil.h"
#include "plugin/adapters/PluginEffect.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <vector>

using plugin::adapters::PluginEffect;
using plugin::clap::DsoRegistry;
using plugin::clap::Instance;
using plugin::clap::Role;

namespace
{
struct Rig
{
    DsoRegistry reg;
    plugintest::AudioThread audio;
    PluginEffect* fx = nullptr;
    engine::BlockContext ctx {};
    std::uint64_t n = 0; // frames fed

    Rig(const std::string& path, const char* id)
    {
        auto r = Instance::create(reg, path, id, Role::Effect);
        REQUIRE(r);
        REQUIRE(r.value()->activate(44100.0));
        fx = new PluginEffect(std::move(r.value()));
    }
    ~Rig()
    {
        plugintest::Block b;
        for (int k = 0; k < 4 && ! fx->instance().detach(); ++k)
            audio.run([&] { fx->process(ctx, b.l.data(), b.r.data()); });
        fx->release();
    }
    static float x(std::uint64_t i) { return static_cast<float>((i % 1000) + 1) / 1000.0f; } // never zero
    // One block of silence; returns the output.
    plugintest::Block quiet()
    {
        plugintest::Block b;
        audio.run([&] { fx->process(ctx, b.l.data(), b.r.data()); });
        n += b.l.size();
        return b;
    }
    // One block of x[n]; returns the output.
    plugintest::Block block()
    {
        plugintest::Block b;
        for (std::size_t i = 0; i < b.l.size(); ++i)
        {
            b.l[i] = x(n + i);
            b.r[i] = -x(n + i);
        }
        audio.run([&] { fx->process(ctx, b.l.data(), b.r.data()); });
        n += b.l.size();
        return b;
    }
    // The block's output equals the input delayed by `d` frames (exactly, or within `tol`).
    bool delayedBy(const plugintest::Block& b, std::uint32_t d, float tol = 0.0f) const
    {
        const std::uint64_t start = n - b.l.size();
        for (std::size_t i = 0; i < b.l.size(); ++i)
        {
            const std::uint64_t at = start + i;
            const float want = at >= d ? x(at - d) : 0.0f;
            if (std::fabs(b.l[i] - want) > tol || std::fabs(b.r[i] + want) > tol)
                return false;
        }
        return true;
    }
};
} // namespace

TEST_CASE("plugin effect: TAIL keeps a delayed last sample through a silent block", "[plugin][effect][tail]")
{
    Rig rig(plugintest::fixture("clap_delay_fixture.clap"), "test.delay");
    plugintest::Block b;
    REQUIRE(rig.fx->latency() == 100);
    REQUIRE(b.l.size() == 64);
    b.l.back() = 0.5f;
    rig.audio.run([&] { rig.fx->process(rig.ctx, b.l.data(), b.r.data()); });
    rig.quiet();
    CHECK(rig.fx->instance().processingNow());
    const auto echo = rig.quiet();
    CHECK(echo.l[rig.fx->latency() - 1 - echo.l.size()] == 0.5f);
    rig.quiet();
    rig.quiet();
    CHECK_FALSE(rig.fx->instance().processingNow());
}

TEST_CASE("plugin effect: the plug-in's latency is padded to the slot's target", "[plugin][effect][latency]")
{
    Rig rig(plugintest::fixture("clap_delay_fixture.clap"), "test.delay");
    CHECK(rig.fx->instance().latency() == 100);
    CHECK(rig.fx->latency() == 100); // no target: the plug-in's own
    rig.fx->setTarget(50);
    CHECK(rig.fx->latency() == 100); // never below it
    rig.fx->setTarget(300);
    CHECK(rig.fx->latency() == 300);
    for (int k = 0; k < 12; ++k)
    {
        const auto b = rig.block();
        REQUIRE(rig.delayedBy(b, 300));
    }

    // Bypass: the dry path is delayed by the same 300 frames, so the crossfade block and the ones after it carry the
    // same signal.
    rig.fx->setBypass(true);
    CHECK(rig.delayedBy(rig.block(), 300, 1.0e-6f));
    CHECK(rig.delayedBy(rig.block(), 300));
    rig.fx->setBypass(false);
    CHECK(rig.delayedBy(rig.block(), 300, 1.0e-6f));
    CHECK(rig.delayedBy(rig.block(), 300));

    // Detached (a restart, an unmount): the plug-in does not run, the dry path takes over in place.
    while (! rig.fx->instance().detach())
        rig.block();
    rig.block(); // the crossfade into the dry path
    CHECK(rig.delayedBy(rig.block(), 300));
    rig.fx->instance().attach();
}

TEST_CASE("plugin effect: one the FX slot stopped running starts clean when it runs again", "[plugin][effect][latency]")
{
    Rig rig(plugintest::fixture("clap_delay_fixture.clap"), "test.delay");
    rig.fx->setTarget(300);
    for (int k = 0; k < 12; ++k) // its delay lines and the plug-in's own are full of the input
        REQUIRE(rig.delayedBy(rig.block(), 300));
    rig.audio.run([&] { rig.fx->drop(::fx::ProcessContext {}); }); // its scene switched away: never run there again
    CHECK_FALSE(rig.fx->instance().processingNow());

    // Run again (its scene came back): silence in is silence out, nothing of the audio from before.
    for (int k = 0; k < 2; ++k)
    {
        const auto b = rig.quiet();
        CHECK(b.peak() == 0.0f);
    }
    // Then the input from here on, delayed by the slot's 300 frames after silence.
    const std::uint64_t from = rig.n;
    for (int k = 0; k < 8; ++k)
    {
        const auto b = rig.block();
        const std::uint64_t start = rig.n - b.l.size();
        bool same = true;
        for (std::size_t i = 0; i < b.l.size(); ++i)
        {
            const std::uint64_t at = start + i;
            const float want = at >= from + 300 ? Rig::x(at - 300) : 0.0f;
            same = same && b.l[i] == want && b.r[i] == -want;
        }
        CHECK(same);
    }
}

TEST_CASE("plugin effect: silence() ends what a plug-in with a note input holds, and it runs on",
          "[plugin][effect][stop]")
{
    for (const char* id : {"test.hold.clap", "test.hold.midi"})
    {
        INFO(id);
        Rig rig(plugintest::fixture("clap_hold_fixture.clap"), id);
        const auto silence = [&] { rig.audio.run([&] { rig.fx->silence(); }); };
        silence(); // it has not run yet: nothing to end, and nothing wakes it
        CHECK(rig.quiet().peak() == 0.0f);
        CHECK_FALSE(rig.fx->instance().processingNow());

        for (int times = 1; times < 3; ++times) // STOP again before its next block: the same
        {
            INFO("times " << times);
            rig.block(); // awake, the dry path crossfaded into the wet one
            const std::uint64_t from = rig.n;
            CHECK(rig.block().l[5] == 2.0f * Rig::x(from + 5));
            REQUIRE(rig.quiet().peak() > 0.0f); // it holds the last input
            rig.audio.run([&] { rig.fx->instance().resetNow(); });
            REQUIRE(rig.quiet().peak() > 0.0f); // and a reset alone does not end that
            for (int k = 0; k < times; ++k)
                silence();
            // Its own 20 ms fade is not heard: the slot has faded out before.
            for (int k = 0; k < 40; ++k)
                CHECK(rig.quiet().peak() == 0.0f);
            CHECK(rig.fx->instance().droppedEvents() == 0);
        }
    }
}

TEST_CASE("plugin effect: silence() resets a plug-in without a note input", "[plugin][effect][stop]")
{
    Rig rig(plugintest::fixture("clap_hold_fixture.clap"), "test.hold.reset");
    rig.block();
    rig.block();
    REQUIRE(rig.quiet().peak() > 0.0f); // it holds the last input
    rig.audio.run([&] { rig.fx->silence(); });
    for (int k = 0; k < 40; ++k)
        CHECK(rig.quiet().peak() == 0.0f);
    CHECK(rig.fx->instance().droppedEvents() == 0); // no choke for a plug-in that takes no notes
    rig.block(); // awake again
    const std::uint64_t from = rig.n;
    CHECK(rig.block().l[5] == 2.0f * Rig::x(from + 5)); // nothing to wait for: neither latency nor a choke's fade
}

TEST_CASE("plugin effect: after silence() a plug-in with a note input sets in without a step", "[plugin][effect][stop]")
{
    Rig rig(plugintest::fixture("clap_hold_fixture.clap"), "test.hold.clap");
    const auto level = [&] // one block of a steady input
    {
        plugintest::Block b;
        b.l.fill(0.25f);
        b.r.fill(0.25f);
        rig.audio.run([&] { rig.fx->process(rig.ctx, b.l.data(), b.r.data()); });
        return b;
    };
    for (const bool bypassed : {false, true})
    {
        INFO("bypassed " << bypassed);
        rig.fx->setBypass(bypassed);
        const float full = bypassed ? 0.25f : 0.5f;
        level();
        REQUIRE(level().l[63] == full);
        rig.audio.run([&] { rig.fx->silence(); });
        float last = bypassed ? full : 0.0f; // bypassed, nothing of the plug-in is heard and nothing has to wait
        int blocks = 0;
        for (; blocks < 100; ++blocks)
        {
            const auto b = level();
            for (const float x : b.l)
            {
                CHECK(std::fabs(x - last) <= 0.01f);
                last = x;
            }
            if (last == full)
                break;
        }
        CHECK(blocks == (bypassed ? 0 : 16)); // 960 frames closed, one block of fade
    }
}

TEST_CASE("plugin effect: nothing in the delay lines is heard after silence()", "[plugin][effect][latency][stop]")
{
    Rig rig(plugintest::fixture("clap_delay_fixture.clap"), "test.delay");
    rig.fx->setTarget(300);
    for (const bool bypassed : {false, true})
    {
        INFO("bypassed " << bypassed);
        rig.fx->setBypass(bypassed);
        for (int k = 0; k < 20; ++k) // the slot's delay lines and the plug-in's own are full of the input
            rig.block();
        REQUIRE(rig.quiet().peak() > 0.0f);
        rig.audio.run([&] { rig.fx->silence(); });
        for (int k = 0; k < 6; ++k)
            CHECK(rig.quiet().peak() == 0.0f);
        rig.block();
        rig.audio.run([&] { rig.fx->silence(); });

        // Then the input from here on, delayed by the slot's 300 frames, faded in over 64.
        const std::uint64_t from = rig.n;
        for (int k = 0; k < 8; ++k)
        {
            const auto b = rig.block();
            const std::uint64_t start = rig.n - b.l.size();
            bool same = true;
            for (std::size_t i = 0; i < b.l.size(); ++i)
            {
                const std::uint64_t at = start + i;
                const float gain = at < from + 300 ? 0.0f : std::min(1.0f, static_cast<float>(at - from - 300) / 64.0f);
                const float want = gain > 0.0f ? gain * Rig::x(at - 300) : 0.0f;
                same = same && b.l[i] == want && b.r[i] == -want;
            }
            CHECK(same);
        }
    }

    // Detached (a restart): the plug-in is left alone, and what the dry line holds is not heard either.
    while (! rig.fx->instance().detach())
        rig.block();
    rig.block();
    rig.audio.run([&] { rig.fx->silence(); });
    CHECK(rig.quiet().peak() == 0.0f);
    CHECK(rig.fx->instance().droppedEvents() == 0);
    rig.fx->instance().attach();
}

TEST_CASE("plugin effect: a plug-in without latency, mono and stereo", "[plugin][effect]")
{
    {
        Rig rig(plugintest::effectFixture(), "test.stereo");
        CHECK(rig.fx->latency() == 0);
        rig.block();
        const auto b = rig.block();
        const std::uint64_t start = rig.n - b.l.size();
        CHECK(b.l[5] == Catch::Approx(0.25f * Rig::x(start + 5)));
        CHECK(b.r[5] == Catch::Approx(-0.25f * Rig::x(start + 5)));
        CHECK(rig.fx->refs() == 1);
    }
    {
        Rig rig(plugintest::effectFixture(), "test.mono");
        rig.fx->setTarget(64);
        CHECK(rig.fx->latency() == 64);
        rig.block();
        const auto b = rig.block();
        CHECK(b.l[0] == b.r[0]); // the mono output on both sides (the input averaged to 0 here: L = -R)
    }
}
