// midi/PortManager end to end on loopback ports (platform/shared LoopbackMidi): the writer threads send the engine's
// messages at their deadlines, the reader threads parse and stamp them back into the hub, and the merge / THRU of
// Appendix A.2 forwards input between ports (SysEx kept whole). Real threads and the real clock: the timing bounds are
// loose (a loaded build machine), the order and the counts are exact.
#include "base/Limits.h"
#include "base/os/Time.h"
#include "base/threads/ThreadMap.h"
#include "midi/PortManager.h"
#include "platform/shared/midi/LoopbackMidi.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <future>
#include <utility>
#include <vector>

using engine::midi_rt::MidiHub;
using engine::midi_rt::MidiInEvent;
using engine::midi_rt::MidiOutEvent;

namespace
{
constexpr std::int64_t kMs = 1'000'000;

std::unique_ptr<hal::MidiPort> loop(platform::shared::LoopbackMidiSystem& sys, int n)
{
    auto r = sys.open("loop:" + std::to_string(n));
    REQUIRE(r.ok());
    return std::move(r.value());
}

class StartupGatedPort final : public hal::MidiPort
{
public:
    StartupGatedPort(std::unique_ptr<hal::MidiPort> port, std::shared_future<void> start)
        : port_(std::move(port)), start_(std::move(start))
    {
    }

    const hal::MidiPortInfo& info() const noexcept override { return port_->info(); }
    int inputHandle() const noexcept override { return port_->inputHandle(); }
    int read(std::span<std::uint8_t> bytes, std::int64_t& timeNs) noexcept override { return port_->read(bytes, timeNs); }
    int write(std::span<const std::uint8_t> bytes) noexcept override { return port_->write(bytes); }
    bool lost() const noexcept override { return port_->lost(); }

    int outputHandle() const noexcept override
    {
        start_.wait(); // Pause the writer before it touches its merge queues.
        return port_->outputHandle();
    }

private:
    std::unique_ptr<hal::MidiPort> port_;
    std::shared_future<void> start_;
};

// Collects what comes back on hub input `port` until `count` messages arrived or `timeoutNs` passed.
std::vector<MidiInEvent> collect(MidiHub& hub, int port, std::size_t count, std::int64_t timeoutNs = 2000 * kMs)
{
    std::vector<MidiInEvent> got;
    const std::int64_t until = base::os::monotonicNs() + timeoutNs;
    MidiInEvent e;
    while (got.size() < count && base::os::monotonicNs() < until)
    {
        if (hub.popIn(port, e))
            got.push_back(e);
        else
            base::os::sleepForNs(200'000);
    }
    return got;
}
void writeAll(hal::MidiPort& p, const std::vector<std::uint8_t>& bytes)
{
    REQUIRE(p.write(bytes) == static_cast<int>(bytes.size()));
}
} // namespace

TEST_CASE("ports: mapped CCs wake the panel once per read and leave the engine's input separate")
{
    MidiHub hub;
    base::os::Event wake;
    const auto map = base::threads::desktopThreadMap();
    midi::PortManager pm(hub, map, &wake);
    platform::shared::LoopbackMidiSystem sys(1);
    midi::PortOptions options;
    options.cc.channels[74] = 1;
    options.cc.revision = 23;
    REQUIRE(pm.attach(0, loop(sys, 1), options).ok());
    writeAll(*pm.port(0), {0xb1, 74, 9, 0xf8});
    REQUIRE(collect(hub, 0, 2).size() == 2);
    CHECK(wake.consume() == 0);
    writeAll(*pm.port(0), {0xb0, 74, 22, 74, 23, 74, 24, 0xf8});
    REQUIRE(collect(hub, 0, 1).size() == 1);
    const auto until = base::os::monotonicNs() + 2000 * kMs;
    std::uint64_t count = 0;
    while (!(count = wake.consume()) && base::os::monotonicNs() < until)
        base::os::sleepForNs(100'000);
    REQUIRE(count >= 1);
    for (int i = 22; i <= 24; ++i)
    {
        midi::MappedCc m;
        REQUIRE(pm.takeCc(0, m));
        CHECK(m.value == i);
        CHECK(m.revision == 23);
        CHECK(m.channel == 1);
    }
    MidiInEvent e;
    CHECK_FALSE(hub.popIn(0, e));
}

TEST_CASE("ports: the engine's messages go out at their deadlines, in order, and come back stamped", "[serial]")
{
    MidiHub hub;
    const auto map = base::threads::desktopThreadMap();
    midi::PortManager pm(hub, map);
    platform::shared::LoopbackMidiSystem sys(1);
    const auto gen = hub.generation(0);
    REQUIRE(pm.attach(0, loop(sys, 1)).ok());
    CHECK(hub.outputMask() == 1u);
    CHECK(hub.generation(0) != gen);

    engine::midi_rt::TimeAnchor a;
    a.frame = 0;
    a.ns = base::os::monotonicNs() + 30 * kMs;
    a.nsPerFrame = 1.0e9 / base::kEngineRate;
    a.valid = true;
    hub.publishAnchor(a);
    const int ticks = 24;
    const auto step = static_cast<std::int64_t>(base::kEngineRate / 100); // 10 ms
    std::vector<std::int64_t> deadlines;
    for (int n = 0; n < ticks; ++n)
    {
        MidiOutEvent e;
        e.frame = n * step;
        e.port = 0;
        e.size = 1;
        e.bytes = {0xF8, 0, 0};
        REQUIRE(hub.pushOut(e));
        deadlines.push_back(a.deadlineNs(e));
        if (n == ticks / 2)
        {
            e.size = 3;
            e.bytes = {0x90, 60, 100};
            REQUIRE(hub.pushOut(e)); // same frame: after the tick
        }
    }
    hub.signalOut(0);
    const auto got = collect(hub, 0, ticks + 1);
    REQUIRE(got.size() == static_cast<std::size_t>(ticks + 1));
    std::vector<std::int64_t> late;
    for (std::size_t i = 0, n = 0; i < got.size(); ++i)
    {
        if (got[i].bytes[0] == 0x90)
        {
            CHECK(got[i - 1].bytes[0] == 0xF8);
            continue;
        }
        late.push_back(got[i].timeNs - deadlines[n++]);
    }
    std::sort(late.begin(), late.end());
    INFO("lateness: min " << late.front() << " ns, median " << late[late.size() / 2] << " ns, max " << late.back());
    CHECK(late.front() >= -kMs / 5);     // never early
    CHECK(late[late.size() / 2] < 2 * kMs); // usually on time
    CHECK(late.back() < 40 * kMs);        // even on a loaded machine
    const auto st = pm.stats(0);
    CHECK(st.written == static_cast<std::uint64_t>(ticks + 1));
    CHECK(st.messagesIn == static_cast<std::uint64_t>(ticks + 1));
    CHECK(st.staleClocks == 0);

    pm.detach(0);
    CHECK(hub.outputMask() == 0u);
    CHECK_FALSE(pm.attached(0));
}

TEST_CASE("ports: OUT + IN merges input into the unit's output (own clock filtered), THRU passes everything")
{
    MidiHub hub;
    const auto map = base::threads::desktopThreadMap();
    midi::PortManager pm(hub, map);
    platform::shared::LoopbackMidiSystem sys(3);
    REQUIRE(pm.attach(0, loop(sys, 1)).ok()); // a THRU output
    REQUIRE(pm.attach(1, loop(sys, 2)).ok()); // the unit's output + the merge
    midi::PortOptions inputOnly;
    inputOnly.output = false;
    REQUIRE(pm.attach(2, loop(sys, 3), inputOnly).ok()); // an external device's input
    CHECK(hub.outputMask() == 3u);

    midi::Routing r;
    r.unitOut = 1u << 1;
    r.from[0] = 1u << 2;
    r.from[1] = 1u << 2;
    r.thru = 1u << 0;
    pm.setRouting(r, midi::OwnOutput {true, true, false});

    std::vector<std::uint8_t> sysex {0xF0, 0x7E, 0x7F};
    for (int i = 0; i < 44; ++i)
        sysex.push_back(static_cast<std::uint8_t>(i));
    sysex.push_back(0xF7);
    std::vector<std::uint8_t> bytes {0x90, 60, 100, 0xF8};
    bytes.insert(bytes.end(), sysex.begin(), sysex.end());
    bytes.insert(bytes.end(), {0xFA, 0x80, 60, 0});
    writeAll(*pm.port(2), bytes);

    const auto in2 = collect(hub, 2, 4); // the device's own input reaches the engine
    REQUIRE(in2.size() == 4);
    const auto thru = collect(hub, 0, 4);
    REQUIRE(thru.size() == 4);
    CHECK(thru[0].bytes[0] == 0x90);
    CHECK(thru[1].bytes[0] == 0xF8); // THRU: everything
    CHECK(thru[2].bytes[0] == 0xFA);
    CHECK(thru[3].bytes[0] == 0x80);
    const auto merged = collect(hub, 1, 2);
    REQUIRE(merged.size() == 2);
    CHECK(merged[0].bytes[0] == 0x90);
    CHECK(merged[1].bytes[0] == 0x80); // F8 and FA filtered: our own clock and START/STOP are out there
    MidiInEvent extra;
    base::os::sleepForNs(20 * kMs);
    CHECK_FALSE(hub.popIn(1, extra));
    // The SysEx went through both, whole.
    const auto s0 = pm.stats(0), s1 = pm.stats(1);
    CHECK(s0.bytesIn == bytes.size());
    CHECK(s1.bytesIn == bytes.size() - 2);
    CHECK(s0.sysexAborted == 0);
    CHECK(s1.sysexAborted == 0);
    CHECK(s1.parseDropped == 0);
}

TEST_CASE("ports: MIDI queued during output startup reaches the new port")
{
    MidiHub hub;
    const auto map = base::threads::desktopThreadMap();
    platform::shared::LoopbackMidiSystem sys(2);
    midi::PortManager pm(hub, map);
    // Destroying the promise also wakes the writer if a requirement aborts the test early.
    std::promise<void> startWriter;
    REQUIRE(pm.attach(0, std::make_unique<StartupGatedPort>(loop(sys, 1), startWriter.get_future().share())).ok());
    midi::PortOptions inputOnly;
    inputOnly.output = false;
    REQUIRE(pm.attach(1, loop(sys, 2), inputOnly).ok());

    midi::Routing routing;
    routing.unitOut = 1u;
    routing.from[0] = 1u << 1;
    pm.setRouting(routing, {});
    writeAll(*pm.port(1), {0x90, 60, 100, 0x80, 60, 0});

    const auto deadline = base::os::monotonicNs() + 2000 * kMs;
    while (pm.stats(1).merged < 2 && base::os::monotonicNs() < deadline)
        base::os::sleepForNs(200'000);
    REQUIRE(pm.stats(1).merged == 2);
    startWriter.set_value();

    const auto received = collect(hub, 0, 2);
    const std::array<std::array<std::uint8_t, 3>, 2> expected {{{0x90, 60, 100}, {0x80, 60, 0}}};
    CAPTURE(received.size());
    CHECK(std::ranges::equal(received, expected, {}, &MidiInEvent::bytes));
}

TEST_CASE("ports: two inputs' SysEx merged into one output never interleave")
{
    MidiHub hub;
    const auto map = base::threads::desktopThreadMap();
    midi::PortManager pm(hub, map);
    platform::shared::LoopbackMidiSystem sys(3);
    REQUIRE(pm.attach(0, loop(sys, 1)).ok());
    midi::PortOptions inputOnly;
    inputOnly.output = false;
    REQUIRE(pm.attach(1, loop(sys, 2), inputOnly).ok());
    REQUIRE(pm.attach(2, loop(sys, 3), inputOnly).ok());
    midi::Routing r;
    r.unitOut = 1u;
    r.from[0] = (1u << 1) | (1u << 2);
    pm.setRouting(r, {});
    std::vector<std::uint8_t> a {0xF0, 0x01}, b {0xF0, 0x02};
    for (int i = 0; i < 600; ++i)
    {
        a.push_back(0x11);
        b.push_back(0x22);
    }
    a.push_back(0xF7);
    b.push_back(0xF7);
    // Both arrive in pieces, interleaved in time.
    for (std::size_t at = 0; at < a.size(); at += 50)
    {
        const std::size_t n = std::min<std::size_t>(50, a.size() - at);
        REQUIRE(pm.port(1)->write({a.data() + at, n}) == static_cast<int>(n));
        REQUIRE(pm.port(2)->write({b.data() + at, n}) == static_cast<int>(n));
        base::os::sleepForNs(kMs / 2);
    }
    const std::int64_t until = base::os::monotonicNs() + 2000 * kMs;
    while (pm.stats(0).bytesIn < a.size() + b.size() && base::os::monotonicNs() < until)
        base::os::sleepForNs(kMs);
    const auto st = pm.stats(0);
    CHECK(st.bytesIn == a.size() + b.size());
    CHECK(st.sysexAborted == 0); // a second F0 inside an open SysEx would abort it
    CHECK(st.parseDropped == 0);
}

TEST_CASE("ports: re-attaching a slot starts fresh threads on the same hub queues")
{
    MidiHub hub;
    const auto map = base::threads::desktopThreadMap();
    midi::PortManager pm(hub, map);
    platform::shared::LoopbackMidiSystem sys(2);
    for (int round = 0; round < 3; ++round)
    {
        REQUIRE(pm.attach(0, loop(sys, 1 + round % 2)).ok());
        engine::midi_rt::TimeAnchor a; // invalid: due at once
        hub.publishAnchor(a);
        MidiOutEvent e;
        e.size = 3;
        e.bytes = {0xB0, 7, static_cast<std::uint8_t>(round)};
        REQUIRE(hub.pushOut(e));
        hub.signalOut(0);
        const auto got = collect(hub, 0, 1);
        REQUIRE(got.size() == 1);
        CHECK(got[0].bytes[2] == round);
    }
}

TEST_CASE("ports: a tapped input (a controller port) goes to takeTapped, not to the engine")
{
    MidiHub hub;
    const auto map = base::threads::desktopThreadMap();
    midi::PortManager pm(hub, map);
    platform::shared::LoopbackMidiSystem sys(1);
    midi::PortOptions o;
    o.tap = true;
    REQUIRE(pm.attach(0, loop(sys, 1), o).ok());
    writeAll(*pm.port(0), {0x99, 36, 100, 0xFA, 0x89, 36, 0});
    std::vector<midi::TapMessage> got;
    std::array<midi::TapMessage, 8> buf {};
    const std::int64_t until = base::os::monotonicNs() + 2000 * kMs;
    while (got.size() < 3 && base::os::monotonicNs() < until)
    {
        const auto n = pm.takeTapped(0, buf);
        got.insert(got.end(), buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(n));
        if (n == 0)
            base::os::sleepForNs(200'000);
    }
    REQUIRE(got.size() == 3);
    CHECK(got[0].size == 3);
    CHECK(got[0].bytes[0] == 0x99);
    CHECK(got[0].bytes[2] == 100);
    CHECK(got[1].size == 1);
    CHECK(got[1].bytes[0] == 0xFA);
    CHECK(got[2].bytes[0] == 0x89);
    MidiInEvent e;
    CHECK_FALSE(hub.popIn(0, e));
    CHECK(pm.takeTapped(3, buf) == 0); // nothing attached there
}

TEST_CASE("ports: traffic counts what lights IN and OUT, on any path, and not the streams that run by themselves",
          "[midi-lights]")
{
    MidiHub hub;
    const auto map = base::threads::desktopThreadMap();
    midi::PortManager pm(hub, map);
    platform::shared::LoopbackMidiSystem sys(2);
    midi::PortOptions in, out;
    in.output = false;
    in.cc.channels[74] = 1; // a mapped CC: not for the engine
    in.tap = GENERATE(false, true); // a controller port
    out.input = false;
    REQUIRE(pm.attach(0, loop(sys, 1), in).ok());
    REQUIRE(pm.attach(1, loop(sys, 2), out).ok());
    const auto settle = [&](std::uint64_t received, std::uint64_t written, std::uint32_t lightIn, std::uint32_t lightOut) {
        const auto there = [&] {
            return pm.stats(0).messagesIn == received && pm.stats(1).written == written &&
                   pm.traffic().in == lightIn && pm.traffic().out == lightOut;
        };
        const auto until = base::os::monotonicNs() + 2000 * kMs;
        while (! there() && base::os::monotonicNs() < until)
            base::os::sleepForNs(200'000);
        CHECK(pm.stats(0).messagesIn == received);
        CHECK(pm.stats(1).written == written);
        CHECK(pm.traffic().in == lightIn);
        CHECK(pm.traffic().out == lightOut);
    };
    settle(0, 0, 0, 0);
    writeAll(*pm.port(0), {0xF8, 0xFE, 0xF1, 0x12, 0xF8}); // clock, active sensing, MTC
    settle(4, 0, 0, 0);
    writeAll(*pm.port(0), {0x90, 60, 100, 0xB0, 74, 5, 0xC0, 3, 0xFA}); // a note, the mapped CC, a program, Start
    settle(8, 0, 4, 0);

    const auto send = [&](std::uint8_t status, std::uint8_t size) {
        MidiOutEvent e;
        e.port = 1;
        e.size = size;
        e.bytes = {status, 60, 100};
        REQUIRE(hub.pushOut(e));
        hub.signalOut(1);
    };
    send(0xF8, 1);
    settle(8, 1, 4, 0);
    send(0x90, 3);
    settle(8, 2, 4, 1);

    midi::Routing thru;
    thru.thru = 2;
    thru.from[1] = 1;
    pm.setRouting(thru, {});
    writeAll(*pm.port(0), {0xF8, 0x80, 60, 0}); // passed on to the output
    settle(10, 4, 5, 2);
    writeAll(*pm.port(0), {0xF0, 0x7E, 0x01, 0xF7}); // a SysEx is one message
    const auto until = base::os::monotonicNs() + 2000 * kMs;
    while ((pm.traffic().in < 6 || pm.traffic().out < 3) && base::os::monotonicNs() < until)
        base::os::sleepForNs(200'000);
    CHECK(pm.traffic().in == 6);
    CHECK(pm.traffic().out == 3);
    pm.detach(0); // an unplugged port takes nothing back
    CHECK(pm.traffic().in == 6);
}
