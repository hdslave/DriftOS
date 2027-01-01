// The TX lamp frame and its schedule, the LCD touch debounce and calibration, the strip codec.
#include "PanelTestFrames.h"

#include "base/TrackPalette.h"
#include "platform/imx6/io/LampSchedule.h"
#include "platform/imx6/io/PanelLampCache.h"
#include "platform/imx6/io/PanelMap.h"
#include "platform/imx6/io/StripCodec.h"
#include "platform/imx6/io/TouchDecoder.h"

#include <catch_amalgamated.hpp>

#include <set>

using namespace platform::imx6::io;

namespace
{
constexpr std::int64_t kMs = 1'000'000;
bool txOk(const TxFrame& f)
{
    const auto* b = f.data();
    return b[0] == kTxHeader && b[kTxMarkerOffset] == kTxMarker &&
           crcX25(b, kCrcOffset) == static_cast<std::uint16_t>(b[kCrcOffset] | b[kCrcOffset + 1] << 8);
}
} // namespace

TEST_CASE("imx6 lamps: repeated Deck frames skip staging and waking the link", "[deck]")
{
    PanelLampCache lamps;
    using hal::Control;
    CHECK(lamps.takeChanges()); // first frame, even when dark
    CHECK(lamps.update(Control::Pad1, {255, 0, 0}, 200));
    CHECK(lamps.update(Control::Sync, {255, 255, 255}, 255));
    CHECK(lamps.takeChanges());
    for (int i = 0; i < 60; ++i)
    {
        CHECK_FALSE(lamps.update(Control::Pad1, {255, 0, 0}, 200));
        CHECK_FALSE(lamps.update(Control::Sync, {255, 255, 255}, 255));
        CHECK_FALSE(lamps.takeChanges());
    }
    CHECK(lamps.update(Control::Pad1, {255, 0, 0}, 100));
    CHECK(lamps.takeChanges());
    CHECK(lamps.update(Control::Pad1, {0, 255, 0}, 100));
    CHECK(lamps.update(Control::Sync, {}, 0));
    CHECK(lamps.takeChanges());
    lamps.republish(); // link restarted
    CHECK(lamps.takeChanges());
    CHECK_FALSE(lamps.takeChanges());
}

TEST_CASE("imx6 lamps: every lamp control of the vocabulary that the panel has maps to one channel")
{
    std::set<int> rgb, mono;
    for (const auto& l : kLamps)
    {
        INFO(hal::nameOf(l.control));
        CHECK(hal::info(l.control).lamp != hal::LampKind::None);
        CHECK((l.rgb ? rgb : mono).insert(l.channel).second); // no channel twice
        CHECK(l.rgb == (hal::info(l.control).lamp == hal::LampKind::Rgb));
    }
    CHECK(rgb.size() == static_cast<std::size_t>(kRgbChannels));
    // The RGB channels' bytes never overlap the mono bytes, the flags or the trailer.
    std::set<int> bytes;
    for (int ch = 0; ch < kRgbChannels; ++ch)
        for (int k = 0; k < 3; ++k)
            CHECK(bytes.insert(rgbOffset(ch) + k).second);
    for (const auto& m : kMono)
    {
        CHECK(bytes.count(m.byte) == 0);
        CHECK(m.byte < kCrcOffset);
    }
}

TEST_CASE("imx6 lamps: colour x level is scaled to the panel's full scale, mono lamps light and dim")
{
    TxFrame f;
    REQUIRE(f.setLamp(hal::pad(1), {255, 128, 0}, 255));
    const auto* p = f.data() + rgbOffset(0x10);
    CHECK(p[0] == kRgbFullScale);
    CHECK(p[1] == 37);
    CHECK(p[2] == 0);
    REQUIRE(f.setLamp(hal::step(3), {1, 0, 0}, 1)); // a lit channel stays lit
    CHECK(f.data()[rgbOffset(2)] == 1);
    REQUIRE(f.setLamp(hal::Control::Play, {0, 255, 0}, 255));
    const auto& play = kMono[7];
    CHECK((f.data()[play.byte] >> play.bit & 1) == 1);
    CHECK((f.data()[play.flagByte] >> play.bit & 1) == 0);
    REQUIRE(f.setLamp(hal::Control::Play, {0, 255, 0}, 40)); // dim
    CHECK((f.data()[play.flagByte] >> play.bit & 1) == 1);
    REQUIRE(f.setLamp(hal::Control::Play, {0, 0, 0}, 255)); // black = off
    CHECK((f.data()[play.byte] >> play.bit & 1) == 0);
    CHECK_FALSE(f.setLamp(hal::Control::Knob1, {255, 255, 255}, 255)); // no lamp
    f.finish();
    CHECK(txOk(f));
    CHECK(f.data()[kTxBrightnessOffset] == 4);
}

// The pads' colours as stock drives them (THIRD_PARTY.md: measured for EMBER16), in the panel's own steps.
TEST_CASE("imx6 lamps: PAD PALETTE STOCK reaches the panel as stock's own steps", "[colour]")
{
    using Steps = std::array<int, 3>;
    constexpr Steps full[] = {{69, 6, 0}, {74, 21, 0}, {74, 36, 0}, {74, 53, 0}, {74, 74, 0}, {67, 74, 6},
                              {40, 74, 0}, {22, 74, 0}, {11, 74, 18}, {7, 43, 47}, {3, 23, 74}, {12, 9, 74},
                              {32, 0, 74}, {48, 0, 74}, {72, 0, 74}, {74, 8, 26}};
    constexpr Steps dim[] = {{22, 1, 0}, {22, 6, 0}, {22, 10, 0}, {22, 15, 0}, {22, 22, 0}, {25, 28, 0},
                             {11, 22, 0}, {6, 22, 0}, {0, 32, 3}, {2, 17, 19}, {0, 7, 25}, {2, 3, 27},
                             {9, 0, 22}, {14, 0, 22}, {21, 0, 22}, {29, 0, 7}};
    const auto sent = [](std::uint32_t c) {
        TxFrame f;
        REQUIRE(f.setLamp(hal::pad(1), {static_cast<std::uint8_t>(c >> 16), static_cast<std::uint8_t>(c >> 8),
                                        static_cast<std::uint8_t>(c)}, 255));
        const auto* p = f.data() + rgbOffset(0x10);
        return Steps {p[0], p[1], p[2]};
    };
    for (std::size_t i = 0; i < base::kStockLedColours.size(); ++i)
    {
        INFO("PAD COLOR " << i + 1);
        CHECK(sent(base::kStockLedColours[i]) == full[i]);
        CHECK(sent(base::kStockLedDimColours[i]) == dim[i]);
    }
}

TEST_CASE("imx6 lamps: a dim colour keeps its hue; only a lamp that would go dark is held on", "[colour]")
{
    const auto sent = [](hal::Rgb c, std::uint8_t level) {
        TxFrame f;
        REQUIRE(f.setLamp(hal::pad(1), c, level));
        const auto* p = f.data() + rgbOffset(0x10);
        return std::array<int, 3> {p[0], p[1], p[2]};
    };
    CHECK(sent({0xFF, 0x13, 0x10}, 255) == std::array {74, 6, 5});
    CHECK(sent({0xFF, 0x13, 0x10}, 6) == std::array {2, 0, 0}); // red: no green or blue step beside it
    CHECK(sent({0xFF, 0x13, 0x10}, 1) == std::array {1, 0, 0}); // would round to nothing: its strongest channel stays
    CHECK(sent({0x10, 0x13, 0xFF}, 1) == std::array {0, 0, 1});
    CHECK(sent({255, 255, 255}, 1) == std::array {1, 1, 1}); // white stays white
    CHECK(sent({255, 255, 255}, 0) == std::array {0, 0, 0});
    CHECK(sent({0, 0, 0}, 255) == std::array {0, 0, 0});
}

TEST_CASE("imx6 lamps: USB CONNECT is independent of WAKE UP, ACTIVE and OVER")
{
    using hal::Control;
    TxFrame f;
    REQUIRE(f.setLamp(Control::UsbStop, {255, 0, 0}, 255));
    CHECK(f.data()[0x65] == 0x04);
    REQUIRE(f.setLamp(Control::UsbConnect, {0, 255, 0}, 64));
    CHECK(f.data()[0x65] == 0x05);
    REQUIRE(f.setLamp(Control::UsbStop, {}, 0));
    CHECK(f.data()[0x65] == 0x01);
    REQUIRE(f.setLamp(Control::AfsActive, {255, 0, 0}, 255));
    REQUIRE(f.setLamp(Control::AfsOver, {255, 128, 0}, 255));
    CHECK(f.data()[0x65] == 0x0b);
    REQUIRE(f.setLamp(Control::UsbConnect, {}, 0));
    CHECK(f.data()[0x65] == 0x0a);
    REQUIRE(f.setLamp(Control::UsbStop, {255, 0, 0}, 1));
    CHECK(f.data()[0x65] == 0x0e);
    CHECK_FALSE(f.hardMuted());
    CHECK_FALSE(f.standby());
    f.finish();
    CHECK(txOk(f));
}

TEST_CASE("imx6 lamps: numbered indicators and BAR buttons occupy separate bits")
{
    using hal::Control;
    constexpr Control numbered[] = {Control::BarPosition1, Control::BarPosition2, Control::BarPosition3,
                                    Control::BarPosition4};
    constexpr Control buttons[] = {Control::Bar1, Control::Bar2, Control::Bar3, Control::Bar4};
    TxFrame f;
    constexpr int barLampByte = 0x61;
    for (int i = 0; i < 4; ++i)
    {
        CAPTURE(i);
        REQUIRE(f.setLamp(numbered[i], {0, 255, 0}, 255));
        REQUIRE(f.setLamp(buttons[i], {0, 0, 255}, 255));
        CHECK(f.data()[barLampByte] == ((1u << i) | (1u << (i + 4))));
        REQUIRE(f.setLamp(buttons[i], {}, 0));
        CHECK(f.data()[barLampByte] == (1u << i));
        REQUIRE(f.setLamp(numbered[i], {}, 0));
        CHECK(f.data()[barLampByte] == 0);
    }
    f.finish();
    CHECK(txOk(f));
}

TEST_CASE("imx6 lamps: the schedule sends on change at most every 10 ms, else the 4 Hz heartbeat")
{
    LampSchedule s;
    TxFrame out;
    std::int64_t wait = 0;
    REQUIRE(s.take(0, out, wait)); // the first frame at once
    CHECK(txOk(out));
    CHECK_FALSE(s.take(5 * kMs, out, wait));
    CHECK(wait >= 240 * kMs);
    TxFrame lit;
    lit.setLamp(hal::Control::Rec, {255, 0, 0}, 255);
    lit.finish();
    s.publish(lit);
    CHECK_FALSE(s.take(6 * kMs, out, wait)); // within 10 ms of the last frame
    CHECK(wait <= 4 * kMs);
    REQUIRE(s.take(10 * kMs, out, wait));
    CHECK(out == lit);
    s.publish(lit); // the same frame again is no change
    CHECK_FALSE(s.take(30 * kMs, out, wait));
    CHECK_FALSE(s.take(259 * kMs, out, wait));
    REQUIRE(s.take(260 * kMs, out, wait)); // heartbeat
    CHECK(out == lit);
}

TEST_CASE("imx6 lamps: HardMute marks every frame at once; standby sends dark frames with the flag for good")
{
    LampSchedule s;
    TxFrame out, lit;
    std::int64_t wait = 0;
    REQUIRE(s.take(0, out, wait));
    lit.setLamp(hal::pad(2), {255, 255, 255}, 255);
    lit.setLamp(hal::Control::UsbConnect, {0, 255, 0}, 255);
    lit.finish();
    s.publish(lit);
    REQUIRE(s.take(20 * kMs, out, wait));
    CHECK_FALSE(out.hardMuted());
    s.setHardMute(true);
    REQUIRE(s.take(31 * kMs, out, wait));
    CHECK(out.hardMuted());
    CHECK(txOk(out));
    CHECK(out.data()[rgbOffset(0x11)] == kRgbFullScale); // the lamps stay
    CHECK(out.data()[0x65] == 1);
    s.enterStandby();
    REQUIRE(s.take(42 * kMs, out, wait));
    CHECK(out.standby());
    CHECK(out.hardMuted());
    CHECK(out.data()[0x65] == 0);
    CHECK(out.data()[rgbOffset(0x11)] == 0);
    CHECK(txOk(out));
    s.publish(lit); // ignored from now on
    REQUIRE(s.take(300 * kMs, out, wait)); // resent on the heartbeat
    CHECK(out.standby());
    CHECK(out.data()[0x65] == 0);
    CHECK(out.data()[rgbOffset(0x11)] == 0);
    s.setHardMute(false); // standby keeps it
    REQUIRE(s.take(310 * kMs, out, wait));
    CHECK(out.hardMuted());
}

TEST_CASE("imx6 touch: Down after 4 stable samples, Move, Up after 2 samples outside, in 800 x 480 points")
{
    paneltest::RxFrame f;
    TouchDecoder d;
    hal::TouchEvent e;
    auto [rx, ry] = paneltest::rawTouch(400, 240);
    f.touch(rx, ry);
    f.finish();
    for (int i = 0; i < 3; ++i)
        CHECK_FALSE(d.decode(f.b.data(), i, e));
    REQUIRE(d.decode(f.b.data(), 3, e));
    CHECK(e.kind == hal::TouchEvent::Kind::Down);
    CHECK(e.x == 400);
    CHECK(e.y == 240);
    CHECK(e.timeNs == 3);
    CHECK_FALSE(d.decode(f.b.data(), 4, e)); // no motion
    std::tie(rx, ry) = paneltest::rawTouch(410, 250);
    f.touch(rx, ry);
    f.finish();
    CHECK_FALSE(d.decode(f.b.data(), 5, e)); // out of nowhere: a second sample confirms it
    REQUIRE(d.decode(f.b.data(), 6, e));
    CHECK(e.kind == hal::TouchEvent::Kind::Move);
    CHECK(e.x == 410);
    CHECK(e.y == 250);
    f.touch(0, 0);
    f.finish();
    CHECK_FALSE(d.decode(f.b.data(), 7, e));
    REQUIRE(d.decode(f.b.data(), 8, e));
    CHECK(e.kind == hal::TouchEvent::Kind::Up);
    CHECK(e.x == 410);
}

TEST_CASE("imx6 touch: jumps and single glitches never touch")
{
    paneltest::RxFrame f;
    TouchDecoder d;
    hal::TouchEvent e;
    int k = 0;
    for (int i = 0; i < 12; ++i) // every sample far from the last: never stable
    {
        f.touch(i % 2 ? 200 : 800, 500);
        f.finish();
        CHECK_FALSE(d.decode(f.b.data(), k++, e));
    }
    f.touch(500, 500); // three stable samples, then a lift
    f.finish();
    for (int i = 0; i < 3; ++i)
        CHECK_FALSE(d.decode(f.b.data(), k++, e));
    f.touch(0, 0);
    f.finish();
    CHECK_FALSE(d.decode(f.b.data(), k++, e));
    CHECK_FALSE(d.down());
}

TEST_CASE("imx6 touch: the leap of a finger that lifts is not its place, one that goes on counts a sample later")
{
    paneltest::RxFrame f;
    TouchDecoder d;
    hal::TouchEvent e;
    int k = 0;
    const auto at = [&](int x, int y) {
        const auto [rx, ry] = x < 0 ? std::pair {0, 0} : paneltest::rawTouch(x, y);
        f.touch(rx, ry);
        f.finish();
        return d.decode(f.b.data(), k++, e);
    };
    for (int i = 0; i < 3; ++i)
        CHECK_FALSE(at(74, 360));
    REQUIRE(at(74, 360));
    // A tap on a unit: it wanders, and leaps 22 px as it lifts.
    CHECK(at(76, 362));
    CHECK(at(79, 362));
    CHECK(at(82, 365));
    CHECK_FALSE(at(104, 365));
    CHECK_FALSE(at(-1, 0));
    REQUIRE(at(-1, 0));
    CHECK(e.kind == hal::TouchEvent::Kind::Up);
    CHECK(e.x == 82);
    CHECK(e.y == 365);

    for (int i = 0; i < 4; ++i)
        (void) at(200, 200);
    REQUIRE(d.down());
    CHECK_FALSE(at(220, 200)); // it stays there: the finger's own
    REQUIRE(at(221, 200));
    CHECK(e.x == 221);
    CHECK_FALSE(at(241, 200)); // a stray sample in between
    CHECK_FALSE(at(221, 200));
    for (int x = 224; x < 400; x += 3 + (x - 221) / 4) // setting off, up to jumpMax: every sample is reported
    {
        CAPTURE(x);
        REQUIRE(at(x, 200));
        CHECK(e.x == x);
    }
}

TEST_CASE("imx6 touch: the factory map matches v1's, setCalibration's affine map replaces it")
{
    const auto c = factoryTouchCalibration();
    int x = 0, y = 0;
    touchToScreen(c, 940, 87, x, y);
    CHECK((x == 40 && y == 29));
    touchToScreen(c, 72, 866, x, y);
    CHECK((x == 760 && y == 434));
    touchToScreen(c, 1023, 1023, x, y);
    CHECK((x >= 0 && x < 800 && y >= 0 && y < 480)); // lint-ok: screen size, not a count

    // Three calibration targets → the affine map; it reproduces them and is used by the decoder.
    const int screen[3][2] = {{100, 100}, {700, 100}, {400, 400}};
    int raw[3][2];
    for (int i = 0; i < 3; ++i)
    {
        auto [rx, ry] = paneltest::rawTouch(screen[i][0] + 5, screen[i][1] - 3); // a slightly shifted panel
        raw[i][0] = rx;
        raw[i][1] = ry;
    }
    hal::TouchCalibration solved;
    REQUIRE(solveTouchCalibration(raw, screen, solved));
    for (int i = 0; i < 3; ++i)
    {
        touchToScreen(solved, raw[i][0], raw[i][1], x, y);
        CHECK(std::abs(x - screen[i][0]) <= 1);
        CHECK(std::abs(y - screen[i][1]) <= 1);
    }
    const int line[3][2] = {{0, 0}, {1, 1}, {2, 2}};
    CHECK_FALSE(solveTouchCalibration(line, screen, solved));

    TouchDecoder d;
    hal::TouchCalibration shift;
    shift.c = 10; // identity + 10 px right
    d.setCalibration(shift);
    paneltest::RxFrame f;
    f.touch(300, 200);
    f.finish();
    hal::TouchEvent e;
    for (int i = 0; i < 3; ++i)
        CHECK_FALSE(d.decode(f.b.data(), i, e));
    REQUIRE(d.decode(f.b.data(), 3, e));
    CHECK(e.x == 310);
    CHECK(e.y == 200);
    CHECK(e.rawX == 300);
    CHECK(e.rawY == 200);

    f.touch(301, 201); // below the logical Move deadband
    f.finish();
    CHECK_FALSE(d.decode(f.b.data(), 4, e));
    f.touch(0, 0); // the controller's release samples have no position
    f.finish();
    CHECK_FALSE(d.decode(f.b.data(), 5, e));
    REQUIRE(d.decode(f.b.data(), 6, e));
    CHECK(e.kind == hal::TouchEvent::Kind::Up);
    CHECK(e.rawX == 301);
    CHECK(e.rawY == 201);
}

TEST_CASE("imx6 strip: contact, moves and release from the 4-byte CDC frames")
{
    auto frame = [](int position, bool contact) {
        const unsigned word = static_cast<unsigned>(position) | (contact ? 0x8000u : 0u);
        return std::array<std::uint8_t, 4> {static_cast<std::uint8_t>(0x7f - (word & 0xff)),
                                            static_cast<std::uint8_t>(word >> 8), 0, 0};
    };
    for (int p : {0, 1, 64, 127})
    {
        const auto f = frame(p, true);
        const auto s = decodeStripFrame(f.data());
        CHECK(s.position == p);
        CHECK(s.contact);
    }
    StripDecoder d;
    hal::StripEvent e;
    CHECK_FALSE(d.decode(frame(10, false).data(), 0, e));
    REQUIRE(d.decode(frame(10, true).data(), 1, e));
    CHECK((e.contact && e.position == 10 && e.timeNs == 1));
    CHECK_FALSE(d.decode(frame(10, true).data(), 2, e));
    REQUIRE(d.decode(frame(90, true).data(), 3, e));
    CHECK((e.contact && e.position == 90));
    CHECK_FALSE(d.decode(frame(0, false).data(), 4, e));
    CHECK_FALSE(d.decode(frame(90, true).data(), 5, e)); // a one-frame gap is not a lift
    CHECK_FALSE(d.decode(frame(0, false).data(), 6, e));
    CHECK_FALSE(d.expire(6 + StripDecoder::kReleaseHoldNs - 1, e));
    REQUIRE(d.expire(6 + StripDecoder::kReleaseHoldNs, e));
    CHECK((! e.contact && e.position == 90 && e.timeNs == 6));
}
