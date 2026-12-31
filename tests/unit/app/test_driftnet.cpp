#include "app/DriftNet.h"
#include "app/DriftNetDiscovery.h"
#include "app/DriftNetRoute.h"
#include "app/SettingsValues.h"
#include "base/os/Time.h"
#include "engine/Engine.h"
#include "engine/scene/SceneImage.h"
#include "fx/EffectRegistryOrder.h"

#include <catch_amalgamated.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <numbers>
#include <optional>
#include <sstream>
#include <vector>

#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

using namespace app::driftnet;

static bool pop(engine::TrackTap& tap, engine::TrackTap::Block& block)
{
    return tap.consume(
        [&](const auto& src)
        {
            block = src;
            for (int r = 0; r < engine::TrackTap::kChannels; ++r) // silent rows hold old audio
                if (! src.has(r))
                    block.samples[static_cast<std::size_t>(r)].fill(0.0f);
        });
}

TEST_CASE("DriftNet filters destinations and encodes both L24 streams", "[driftnet]")
{
    CHECK(destination("239.16.0.16")->octets[3] == 16);
    CHECK(destination("127.0.0.1") == base::os::Ipv4::loopback());
    for (auto s : {"", "off", "0.0.0.0", "224.0.0.1", "255.255.255.255", "2.3.4", "2.3.4.256", "2.3.4.5."})
        CHECK_FALSE(destination(s));
    Audio audio{};
    audio[0][0] = -1;
    audio[7][0] = 1.1f;
    audio[8][0] = 0.5f;
    audio[15][47] = -0.25f;
    audio[1][0] = std::numeric_limits<float>::quiet_NaN();
    Packet lo, hi;
    encode(lo, audio, 0, 65535, 0x11223344, 0x11223345, true);
    encode(hi, audio, 1, 0, 0x11223344, 0x91223345, false);
    const unsigned expected[] = {128, 224, 255, 255, 17, 34, 51, 68, 17, 34, 51, 69, 128, 0, 0, 0, 0, 0};
    for (std::size_t i = 0; i < std::size(expected); ++i)
        CHECK(std::to_integer<unsigned>(lo[i]) == expected[i]);
    CHECK(lo.size() == 1164);
    CHECK(lo[33] == std::byte{127});
    CHECK(lo[35] == std::byte{255});
    CHECK(hi[1] == std::byte{96});
    CHECK(hi[12] == std::byte{64});
    CHECK(hi[1161] == std::byte{224});
}

TEST_CASE("DriftNet track tap respects the strip mask and mute ramp without blocking", "[driftnet]")
{
    engine::TrackTap tap;
    std::array<engine::StereoBlock, base::kTracks> tracks{};
    tracks[0].l[4] = 1;
    tracks[9].r[4] = -1;
    float gain[base::kBlockFrames]{};
    gain[4] = 0.5f;
    for (std::size_t i = 0; i < engine::TrackTap::kCapacity + 2; ++i)
        tap.capture(tracks, 1u << 9, gain);
    CHECK(tap.dropped() == 2);
    engine::TrackTap::Block b;
    REQUIRE(pop(tap, b));
    CHECK(b.samples[0][4] == 0.0f);
    CHECK(b.samples[9][4] == -0.25f);
    while (pop(tap, b))
    {
    }
    auto e = std::make_unique<engine::Engine>();
    e->prepare({});
    e->setTrackTap(&tap);
    e->process({.frames = 2 * base::kBlockFrames});
    REQUIRE(pop(tap, b));
    CHECK(b.index == engine::TrackTap::kCapacity + 2);
    REQUIRE(pop(tap, b));
    CHECK(b.index == engine::TrackTap::kCapacity + 3);
    for (const auto& channel : b.samples)
        CHECK(channel == std::array<float, base::kBlockFrames>{});
}

TEST_CASE("DriftNet converts 44.1 kHz blocks to paired millisecond packets and re-primes on gaps", "[driftnet]")
{
    auto converter = std::make_unique<Converter>(64, true, true);
    REQUIRE(converter->channels() == kTotal);
    Audio out;
    engine::TrackTap::Block b{};
    for (std::size_t c = 0; c < b.samples.size(); ++c)
        b.samples[c].fill(static_cast<float>(c + 1) / 32);
    int played = 0;
    for (int tick = 0; tick < 1000; ++tick)
    {
        while ((b.index + 1) * base::kBlockFrames <= static_cast<unsigned>((tick + 1) * 441 / 10))
        {
            converter->append(b);
            ++b.index;
        }
        const auto now = (tick + 1) * PacketClock::kPeriod;
        converter->observe(now);
        if (converter->render(out, now))
            ++played;
    }
    CHECK(played >= 995);
    CHECK(converter->resets() == 0);
    for (std::size_t c = 0; c < out.size(); ++c)
        CHECK(std::abs(out[c][47] - b.samples[c][0]) < 0.0001f);
    // Delayed producer, no data loss. Retrying an empty render must preserve history.
    const auto end = 1001 * PacketClock::kPeriod;
    while (converter->render(out, end))
    {
    }
    CHECK_FALSE(converter->render(out, end));
    CHECK(converter->resets() == 0);
    converter->append(b);
    REQUIRE(converter->render(out, end));
    b.index += 2;
    converter->append(b);
    CHECK_FALSE(converter->render(out, end));
    CHECK(converter->resets() == 1);
}

static void enableAllInputs(engine::Engine& e)
{
    for (int t = 0; t < base::kTracks; ++t)
    {
        e.router().setTrackParam(0, t, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Thru));
        e.router().setTrackParam(0, t, engine::notes::TrackField::Input, static_cast<float>(model::input::kCodeLine));
    }
}

TEST_CASE("DriftNet carries all sixteen live strips and follows the global mute", "[driftnet]")
{
    engine::TrackTap tap;
    auto e = std::make_unique<engine::Engine>();
    e->prepare({});
    e->setTrackTap(&tap);
    enableAllInputs(*e);
    std::array<float, base::kBlockFrames> left{}, right{};
    left.fill(0.03f);
    right.fill(0.01f);
    const float* inputs[] = {left.data(), right.data()};
    engine::TrackTap::Block block;
    const auto process = [&]
    {
        {
            base::rt::ScopedRealtimeThread rt;
            e->process({.in = inputs, .numIn = 2, .frames = base::kBlockFrames});
        }
        REQUIRE(pop(tap, block));
    };
    for (int i = 0; i < 70; ++i)
        process();
    for (int t = 0; t < base::kTracks; ++t)
        CHECK(std::fabs(block.samples[t].back() - 0.02f) < 0.00001f);
    e->outputs().router().setMuteAll(true);
    process();
    CHECK(block.samples[0].back() < block.samples[0].front());
    process();
    for (const auto& channel : block.samples)
        CHECK(channel == std::array<float, base::kBlockFrames>{});
}

TEST_CASE("DriftNet master switches sides of the analog loop without changing main or cue", "[driftnet]")
{
    using Block = std::array<float, base::kBlockFrames>;
    auto e = std::make_unique<engine::Engine>();
    engine::EngineConfig config;
    config.topology.outputs |= engine::bit(engine::OutPort::Phones) | engine::bit(engine::OutPort::FilterSend);
    e->prepare(config);
    engine::scene::SceneImage scene;
    scene.afs = {.active = true, .track = -1};
    e->installScene(scene);
    e->router().setTrackParam(0, 0, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Thru));
    e->router().setTrackParam(0, 0, engine::notes::TrackField::Input, static_cast<float>(model::input::kCodeLine));
    engine::TrackTap tap;
    tap.activate(true);
    e->setTrackTap(&tap);
    Block left, right, retL, retR;
    left.fill(0.25f);
    right.fill(-0.25f);
    retL.fill(0.125f);
    retR.fill(-0.375f);
    const float* in[] = {left.data(), right.data(), retL.data(), retR.data()};
    std::array<Block, engine::Engine::kOutputs> audio{};
    std::array<float*, engine::Engine::kOutputs> out{};
    for (std::size_t c = 0; c < out.size(); ++c)
        out[c] = audio[c].data();
    engine::TrackTap::Block capture{};
    for (int n = 0; n < 72; ++n)
    {
        if (n == 66 || n == 69)
            tap.setPreFilter(n == 66);
        {
            base::rt::ScopedRealtimeThread rt;
            e->process({.in = in, .numIn = 4, .out = out.data(), .numOut = engine::Engine::kOutputs,
                        .frames = base::kBlockFrames});
        }
        REQUIRE(pop(tap, capture));
        if (n < 64)
            continue;
        const bool pre = n >= 66 && n < 69;
        constexpr int bus = engine::TrackTap::kBusBase;
        CHECK(capture.samples[bus] == (pre ? left : retL));
        CHECK(capture.samples[bus + 1] == (pre ? right : retR));
        CHECK(capture.samples[bus + 2] == Block{});
        CHECK(capture.samples[bus + 3] == Block{});
        CHECK(audio[0] == retL);
        CHECK(audio[1] == retR);
        constexpr int phones = 2 * static_cast<int>(engine::OutPort::Phones);
        CHECK(capture.samples[bus + 4] == audio[phones]);
        CHECK(capture.samples[bus + 5] == audio[phones + 1]);
        CHECK(capture.samples[bus + 4].back() != 0.0f);
    }
}

TEST_CASE("DriftNet captures only the processed stereo send return and follows its level", "[driftnet]")
{
    using Block = std::array<float, base::kBlockFrames>;
    auto e = std::make_unique<engine::Engine>();
    e->prepare({});
    e->installScene(engine::scene::SceneImage{});
    e->router().setTrackParam(0, 0, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Thru));
    e->router().setTrackParam(0, 0, engine::notes::TrackField::Input, static_cast<float>(model::input::kCodeLine));
    e->mixer().setStrip(0, 0, {.send = 100}, 0);
    const int compressor = fx::typeIndexOf(e->fx().types(fx::SlotKind::Send), "compressor");
    REQUIRE(compressor >= 0);
    e->fx().setType(engine::fxbank::kSendSlot, compressor);
    engine::TrackTap tap;
    tap.activate(true);
    e->setTrackTap(&tap);
    Block left, right;
    left.fill(0.25f);
    right.fill(-0.125f);
    const float* in[] = {left.data(), right.data()};
    engine::TrackTap::Block capture{};
    for (int n = 0; n < 128; ++n)
    {
        if (n == 64)
            e->mixer().setGlobal(engine::mix::GlobalParam::SendReturnVolume, 0);
        {
            base::rt::ScopedRealtimeThread rt;
            e->process({.in = in, .numIn = 2, .frames = base::kBlockFrames});
        }
        REQUIRE(pop(tap, capture));
        if (n == 63 || n == 127)
        {
            REQUIRE(e->mixer().sendReturnActive());
            const auto& wet = e->mixer().sendReturn();
            constexpr int fx = engine::TrackTap::kBusBase + 2;
            CHECK(std::equal(capture.samples[fx].begin(), capture.samples[fx].end(), wet.l));
            CHECK(std::equal(capture.samples[fx + 1].begin(), capture.samples[fx + 1].end(), wet.r));
            CHECK((capture.samples[fx].back() > 0.0f) == (n == 63));
            CHECK((capture.samples[fx + 1].back() < 0.0f) == (n == 63));
            CHECK(capture.samples[0].back() > 0.0f);
        }
    }
}

TEST_CASE("DriftNet leaves local output bit identical even when the network stops draining", "[driftnet]")
{
    using Block = std::array<float, base::kBlockFrames>;
    using Outputs = std::array<Block, engine::Engine::kOutputs>;
    auto tap = std::make_unique<engine::TrackTap>();
    tap->setPeriod(1024); // 32 slots
    auto local = std::make_unique<engine::Engine>();
    auto linked = std::make_unique<engine::Engine>();
    for (auto* e : {local.get(), linked.get()})
    {
        e->prepare({});
        enableAllInputs(*e);
    }
    linked->setTrackTap(tap.get());
    Block left{}, right{};
    const float* in[] = {left.data(), right.data()};
    const auto render = [&](engine::Engine& e, Outputs& audio)
    {
        std::array<float*, engine::Engine::kOutputs> out{};
        for (std::size_t c = 0; c < audio.size(); ++c)
            out[c] = audio[c].data();
        base::rt::ScopedRealtimeThread rt;
        e.process({.in = in, .numIn = 2, .out = out.data(), .numOut = engine::Engine::kOutputs,
                   .frames = base::kBlockFrames});
    };
    bool heardWhileFull = false;
    for (int n = 0; n < 160; ++n)
    {
        for (std::size_t i = 0; i < left.size(); ++i)
        {
            left[i] = static_cast<float>((n + static_cast<int>(i)) % 31 - 15) * 0.001f;
            right[i] = -0.5f * left[i];
        }
        if (n == 104 || n == 108)
            for (auto* e : {local.get(), linked.get()})
                e->outputs().router().setMuteAll(n == 104);
        if (n == 128)
            tap->deactivate();
        if (n == 144)
            tap->activate();
        Outputs reference{}, actual{};
        render(*local, reference);
        render(*linked, actual);
        REQUIRE(std::memcmp(reference.data(), actual.data(), sizeof(Outputs)) == 0);
        if (n < 64 || n >= 144)
            REQUIRE(tap->consume([](const auto&) {}));
        if (n < 128 && tap->dropped() != 0 && std::abs(actual[0].back()) > 0.0001f)
            heardWhileFull = true;
    }
    CHECK(heardWhileFull);
    CHECK(tap->dropped() == 64 - tap->capacity());
}

TEST_CASE("DriftNet trims stale slots and keeps every channel aligned across ring wraps", "[driftnet]")
{
    engine::TrackTap tap;
    std::array<engine::StereoBlock, base::kTracks> tracks{};
    const auto write = [&](unsigned index) {
        for (std::size_t c = 0; c < tracks.size(); ++c)
            for (int f = 0; f < base::kBlockFrames; ++f)
                tracks[c].l[f] = tracks[c].r[f] =
                    static_cast<float>(index * 1024 + c * base::kBlockFrames + f);
        tap.capture(tracks, 0xffff, nullptr);
    };
    auto converter = std::make_unique<Converter>(64, true);
    const auto prime = converter->primeBlocks();
    REQUIRE(prime == 3); // 136 frames: a burst, a block and the 32-tap filter's 8 extra frames
    const auto capacity = engine::TrackTap::kCapacity;
    for (unsigned i = 0; i < capacity + 3; ++i)
        write(i);
    REQUIRE(tap.dropped() == 3);
    REQUIRE(tap.trim(prime) == capacity - prime);
    REQUIRE(tap.trim(prime) == 0);
    const auto read = [&](unsigned index) {
        bool intact = true;
        const auto received = tap.consume([&](const auto& block) {
            intact = block.index == index;
            for (std::size_t c = 0; c < tracks.size(); ++c)
                for (int f = 0; f < base::kBlockFrames; ++f)
                    if (block.samples[c][f] != static_cast<float>(index * 1024 + c * base::kBlockFrames + f))
                        intact = false;
        });
        REQUIRE(received);
        REQUIRE(intact);
    };
    for (unsigned i = capacity - prime; i < capacity; ++i)
        read(i);
    for (unsigned i = capacity + 3; i < 4 * capacity; ++i)
    {
        write(i);
        read(i);
    }
    REQUIRE_FALSE(tap.consume([](const auto&) {}));
}

TEST_CASE("DriftNet bounds startup latency without trimming ongoing bursts", "[driftnet]")
{
    auto converter = std::make_unique<Converter>(64, true, true);
    engine::TrackTap::Block block{};
    Audio out;
    for (unsigned n = 0; n < 16; ++n)
    {
        block.index = n;
        for (auto& channel : block.samples)
            channel.fill(static_cast<float>(n) / 32.0f);
        converter->append(block);
    }
    // 1024 queued frames against a 136-frame prime: 13 whole blocks go.
    REQUIRE(converter->render(out, 0));
    REQUIRE(converter->trimmed() == 13);
    for (const auto& channel : out)
        CHECK(std::abs(channel[24] - 13.0f / 32.0f) < 0.00001f);
    for (unsigned n = 16; n < 20; ++n)
    {
        block.index = n;
        converter->append(block);
    }
    REQUIRE(converter->render(out, 0));
    REQUIRE(converter->trimmed() == 13);
    REQUIRE(converter->resets() == 0);
}

TEST_CASE("DriftNet pairs Mac sends and preserves sample time across late production", "[driftnet]")
{
    constexpr auto ms = PacketClock::kPeriod;
    PacketClock direct(false);
    direct.anchor(100 * ms);
    CHECK(direct.deadline() == 101 * ms);
    CHECK(direct.firstSend() == direct.deadline());
    CHECK(direct.prepareAt() == direct.deadline() - 350'000);
    auto ts = direct.timestamp(true);
    CHECK(ts == 4800);
    direct.sent(ts);
    CHECK_FALSE(direct.empty(103 * ms, false));
    CHECK(direct.empty(106 * ms, false));
    CHECK(direct.deadline() == 107 * ms);
    CHECK(direct.timestamp(false) == ts + 48);
    direct.sent(0xffffffd0u);
    CHECK(direct.timestamp(false) == 0);

    PacketClock multicast(false, true);
    multicast.anchor(100 * ms);
    CHECK(multicast.firstSend() == multicast.deadline() - ms / 2);
    CHECK(multicast.prepareAt() == multicast.firstSend() - 150'000);
    PacketClock external(true);
    external.anchor(100 * ms);
    CHECK(external.firstSend() == external.deadline() - ms / 2);
    CHECK(external.prepareAt() == multicast.prepareAt());
    external.sent(external.timestamp(true));
    CHECK_FALSE(external.empty(106 * ms, false));
    CHECK(external.deadline() == 102 * ms);
    external.anchor(123 * ms);
    CHECK(external.timestamp(false) == 123 * 48);
}

TEST_CASE("DriftNet rebases cannot keep a stalled source alive indefinitely", "[driftnet]")
{
    constexpr auto ms = PacketClock::kPeriod;
    for (bool multicast : {false, true})
    {
        PacketClock clock(false, multicast);
        clock.anchor(100 * ms);
        const auto ts = clock.timestamp(true);
        clock.sent(ts);
        for (int tick = 105; tick <= 121; tick += 4)
        {
            REQUIRE(clock.empty(tick * ms, false));
            CHECK(clock.remaining(tick * ms, false) > -PacketClock::kStale);
            CHECK(clock.timestamp(false) == ts + kFrames);
        }
        CHECK(clock.deadline() == 122 * ms);
        CHECK(clock.remaining(122 * ms, false) == -PacketClock::kStale);
        clock.anchor(122 * ms);
        CHECK(clock.remaining(122 * ms, true) == ms);
        clock.sent(clock.timestamp(true));
        CHECK(clock.remaining(124 * ms, false) == 0);
    }
}

TEST_CASE("DriftNet packs every L24 lane exactly including halfway and invalid inputs", "[driftnet]")
{
    constexpr float scale = 8388608.0f;
    const float edges[] = {0, -0.0f, 1, -1, 1.25f, -1.25f, 0.5f / scale, -0.5f / scale,
                           1.5f / scale, -1.5f / scale, 2.5f / scale, -2.5f / scale,
                           1 - 0.5f / scale, -1 + 0.5f / scale, 2097154.75f / scale, -2097154.75f / scale,
                           std::numeric_limits<float>::quiet_NaN(),
                           std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(),
                           std::numeric_limits<float>::max(), std::numeric_limits<float>::lowest()};
    std::uint32_t seed = 42;
    Audio audio;
    for (int pass = 0; pass < 64; ++pass)
    {
        for (auto& channel : audio)
            for (auto& x : channel)
            {
                seed = seed * 1664525u + 1013904223u;
                x = pass == 0 ? edges[seed % std::size(edges)]
                              : (static_cast<float>(seed >> 8) - scale) / (scale * 0.8f);
            }
        for (const bool stereo : {false, true})
        for (unsigned flow = 0; flow < kFlows; ++flow)
        {
            Packet packet;
            encode(packet, audio, flow, 0, 0, 1, false, stereo ? Layout::Stereo : Layout::Mono);
            REQUIRE(std::to_integer<unsigned>(packet[1]) == (stereo ? 97u : 96u));
            std::size_t pos = 12;
            bool equal = true;
            for (int i = 0; i < kFrames; ++i)
                for (int c = 0; c < width(flow, stereo); ++c)
                {
                    const float x = audio[firstChannel(flow) + c][i];
                    const auto y = std::isfinite(x) ? std::clamp(x * scale, -scale, scale - 1.0f) : 0.0f;
                    // GCC can narrow nearbyint(double(y)) to nearbyintf.
                    // On the unit ABI that rounds 2097154.75 to 2097154.
                    // Check nearest-even independently of the math library.
                    const auto magnitude = std::abs(y);
                    auto whole = static_cast<std::int32_t>(magnitude);
                    const float fraction = magnitude - static_cast<float>(whole);
                    if (fraction > 0.5f || (fraction == 0.5f && (whole & 1)))
                        ++whole;
                    const auto ref = static_cast<std::uint32_t>(y < 0 ? -whole : whole);
                    for (int shift : {16, 8, 0})
                        equal &= packet[pos++] == static_cast<std::byte>(ref >> shift);
                }
            REQUIRE(pos == packetBytes(flow, stereo));
            REQUIRE(equal);
            REQUIRE(std::all_of(packet.begin() + pos, packet.end(), [](std::byte b) { return b == std::byte {}; }));
        }
    }
}

TEST_CASE("DriftNet can prepare a staggered pair early without changing the source rate", "[driftnet]")
{
    // An independent 44.1 kHz producer commits 64-frame blocks. Try to
    // convert just after the previous deadline, then retry at the usual
    // preparation point if the producer has not committed the block yet.
    auto converter = std::make_unique<Converter>(64, true, true);
    engine::TrackTap::Block b{};
    Audio out;
    for (std::size_t c = 0; c < b.samples.size(); ++c)
        b.samples[c].fill(static_cast<float>(c + 1) / 32.0f);
    const auto feed = [&](std::int64_t ns) {
        const auto available = (ns + 720'000) * 44100 / 1'000'000'000;
        while ((b.index + 1) * base::kBlockFrames <= available)
        {
            converter->append(b);
            ++b.index;
        }
        converter->observe(ns);
    };
    int early = 0, pairs = 0, late = 0;
    for (int tick = 0; tick < 6000; ++tick)
    {
        const auto start = tick * PacketClock::kPeriod;
        const auto slot = start + 350'000;
        feed(start);
        if (pairs != 0 && converter->render(out, slot))
            ++early;
        else
        {
            feed(slot);
            if (! converter->render(out, slot))
            {
                feed(start + 500'000);
                if (! converter->render(out, slot))
                {
                    feed(start + 1'000'000);
                    if (! converter->render(out, slot))
                        continue;
                    if (pairs != 0)
                        ++late;
                }
            }
        }
        ++pairs;
    }
    CHECK(pairs >= 5996);
    CHECK(early > pairs / 2);
    CHECK(late == 0);
    CHECK(converter->resets() == 0);
    CHECK(converter->trimmed() == 0);
    for (std::size_t c = 0; c < out.size(); ++c)
        CHECK(std::abs(out[c].back() - b.samples[c][0]) < 0.0001f);
}

TEST_CASE("DriftNet prepares all 16 direct channels through jitter without an extra wake per flow", "[driftnet]")
{
    // A 64-frame producer and a 1 ms network clock start out of phase.
    // Delay each published block by up to 600 us, with independent clocks.
    for (const int ppm : {-150, 150})
    {
        auto converter = std::make_unique<Converter>(base::kBlockFrames, true, true);
        engine::TrackTap::Block block{};
        Audio out;
        for (std::size_t c = 0; c < block.samples.size(); ++c)
            block.samples[c].fill(static_cast<float>(c + 1) / 32.0f);
        const double nsPerBlock = 1e9 * base::kBlockFrames / (base::kEngineRate * (1.0 + ppm * 1e-6));
        std::uint32_t seed = 42;
        std::int64_t next = 370'000;
        const auto feed = [&](std::int64_t now) {
            while (next <= now)
            {
                converter->append(block);
                ++block.index;
                seed = seed * 1664525u + 1013904223u;
                next = 370'000 + static_cast<std::int64_t>(block.index * nsPerBlock) + seed % 600'001u;
            }
            converter->observe(now);
        };
        PacketClock clock(false);
        clock.anchor(0);
        int pairs = 0, early = 0;
        std::uint32_t expected = 0;
        for (int tick = 0; tick < 4000; ++tick)
        {
            const auto start = tick * PacketClock::kPeriod;
            feed(start);
            if (pairs && converter->render(out, clock.prepareAt()))
                ++early;
            else
            {
                feed(clock.prepareAt());
                if (! converter->render(out, clock.prepareAt()))
                {
                    feed(clock.deadline());
                    if (! converter->render(out, clock.prepareAt()))
                    {
                        REQUIRE(pairs == 0);
                        clock.empty(clock.deadline(), true);
                        continue;
                    }
                }
            }
            const auto ts = clock.timestamp(pairs == 0);
            if (pairs && ts != expected)
                FAIL("Discontinuous direct RTP time");
            expected = ts + kFrames;
            clock.sent(ts);
            ++pairs;
        }
        CHECK(pairs >= 3997);
        CHECK(early > pairs / 2);
        CHECK(converter->resets() == 0);
        CHECK(converter->trimmed() == 0);
        for (std::size_t c = 0; c < out.size(); ++c)
            CHECK(std::abs(out[c].back() - block.samples[c][0]) < 0.0001f);
    }
}

TEST_CASE("DriftNet switches the network tap without replaying buffered tracks", "[driftnet]")
{
    auto tap = std::make_unique<engine::TrackTap>();
    std::array<engine::StereoBlock, base::kTracks> tracks {};
    engine::TrackTap::Block block {};
    tap->capture(tracks, 1, nullptr);
    tap->deactivate();
    tap->capture(tracks, 1, nullptr);
    tap->activate();
    CHECK_FALSE(pop(*tap, block));
    tracks[0].l[0] = 0.5f;
    tap->capture(tracks, 1, nullptr);
    REQUIRE(pop(*tap, block));
    CHECK(block.samples[0][0] == 0.25f);
    tap->deactivate();
    tap->capture(tracks, 1, nullptr);
    CHECK_FALSE(pop(*tap, block));
}

TEST_CASE("DriftNet route follows Utility only without an explicit launch setting", "[driftnet][serial]")
{
    app::SettingsValues prefs;
    const base::threads::ThreadMap map;
    auto route = std::make_unique<Route>(64, map, "", "", true);
    auto reaches = [](const auto& r, std::string_view target) {
        for (int i = 0; i < 1000 && r->status() != target; ++i)
            base::os::sleepForNs(2'000'000);
        return r->status();
    };
    CHECK(prefs.get("driftnet.transport", 0) == 0);
    CHECK(prefs.get("driftnet.mode", 0) == 3);
    prefs.set("driftnet.mode", 0, 0);
    route->frame(prefs, std::nullopt);
    CHECK(reaches(route, "OFF") == "OFF");
    prefs.set("driftnet.mode", 0, 1);
    route->frame(prefs, std::nullopt);
    CHECK(reaches(route, "CHECK IP") == "CHECK IP");
    prefs.set("driftnet.mode", 0, 0);
    route->frame(prefs, std::nullopt);
    prefs.set("driftnet.ip1", 0, 127);
    prefs.set("driftnet.ip4", 0, 1);
    prefs.set("driftnet.mode", 0, 1);
    prefs.set("driftnet.buses", 0, 2);
    prefs.set("driftnet.stereo", 0, 2);
    route->frame(prefs, std::nullopt);
    REQUIRE(reaches(route, "127.0.0.1") == "127.0.0.1");
    CHECK_FALSE(route->tap.wantsPreFilter());
    prefs.set("driftnet.master", 0, 1);
    route->frame(prefs, std::nullopt);
    CHECK(route->tap.wantsPreFilter());
    prefs.set("driftnet.master", 0, 0);
    route->frame(prefs, std::nullopt);
    CHECK_FALSE(route->tap.wantsPreFilter());
    CHECK(route->status() == "127.0.0.1");
    {
        // A layout change starts a new audio session on the same route. It
        // must not drop the destination, which in AUTO holds the Mac's lease.
        auto rx = base::os::UdpSocket::bind(base::os::Ipv4::loopback(), kPort, false);
        REQUIRE(rx);
        std::array<engine::StereoBlock, base::kTracks> live {};
        const auto type = [&](unsigned wanted, bool switchingTransport = false) {
            Packet packet;
            base::os::Datagram info;
            for (int i = 0; i < 2000; ++i)
            {
                const auto state = route->status();
                if (state != "127.0.0.1" && !(switchingTransport && state == "STARTING"))
                    return 0u;
                if (i % 2 == 0)
                    route->tap.capture(live, 0xffff, nullptr);
                while (rx->receive(packet, info))
                    if (const auto seen = std::to_integer<unsigned>(packet[1]) & 0x7f; seen == wanted)
                        return seen;
                base::os::sleepForNs(700'000);
            }
            return 1u;
        };
        CHECK(type(98) == 98);
        prefs.set("driftnet.stereo", 0, 1);
        route->frame(prefs, std::nullopt);
        CHECK(type(96) == 96);
        prefs.set("driftnet.stereo", 0, 2);
        prefs.set("driftnet.buses", 0, 1);
        route->frame(prefs, std::nullopt);
        CHECK(type(98) == 98);

        auto vban = base::os::UdpSocket::bind(base::os::Ipv4::loopback(), kVbanPort, false);
        REQUIRE(vban);
        prefs.set("driftnet.transport", 0, 1);
        route->frame(prefs, std::nullopt);
        VbanTick packets;
        std::size_t received = 0;
        for (int i = 0; i < 2000 && received < packets.size(); ++i)
        {
            route->tap.capture(live, 0xffff, nullptr);
            base::os::Datagram info;
            while (received < packets.size() && vban->receive(packets[received], info))
            {
                CHECK(info.size == kVbanHeader + 3 * kFrames * (received == 0 ? 2 : received == 5 ? 6 : 8));
                CHECK(std::memcmp(packets[received].data(), "VBAN", 4) == 0);
                ++received;
            }
            base::os::sleepForNs(1'500'000);
        }
        REQUIRE(received == kVbanStreams);
        Packet discard;
        base::os::Datagram datagram;
        while (rx->receive(discard, datagram)) {}
        prefs.set("driftnet.transport", 0, 0);
        route->frame(prefs, std::nullopt);
        // The IP is unchanged. Only a fresh RTP packet proves the new
        // sender is ready.
        REQUIRE(type(98, true) == 98);
        CHECK(reaches(route, "127.0.0.1") == "127.0.0.1");
    }
    prefs.set("driftnet.ip4", 0, 2);
    route->frame(prefs, std::nullopt);
    CHECK(reaches(route, "127.0.0.1") == "127.0.0.1");
    route->frame(prefs, "off");
    CHECK(reaches(route, "OFF") == "OFF");
    route->frame(prefs, std::nullopt);
    CHECK(reaches(route, "127.0.0.2") == "127.0.0.2");
    route->frame(prefs, "127.0.0.3");
    CHECK(reaches(route, "127.0.0.3") == "127.0.0.3");
    route->frame(prefs, "off");
    CHECK(reaches(route, "OFF") == "OFF");
    auto bad = std::make_unique<Route>(64, map, "missing-interface", "", true);
    prefs.set("driftnet.mode", 0, 2);
    bad->frame(prefs, std::nullopt);
    CHECK(reaches(bad, "CHECK NETWORK") == "CHECK NETWORK");
    prefs.set("driftnet.mode", 0, 3);
    bad->frame(prefs, std::nullopt);
    CHECK(reaches(bad, "WAITING FOR IP") == "WAITING FOR IP");
    std::array<engine::StereoBlock, base::kTracks> tracks {};
    bad->tap.capture(tracks, 0xffff, nullptr);
    CHECK_FALSE(bad->tap.consume([](const auto&) {}));
}

TEST_CASE("DriftNet starts a manual route at once when it is chosen", "[driftnet][serial]")
{
    // The menu writes a choice on the push only, so no intermediate one has to be waited out.
    app::SettingsValues prefs;
    prefs.set("driftnet.mode", 0, 0);
    prefs.set("driftnet.ip1", 0, 127);
    prefs.set("driftnet.ip4", 0, 1);
    Route route(64, base::threads::ThreadMap {}, "", "", true);
    route.frame(prefs, std::nullopt);
    auto fastest = std::numeric_limits<std::int64_t>::max();
    // A busy machine can delay one start, but not each of ten.
    for (int i = 0; i < 10 && fastest >= 250'000'000; ++i)
    {
        prefs.set("driftnet.mode", 0, 1);
        const auto chosen = base::os::monotonicNs();
        route.frame(prefs, std::nullopt);
        while (route.status() != "127.0.0.1" && base::os::monotonicNs() - chosen < 2'000'000'000)
            base::os::sleepForNs(1'000'000);
        fastest = std::min(fastest, base::os::monotonicNs() - chosen);
        prefs.set("driftnet.mode", 0, 0);
        route.frame(prefs, std::nullopt);
        while (route.status() != "OFF" && base::os::monotonicNs() - chosen < 4'000'000'000)
            base::os::sleepForNs(1'000'000);
        REQUIRE(route.status() == "OFF");
    }
    CHECK(fastest < 250'000'000);
}

TEST_CASE("DriftNet keeps Utility settings saved under the older keys", "[driftnet]")
{
    const auto file = std::filesystem::temp_directory_path() / ("driftnet-legacy-" + std::to_string(::getpid()) + ".txt");
    {
        std::ofstream out(file);
        out << "spante.mode 0 1\nspante.ip1 0 192\nspante.ip4 0 7\n";
    }
    {
        app::SettingsValues prefs(file);
        CHECK(prefs.get("driftnet.mode", 0) == 1);
        CHECK(prefs.get("driftnet.master", 0) == 0);
        CHECK(prefs.get("driftnet.buses", 0) == 0);
        CHECK(prefs.get("driftnet.stereo", 0) == 0);
        CHECK(prefs.get("driftnet.ip1", 0) == 192);
        CHECK(prefs.get("driftnet.ip4", 0) == 7);
        prefs.set("driftnet.master", 0, 1);
        prefs.set("driftnet.buses", 0, 2);
        prefs.set("driftnet.stereo", 0, 1);
        CHECK(prefs.save());
    }
    {
        app::SettingsValues restored(file);
        CHECK(restored.get("driftnet.master", 0) == 1);
        CHECK(restored.get("driftnet.buses", 0) == 2);
        CHECK(restored.get("driftnet.stereo", 0) == 1);
    }
    std::ifstream in(file);
    std::ostringstream saved; // (not istreambuf_iterator: GCC 13 -O3 sees a null streambuf in its inlined sbumpc)
    saved << in.rdbuf();
    const std::string text = saved.str();
    CHECK(text.find("spante.") == std::string::npos);
    CHECK(text.find("driftnet.mode 0 1") != std::string::npos);
    std::filesystem::remove(file);
}

TEST_CASE("DriftNet limits a discovery lease to one responsive peer on the local subnet", "[driftnet]")
{
    base::os::NetInterface nic;
    nic.address = {{192, 168, 5, 3}};
    nic.netmask = {{255, 255, 255, 0}};
    nic.broadcastAddress = {{192, 168, 5, 255}};
    const Ipv4 mac {{192, 168, 5, 7}}, other {{192, 168, 5, 8}};
    CHECK(sameLan(nic, mac));
    CHECK_FALSE(sameLan(nic, nic.address));
    CHECK_FALSE(sameLan(nic, nic.broadcastAddress));
    CHECK_FALSE(sameLan(nic, {{192, 168, 5, 0}}));
    CHECK_FALSE(sameLan(nic, {{192, 168, 6, 7}}));
    CHECK_FALSE(sameLan(nic, Ipv4::loopback()));
    Subscription sub("0123456789abcdef");
    CHECK(sub.hellos()[0] == "DRIFTNET1 SP16 0123456789abcdef");
    CHECK(sub.hellos()[1] == std::string(kOlderWord) + " SP16 0123456789abcdef"); // for earlier Macs
    const std::string select = "DRIFTNET1 SELECT 0123456789abcdef";
    CHECK(sub.handle(mac, select + "x", 0).empty());
    const auto grant = sub.handle(mac, select, 0);
    REQUIRE(grant.starts_with("DRIFTNET1 OFFER 0123456789abcdef "));
    const auto key = grant.substr(grant.size() - 16);
    CHECK(sub.handle(mac, select, 1) == grant);
    CHECK(sub.handle(other, select, 2).starts_with("DRIFTNET1 BUSY "));
    sub.handle(other, "DRIFTNET1 PLAY " + key, 3);
    sub.handle(mac, "DRIFTNET1 PLAY wrong", 4);
    CHECK_FALSE(sub.target());
    sub.handle(other, "DRIFTNET1 BUSES " + key, 4);
    sub.handle(mac, "DRIFTNET1 PLAY " + key, kSecond);
    CHECK_FALSE(sub.buses());
    sub.handle(mac, "DRIFTNET1 BUSES " + key, kSecond);
    CHECK(sub.buses());
    CHECK(sub.target() == mac);
    sub.handle(mac, "DRIFTNET1 PLAY " + key, 3 * kSecond);
    sub.handle(other, "DRIFTNET1 STOP " + key, 4 * kSecond);
    sub.expire(6 * kSecond);
    CHECK(sub.target() == mac);
    sub.expire(7 * kSecond);
    CHECK_FALSE(sub.target());
    sub.handle(mac, "DRIFTNET1 PLAY " + key, 8 * kSecond);
    CHECK_FALSE(sub.target());
    const auto again = sub.handle(other, select, 9 * kSecond);
    REQUIRE(again.size() == grant.size());
    const auto next = again.substr(again.size() - 16);
    CHECK(next != key);
    sub.handle(other, "DRIFTNET1 PLAY " + next, 10 * kSecond);
    CHECK(sub.target() == other);
    CHECK_FALSE(sub.buses());
    sub.handle(other, "DRIFTNET1 STOP " + next, 11 * kSecond);
    CHECK_FALSE(sub.target());
    // DriftNet requests buses before PLAY. The request alone must
    // neither activate the tap nor extend the two-second reservation.
    const auto offer = sub.handle(mac, select, 12 * kSecond);
    REQUIRE(offer.size() == grant.size());
    const auto challenge = offer.substr(offer.size() - 16);
    sub.handle(mac, "DRIFTNET1 BUSES " + challenge, 13 * kSecond);
    CHECK_FALSE(sub.target());
    CHECK_FALSE(sub.buses());
    CHECK(sub.expiry() == 14 * kSecond);
    sub.handle(mac, "DRIFTNET1 PLAY " + challenge, 13 * kSecond);
    CHECK(sub.target() == mac);
    CHECK(sub.buses());
    CHECK(base::os::isLeaseEvent("/proc/1234/exe", "deconfig"));
    CHECK_FALSE(base::os::isLeaseEvent("driftos", "bound"));
}

TEST_CASE("A stalled DriftNet consumer cannot hold up or overwrite the audio producer", "[driftnet]")
{
    auto tap = std::make_unique<engine::TrackTap>();
    std::array<engine::StereoBlock, base::kTracks> tracks {};
    for (unsigned i = 0; i < engine::TrackTap::kCapacity + 100000; ++i)
    {
        tracks[0].l[0] = static_cast<float>(i);
        tap->capture(tracks, 0xffff, nullptr);
    }
    CHECK(tap->dropped() == 100000);
    engine::TrackTap::Block block {};
    REQUIRE(pop(*tap, block));
    CHECK(block.samples[0][0] == 0.0f);
    tap->deactivate();
    tap->activate();
    CHECK_FALSE(pop(*tap, block));
}

TEST_CASE("DriftNet retries only sustained local send failures", "[driftnet]")
{
    SendHealth link;
    for (int burst = 0; burst < 100; ++burst)
    {
        for (int i = 0; i < 63; ++i)
            link.observe(false);
        REQUIRE_FALSE(link.failed());
        link.observe(true);
    }
    for (int i = 0; i < 1000; ++i)
        link.observe(false);
    CHECK(link.failed());
    link.observe(true);
    CHECK_FALSE(link.failed());
}

TEST_CASE("Local output stays bit identical through DriftNet stalls and reconnects", "[driftnet]")
{
    using Engine = engine::Engine;
    using Block = std::array<float, base::kBlockFrames>;
    using Outputs = std::array<Block, Engine::kOutputs>;
    const auto makeEngine = [] {
        auto e = std::make_unique<Engine>();
        e->prepare({});
        for (int t = 0; t < base::kTracks; ++t)
        {
            e->router().setTrackParam(0, t, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Thru));
            e->router().setTrackParam(0, t, engine::notes::TrackField::Input, static_cast<float>(model::input::kCodeLine));
        }
        return e;
    };
    auto tap = std::make_unique<engine::TrackTap>();
    auto reference = makeEngine(), live = makeEngine();
    tap->deactivate();
    live->setTrackTap(tap.get());
    Block left {}, right {};
    const float* inputs[] = {left.data(), right.data()};
    auto render = [&](Engine& e, Outputs& buf) {
        std::array<float*, Engine::kOutputs> out {};
        for (std::size_t i = 0; i < out.size(); ++i)
            out[i] = buf[i].data();
        base::rt::ScopedRealtimeThread realtime;
        e.process({.in = inputs, .numIn = 2, .out = out.data(), .numOut = Engine::kOutputs, .frames = base::kBlockFrames});
    };
    Outputs expected {}, actual {};
    bool audible = false;
    for (int n = 0; n < 256; ++n)
    {
        if (n == 16 || n == 168)
            tap->activate(true);
        if (n == 48 || n == 192)
            tap->setPreFilter(n == 48);
        if (n == 136 || n == 224)
            tap->deactivate();
        if (n == 80 || n == 88)
        {
            reference->outputs().router().setMuteAll(n == 80);
            live->outputs().router().setMuteAll(n == 80);
        }
        for (std::size_t i = 0; i < left.size(); ++i)
        {
            left[i] = 0.015f * std::sin((static_cast<float>(n) * 64 + static_cast<float>(i)) * 0.07f);
            right[i] = left[i] * 0.5f;
        }
        render(*reference, expected);
        render(*live, actual);
        REQUIRE(std::memcmp(expected.data(), actual.data(), sizeof(Outputs)) == 0);
        audible |= std::abs(actual[0].back()) > 0.00001f;
        if (n >= 168 && n < 224)
            REQUIRE(tap->consume([](const auto&) {}));
    }
    CHECK(audible);
    CHECK(tap->dropped() == 120 - engine::TrackTap::kCapacity);
}

namespace
{
// One big-endian L24 sample of an encoded packet.
std::int32_t sampleAt(const Packet& packet, unsigned flow, bool stereo, int frame, int channel)
{
    const auto* p = packet.data() + 12 + (frame * width(flow, stereo) + channel) * 3;
    const auto u = (std::to_integer<std::uint32_t>(p[0]) << 16) | (std::to_integer<std::uint32_t>(p[1]) << 8) |
                   std::to_integer<std::uint32_t>(p[2]);
    return static_cast<std::int32_t>(u << 8) >> 8;
}

// The stereo flow and channel of a track's L (R is the next channel).
std::pair<unsigned, int> stereoSlot(int track)
{
    const auto group = static_cast<unsigned>(track / 4);
    return {group < kTrackFlows ? group : group + 1, 2 * (track % 4)};
}

// Distinct constants per track and side; track 6 is hard left (R = 0).
float leftOf(int t) { return static_cast<float>(t + 1) / 64.0f; }
float rightOf(int t) { return t == 5 ? 0.0f : -static_cast<float>(t + 1) / 128.0f; }
constexpr float kInputL = 0.6875f, kInputR = -0.3125f;

// The sender's media path without the clock: tap, converter and encoder at 44.1 kHz, 200 packet ticks.
template <typename Produce>
std::vector<std::array<Packet, kFlows>> pipeline(bool buses, bool stereo, Produce&& produce)
{
    auto tap = std::make_unique<engine::TrackTap>();
    tap->activate(buses, stereo);
    auto converter = std::make_unique<Converter>(64, buses, stereo);
    const auto order = sendOrder(buses, stereo);
    std::vector<std::array<Packet, kFlows>> ticks;
    unsigned produced = 0;
    for (int tick = 0; tick < 200; ++tick)
    {
        while ((produced + 1) * base::kBlockFrames <= static_cast<unsigned>((tick + 1) * 441 / 10))
            produce(*tap, produced++);
        while (tap->consume([&](const auto& b) { converter->append(b); }))
        {
        }
        Audio audio;
        const auto now = (tick + 1) * PacketClock::kPeriod;
        converter->observe(now);
        if (! converter->render(audio, now))
            continue;
        auto& out = ticks.emplace_back();
        for (unsigned i = 0; i < order.count; ++i)
        {
            const auto f = order.flow[i];
            encode(out[f], audio, f, static_cast<std::uint16_t>(tick), static_cast<std::uint32_t>(tick) * kFrames,
                   0x1234567u ^ kSsrcTag[f], ticks.size() == 1, stereo ? Layout::Stereo : Layout::Mono);
        }
    }
    return ticks;
}

void constantBlock(engine::TrackTap& tap, unsigned)
{
    std::array<engine::StereoBlock, base::kTracks> tracks;
    for (int t = 0; t < base::kTracks; ++t)
    {
        std::fill_n(tracks[static_cast<std::size_t>(t)].l, base::kBlockFrames, leftOf(t));
        std::fill_n(tracks[static_cast<std::size_t>(t)].r, base::kBlockFrames, rightOf(t));
    }
    std::array<std::array<float, base::kBlockFrames>, engine::TrackTap::kBusChannels> bus;
    for (std::size_t c = 0; c < bus.size(); ++c)
        bus[c].fill(0.0625f * static_cast<float>(c + 1));
    std::array<float, base::kBlockFrames> in[2];
    in[0].fill(kInputL);
    in[1].fill(kInputR);
    tap.capture(tracks, 0xffff, nullptr,
                {bus[0].data(), bus[1].data(), bus[2].data(), bus[3].data(), bus[4].data(), bus[5].data()},
                {in[0].data(), in[1].data()});
}
} // namespace

TEST_CASE("DriftNet stereo uses its own ports, SSRC bits, payload type and the first wake", "[driftnet]")
{
    CHECK(kTotal == 2 * base::kTracks + kBusChannels + engine::TrackTap::kInputChannels);
    CHECK(kFlows == 5);
    CHECK(kPort + 2 * kBusFlow == 5008);
    CHECK(kPort + 2 * kStereoFlow == 5010);
    CHECK(kPort + 2 * (kStereoFlow + 1) == 5012);
    CHECK(payloadType(Layout::Mono) == 96);
    CHECK(payloadType(Layout::Stereo) == 97);
    CHECK(payloadType(Layout::Native) == 98);
    for (unsigned f = 0; f < kFlows; ++f)
    {
        CAPTURE(f);
        CHECK(packetBytes(f, false) == (f == kBusFlow ? 876u : 1164u)); // mono: as before
        CHECK(packetBytes(f, true) == 1164u);                           // stereo: 8 channels everywhere
    }
    CHECK(firstChannel(0) == 0);
    CHECK(firstChannel(1) == kChannels);
    CHECK(firstChannel(kStereoFlow) == 2 * kChannels);
    CHECK(firstChannel(kStereoFlow + 1) == 3 * kChannels);
    CHECK(firstChannel(kBusFlow) == engine::TrackTap::kBusBase);
    CHECK(engine::TrackTap::kInputBase == engine::TrackTap::kBusBase + kBusChannels);
    CHECK(kSsrcTag[0] == 0);
    CHECK(kSsrcTag[1] == 0x80000000u);
    CHECK(kSsrcTag[kBusFlow] == 0x40000000u);
    CHECK(kSsrcTag[kStereoFlow] == 0x20000000u);
    CHECK(kSsrcTag[kStereoFlow + 1] == 0xA0000000u);
    const auto flows = [](bool buses, bool stereo) {
        const auto order = sendOrder(buses, stereo);
        return std::vector<unsigned>(order.flow.begin(), order.flow.begin() + order.count);
    };
    CHECK(flows(false, false) == std::vector<unsigned> {0, 1});
    CHECK(flows(true, false) == std::vector<unsigned> {2, 0, 1});
    CHECK(flows(false, true) == std::vector<unsigned> {3, 4, 0, 1});
    CHECK(flows(true, true) == std::vector<unsigned> {2, 3, 4, 0, 1});
}

TEST_CASE("DriftNet stereo tap keeps each track's own L and R and a dry, unmuted input", "[driftnet]")
{
    auto tap = std::make_unique<engine::TrackTap>();
    std::array<engine::StereoBlock, base::kTracks> tracks {};
    for (int t = 0; t < base::kTracks; ++t)
    {
        std::fill_n(tracks[static_cast<std::size_t>(t)].l, base::kBlockFrames, leftOf(t));
        std::fill_n(tracks[static_cast<std::size_t>(t)].r, base::kBlockFrames, rightOf(t));
    }
    float gain[base::kBlockFrames];
    for (int i = 0; i < base::kBlockFrames; ++i)
        gain[i] = static_cast<float>(i) / base::kBlockFrames;
    float bus[base::kBlockFrames], inL[base::kBlockFrames], inR[base::kBlockFrames];
    std::fill_n(bus, base::kBlockFrames, 0.75f);
    for (int i = 0; i < base::kBlockFrames; ++i)
    {
        inL[i] = 1.5f - static_cast<float>(i) / 7.0f; // over full scale too: a dry copy, no limiter
        inR[i] = -static_cast<float>(i) / 3.0f;
    }
    const engine::TrackTap::BusSources buses {bus, bus, bus, bus, bus, bus};
    // Dirty every slot: an absent strip must clear both of its rows.
    tap->activate(true, true);
    for (unsigned i = 0; i < engine::TrackTap::kCapacity; ++i)
        tap->capture(tracks, 0xffff, gain, buses, {inL, inR});
    engine::TrackTap::Block b;
    while (pop(*tap, b))
    {
    }
    const std::uint16_t valid = static_cast<std::uint16_t>(0xffff & ~(1u << 3));
    tap->capture(tracks, valid, gain, buses, {inL, inR});
    REQUIRE(pop(*tap, b));
    for (int t = 0; t < base::kTracks; ++t)
        for (int i = 0; i < base::kBlockFrames; ++i)
        {
            CAPTURE(t, i);
            const bool absent = t == 3;
            CHECK(b.samples[2 * t][i] == (absent ? 0.0f : leftOf(t) * gain[i]));
            CHECK(b.samples[2 * t + 1][i] == (absent ? 0.0f : rightOf(t) * gain[i]));
        }
    const auto zero = std::array<float, base::kBlockFrames> {};
    CHECK(b.samples[2 * 5 + 1] == zero); // hard left: R exactly 0
    for (int c = 0; c < kBusChannels; ++c)
        for (int i = 0; i < base::kBlockFrames; ++i)
            CHECK(b.samples[engine::TrackTap::kBusBase + c][i] == 0.75f * gain[i]);
    const auto in = engine::TrackTap::kInputBase;
    CHECK(std::equal(b.samples[in].begin(), b.samples[in].end(), inL));
    CHECK(std::equal(b.samples[in + 1].begin(), b.samples[in + 1].end(), inR));
    // Mute all (the engine passes no strips, no buses and a zero ramp): only the input stays.
    std::fill_n(gain, base::kBlockFrames, 0.0f);
    tap->capture(tracks, 0, gain, {}, {inL, inR});
    REQUIRE(pop(*tap, b));
    for (int c = 0; c < engine::TrackTap::kInputBase; ++c)
        CHECK(b.samples[c] == zero);
    CHECK(std::equal(b.samples[in].begin(), b.samples[in].end(), inL));
    // A missing input is silence.
    tap->capture(tracks, 0xffff, nullptr, buses, {nullptr, inR});
    REQUIRE(pop(*tap, b));
    CHECK(b.samples[in] == zero);
    CHECK(std::equal(b.samples[in + 1].begin(), b.samples[in + 1].end(), inR));
    // A mono session fills the original rows exactly as before.
    tap->activate(true, false);
    tap->capture(tracks, valid, gain, buses, {inL, inR});
    REQUIRE(pop(*tap, b));
    for (int t = 0; t < base::kTracks; ++t)
        for (int i = 0; i < base::kBlockFrames; ++i)
            CHECK(b.samples[t][i] == (t == 3 ? 0.0f : (leftOf(t) + rightOf(t)) * 0.5f * gain[i]));
}

TEST_CASE("DriftNet engine tap follows pan, fader and mute per side and leaves LINE IN dry", "[driftnet]")
{
    auto tap = std::make_unique<engine::TrackTap>();
    auto e = std::make_unique<engine::Engine>();
    e->prepare({});
    e->setTrackTap(tap.get());
    enableAllInputs(*e);
    e->mixer().setStrip(0, 0, {.pan = -64}, 0);
    e->mixer().setStrip(0, 1, {.pan = 64}, 0);
    e->sampling().setLimiter(true);
    tap->activate(true, true);
    std::array<float, base::kBlockFrames> left {}, right {};
    left.fill(1.5f); // the limiter shapes what the tracks hear, not INPUT L
    right.fill(0.25f);
    const float* inputs[] = {left.data(), right.data()};
    engine::TrackTap::Block block;
    const auto process = [&] {
        {
            base::rt::ScopedRealtimeThread rt;
            e->process({.in = inputs, .numIn = 2, .frames = base::kBlockFrames});
        }
        REQUIRE(pop(*tap, block));
    };
    for (int i = 0; i < 70; ++i)
        process();
    const auto zero = std::array<float, base::kBlockFrames> {};
    const auto in = engine::TrackTap::kInputBase;
    CHECK(block.samples[in] == left);
    CHECK(block.samples[in + 1] == right);
    CHECK(block.samples[0].back() > 0.5f);
    CHECK(block.samples[0].back() < 1.5f); // the track got the limited input
    CHECK(block.samples[1] == zero);       // track 1 hard left: R exactly 0
    CHECK(block.samples[2] == zero);       // track 2 hard right: L exactly 0
    CHECK(std::fabs(block.samples[3].back() - 0.25f) < 0.00001f);
    for (int t = 2; t < base::kTracks; ++t)
        CHECK(std::fabs(block.samples[2 * t + 1].back() - 0.25f) < 0.00001f);
    e->outputs().router().setMuteAll(true);
    process();
    process();
    for (int c = 0; c < in; ++c)
        CHECK(block.samples[c] == zero);
    CHECK(block.samples[in] == left);
    CHECK(block.samples[in + 1] == right);
    // No input channels: INPUT L / R are silence.
    e->outputs().router().setMuteAll(false);
    {
        base::rt::ScopedRealtimeThread rt;
        e->process({.frames = base::kBlockFrames});
        e->process({.frames = base::kBlockFrames});
    }
    REQUIRE(pop(*tap, block));
    REQUIRE(pop(*tap, block));
    CHECK(block.samples[in] == zero);
    CHECK(block.samples[in + 1] == zero);
}

TEST_CASE("DriftNet stereo packets carry each track's L and R on its own flow and channel", "[driftnet]")
{
    const auto ticks = pipeline(true, true, constantBlock);
    REQUIRE(ticks.size() >= 190);
    const auto near = [](std::int32_t actual, float expected) {
        return std::abs(actual - static_cast<double>(expected) * 8388608.0) <= 2.0;
    };
    for (const auto* tick : {&ticks[1], &ticks.back()})
    {
        for (unsigned f = 0; f < kFlows; ++f)
            CHECK(std::to_integer<unsigned>((*tick)[f][1]) == 97);
        for (int frame : {0, 23, 47})
        {
            CAPTURE(frame);
            for (int t = 0; t < base::kTracks; ++t)
            {
                CAPTURE(t);
                const auto [flow, channel] = stereoSlot(t);
                CHECK(near(sampleAt((*tick)[flow], flow, true, frame, channel), leftOf(t)));
                CHECK(near(sampleAt((*tick)[flow], flow, true, frame, channel + 1), rightOf(t)));
            }
            CHECK(sampleAt((*tick)[1], 1, true, frame, 3) == 0); // track 6 hard left: R exactly 0
            for (int c = 0; c < kBusChannels; ++c)
                CHECK(near(sampleAt((*tick)[kBusFlow], kBusFlow, true, frame, c), 0.0625f * static_cast<float>(c + 1)));
            CHECK(near(sampleAt((*tick)[kBusFlow], kBusFlow, true, frame, 6), kInputL));
            CHECK(near(sampleAt((*tick)[kBusFlow], kBusFlow, true, frame, 7), kInputR));
        }
    }
    CHECK(std::to_integer<unsigned>(ticks.front()[kStereoFlow][1]) == 0xe1);
    // The same input in a mono session: PT 96, (L+R)/2, the original six bus channels.
    const auto mono = pipeline(true, false, constantBlock);
    REQUIRE(mono.size() == ticks.size());
    const auto& last = mono.back();
    CHECK(std::to_integer<unsigned>(last[0][1]) == 96);
    CHECK(std::to_integer<unsigned>(last[kBusFlow][1]) == 96);
    for (int t = 0; t < base::kTracks; ++t)
        CHECK(near(sampleAt(last[static_cast<unsigned>(t / kChannels)], static_cast<unsigned>(t / kChannels), false, 47,
                            t % kChannels),
                   (leftOf(t) + rightOf(t)) * 0.5f));
    CHECK(near(sampleAt(last[kBusFlow], kBusFlow, false, 47, 5), 0.375f));
}

TEST_CASE("DriftNet sends the stereo layout in AUTO only to a peer that asked for STEREO", "[driftnet]")
{
    // UTILITY: AUTO 0, OFF 1, ON 2.
    CHECK(optionalFlow(0, true));
    CHECK_FALSE(optionalFlow(0, false));
    CHECK_FALSE(optionalFlow(1, true));
    CHECK_FALSE(optionalFlow(1, false));
    CHECK(optionalFlow(2, false));
    CHECK(optionalFlow(2, true));
    Subscription sub("0123456789abcdef");
    const Ipv4 mac {{192, 168, 5, 7}}, other {{192, 168, 5, 8}};
    const std::string select = "DRIFTNET1 SELECT 0123456789abcdef";
    const auto offer = sub.handle(mac, select, 0);
    REQUIRE(offer.starts_with("DRIFTNET1 OFFER "));
    const auto key = offer.substr(offer.size() - 16);
    // The request alone neither starts nor extends the reservation.
    sub.handle(mac, "DRIFTNET1 STEREO " + key, kSecond);
    CHECK_FALSE(sub.target());
    CHECK_FALSE(sub.stereo());
    CHECK(sub.expiry() == 2 * kSecond);
    sub.handle(mac, "DRIFTNET1 PLAY " + key, kSecond);
    CHECK(sub.target() == mac);
    CHECK(sub.stereo());
    CHECK_FALSE(sub.buses()); // independent capabilities
    CHECK_FALSE(sub.native());
    sub.handle(mac, "DRIFTNET1 BUSES " + key, kSecond);
    sub.handle(mac, "DRIFTNET1 NATIVE " + key, kSecond);
    CHECK_FALSE(sub.repair()); // DriftNet 0.5.0
    sub.handle(other, "DRIFTNET1 REPAIR " + key, kSecond);
    CHECK_FALSE(sub.repair());
    sub.handle(mac, "DRIFTNET1 REPAIR " + key, kSecond);
    CHECK(sub.buses());
    CHECK(sub.stereo());
    CHECK(sub.native());
    CHECK(sub.repair());
    sub.expire(5 * kSecond);
    CHECK_FALSE(sub.target());
    CHECK_FALSE(sub.stereo());
    CHECK_FALSE(sub.native());
    CHECK_FALSE(sub.repair());
    // A new lease starts without it. Old keys, other hosts and near misses are ignored.
    const auto again = sub.handle(other, select, 6 * kSecond);
    const auto next = again.substr(again.size() - 16);
    REQUIRE(next != key);
    sub.handle(other, "DRIFTNET1 STEREO " + key, 6 * kSecond);
    sub.handle(mac, "DRIFTNET1 STEREO " + next, 6 * kSecond);
    sub.handle(other, "DRIFTNET1 STEREO  " + next, 6 * kSecond);
    sub.handle(other, "DRIFTNET1 STEREO " + next + " ", 6 * kSecond);
    sub.handle(other, "DRIFTNET1 PLAY " + next, 6 * kSecond);
    CHECK(sub.target() == other);
    CHECK_FALSE(sub.stereo());
    sub.handle(other, "DRIFTNET1 STEREO " + next, 7 * kSecond);
    CHECK(sub.stereo());
    CHECK_FALSE(sub.buses());
}

TEST_CASE("DriftNet batches a wake's packets and keeps each packet's send result", "[driftnet]")
{
    using namespace base::os;
    std::array<UdpSocket, 3> rx;
    std::array<std::uint16_t, 3> ports {};
    for (std::size_t i = 0; i < rx.size(); ++i)
    {
        auto bound = UdpSocket::bind(Ipv4::loopback(), 0, false);
        REQUIRE(bound);
        rx[i] = std::move(bound.value());
        ports[i] = rx[i].localPort();
    }
    auto tx = UdpSocket::bind(Ipv4::loopback(), 0, false);
    REQUIRE(tx);
    REQUIRE(tx->configureAudio(Ipv4::loopback(), Ipv4::any()));
    const auto option = [&](int level, int name) {
        int value = -1;
        socklen_t length = sizeof value;
        REQUIRE(::getsockopt(tx->nativeHandle(), level, name, &value, &length) == 0);
        return value;
    };
    CHECK(option(IPPROTO_IP, IP_TOS) == 0xb8);
#if defined(SO_PRIORITY)
    CHECK(option(SOL_SOCKET, SO_PRIORITY) == UdpSocket::kAudioPriority);
#endif
    CHECK(option(SOL_SOCKET, SO_SNDBUF) >= UdpSocket::kAudioSendBuffer);
    std::array<std::byte, 1500> buffer;
    Datagram info;
    for (const bool oneByOne : {false, true})
    {
        CAPTURE(oneByOne);
        std::array<std::array<std::byte, 64>, 4> payload;
        for (std::size_t i = 0; i < payload.size(); ++i)
            payload[i].fill(static_cast<std::byte>(i + 1 + (oneByOne ? 16 : 0)));
        // Port 0 is refused locally. The datagrams after it still go.
        const Outgoing batch[] = {{ports[0], std::span(payload[0]).first(64)},
                                  {0, std::span(payload[1]).first(56)},
                                  {ports[1], std::span(payload[2]).first(48)},
                                  {ports[2], std::span(payload[3]).first(40)}};
        std::array<bool, 4> ok {false, true, false, false};
        CHECK(tx->sendBatch(Ipv4::loopback(), batch, ok, oneByOne) == 3);
        CHECK(ok == std::array<bool, 4> {true, false, true, true});
        for (std::size_t r = 0; r < rx.size(); ++r)
        {
            const auto& sent = batch[r == 0 ? 0 : r + 1];
            REQUIRE(rx[r].receive(buffer, info));
            CHECK(info.size == sent.payload.size());
            CHECK(std::equal(sent.payload.begin(), sent.payload.end(), buffer.begin()));
            CHECK_FALSE(rx[r].receive(buffer, info));
        }
        // A batch over the limit is cut, never overrun.
        std::vector<Outgoing> many(UdpSocket::kMaxBatch + 2, batch[0]);
        std::array<bool, UdpSocket::kMaxBatch + 2> okMany {};
        CHECK(tx->sendBatch(Ipv4::loopback(), many, okMany, oneByOne) == UdpSocket::kMaxBatch);
        CHECK_FALSE(okMany[UdpSocket::kMaxBatch]);
        std::size_t received = 0;
        while (rx[0].receive(buffer, info))
            ++received;
        CHECK(received == UdpSocket::kMaxBatch);
    }
}

TEST_CASE("DriftNet sends every flow of a tick with one sequence number, timestamp and SSRC family",
          "[driftnet][serial]")
{
    using namespace base::os;
    std::array<UdpSocket, kFlows> rx;
    for (unsigned f = 0; f < kFlows; ++f)
    {
        auto bound = UdpSocket::bind(Ipv4::loopback(), static_cast<std::uint16_t>(kPort + 2 * f), false);
        REQUIRE(bound);
        rx[f] = std::move(bound.value());
    }
    struct Seen
    {
        std::uint32_t timestamp = 0, ssrc = 0;
        unsigned type = 0;
        bool marker = false;
        Packet packet {};
        std::size_t size = 0;
    };
    using Tick = std::array<std::optional<Seen>, kFlows>;
    const base::threads::ThreadMap map;
    auto tap = std::make_unique<engine::TrackTap>();
    std::array<engine::StereoBlock, base::kTracks> tracks {};
    std::fill_n(tracks[0].l, base::kBlockFrames, 0.5f); // hard left
    std::fill_n(tracks[9].l, base::kBlockFrames, -0.5f);
    std::fill_n(tracks[9].r, base::kBlockFrames, 0.25f);
    std::array<float, base::kBlockFrames> inL;
    inL.fill(kInputL);
    const auto word = [](const Packet& p, std::size_t at) {
        return (std::to_integer<std::uint32_t>(p[at]) << 24) | (std::to_integer<std::uint32_t>(p[at + 1]) << 16) |
               (std::to_integer<std::uint32_t>(p[at + 2]) << 8) | std::to_integer<std::uint32_t>(p[at + 3]);
    };
    const auto drain = [&](std::map<std::uint16_t, Tick>* ticks) {
        std::size_t count = 0;
        for (unsigned f = 0; f < kFlows; ++f)
        {
            Seen seen;
            Datagram info;
            while (rx[f].receive(seen.packet, info))
            {
                ++count;
                if (! ticks)
                    continue;
                seen.size = info.size;
                seen.marker = (std::to_integer<unsigned>(seen.packet[1]) & 0x80) != 0;
                seen.type = std::to_integer<unsigned>(seen.packet[1]) & 0x7f;
                seen.timestamp = word(seen.packet, 4);
                seen.ssrc = word(seen.packet, 8);
                (*ticks)[static_cast<std::uint16_t>(word(seen.packet, 0) & 0xffff)][f] = seen;
            }
        }
        return count;
    };
    // Run a sender for up to 5 s, until `wanted` ticks arrived complete.
    const auto run = [&](bool buses, Layout layout, int wanted) {
        std::map<std::uint16_t, Tick> ticks;
        const auto order = sendOrder(buses, layout != Layout::Mono);
        int complete = 0;
        {
            auto sender = std::make_unique<Sender>(64, *tap, buses, layout); // about 0.7 MB of converter history
            REQUIRE(sender->start(map, "127.0.0.1", "", ""));
            const auto start = monotonicNs();
            unsigned produced = 0;
            while (complete < wanted && monotonicNs() - start < 5'000'000'000)
            {
                const auto due = static_cast<unsigned>((monotonicNs() - start) * 441 / 640'000'000) + 2;
                for (; produced < due; ++produced)
                    tap->capture(tracks, 0xffff, nullptr, {}, {inL.data(), nullptr});
                drain(&ticks);
                complete = 0;
                for (const auto& [seq, tick] : ticks)
                {
                    bool all = true;
                    for (unsigned i = 0; i < order.count; ++i)
                        all &= tick[order.flow[i]].has_value();
                    complete += all ? 1 : 0;
                }
                sleepForNs(250'000);
            }
        }
        drain(&ticks);
        CHECK(complete >= wanted);
        return ticks;
    };
    const auto near = [](std::int32_t actual, double expected) { return std::abs(actual - expected * 8388608.0) <= 2.0; };
    for (const auto layout : {Layout::Stereo, Layout::Native})
    {
        CAPTURE(payloadType(layout));
        const auto ticks = run(true, layout, 40);
        int checked = 0, markers = 0;
        const Tick* last = nullptr;
        for (const auto& [seq, tick] : ticks)
        {
            if (! std::all_of(tick.begin(), tick.end(), [](const auto& s) { return s.has_value(); }))
                continue;
            CAPTURE(seq);
            ++checked;
            markers += tick[0]->marker ? 1 : 0;
            for (unsigned f = 0; f < kFlows; ++f)
            {
                CHECK(tick[f]->size == 1164);
                CHECK(tick[f]->type == payloadType(layout));
                CHECK(tick[f]->timestamp == tick[0]->timestamp);
                CHECK(tick[f]->ssrc == (tick[0]->ssrc ^ kSsrcTag[f]));
                CHECK(tick[f]->marker == tick[0]->marker);
            }
            last = &tick;
        }
        CHECK(checked >= 40);
        CHECK(markers >= 1); // the first tick of the session, on every flow
        REQUIRE(last);
        CHECK(near(sampleAt((*last)[0]->packet, 0, true, 47, 0), 0.5));
        CHECK(sampleAt((*last)[0]->packet, 0, true, 47, 1) == 0); // hard left
        const auto [flow, channel] = stereoSlot(9);
        CHECK(near(sampleAt((*last)[flow]->packet, flow, true, 47, channel), -0.5));
        CHECK(near(sampleAt((*last)[flow]->packet, flow, true, 47, channel + 1), 0.25));
        CHECK(near(sampleAt((*last)[kBusFlow]->packet, kBusFlow, true, 47, 6), static_cast<double>(kInputL)));
        CHECK(sampleAt((*last)[kBusFlow]->packet, kBusFlow, true, 47, 7) == 0);
    }
    // A mono session with buses: the original three ports, payload type 96, a six-channel bus packet.
    const auto mono = run(true, Layout::Mono, 20);
    int monoTicks = 0;
    for (const auto& [seq, tick] : mono)
    {
        for (unsigned f = kStereoFlow; f < kFlows; ++f)
            CHECK_FALSE(tick[f].has_value());
        if (! tick[0] || ! tick[1] || ! tick[kBusFlow])
            continue;
        ++monoTicks;
        for (unsigned f = 0; f <= kBusFlow; ++f)
        {
            CHECK(tick[f]->type == 96);
            CHECK(tick[f]->size == packetBytes(f, false));
            CHECK(tick[f]->ssrc == (tick[0]->ssrc ^ kSsrcTag[f]));
        }
    }
    CHECK(monoTicks >= 20);
    CHECK(drain(nullptr) == 0);
}

TEST_CASE("DriftNet encodes from the engine's blocks exactly as from a copy", "[driftnet]")
{
    const std::array<float, 10> odd {0.0f, -0.0f, 1.0f, -1.0f, 1.5f, -1.5f, 0x1p-24f, -0x1.8p-23f,
                                     std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()};
    std::uint32_t x = 5;
    const auto random = [&x] { return x = x * 1664525u + 1013904223u; };
    auto blocks = std::make_unique<std::array<engine::TrackTap::Block, 4>>();
    for (int round = 0; round < 60; ++round)
    {
        for (auto& b : *blocks)
        {
            b.present = round == 0 ? ~std::uint64_t {0} : round == 1 ? 0 : (std::uint64_t {random()} << 32 | random());
            if (round % 3 == 2)
                b.present &= ~(std::uint64_t {0xff} << (8 * (random() >> 8) % 40)); // a whole silent flow
            for (auto& row : b.samples)
                for (float& s : row)
                {
                    const auto v = random();
                    s = v % 17 == 0 ? odd[(v >> 8) % odd.size()] : static_cast<float>(static_cast<std::int32_t>(v)) * 0x1p-31f;
                }
        }
        Packer packer(64);
        for (std::uint32_t i = 0; i < 4; ++i)
        {
            (*blocks)[i].index = i;
            packer.append((*blocks)[i]);
        }
        Slices slices;
        for (int tick = 0, frame = 0; packer.next(slices, 0); ++tick, frame += kFrames)
        {
            Audio copy;
            for (int r = 0; r < kTotal; ++r)
                for (int i = 0; i < kFrames; ++i)
                {
                    const auto& b = (*blocks)[static_cast<std::size_t>((frame + i) / 64)];
                    copy[static_cast<std::size_t>(r)][static_cast<std::size_t>(i)] =
                        b.has(r) ? b.samples[static_cast<std::size_t>(r)][static_cast<std::size_t>((frame + i) % 64)] : 0.0f;
                }
            for (unsigned f = 0; f < kFlows; ++f)
            {
                CAPTURE(round, tick, f);
                Packet direct, reference;
                direct.fill(std::byte {0xaa});
                reference.fill(std::byte {0x55});
                encode(direct, slices, f, 7, 9, 11, tick == 0);
                encode(reference, copy, f, 7, 9, 11, tick == 0, Layout::Native);
                CHECK(direct == reference);
            }
        }
        CHECK(packer.release() == 3); // 5 packets use 240 of 256 frames: the last block is begun, not done
    }
}

TEST_CASE("DriftNet packs every sparse channel mask across a changing block boundary", "[driftnet]")
{
    engine::TrackTap::Block a {}, b {};
    for (int c = 0; c < kChannels; ++c)
    {
        // The tap leaves old samples in rows it marks absent.
        a.samples[c].fill(static_cast<float>(c + 1) / 32.0f);
        b.samples[c].fill(-a.samples[c][0]);
    }
    const Slices slices {{{&a, 48, 16}, {&b, 0, 32}}};
    VbanTick vban;
    std::array<base::os::Outgoing, kVbanStreams> batch;
    Packet packet;
    for (unsigned mask = 0; mask < 256; ++mask)
    {
        CAPTURE(mask);
        a.present = mask;
        b.present = mask ^ 0xffu;
        packet.fill(std::byte {0xaa});
        vban[1].fill(std::byte {0x55});
        encode(packet, slices, 0, 42, 96, 123, false);
        encodeVban(vban, batch, slices, 42);
        bool exact = true;
        for (int i = 0; i < kFrames * kChannels; ++i)
        {
            const auto sample = (i < 16 * kChannels ? a : b).row(i % kChannels)[0];
            const auto word = static_cast<std::uint32_t>(static_cast<int>(sample * 0x1p23f));
            for (int j = 0; j < 3; ++j)
            {
                const auto byte = static_cast<std::byte>(word >> (8 * j));
                exact &= packet[12 + 3 * i + 2 - j] == byte && batch[1].payload[kVbanHeader + 3 * i + j] == byte;
            }
        }
        CHECK(exact);
    }
}

TEST_CASE("VBAN sends all 40 Emberline channels in six aligned PCM24 streams", "[driftnet]")
{
    constexpr std::array<const char*, 6> names {
        "SP16-MASTER", "SP16-T01-04", "SP16-T05-08", "SP16-T09-12", "SP16-T13-16", "SP16-BUSES"};
    constexpr int rows[] {32, 0, 8, 16, 24, 34};
    engine::TrackTap::Block a {}, b {};
    for (int ch = 0; ch < kTotal; ++ch)
        for (int i = 0; i < 64; ++i)
        {
            a.samples[ch][i] = static_cast<float>(-4000000 + ch * 157003 + i) * 0x1p-23f;
            b.samples[ch][i] = static_cast<float>(3000000 - ch * 112301 - i) * 0x1p-23f;
        }
    b.present &= ~(std::uint64_t{1} << 35);
    const Slices slices {{{&a, 48, 16}, {&b, 0, 32}}};
    VbanTick packets;
    std::array<base::os::Outgoing, kVbanStreams> batch;
    for (auto& packet : packets)
        packet.fill(std::byte {0xff});
    encodeVban(packets, batch, slices, 0x781234ff);
    for (std::size_t i = 0; i < batch.size(); ++i)
    {
        const auto bytes = batch[i].payload;
        const int channels = i == 0 ? 2 : i == 5 ? 6 : 8;
        CHECK(batch[i].port == 6980);
        REQUIRE(bytes.size() == static_cast<std::size_t>(28 + 48 * 3 * channels));
        CHECK(std::memcmp(bytes.data(), "VBAN", 4) == 0);
        CHECK(bytes[4] == std::byte{16});
        CHECK(bytes[5] == std::byte{47});
        CHECK(bytes[6] == static_cast<std::byte>(channels - 1));
        CHECK(bytes[7] == std::byte{2});
        std::array<char, 16> name {};
        std::memcpy(name.data(), names[i], std::strlen(names[i]));
        CHECK(std::memcmp(bytes.data() + 8, name.data(), 16) == 0);
        CHECK(std::memcmp(bytes.data() + 24, "\xff\x34\x12\x78", 4) == 0);
        for (int f = 0; f < 48; ++f)
            for (int c = 0; c < channels; ++c)
            {
                const auto x = f < 16 ? a.row(rows[i] + c)[48 + f] : b.row(rows[i] + c)[f - 16];
                const auto word = static_cast<std::uint32_t>(static_cast<int>(x * 0x1p23f));
                for (int j = 0; j < 3; ++j)
                    REQUIRE(bytes[28 + 3 * (f * channels + c) + j] == static_cast<std::byte>(word >> (8 * j)));
            }
    }
}

TEST_CASE("DriftNet Auto accepts the Mac's protocol for each connection", "[driftnet]")
{
    const std::string id = "0123456789abcdef";
    Subscription sub(id);
    const auto ip = base::os::Ipv4::loopback();
    const auto other = Ipv4 {{127, 0, 0, 2}};
    const std::string vban(kVbanWord), native(kWord), older(kOlderWord);
    CHECK(sub.hellos() == std::array {native + " SP16 " + id, older + " SP16 " + id, vban + " SP16 " + id});

    const auto reply = sub.handle(ip, vban + " SELECT " + id, 0);
    REQUIRE(reply.starts_with(vban + " OFFER " + id + " "));
    const auto vbanKey = reply.substr(reply.size() - 16);
    CHECK(sub.handle(ip, native + " SELECT " + id, 1) == native + " BUSY " + id);
    sub.handle(ip, native + " PLAY " + vbanKey, 2);
    CHECK_FALSE(sub.target());
    sub.handle(ip, vban + " PLAY " + vbanKey, 3);
    REQUIRE(sub.target() == ip);
    CHECK(sub.transport() == Transport::Vban);
    CHECK(sub.handle(other, native + " SELECT " + id, 4) == native + " BUSY " + id);
    sub.handle(ip, native + " STOP " + vbanKey, 5);
    CHECK(sub.target() == ip);
    sub.handle(ip, vban + " STOP " + vbanKey, 6);
    CHECK_FALSE(sub.target());

    const auto nativeReply = sub.handle(ip, older + " SELECT " + id, 7);
    REQUIRE(nativeReply.starts_with(older + " OFFER " + id + " "));
    const auto nativeKey = nativeReply.substr(nativeReply.size() - 16);
    CHECK(nativeKey != vbanKey);
    sub.handle(ip, native + " PLAY " + nativeKey, 8);
    CHECK(sub.target() == ip);
    CHECK(sub.transport() == Transport::DriftNet);
    sub.handle(ip, older + " STOP " + nativeKey, 9);
    CHECK(sub.handle(ip, vban + " SELECT " + id, 10).starts_with(vban + " OFFER " + id + " "));
    CHECK_FALSE(sub.target());
}

TEST_CASE("A DriftNet repair packet rebuilds any one lost packet of its tick", "[driftnet]")
{
    for (const bool buses : {true, false})
    {
        const auto order = sendOrder(buses, true);
        std::array<Packet, kFlows> tick;
        std::uint32_t x = 1;
        for (unsigned i = 0; i < order.count; ++i)
        {
            Audio audio;
            for (auto& row : audio)
                for (float& s : row)
                {
                    x = x * 1664525u + 1013904223u;
                    s = static_cast<float>(static_cast<std::int32_t>(x)) * 0x1p-31f;
                }
            encode(tick[i], audio, order.flow[i], 0xfffe, 0xffffffe0u, 0x12345678u ^ kSsrcTag[order.flow[i]],
                   i % 2 == 0, Layout::Native);
            tick[i][1] |= std::byte {0x80};
        }
        RepairPacket repair;
        repair.fill(std::byte {0xff});
        repairPacket(repair, tick, buses);
        const std::array<unsigned, 16> header {0x80, 0x80 | 99, 0xff, 0xfe, 0xff, 0xff, 0xff, 0xe0,
                                               0x12 ^ 0x60, 0x34, 0x56, 0x78, buses ? 0x1fu : 0x1bu, 0, 0, 0};
        for (std::size_t i = 0; i < header.size(); ++i)
            CHECK(std::to_integer<unsigned>(repair[i]) == header[i]);
        for (unsigned lost = 0; lost < order.count; ++lost)
        {
            CAPTURE(buses, lost);
            bool exact = true;
            for (std::size_t b = 12; b < tick[lost].size(); ++b)
            {
                auto sum = repair[b + kRepairHeader - 12];
                for (unsigned i = 0; i < order.count; ++i)
                    if (i != lost)
                        sum ^= tick[i][b];
                exact &= sum == tick[lost][b];
            }
            CHECK(exact);
        }
    }
}

TEST_CASE("DriftNet sends repair packets only when asked, one behind every native tick", "[driftnet][serial]")
{
    using namespace base::os;
    std::array<UdpSocket, kFlows + 1> rx;
    for (unsigned f = 0; f <= kFlows; ++f)
    {
        auto bound = UdpSocket::bind(Ipv4::loopback(), static_cast<std::uint16_t>(kPort + 2 * f), false);
        REQUIRE(bound);
        rx[f] = std::move(bound.value());
    }
    const base::threads::ThreadMap map;
    auto tap = std::make_unique<engine::TrackTap>();
    std::array<engine::StereoBlock, base::kTracks> tracks {};
    for (const bool on : {true, false})
    {
        using Data = std::array<std::byte, std::tuple_size_v<RepairPacket>>;
        std::map<std::uint16_t, std::array<std::optional<Data>, kFlows + 1>> ticks;
        const auto drain = [&] {
            for (unsigned f = 0; f <= kFlows; ++f)
            {
                Data data {};
                Datagram info;
                while (rx[f].receive(data, info))
                {
                    CHECK(info.size == (f == kRepairFlow ? 1168u : 1164u));
                    ticks[static_cast<std::uint16_t>(std::to_integer<unsigned>(data[2]) << 8 | std::to_integer<unsigned>(data[3]))][f] = data;
                }
            }
        };
        {
            auto sender = std::make_unique<Sender>(64, *tap, true, Layout::Native, on);
            REQUIRE(sender->start(map, "127.0.0.1", "", ""));
            const auto start = monotonicNs();
            unsigned produced = 0;
            while (monotonicNs() - start < 5'000'000'000 && ticks.size() < 60)
            {
                const auto due = static_cast<unsigned>((monotonicNs() - start) * 441 / 640'000'000) + 2;
                for (; produced < due; ++produced)
                {
                    for (auto& t : tracks)
                        for (int i = 0; i < base::kBlockFrames; ++i)
                            t.l[i] = static_cast<float>((produced * 7919u + static_cast<unsigned>(i * 31 + (&t - tracks.data()) * 977)) % 2000u) * 1e-3f - 1.0f;
                    tap->capture(tracks, 0xffff, nullptr);
                }
                drain();
                sleepForNs(250'000);
            }
        }
        drain();
        int exact = 0;
        for (const auto& [seq, tick] : ticks)
        {
            CHECK((on || ! tick[kRepairFlow]));
            if (! std::all_of(tick.begin(), tick.end(), [](const auto& p) { return p.has_value(); }))
                continue;
            bool zero = true;
            for (std::size_t b = 0; b < 1152; ++b)
            {
                auto sum = (*tick[kRepairFlow])[kRepairHeader + b];
                for (unsigned f = 0; f < kFlows; ++f)
                    sum ^= (*tick[f])[12 + b];
                zero &= sum == std::byte {};
            }
            exact += zero ? 1 : 0;
            CHECK(zero);
        }
        CHECK((on ? exact >= 50 : exact == 0));
        CHECK(ticks.size() >= 50);
    }
}

TEST_CASE("DriftNet's tap uses no more slots than the device period needs", "[driftnet]")
{
    const std::map<int, std::uint32_t> expected {{64, 16}, {128, 16}, {256, 16}, {512, 16}, {1024, 32}, {2048, 64}};
    for (const auto& [period, slots] : expected)
    {
        CAPTURE(period);
        auto tap = std::make_unique<engine::TrackTap>();
        tap->setPeriod(period);
        CHECK(tap->capacity() == slots);
        tap->activate(true, true);
        std::array<engine::StereoBlock, base::kTracks> tracks {};
        std::uint32_t next = 0, seen = 0;
        const auto put = [&] {
            for (int i = 0; i < base::kBlockFrames; ++i)
                tracks[15].r[i] = static_cast<float>(next * 64 + static_cast<unsigned>(i));
            tap->capture(tracks, 0xffff, nullptr);
            ++next;
        };
        const auto take = [&](std::uint32_t index) {
            return tap->consume([&](const auto& b) {
                CHECK(b.index == index);
                for (int i = 0; i < base::kBlockFrames; ++i)
                    if (b.row(31)[i] != static_cast<float>(index * 64 + static_cast<unsigned>(i)))
                        FAIL("wrong samples");
                ++seen;
            });
        };
        // Full and empty again, many times round the ring, in order and exact.
        for (std::uint32_t round = 0; round < 40; ++round)
        {
            const auto first = next;
            for (std::uint32_t i = 0; i < slots - round % 3; ++i)
                put();
            for (std::uint32_t i = first; i < next; ++i)
                CHECK(take(i));
        }
        CHECK(seen == next);
        CHECK(tap->dropped() == 0);
        // One too many is dropped, and the gap shows in the index.
        const auto first = next;
        for (std::uint32_t i = 0; i < slots + 1; ++i)
            put();
        CHECK(tap->dropped() == 1);
        for (std::uint32_t i = 0; i < slots; ++i)
            CHECK(take(first + i));
        put();
        CHECK(take(first + slots + 1));
    }
}

TEST_CASE("DriftNet adds repair packets in place and marks a new session after lost audio", "[driftnet][serial]")
{
    using namespace base::os;
    std::array<UdpSocket, 2> rx; // tracks 1-4 and the repair packets
    for (const unsigned i : {0u, 1u})
    {
        auto bound = UdpSocket::bind(Ipv4::loopback(), static_cast<std::uint16_t>(kPort + 2 * i * kRepairFlow), false);
        REQUIRE(bound);
        rx[i] = std::move(bound.value());
    }
    struct Head
    {
        std::uint32_t ssrc, timestamp;
        bool marker;
    };
    const base::threads::ThreadMap map;
    auto tap = std::make_unique<engine::TrackTap>();
    std::array<engine::StereoBlock, base::kTracks> tracks {};
    std::vector<Head> heads;
    int repairs = 0;
    const auto drain = [&] {
        RepairPacket data;
        Datagram info;
        const auto word = [&](std::size_t at) {
            std::uint32_t value = 0;
            for (std::size_t i = at; i < at + 4; ++i)
                value = value << 8 | std::to_integer<std::uint32_t>(data[i]);
            return value;
        };
        while (rx[0].receive(data, info))
            heads.push_back({word(8), word(4), (std::to_integer<unsigned>(data[1]) & 0x80) != 0});
        while (rx[1].receive(data, info))
            ++repairs;
    };
    auto sender = std::make_unique<Sender>(64, *tap, false, Layout::Native);
    REQUIRE(sender->start(map, "127.0.0.1", "", ""));
    auto start = monotonicNs();
    unsigned produced = 0;
    const auto play = [&](std::size_t packets) {
        const auto until = heads.size() + packets;
        while (heads.size() < until && monotonicNs() - start < 5'000'000'000)
        {
            const auto due = static_cast<unsigned>((monotonicNs() - start) * 441 / 640'000'000) + 2;
            for (; produced < due; ++produced)
                tap->capture(tracks, 0xffff, nullptr);
            drain();
            sleepForNs(250'000);
        }
        REQUIRE(heads.size() >= until);
    };
    play(30);
    CHECK(repairs == 0);
    sender->setRepair(true);
    play(60);
    CHECK(repairs >= 40);
    for (std::size_t i = 1; i < heads.size(); ++i) // one session throughout
    {
        CHECK(heads[i].ssrc == heads[0].ssrc);
        CHECK_FALSE(heads[i].marker);
    }
    CHECK(heads[0].marker);
    // Far more audio at once than the tap holds: some is lost.
    const auto before = tap->dropped();
    while (tap->dropped() == before)
        for (int i = 0; i < 256; ++i)
            tap->capture(tracks, 0xffff, nullptr);
    sleepForNs(5'000'000);
    start = monotonicNs();
    produced = 0;
    play(60);
    sender.reset();
    drain();
    std::size_t sessions = 1;
    for (std::size_t i = 1; i < heads.size(); ++i)
    {
        const bool fresh = heads[i].ssrc != heads[i - 1].ssrc;
        sessions += fresh ? 1 : 0;
        CHECK(heads[i].marker == fresh); // the Mac restarts on the marker
        CHECK(heads[i].timestamp - heads[i - 1].timestamp == static_cast<std::uint32_t>(kFrames));
    }
    CHECK(sessions >= 2);
}

TEST_CASE("DriftNet converter is flat to 18 kHz and keeps images and distortion below -90 dB", "[driftnet]")
{
    // The converter's own table at its nominal ratio (the drift servo only
    // moves the ratio by parts per million). Least squares fit of the input
    // frequency on 0.2 s of output; the residual holds images and distortion.
    dsp::AsrcTable table;
    table.build(Converter::kQuality, Converter::kCutoff);
    dsp::Asrc asrc;
    asrc.prepare(table, Converter::kStep);
    constexpr int kOut = 9600;
    const int history = table.history();
    const int frames = static_cast<int>(kOut * Converter::kStep) + 2 * kFrames + table.lookahead();
    for (const double hz : {1000.0, 10000.0, 16000.0, 18000.0})
    {
        CAPTURE(hz);
        std::vector<float> x(static_cast<std::size_t>(history + frames));
        for (std::size_t i = 0; i < x.size(); ++i)
            x[i] = static_cast<float>(0.5 * std::sin(2 * std::numbers::pi * hz * (static_cast<double>(i) - history) /
                                                     base::kEngineRate));
        std::vector<float> y(kOut);
        asrc.reset(Converter::kStep);
        const float* in = x.data() + history;
        for (int m = 0; m < kOut; m += kFrames)
        {
            float* out = y.data() + m;
            in += asrc.process(&in, &out, 1, kFrames, Converter::kStep);
        }
        double ss = 0, sc = 0, cc = 0, ys = 0, yc = 0;
        for (int m = 0; m < kOut; ++m)
        {
            const double w = 2 * std::numbers::pi * hz * m / kRate;
            const double sn = std::sin(w), cs = std::cos(w);
            ss += sn * sn;
            sc += sn * cs;
            cc += cs * cs;
            ys += static_cast<double>(y[static_cast<std::size_t>(m)]) * sn;
            yc += static_cast<double>(y[static_cast<std::size_t>(m)]) * cs;
        }
        const double det = ss * cc - sc * sc;
        const double a = (ys * cc - yc * sc) / det, b = (yc * ss - ys * sc) / det;
        double residual = 0;
        for (int m = 0; m < kOut; ++m)
        {
            const double w = 2 * std::numbers::pi * hz * m / kRate;
            const double e = static_cast<double>(y[static_cast<std::size_t>(m)]) - (a * std::sin(w) + b * std::cos(w));
            residual += e * e;
        }
        const double amplitude = std::hypot(a, b);
        const double gainDb = 20 * std::log10(amplitude / 0.5);
        const double residualDb = 20 * std::log10(std::sqrt(residual / kOut) / (amplitude / std::sqrt(2.0)));
        WARN("converter " << hz << " Hz: gain " << gainDb << " dB, residual " << residualDb << " dB");
        CHECK(std::abs(gainDb) < 0.1);
        if (hz < 17000)
            CHECK(residualDb < -90);
    }
}

TEST_CASE("DriftNet places the engine's timeline between late block arrivals", "[driftnet]")
{
    // Blocks of one device period, up to 0.6 ms late, seen by a 1 ms poll.
    for (const int period : {64, 512, 1024})
    {
        CAPTURE(period);
        SourceClock clock;
        const double nsPerFrame = 1e9 / base::kEngineRate;
        const double lostAt = 6000.0; // ms: the audio device then loses 5 ms
        std::int64_t produced = 0;
        std::uint32_t seed = 7;
        double lost = 0.0;
        std::int64_t next = static_cast<std::int64_t>(period * nsPerFrame);
        for (int ms = 1; ms <= 12000; ++ms)
        {
            const std::int64_t now = ms * 1'000'000LL;
            bool any = false;
            while (next <= now)
            {
                produced += period;
                any = true;
                if (lost == 0.0 && ms >= lostAt)
                    lost = 5e6;
                seed = seed * 1664525u + 1013904223u;
                next = static_cast<std::int64_t>(lost + static_cast<double>(produced + period) * nsPerFrame) +
                       seed % 600'001u;
            }
            if (any)
                clock.arrived(produced, now);
            // Half a second to settle, at the start and after the loss.
            const bool settling = ms < 700 || (ms >= lostAt && ms < lostAt + 700);
            if (settling || ms % 10 != 0)
                continue;
            REQUIRE(clock.settled());
            const double truth = (static_cast<double>(now) - lost) / nsPerFrame;
            const double error = clock.ahead(0, now) - truth;
            CAPTURE(ms);
            REQUIRE(error < 0.5);
            REQUIRE(error > -44.1); // one poll
        }
    }
}

TEST_CASE("DriftNet follows the engine's clock without bending the pitch", "[driftnet]")
{
    // A 10 kHz tone through the worker's timing: device periods up to 0.1 ms
    // late, an engine clock 30 ppm fast. Any ripple of the conversion rate
    // shows as a residual beside the best-fitting sine in 0.1 s of output.
    // Periods up to 0.6 ms late are only required to leave on time, also
    // once the queue has come down to its target.
    constexpr double kTone = 2 * std::numbers::pi * 10000.0;
    struct Run
    {
        int period;
        std::uint32_t lateNs;
    };
    for (const auto& [period, lateNs] : {Run {64, 100'000}, Run {512, 100'000}, Run {64, 600'000}})
    {
        CAPTURE(period, lateNs);
        auto converter = std::make_unique<Converter>(period);
        auto block = std::make_unique<engine::TrackTap::Block>();
        for (auto& row : block->samples)
            row.fill(0.0f);
        const double rate = base::kEngineRate * (1 + 30e-6);
        std::uint32_t seed = 42;
        std::int64_t next = 370'000 + static_cast<std::int64_t>(period / rate * 1e9);
        const auto feed = [&](std::int64_t now) {
            while (next <= now)
            {
                for (int b = 0; b < period / base::kBlockFrames; ++b)
                {
                    for (int i = 0; i < base::kBlockFrames; ++i)
                        block->samples[0][static_cast<std::size_t>(i)] = static_cast<float>(
                            0.8 * std::sin(kTone * (static_cast<double>(block->index) * base::kBlockFrames + i) / rate));
                    converter->append(*block);
                    ++block->index;
                }
                seed = seed * 1664525u + 1013904223u;
                next = 370'000 + seed % (lateNs + 1) +
                       static_cast<std::int64_t>((block->index * double(base::kBlockFrames) + period) / rate * 1e9);
            }
            converter->observe(now);
        };
        std::vector<float> y;
        Audio out;
        PacketClock clock(false);
        clock.anchor(0);
        int late = 0;
        while (y.size() < (lateNs > 100'000 ? 30u : 6u) * kRate)
        {
            std::int64_t now = clock.prepareAt() + (seed >> 8) % 100'001u; // the worker's own wake-up
            feed(now);
            bool ready = converter->render(out, clock.prepareAt());
            if (! ready && y.empty()) // still priming
            {
                clock.empty(now, true);
                continue;
            }
            while (! ready)
            {
                now += 150'000;
                feed(now);
                ready = converter->render(out, clock.prepareAt());
            }
            late += now + 100'000 > clock.deadline() ? 1 : 0; // no time left to encode
            y.insert(y.end(), out[0].begin(), out[0].end());
            clock.sent(clock.timestamp(false));
        }
        CHECK(late == 0);
        CHECK(converter->resets() == 0);
        WARN("period " << period << ", late " << lateNs << " ns: " << late << " late, clock " << converter->clockPpm() << " ppm");
        // The start-up glide must not be taken for part of the clock's offset.
        CHECK(std::abs(converter->clockPpm() - 30) < (lateNs > 100'000 ? 80 : 30));
        if (lateNs > 100'000)
            continue;
        for (int second = 1; second < 6; ++second)
        {
            CAPTURE(second);
            const float* at = y.data() + second * kRate;
            constexpr int n = kRate / 10;
            const auto residual = [&](double w) {
                double ss = 0, sc = 0, cc = 0, ys = 0, yc = 0, yy = 0;
                for (int i = 0; i < n; ++i)
                {
                    const double sn = std::sin(w * i), cs = std::cos(w * i), v = static_cast<double>(at[i]);
                    ss += sn * sn;
                    sc += sn * cs;
                    cc += cs * cs;
                    ys += v * sn;
                    yc += v * cs;
                    yy += v * v;
                }
                const double det = ss * cc - sc * sc;
                const double a = (ys * cc - yc * sc) / det, b = (yc * ss - ys * sc) / det;
                return std::max(1e-16, (yy - a * ys - b * yc) / yy);
            };
            double lo = kTone / kRate * (1 - 1.2e-3), hi = kTone / kRate * (1 + 1.2e-3);
            for (int k = 0; k < 45; ++k)
            {
                const double a = lo + (hi - lo) / 3, b = hi - (hi - lo) / 3;
                (residual(a) < residual(b) ? hi : lo) = residual(a) < residual(b) ? b : a;
            }
            const double ppm = ((lo + hi) / 2 * kRate / kTone - 1) * 1e6;
            const double db = 10 * std::log10(residual((lo + hi) / 2));
            WARN("period " << period << ", " << second << " s: " << ppm << " ppm, " << db << " dB");
            CHECK(std::abs(ppm) < 260);
            CHECK(db < -44);
        }
    }
}

TEST_CASE("DriftNet picks the track layout from UTILITY, the peer and the clock", "[driftnet]")
{
    // UTILITY: AUTO 0, OFF 1, ON 2. Arguments: setting, STEREO asked, NATIVE asked, external clock.
    CHECK(trackLayout(0, false, false, false) == Layout::Mono);
    CHECK(trackLayout(0, true, false, false) == Layout::Stereo); // DriftNet 0.4.0
    CHECK(trackLayout(0, true, true, false) == Layout::Native);
    CHECK(trackLayout(1, true, true, false) == Layout::Mono);
    CHECK(trackLayout(2, false, false, false) == Layout::Native); // Mac IP and multicast
    CHECK(trackLayout(2, true, false, false) == Layout::Stereo);
    CHECK(trackLayout(0, true, true, true) == Layout::Stereo); // an external 48 kHz clock needs the converter
    CHECK(trackLayout(2, false, false, true) == Layout::Stereo);
    CHECK(repairFlow(Layout::Native, true));
    CHECK_FALSE(repairFlow(Layout::Native, false)); // DriftNet 0.5.0, Mac IP and multicast
    CHECK_FALSE(repairFlow(Layout::Stereo, true));
    CHECK_FALSE(repairFlow(Layout::Mono, true));
}

TEST_CASE("DriftNet answers each Mac in the word it used", "[driftnet]")
{
    Subscription sub("0123456789abcdef");
    const Ipv4 mac {{192, 168, 5, 7}};
    const std::string older(kOlderWord);
    // An earlier Mac: the older word throughout, and the same lease.
    const auto offer = sub.handle(mac, older + " SELECT 0123456789abcdef", 0);
    REQUIRE(offer.starts_with(older + " OFFER 0123456789abcdef "));
    const auto key = offer.substr(offer.size() - 16);
    sub.handle(mac, older + " STEREO " + key, 0);
    sub.handle(mac, older + " PLAY " + key, 0);
    CHECK(sub.target() == mac);
    CHECK(sub.stereo());
    // A message in either word renews it; an unknown or glued word does nothing.
    sub.handle(mac, "DRIFTNET1 PLAY " + key, 3 * kSecond);
    CHECK(sub.expiry() == 7 * kSecond);
    for (const auto bad : {"DRIFTNET2 PLAY ", "DRIFTNET1PLAY ", "driftnet1 PLAY ", " DRIFTNET1 PLAY "})
        sub.handle(mac, bad + key, 5 * kSecond);
    CHECK(sub.expiry() == 7 * kSecond);
    // Another Mac is told it is busy, in its own word.
    CHECK(sub.handle({{192, 168, 5, 8}}, "DRIFTNET1 SELECT 0123456789abcdef", 4 * kSecond) == "DRIFTNET1 BUSY 0123456789abcdef");
    CHECK(sub.handle({{192, 168, 5, 8}}, older + " SELECT 0123456789abcdef", 4 * kSecond) == older + " BUSY 0123456789abcdef");
    sub.handle(mac, older + " STOP " + key, 5 * kSecond);
    CHECK_FALSE(sub.target());
    CHECK(sub.handle(mac, "DRIFTNET1 SELECT 0123456789abcdef", 6 * kSecond).starts_with("DRIFTNET1 OFFER "));
}

TEST_CASE("A restarted DriftNet does not inherit the old one's requests", "[driftnet]")
{
    Subscription sub("0123456789abcdef");
    const Ipv4 mac {{192, 168, 5, 7}};
    const std::string select = "DRIFTNET1 SELECT 0123456789abcdef";
    const auto key = [](const std::string& offer) { return offer.substr(offer.size() - 16); };
    const auto old = key(sub.handle(mac, select, 0));
    for (const auto word : {"BUSES ", "STEREO ", "NATIVE ", "REPAIR ", "PLAY "})
        sub.handle(mac, std::string("DRIFTNET1 ") + word + old, 0);
    REQUIRE(sub.repair());
    // A stray copy of the first request changes nothing.
    CHECK(sub.handle(mac, select, kSecond / 2).empty());
    CHECK(sub.target() == mac);
    CHECK(sub.native());
    // It crashed. An older one starts within the lease and asks for less.
    const auto offer = sub.handle(mac, select, kSecond + 1);
    REQUIRE(offer.starts_with("DRIFTNET1 OFFER "));
    CHECK(key(offer) != old);
    CHECK_FALSE(sub.target());
    sub.handle(mac, "DRIFTNET1 STEREO " + key(offer), kSecond + 2);
    sub.handle(mac, "DRIFTNET1 PLAY " + key(offer), kSecond + 2);
    CHECK(sub.target() == mac);
    CHECK(sub.stereo());
    CHECK_FALSE(sub.buses());
    CHECK_FALSE(sub.native());
    CHECK_FALSE(sub.repair());

    // The same before its first PLAY: a newer DriftNet asked for everything, then quit.
    Subscription early("0123456789abcdef");
    const auto first = key(early.handle(mac, select, 0));
    for (const auto word : {"BUSES ", "STEREO ", "NATIVE ", "REPAIR "})
        early.handle(mac, std::string("DRIFTNET1 ") + word + first, 0);
    const auto again = early.handle(mac, std::string(kOlderWord) + " SELECT 0123456789abcdef", kSecond);
    REQUIRE(again.starts_with(std::string(kOlderWord) + " OFFER "));
    CHECK(key(again) != first);
    early.handle(mac, std::string(kOlderWord) + " PLAY " + first, kSecond); // the old key is gone
    CHECK_FALSE(early.target());
    early.handle(mac, std::string(kOlderWord) + " PLAY " + key(again), kSecond);
    CHECK(early.target() == mac);
    CHECK_FALSE(early.buses());
    CHECK_FALSE(early.stereo());
    CHECK_FALSE(early.native());
    CHECK_FALSE(early.repair());
    // A repeated SELECT before any request keeps the key, as before.
    Subscription quiet("0123456789abcdef");
    const auto offered = key(quiet.handle(mac, select, 0));
    CHECK(key(quiet.handle(mac, select, kSecond / 2)) == offered);
}

TEST_CASE("DriftNet passes the engine's samples on unchanged and without waiting", "[driftnet]")
{
    for (const int period : {64, 128, 512, 2048})
    {
        CAPTURE(period);
        auto packer = std::make_unique<Packer>(period);
        engine::TrackTap::Block block {};
        std::deque<engine::TrackTap::Block> tap; // the blocks the packer holds
        const auto value = [](std::int64_t frame, std::size_t row) {
            const auto x = static_cast<std::uint32_t>(frame * 40 + static_cast<std::int64_t>(row)) * 2654435761u;
            return static_cast<float>(static_cast<std::int32_t>(x)) * 0x1p-31f;
        };
        // Device periods up to 0.2 ms late on an engine clock 80 ppm fast.
        const double nsPerFrame = 1e9 / (base::kEngineRate * (1 + 80e-6));
        std::uint32_t seed = 3;
        std::int64_t now = 0, produced = 0, sent = 0;
        auto next = static_cast<std::int64_t>(period * nsPerFrame);
        std::vector<float> waits;
        int wakes = 0, bursts = 0;
        std::size_t held = 0;
        Slices out;
        while (now < 4'000'000'000)
        {
            while (next <= now)
            {
                for (int b = 0; b < period / base::kBlockFrames; ++b, ++block.index)
                {
                    for (std::size_t r = 0; r < block.samples.size(); ++r)
                        for (int i = 0; i < base::kBlockFrames; ++i)
                            block.samples[r][static_cast<std::size_t>(i)] = value(produced + i, r);
                    packer->append(tap.emplace_back(block));
                    produced += base::kBlockFrames;
                }
                seed = seed * 1664525u + 1013904223u;
                next = static_cast<std::int64_t>(static_cast<double>(produced + period) * nsPerFrame) + seed % 200'001u;
            }
            packer->observe(now);
            REQUIRE_FALSE(packer->stale());
            int packets = 0;
            while (packer->next(out, now))
            {
                bool exact = true;
                int frames = 0;
                for (const auto& part : out)
                    for (int i = 0; i < part.frames; ++i, ++frames)
                        for (int r = 0; r < kTotal; ++r)
                            exact &= part.block->row(r)[part.offset + i] == value(sent + frames, static_cast<std::size_t>(r));
                REQUIRE(exact);
                REQUIRE(frames == kFrames);
                for (auto done = packer->release(); done > 0; --done)
                    tap.pop_front();
                held = std::max(held, tap.size());
                sent += kFrames;
                ++packets;
                // From the packet's last sample being made to the packet leaving.
                if (now > 1'000'000'000)
                    waits.push_back(static_cast<float>((static_cast<double>(now) - static_cast<double>(sent) * nsPerFrame) * 1e-6));
            }
            if (now > 1'000'000'000)
            {
                ++wakes;
                bursts = std::max(bursts, packets);
            }
            now = packer->wakeAt(now) + 20'000;
        }
        CHECK(packer->resets() == 0);
        CHECK(held <= static_cast<std::size_t>(period / base::kBlockFrames) + 1); // the tap has twice a period
        CHECK(produced - sent < period + kFrames + base::kBlockFrames);
        std::sort(waits.begin(), waits.end());
        const float blockMs = static_cast<float>(period * nsPerFrame * 1e-6);
        WARN("period " << period << ": last sample waits " << waits.front() << " to " << waits.back() << " ms, "
                       << static_cast<double>(wakes) / 3.0 << " wakes/s, up to " << bursts << " packets at once");
        CHECK(waits.back() < blockMs + 0.75f); // the block itself, then at most 0.75 ms
        CHECK(bursts <= 2);
        CHECK(wakes < 3 * (period == 64 ? 1000 : 3500));
        // The engine stops: the worker must not keep polling fast.
        int idle = 0;
        for (const auto end = now + 1'000'000'000; now < end; ++idle)
        {
            packer->observe(now);
            while (packer->next(out, now))
            {
            }
            now = packer->wakeAt(now) + 20'000;
        }
        CHECK(idle < 2000);
    }
}

TEST_CASE("DriftNet starts a new native session after lost audio or a long stall", "[driftnet]")
{
    auto packer = std::make_unique<Packer>(64);
    engine::TrackTap::Block block {};
    std::deque<engine::TrackTap::Block> tap;
    Slices out;
    for (; block.index < 4; ++block.index)
        packer->append(tap.emplace_back(block));
    while (packer->next(out, 0))
    {
    }
    CHECK(packer->resets() == 0);
    for (auto& row : block.samples)
        row.fill(0.5f);
    ++block.index; // one block never arrived
    packer->append(tap.emplace_back(block));
    CHECK(packer->resets() == 1);
    CHECK(packer->release() == 4); // the old blocks go back, sent or not
    REQUIRE(packer->next(out, 0));
    CHECK(out[0].block == &tap.back()); // nothing from before the gap
    for (int n = 0; n < 8; ++n)
    {
        ++block.index;
        packer->append(tap.emplace_back(block));
    }
    CHECK_FALSE(packer->stale()); // 12 ms
    for (int n = 0; n < 10; ++n)
    {
        ++block.index;
        packer->append(tap.emplace_back(block));
    }
    CHECK(packer->stale());
    packer->reset();
    CHECK_FALSE(packer->stale());
    CHECK_FALSE(packer->next(out, 0));
}
