#include "engine/midi_rt/PerformanceMidi.h"
#include <catch_amalgamated.hpp>
#include <vector>

TEST_CASE("XY sends one gate per gesture, throttles motion and releases the old controller on remap", "[midi]")
{
    engine::midi_rt::XyMidi xy;
    using Message = std::array<int, 4>;
    std::vector<Message> output;
    const auto tick = [&](bool down, float x, unsigned ports = 3) {
        xy.process(ports, down, x, 1, 64, 128, [&](auto mask, int ch, int cc, int v) {
            output.push_back({static_cast<int>(mask), ch, cc, v});
        });
    };
    tick(true, 0);
    CHECK(output.empty());
    xy.map = {16, 70, 71, 72, 2};
    tick(false, 0);
    CHECK(output.empty());
    tick(true, 0);
    REQUIRE(output.size() == 3);
    CHECK(output[0] == Message{3, 15, 72, 127});
    CHECK(output[1] == Message{3, 15, 70, 0});
    CHECK(output[2] == Message{3, 15, 71, 0});
    tick(true, 0.5f);
    CHECK(output.size() == 3);
    tick(true, 0.5f);
    REQUIRE(output.size() == 4);
    CHECK(output.back() == Message{3, 15, 70, 64});
    tick(true, 0.5f);
    tick(true, 0.5f);
    CHECK(output.size() == 4);
    xy.map = {2, 28, -1, 29, 1};
    tick(true, 1);
    REQUIRE(output.size() == 7);
    CHECK(output[4] == Message{3, 15, 72, 0});
    CHECK(output[5] == Message{3, 1, 29, 127});
    CHECK(output.back() == Message{3, 1, 28, 0});
    tick(false, 1);
    CHECK(output.back() == Message{3, 1, 29, 0});
    tick(false, 0);
    CHECK(output.size() == 8);
}

TEST_CASE("Track XY follows the external channel and releases its touch gate", "[midi]")
{
    using namespace engine::midi_rt;
    XyMidi midi;
    TrackPad pad {10, 91, 80, 74, 71, 85, 2, 0};
    std::vector<std::array<int, 3>> messages;
    const auto send = [&](auto, int ch, int cc, int v) { messages.push_back({ch + 1, cc, v}); };
    pad.process(midi, 1, 3, 64, 480, send);
    REQUIRE(messages.size() == 3);
    CHECK(messages[0] == std::array<int, 3>{3, 85, 127});
    CHECK(messages[1] == std::array<int, 3>{3, 74, 91});
    CHECK(messages[2] == std::array<int, 3>{3, 71, 47});
    pad.process(midi, 1, 3, 64, 480, send);
    CHECK(messages.size() == 3);
    pad.process(midi, 1, 8, 64, 480, send);
    REQUIRE(messages.size() == 7);
    CHECK(messages[3] == std::array<int, 3>{3, 85, 0});
    CHECK(messages[4] == std::array<int, 3>{8, 85, 127});
    TrackPad {}.process(midi, 1, 0, 64, 480, send);
    CHECK(messages.back() == std::array<int, 3>{8, 85, 0});
    pad.process(midi, 0, 8, 64, 480, send);
    CHECK(messages.size() == 8);
}

TEST_CASE("Default XY mappings emit axes only and never send touch down or up", "[midi]")
{
    using namespace engine::midi_rt;
    XyMidi xy;
    xy.map[0] = 1;
    std::vector<int> controllers;
    const auto send = [&](auto, int, int cc, int) { controllers.push_back(cc); };
    xy.process(1, true, 0.25f, 0.75f, 64, 480, send);
    xy.process(1, false, 0.25f, 0.75f, 64, 480, send);
    CHECK(controllers == std::vector<int>{85, 86});
    controllers.clear();
    TrackPad pad {1, 64, 32, 85, 86};
    pad.process(xy, 1, 1, 64, 480, send);
    TrackPad {}.process(xy, 1, 0, 64, 480, send);
    CHECK(controllers == std::vector<int>{85, 86});
}

TEST_CASE("XY keeps the touch gate steady across axis edits and port changes", "[midi][xy]")
{
    engine::midi_rt::XyMidi pad;
    pad.map = {4, 70, 71, 72, 0};
    std::vector<std::pair<unsigned, int>> gates;
    const auto tick = [&](unsigned ports, bool down = true) {
        pad.process(ports, down, 0.25f, 0.75f, 64, 480, [&](auto mask, int, int cc, int value) {
            if (cc == 72)
                gates.emplace_back(mask, value);
        });
    };
    tick(1);
    pad.map[1] = 73;
    tick(1);
    pad.map[4] = 3;
    tick(1);
    tick(3);
    tick(2);
    tick(3, false); // The newly connected port never saw this touch.
    CHECK(gates == std::vector<std::pair<unsigned, int>>{{1, 127}, {2, 127}, {1, 0}, {2, 0}});
}

TEST_CASE("XY flushes the last quick movement before lift and protects the touch controller", "[midi][xy]")
{
    engine::midi_rt::XyMidi pad;
    pad.map = {7, 74, 86, 86, 0};
    std::vector<std::pair<int, int>> sent;
    const auto send = [&](auto, int, int n, int v) { sent.emplace_back(n, v); };
    pad.process(1, true, 0, 0.5f, 64, 480, send);
    pad.process(1, true, 0.4f, 0.2f, 64, 480, send);
    pad.process(1, true, 1, 0.2f, 64, 480, send);
    CHECK(sent.size() == 2);
    pad.process(1, false, 0, 0, 64, 480, send);
    CHECK(sent == std::vector<std::pair<int, int>>{{86, 127}, {74, 0}, {74, 127}, {86, 0}});
}

TEST_CASE("A duplicated axis has a single writer across the full MIDI range", "[midi][xy]")
{
    using namespace engine::midi_rt;
    XyMidi pad;
    TrackPad touch {1, 0, 0, 74, 74, -1};
    std::vector<int> sent;
    for (int x = 0; x < 128; ++x)
    {
        touch.x = static_cast<std::uint8_t>(x);
        touch.y = static_cast<std::uint8_t>(127 - x);
        touch.process(pad, 1, 1, 64, 64, [&](auto, int, int, int value) { sent.push_back(value); });
        REQUIRE(sent.size() == static_cast<std::size_t>(x + 1));
        CHECK(sent.back() == x);
    }
}
