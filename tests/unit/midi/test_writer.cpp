// midi/Writer and midi/DinBudget (plan §9.2): one deadline heap per port, class order, DIN pre-roll and backlog,
// stale ticks and notes on a stuck port, room in a full heap, partial writes, running status, atomic SysEx, the
// realtime queue.
#include "MidiRig.h"
#include "midi/Writer.h"

#include <catch_amalgamated.hpp>

#include <cstdlib>
#include <vector>

using miditest::FakePort;

namespace
{
constexpr std::int64_t kMs = 1'000'000;

std::vector<std::uint8_t> values(const FakePort& p)
{
    std::vector<std::uint8_t> v;
    for (const auto& b : p.bytes)
        v.push_back(b.value);
    return v;
}

bool pushAt(midi::Writer& w, std::int64_t at, std::initializer_list<std::uint8_t> b)
{
    const std::vector<std::uint8_t> v(b);
    return w.pushAt(at, v);
}

// Runs the writer as its thread would: wakes at each returned time until nothing waits (or `until`).
void run(midi::Writer& w, FakePort& port, std::int64_t until)
{
    std::int64_t t = port.now;
    for (int guard = 0; guard < 100000 && t <= until; ++guard)
    {
        port.now = t;
        const std::int64_t next = w.service(t, port);
        if (next == midi::Writer::kNever)
            return;
        t = next > t ? next : t + 1;
    }
}

// The same for a port that takes nothing before `openAt` (a USB host that does not read): while it is full the thread
// waits for POLLOUT, here 1 ms.
void runGate(midi::Writer& w, FakePort& port, std::int64_t until, std::int64_t openAt)
{
    std::int64_t t = port.now;
    for (int guard = 0; guard < 100000 && t <= until; ++guard)
    {
        port.now = t;
        port.accept = t < openAt ? 0 : -1;
        const std::int64_t next = w.service(t, port);
        if (next == midi::Writer::kNever)
            return;
        t = next > t ? next : t + kMs;
    }
}

std::vector<std::uint8_t> statuses(const FakePort& p) // the status bytes written, in order (no running status)
{
    std::vector<std::uint8_t> v;
    for (const auto& b : p.bytes)
        if (b.value >= 0x80)
            v.push_back(b.value);
    return v;
}
} // namespace

TEST_CASE("din budget: 320 us per byte, pre-roll, busy line, backlog")
{
    midi::DinBudget b(midi::DinBudget::kDinBytesPerSecond);
    CHECK(b.byteNs() == 320'000);
    CHECK(b.prerollNs(3) == 960'000);
    CHECK(b.writeAt(10 * kMs, 3) == 10 * kMs - 960'000);
    CHECK(b.doneAt(0, 3) == 960'000);
    b.wrote(0, 3);
    CHECK(b.backlogNs(0) == 960'000);
    CHECK(b.doneAt(500'000, 1) == 960'000 + 320'000); // the line is still busy
    CHECK(b.backlogNs(2 * kMs) == 0);
    midi::DinBudget usb(0);
    CHECK_FALSE(usb.limited());
    CHECK(usb.prerollNs(3) == 0);
}

TEST_CASE("writer: earliest deadline first, then Stop < SPP < Start / Continue < clock < channel, then arrival")
{
    midi::Writer w;
    w.configure({});
    FakePort port;
    pushAt(w, 300, {0x90, 60, 100});
    pushAt(w, 100, {0xB0, 7, 1});
    pushAt(w, 100, {0xF2, 0, 0});
    pushAt(w, 100, {0xF8});
    pushAt(w, 100, {0xB0, 7, 2});
    port.now = 100;
    CHECK(w.service(100, port) == 300); // the note is not due yet
    CHECK(values(port) == std::vector<std::uint8_t> {0xF2, 0, 0, 0xF8, 0xB0, 7, 1, 0xB0, 7, 2});
    CHECK(w.service(300, port) == midi::Writer::kNever);
    CHECK(values(port).size() == 13);
    CHECK(w.written() == 5);
    midi::Writer t;
    t.configure({});
    FakePort p2;
    pushAt(t, 0, {0x90, 60, 100});
    pushAt(t, 0, {0xF8});
    pushAt(t, 0, {0xFB});
    pushAt(t, 0, {0xF2, 8, 0});
    pushAt(t, 0, {0xFC});
    t.service(0, p2);
    CHECK(values(p2) == std::vector<std::uint8_t> {0xFC, 0xF2, 8, 0, 0xFB, 0xF8, 0x90, 60, 100});
}

TEST_CASE("writer: an engine event's deadline is its frame on the anchor plus lead and the port offset")
{
    midi::Writer w;
    midi::Writer::Config c;
    c.offsetNs = 2 * kMs;
    w.configure(c);
    engine::midi_rt::TimeAnchor a;
    a.frame = 1000;
    a.ns = 50 * kMs;
    a.nsPerFrame = 1.0e9 / base::kEngineRate;
    a.leadNs = 3 * kMs;
    a.valid = true;
    engine::midi_rt::MidiOutEvent e;
    e.frame = 1000 + static_cast<std::int64_t>(base::kEngineRate / 100); // 10 ms later
    e.size = 3;
    e.bytes = {0x90, 60, 100};
    REQUIRE(w.push(e, a));
    FakePort port;
    const std::int64_t due = w.service(0, port);
    CHECK(std::abs(due - (50 + 10 + 3 + 2) * kMs) <= 1);
}

TEST_CASE("writer: DIN pre-roll puts the last byte on the deadline, the backlog is bounded")
{
    midi::Writer w;
    midi::Writer::Config c;
    c.bytesPerSecond = midi::DinBudget::kDinBytesPerSecond;
    w.configure(c);
    FakePort port;
    pushAt(w, 10 * kMs, {0x90, 60, 100});
    CHECK(w.service(0, port) == 10 * kMs - 960'000);
    port.now = 10 * kMs - 960'000;
    w.service(port.now, port);
    REQUIRE(port.bytes.size() == 3);
    CHECK(w.late() == 0);

    // A burst due at once: the driver gets at most maxBacklog (20 ms) ahead of the line, the rest waits.
    midi::Writer burst;
    burst.configure(c);
    FakePort din;
    for (int i = 0; i < 100; ++i)
        pushAt(burst, 0, {0x90, static_cast<std::uint8_t>(i), 100});
    const std::int64_t next = burst.service(0, din);
    CHECK(din.bytes.size() == 21 * 3);
    CHECK(next > 0);
    CHECK(next <= 2 * kMs);
    run(burst, din, kMs * 1000);
    CHECK(din.bytes.size() == 300);
    CHECK(burst.empty());
    // Every message after the first ~21 is written no earlier than the line can take it.
    for (std::size_t i = 3 * 30; i < din.bytes.size(); i += 3)
        CHECK(din.bytes[i].timeNs >= static_cast<std::int64_t>(i / 3) * 960'000 - 21 * 960'000);
}

TEST_CASE("writer: on a stuck port a clock tick more than 50 ms late is dropped, a late note is still sent")
{
    midi::Writer w;
    w.configure({});
    FakePort port;
    port.accept = 0; // the host reads nothing: the port refuses the first message, and is stuck
    pushAt(w, 0, {0xB0, 7, 1});
    CHECK(w.service(0, port) == 0);
    CHECK(w.stuck());
    pushAt(w, 0, {0xF8});
    pushAt(w, 0, {0x90, 60, 100});
    pushAt(w, 30 * kMs, {0xF8});
    port.accept = -1;
    port.now = 60 * kMs;
    w.service(port.now, port);
    CHECK(w.staleClocks() == 1);
    CHECK(values(port) == std::vector<std::uint8_t> {0xB0, 7, 1, 0x90, 60, 100, 0xF8}); // the tick 30 ms late still goes
    CHECK(w.late() == 2);
    CHECK(w.worstLatenessNs() == 60 * kMs);
    CHECK_FALSE(w.stuck()); // the tick went out in time: the port takes data again
}

TEST_CASE("writer: a port that takes data drops nothing, however late the writer comes to it")
{
    // A receiver counting ticks would fall behind: a late tick or note on a port that never refused goes out.
    midi::Writer w;
    w.configure({});
    FakePort port;
    pushAt(w, 0, {0xF8});
    pushAt(w, 0, {0x90, 60, 100});
    port.now = 800 * kMs;
    w.service(port.now, port);
    CHECK(values(port) == std::vector<std::uint8_t> {0xF8, 0x90, 60, 100});
    CHECK(w.staleClocks() == 0);
    CHECK(w.staleNotes() == 0);
}

TEST_CASE("writer: a stuck port still gets its Start / Stop late, and none of its stale ticks")
{
    // Busy for 250 ms around a Stop: the Stop goes out when the port takes data again (a receiver that misses it
    // never stops); the ticks that went stale meanwhile are dropped, not sent in a burst behind it.
    midi::Writer w;
    w.configure({});
    FakePort port;
    for (int n = 0; n < 30; ++n) // a tick every 10 ms for 300 ms; Stop after the 4th, Start after the 28th
    {
        pushAt(w, n * 10 * kMs, {0xF8});
        if (n == 3)
            pushAt(w, n * 10 * kMs + 1, {0xFC});
        if (n == 27)
            pushAt(w, n * 10 * kMs + 1, {0xFA});
    }
    runGate(w, port, 400 * kMs, 250 * kMs);
    const auto got = statuses(port);
    int stops = 0, starts = 0, ticks = 0;
    for (const auto b : got)
    {
        stops += b == 0xFC ? 1 : 0;
        starts += b == 0xFA ? 1 : 0;
        ticks += b == 0xF8 ? 1 : 0;
    }
    REQUIRE_FALSE(got.empty());
    CHECK(got.front() == 0xFC); // the Stop first, when the port opens
    CHECK(stops == 1);
    CHECK(starts == 1);
    CHECK(ticks >= 5);       // the ticks from shortly before the opening on (≤ 50 ms stale)
    CHECK(ticks <= 30 - 19); // the ones more than 50 ms stale were not sent
    CHECK(w.staleClocks() == static_cast<std::uint64_t>(30 - ticks));
    // Once the port takes data every later tick goes out, so the ticks sent are the last `ticks` of the 30: each one
    // at most 50 ms after its own time (tick k at k · 10 ms).
    int k = 30 - ticks;
    for (const auto& b : port.bytes)
        if (b.value == 0xF8)
            CHECK(b.timeNs - 10 * kMs * k++ <= 50 * kMs);
}

TEST_CASE("writer: a stuck port's stale Note-Ons are dropped, also the one it refused; its Note-Offs still go out")
{
    // A host that reads nothing for 0.7 s: a note held across it must not sound 0.7 s late, and its Note-Off (and a
    // control change) must still arrive, so nothing hangs. The Note-On was the message the port refused.
    midi::Writer w;
    w.configure({});
    FakePort port;
    pushAt(w, 0, {0x90, 60, 100});
    pushAt(w, 100 * kMs, {0xB0, 7, 90});
    pushAt(w, 200 * kMs, {0x80, 60, 0});
    pushAt(w, 800 * kMs, {0x90, 62, 100}); // after: on time
    runGate(w, port, 1000 * kMs, 700 * kMs);
    CHECK(values(port) == std::vector<std::uint8_t> {0xB0, 7, 90, 0x80, 60, 0, 0x90, 62, 100});
    CHECK(w.staleNotes() == 1);
    CHECK(w.written() == 3);
    CHECK_FALSE(w.stuck());
}

TEST_CASE("writer: a full heap makes room for a Note-Off by dropping a Note-On, and for a Start by dropping a tick")
{
    {
        // Note-Ons waiting for their deadline fill the heap; the Note-Off that follows must not be the one dropped
        // (its note would hang).
        midi::Writer w;
        w.configure({});
        for (int i = 0; i < midi::Writer::kCapacity; ++i)
            REQUIRE(pushAt(w, 1000 + i, {0x90, static_cast<std::uint8_t>(i % 128), 100}));
        CHECK(pushAt(w, 1000 + midi::Writer::kCapacity, {0x80, 1, 0}));
        CHECK(w.dropped() == 1);
        CHECK_FALSE(pushAt(w, 0, {0x90, 1, 100})); // a Note-On makes no room
        CHECK(w.dropped() == 2);
        FakePort port;
        run(w, port, 1'000'000);
        int ons = 0, offs = 0;
        for (const auto b : statuses(port))
            (b == 0x80 ? offs : ons) += 1;
        CHECK(offs == 1);
        CHECK(ons == midi::Writer::kCapacity - 1);
        CHECK(port.bytes[0].value == 0x90);
        CHECK(port.bytes[1].value == 1); // the oldest Note-On (key 0) went
    }
    {
        // A Stop waits on a port that does not read; the ticks behind it fill the heap. A later Start takes a stale
        // tick's place: when the host reads again it gets the Stop and then the Start.
        midi::Writer w;
        w.configure({});
        FakePort port;
        pushAt(w, 0, {0xFC});
        port.accept = 0;
        CHECK(w.service(0, port) == 0);
        for (int n = 0; n < midi::Writer::kCapacity; ++n)
            REQUIRE(pushAt(w, 1 + n, {0xF8}));
        CHECK(pushAt(w, 2 + midi::Writer::kCapacity, {0xFA}));
        runGate(w, port, 700 * kMs, 600 * kMs);
        std::vector<std::uint8_t> transport;
        for (const auto b : statuses(port))
            if (b != 0xF8)
                transport.push_back(b);
        CHECK(transport == std::vector<std::uint8_t> {0xFC, 0xFA});
    }
}

TEST_CASE("writer: making room in a full heap never drops a sustain-off, an All Notes Off or a Stop")
{
    // A heap full of control changes, its oldest a sustain-off, an All Notes Off and a Stop: a Note-Off that needs
    // room takes a CC 7's place.
    midi::Writer w;
    w.configure({});
    REQUIRE(pushAt(w, 0, {0xB0, 64, 0}));  // sustain off
    REQUIRE(pushAt(w, 1, {0xB0, 123, 0})); // All Notes Off
    REQUIRE(pushAt(w, 2, {0xFC}));         // Stop
    for (int i = 3; i < midi::Writer::kCapacity; ++i)
        REQUIRE(pushAt(w, i, {0xB0, 7, static_cast<std::uint8_t>(i % 128)}));
    CHECK(pushAt(w, midi::Writer::kCapacity, {0x80, 1, 0}));
    FakePort port;
    run(w, port, 1'000'000);
    int sustainOff = 0, allOff = 0, stops = 0, offs = 0, volume = 0;
    for (std::size_t i = 0; i < port.bytes.size(); ++i)
    {
        const auto b = port.bytes[i].value;
        const auto d1 = i + 1 < port.bytes.size() ? port.bytes[i + 1].value : 0;
        sustainOff += b == 0xB0 && d1 == 64 ? 1 : 0;
        allOff += b == 0xB0 && d1 == 123 ? 1 : 0;
        stops += b == 0xFC ? 1 : 0;
        offs += b == 0x80 ? 1 : 0;
        volume += b == 0xB0 && d1 == 7 ? 1 : 0;
    }
    CHECK(sustainOff == 1);
    CHECK(allOff == 1);
    CHECK(stops == 1);
    CHECK(offs == 1);
    CHECK(volume == midi::Writer::kCapacity - 4);
}

TEST_CASE("writer: merged input keeps its arrival order whatever the status")
{
    midi::Writer w;
    w.configure({});
    FakePort port;
    for (const auto& m : {std::vector<std::uint8_t> {0x90, 60, 100}, {0xF8}, {0xFA}, {0xF2, 1, 0}})
        w.pushMerged(5, m);
    w.service(5, port);
    CHECK(values(port) == std::vector<std::uint8_t> {0x90, 60, 100, 0xF8, 0xFA, 0xF2, 1, 0});
}

TEST_CASE("writer: a bank/program group precedes its note on a byte-limited DIN port", "[as1-scene]")
{
    miditest::Rig r;
    r.setType(0, model::TrackType::As1);
    engine::midi_rt::TxTrack tx;
    tx.bankLsb = 7;
    tx.program = 41;
    tx.notes[0] = 60;
    r.midi().setTrack(0, 0, tx);
    r.press(0);
    r.e->processBlock();
    midi::Writer writer;
    midi::Writer::Config config;
    config.bytesPerSecond = 3125;
    writer.configure(config);
    engine::midi_rt::TimeAnchor anchor;
    anchor.valid = true;
    anchor.ns = 10 * kMs;
    engine::midi_rt::MidiOutEvent event;
    while (r.midi().hub().popOut(0, event))
        if (event.bytes[0] < 0xf0)
            REQUIRE(writer.push(event, anchor));
    FakePort port;
    port.accept = 1;
    run(writer, port, 50 * kMs);
    REQUIRE(writer.empty());
    const auto bytes = values(port);
    REQUIRE(bytes.size() == 23);
    CHECK(std::vector<std::uint8_t>(bytes.begin(), bytes.end() - 1) ==
          std::vector<std::uint8_t>{0xb0, 99, 8, 0xb0, 98, 6, 0xb0, 6, 0, 0xb0, 38, 1,
                                    0xb0, 0, 0, 0xb0, 32, 7, 0xc0, 41, 0x90, 60});
    CHECK(bytes.back() != 0);
}

TEST_CASE("writer: a partial write resumes with the rest before anything else")
{
    midi::Writer w;
    w.configure({});
    FakePort port;
    port.accept = 2;
    pushAt(w, 0, {0x90, 60, 100});
    pushAt(w, 0, {0x80, 60, 0});
    CHECK(w.service(0, port) == 0); // full: wait for POLLOUT
    CHECK(port.bytes.size() == 2);
    port.accept = 0;
    CHECK(w.service(1, port) == 1);
    port.accept = -1;
    CHECK(w.service(2, port) == midi::Writer::kNever);
    CHECK(values(port) == std::vector<std::uint8_t> {0x90, 60, 100, 0x80, 60, 0});
}

TEST_CASE("writer: optional running status, cancelled by system common, kept across realtime")
{
    midi::Writer w;
    midi::Writer::Config c;
    c.runningStatus = true;
    w.configure(c);
    FakePort port;
    pushAt(w, 0, {0x90, 60, 100});
    pushAt(w, 1, {0x90, 62, 100});
    pushAt(w, 2, {0xF8});
    pushAt(w, 3, {0x90, 64, 100});
    pushAt(w, 4, {0xF2, 0, 0});
    pushAt(w, 5, {0x90, 65, 100});
    pushAt(w, 6, {0xB0, 7, 1});
    run(w, port, 10);
    CHECK(values(port) == std::vector<std::uint8_t> {0x90, 60, 100, 62, 100, 0xF8, 64, 100, 0xF2, 0, 0, 0x90, 65, 100,
                                                     0xB0, 7, 1});
    midi::Writer plain;
    plain.configure({});
    FakePort p2;
    pushAt(plain, 0, {0x90, 60, 100});
    pushAt(plain, 1, {0x90, 62, 100});
    run(plain, p2, 10);
    CHECK(p2.bytes.size() == 6);
}

TEST_CASE("writer: a merged SysEx goes out whole, only realtime cuts into one open on the wire")
{
    midi::Writer w;
    w.configure({});
    FakePort port;
    const std::vector<std::uint8_t> a {0xF0, 0x7E, 0x7F}, b {0x06, 0x01, 0xF7};
    w.pushSysex(a, false, false);
    pushAt(w, 0, {0x90, 60, 100});
    w.service(0, port);
    CHECK(values(port) == std::vector<std::uint8_t> {0x90, 60, 100}); // the SysEx waits until it is complete
    w.pushSysex(b, true, false);
    pushAt(w, 0, {0x80, 60, 0});
    w.service(0, port);
    CHECK(values(port) ==
          std::vector<std::uint8_t> {0x90, 60, 100, 0xF0, 0x7E, 0x7F, 0x06, 0x01, 0xF7, 0x80, 60, 0});

    // A SysEx too long to hold is streamed; while it is open only realtime may cut in.
    midi::Writer s;
    s.configure({});
    FakePort p2;
    std::vector<std::uint8_t> big {0xF0};
    big.resize(midi::Writer::kSysexBytes / 2 + 10, 0x11);
    s.pushSysex(big, false, false);
    pushAt(s, 0, {0x90, 60, 100});
    pushAt(s, 0, {0xF8});
    const std::int64_t next = s.service(0, p2);
    CHECK(next > 0);
    CHECK(p2.bytes.size() == big.size() + 1);
    CHECK(p2.bytes.back().value == 0xF8);
    const std::vector<std::uint8_t> end {0xF7};
    s.pushSysex(end, true, false);
    s.service(next, p2);
    REQUIRE(p2.bytes.size() == big.size() + 5);
    CHECK(p2.bytes[big.size() + 1].value == 0xF7);
    CHECK(p2.bytes[big.size() + 2].value == 0x90);
}

TEST_CASE("writer: an aborted SysEx is closed with F7; a full buffer drops and counts")
{
    midi::Writer w;
    w.configure({});
    FakePort port;
    const std::vector<std::uint8_t> a {0xF0, 0x41, 0x10};
    w.pushSysex(a, true, true);
    w.service(0, port);
    CHECK(values(port) == std::vector<std::uint8_t> {0xF0, 0x41, 0x10, 0xF7});
    std::vector<std::uint8_t> huge(midi::Writer::kSysexBytes + 1, 0x22);
    CHECK_FALSE(w.pushSysex(huge, false, false));
    CHECK(w.dropped() == 1);
}

TEST_CASE("writer: single realtime bytes use the port's realtime queue where it has one")
{
    midi::Writer w;
    midi::Writer::Config c;
    c.realtimeQueue = true;
    w.configure(c);
    FakePort port;
    pushAt(w, 0, {0xF8});
    pushAt(w, 0, {0xFA});
    pushAt(w, 0, {0x90, 60, 100});
    w.service(0, port);
    CHECK(port.realtime == std::vector<std::uint8_t> {0xFA, 0xF8}); // the Start before the tick
    CHECK(values(port) == std::vector<std::uint8_t> {0x90, 60, 100});
}

TEST_CASE("writer: clear drops everything waiting, the heap rejects past its capacity")
{
    midi::Writer w;
    w.configure({});
    for (int i = 0; i < midi::Writer::kCapacity; ++i)
        REQUIRE(pushAt(w, i, {0xF8}));
    CHECK_FALSE(pushAt(w, 0, {0xF8}));
    CHECK(w.dropped() == 1);
    w.clear();
    CHECK(w.empty());
    FakePort port;
    CHECK(w.service(0, port) == midi::Writer::kNever);
    CHECK(port.bytes.empty());
}

TEST_CASE("writer: an engine Stop drops the unit's own clock ticks queued at or after it, nothing else")
{
    // A followed master's Stop is stamped where it was heard; the ticks the unit had rendered past it (its output
    // latency ahead) the master never sent, so they must not go out. Ticks before it, merged (thru) ticks, notes and
    // a later Start stay.
    midi::Writer w;
    w.configure(midi::Writer::Config{});
    engine::midi_rt::TimeAnchor a;
    a.frame = 0;
    a.ns = 0;
    a.nsPerFrame = 1.0e9 / base::kEngineRate;
    a.leadNs = 0;
    a.valid = true;
    const auto at = [](double ms) { return static_cast<std::int64_t>(ms * base::kEngineRate / 1000.0); };
    const auto push = [&](double ms, std::initializer_list<std::uint8_t> b)
    {
        engine::midi_rt::MidiOutEvent e;
        e.frame = at(ms);
        e.size = static_cast<std::uint8_t>(b.size());
        std::size_t i = 0;
        for (const auto x : b)
            e.bytes[i++] = x;
        REQUIRE(w.push(e, a));
    };
    push(10.0, {0xF8});          // before the Stop: sent
    push(20.0, {0xF8});          // at the Stop: dropped
    push(30.0, {0xF8});          // after it: dropped
    push(26.0, {0x90, 60, 100}); // a note: kept
    const std::vector<std::uint8_t> thru{0xF8};
    REQUIRE(w.pushMerged(25 * kMs, thru)); // a merged master tick: kept
    push(20.0, {0xFC});
    push(40.0, {0xFA}); // a Start after it, and its clock: a new run, kept
    push(50.0, {0xF8});
    FakePort port;
    run(w, port, 200 * kMs);
    CHECK(statuses(port) == std::vector<std::uint8_t>{0xF8, 0xFC, 0xF8, 0x90, 0xFA, 0xF8});
}
