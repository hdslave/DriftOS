// The VHS launch transition's renderer (tools/launch-transition): the menu goes to static in stages only after the
// app's first frame, the static keeps moving, and the fade starts only once the picture is fully lost.
#include "launch-transition/vhs.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <vector>

TEST_CASE("launch transition: tracking loses the menu in stages and stays in moving static", "[app][launcher]")
{
    const auto a = std::make_unique<Tape>();
    const auto b = std::make_unique<Tape>();
    std::vector<std::uint8_t> source(TAPE_W * TAPE_H * 4);
    tape_record(a.get(), source.data());
    std::fill(source.begin(), source.end(), 240);
    tape_record(b.get(), source.data());

    std::vector<std::uint16_t> first(TAPE_W * TAPE_H), second(first.size());
    const auto matchingLines = [&](double age, double ready)
    {
        tape_frame_with_ready(a.get(), age, ready, first.data(), TAPE_W);
        tape_frame_with_ready(b.get(), age, ready, second.data(), TAPE_W);
        int count = 0;
        for (int row = 0; row < TAPE_H; ++row)
        {
            auto start = first.begin() + row * TAPE_W;
            count += std::equal(start, start + TAPE_W, second.begin() + row * TAPE_W);
        }
        return count;
    };
    CHECK(matchingLines(0.0, -1) == 0);
    CHECK(matchingLines(18.0, -1) == 0);
    CHECK(matchingLines(0.89, 0.02) == 0);
    CHECK(matchingLines(18.0, 18.0) == 0);
    const auto halfway = matchingLines(18.16, 18.0);
    CHECK(halfway > 15);
    CHECK(halfway < TAPE_H - 15);
    CHECK(matchingLines(18.31, 18.0) == TAPE_H);
    tape_frame_with_ready(b.get(), 18.37, 18.0, second.data(), TAPE_W);
    std::size_t changed = 0;
    for (std::size_t i = 0; i < first.size(); ++i)
        changed += first[i] != second[i];
    CHECK(changed > first.size() * 85 / 100);
}

TEST_CASE("launch transition: the static fades only after full signal loss and a live frame", "[app][launcher]")
{
    CHECK(tape_opacity(60, -1) == 255);
    CHECK(tape_opacity(1.299, 0.02) == 255);
    CHECK(tape_opacity(1.57, 0.02) >= 127);
    CHECK(tape_opacity(1.57, 0.02) <= 128);
    CHECK(tape_opacity(4, 4) == 255);
    CHECK(tape_opacity(4.39, 4) == 255);
    int last = 255;
    for (int field = 1; field <= 60; ++field)
    {
        const int opacity = tape_opacity(4.0 + field / 60.0, 4.0);
        CHECK(opacity <= last);
        last = opacity;
    }
    CHECK(last == 0);
}
