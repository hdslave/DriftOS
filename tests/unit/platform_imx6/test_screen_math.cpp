// The unit's screen arithmetic and touch calibration.
#include "platform/imx6/io/ScreenMath.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <vector>

using namespace platform::imx6::io;

TEST_CASE("imx6 screen: the picture shown at power-off is moved to the page the next program draws on")
{
    std::vector<std::byte> memory(12);
    for (std::size_t i = 0; i < memory.size(); ++i)
        memory[i] = static_cast<std::byte>(i);
    CHECK(copyPageToFront(memory, 0, 6));
    CHECK(memory[0] == std::byte{0});
    CHECK(copyPageToFront(memory, 6, 6));
    CHECK(memory[0] == std::byte{6});
    CHECK(memory[5] == std::byte{11});
    CHECK_FALSE(copyPageToFront(memory, 7, 6));
    CHECK_FALSE(copyPageToFront(memory, 13, 0));
    CHECK(memory[0] == std::byte{6});
}

TEST_CASE("The Vivante framebuffer uses only pages that fit the existing mode and allocation")
{
    constexpr std::uint32_t height = 480;
    constexpr std::uint32_t stride = 1600;
    constexpr auto pageBytes = height * stride;
    CHECK(framebufferPageCount(height, height, stride, pageBytes, false) == 1);
    CHECK(framebufferPageCount(height, 2 * height, stride, 2 * pageBytes, false) == 2);
    CHECK(framebufferPageCount(height, 2 * height, stride, 2 * pageBytes, true) == 1);
    CHECK(framebufferPageCount(height, height, stride, 2 * pageBytes, false) == 1);
    CHECK(framebufferPageCount(height, 2 * height, stride, pageBytes, false) == 1);
    CHECK(framebufferPageCount(height, 2 * height, stride, 2 * pageBytes - 1, false) == 1);
    CHECK(framebufferPageCount(height, 2 * height, stride + 32, 2 * pageBytes, false) == 1);
    CHECK(framebufferPageCount(height, 3 * height, stride, 3 * pageBytes, false) == 2);
    CHECK(framebufferPageCount(0, 2 * height, stride, 2 * pageBytes, false) == 1);
    CHECK(framebufferPageCount(height, 2 * height, 0, 2 * pageBytes, false) == 1);
}

TEST_CASE("An RGB565 frame fits only in aligned rows backed by framebuffer memory")
{
    CHECK(rgb565FrameFits(800, 480, 1600, 768000));
    CHECK(rgb565FrameFits(800, 480, 1632, 783360));
    CHECK_FALSE(rgb565FrameFits(800, 480, 1600, 4096));
    CHECK_FALSE(rgb565FrameFits(800, 480, 1632, 783359));
    CHECK_FALSE(rgb565FrameFits(800, 480, 1598, 768000));
    CHECK_FALSE(rgb565FrameFits(800, 480, 1601, 783360));
    CHECK_FALSE(rgb565FrameFits(800, 480, 0, 768000));
    CHECK_FALSE(rgb565FrameFits(0, 480, 1600, 768000));
    CHECK_FALSE(rgb565FrameFits(800, 0, 1600, 768000));
}

TEST_CASE("XRGB8888 rows convert to RGB565 by dropping the low bits")
{
    const std::array<std::uint32_t, 5> in {0x00ffffffu, 0x00000000u, 0x00ff0000u, 0x0000ff00u, 0xff0000ffu};
    std::array<std::uint16_t, 5> out {};
    toRgb565(in.data(), out.data(), static_cast<int>(in.size()));
    CHECK(out[0] == 0xffff);
    CHECK(out[1] == 0x0000);
    CHECK(out[2] == 0xf800);
    CHECK(out[3] == 0x07e0);
    CHECK(out[4] == 0x001f); // the X byte is ignored
    std::array<std::uint16_t, 1> mid {};
    const std::uint32_t grey = 0x00848284u; // 0x84 → 5 bits 16, 0x82 → 6 bits 32
    toRgb565(&grey, mid.data(), 1);
    CHECK(mid[0] == static_cast<std::uint16_t>((16u << 11) | (32u << 5) | 16u));
}

TEST_CASE("The backlight's raw value: rounded, never black above zero, clamped")
{
    CHECK(backlightValue(1.0f, 248) == 248);
    CHECK(backlightValue(0.5f, 248) == 124);
    CHECK(backlightValue(0.0f, 248) == 0);
    CHECK(backlightValue(0.001f, 248) == 1);
    CHECK(backlightValue(2.0f, 7) == 7);
    CHECK(backlightValue(-1.0f, 7) == 0);
    CHECK(backlightValue(0.5f, 0) == 0); // no device
}

#include "platform/imx6/io/TouchCalibrationFile.h"
#include "platform/imx6/io/TouchDecoder.h"

TEST_CASE("The saved touch calibration round-trips and refuses damaged or impossible maps")
{
    const auto factory = factoryTouchCalibration();
    const auto text = formatTouchCalibration(factory);
    const auto back = parseTouchCalibration(text);
    REQUIRE(back.has_value());
    CHECK(back->a == Catch::Approx(factory.a));
    CHECK(back->b == Catch::Approx(factory.b));
    CHECK(back->c == Catch::Approx(factory.c));
    CHECK(back->d == Catch::Approx(factory.d));
    CHECK(back->e == Catch::Approx(factory.e));
    CHECK(back->f == Catch::Approx(factory.f));

    CHECK_FALSE(parseTouchCalibration(""));
    CHECK_FALSE(parseTouchCalibration(text + "trailing record"));
    CHECK_FALSE(parseTouchCalibration("freesp16-touch-calibration 1\n0.8 0 0 0 0.5 0\n")); // reflected
    CHECK_FALSE(parseTouchCalibration("freesp16-touch-calibration 1\n-8 0 4400 0 0.5 0\n")); // excessive scale
    CHECK_FALSE(parseTouchCalibration("1 0 0 0 1 0\n"));                                  // no header
    CHECK_FALSE(parseTouchCalibration("freesp16-touch-calibration 1\n1 0 0 0 1\n"));     // five numbers
    CHECK_FALSE(parseTouchCalibration("freesp16-touch-calibration 1\n1 0 0 nan 1 0\n")); // not finite
    CHECK_FALSE(parseTouchCalibration("freesp16-touch-calibration 1\n1 2 0 2 4 0\n"));   // folded flat
    CHECK_FALSE(parseTouchCalibration("freesp16-touch-calibration 1\n1 0 5000 0 1 0\n")); // centre off the screen
}
