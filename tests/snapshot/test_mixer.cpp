// MIXER: the shared wide layout in all themes (the original narrow v1 mixer reference stays in
// tests/snapshot/v1/mixer.dl). Sixteen ChannelStrips, the SEND / MASTER bus pair, rail, touch faders and solo states.
#include "snapshot/Fixture.h"

#include "gui/core/Touch.h"
#include "gui/screens/mixer/FaderTouch.h"
#include "gui/screens/mixer/GainDb.h"
#include "gui/screens/mixer/MixerView.h"
#include "gui/theme/ClassicMixer.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/ChannelStrip.h"
#include "gui/widgets/Meter.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace
{
gui::RectF wideChip(int t)
{
    const auto mute = gui::ChannelStrip::mixerLayout(t, true).mute;
    constexpr float px = gui::touch::kToCanvas;
    return {mute.x + px, mute.y + 3 * px, 32 * px, 24 * px};
}

bool filled(const gui::DrawList& dl, gui::RectF r, std::uint32_t ink)
{
    return std::any_of(dl.commands().begin(), dl.commands().end(), [&](const auto& c)
    {
        return c.op == gui::DrawCmd::Op::Fill && c.argb == ink && c.rect.x == r.x && c.rect.y == r.y &&
               c.rect.w == r.w && c.rect.h == r.h;
    });
}

// A touch down at canvas (x, y0) on the open screen, dragged to y1 and released there; then the volume of track t.
float dragVolume(snapshot::ShellFixture& fx, int t, float x, float y0, float y1)
{
    hal::ControlEvent e;
    e.kind = hal::ControlEvent::Kind::Touch;
    e.control = hal::Control::Screen;
    const auto at = [&e](float cx, float cy) {
        e.x = static_cast<std::int16_t>(std::lround(cx / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(cy / gui::touch::kToCanvas));
    };
    at(x, y0);
    e.value = gui::touch::kDown;
    fx.shell->dispatch(e, fx.now);
    at(x, y1);
    e.value = gui::touch::kDrag;
    fx.shell->dispatch(e, fx.now);
    e.value = gui::touch::kUp;
    fx.shell->dispatch(e, fx.now);
    return fx.values.get("track.volume", fx.shell->state().trackScope(t));
}
} // namespace

TEST_CASE("snapshot.mixer: DARK keeps its palette and draws all sixteen wide channel strips", "[snapshot][wide-mixer]")
{
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("mixer"));
    const auto& dl = fx.settle();
    const auto& p = gui::theme::mixerPalette(gui::theme::Skin::Dark);
    CHECK(p.bg == gui::tokens::dark.bg);
    CHECK(p.surface1 == gui::tokens::dark.surface1);
    CHECK(p.meterLow == gui::tokens::dark.meterLow);
    for (int t = 1; t <= base::kTracks; ++t)
    {
        CAPTURE(t);
        const auto ink = fx.shell->state().tracks[t - 1].hasContent ? gui::theme::trackColour(t) : p.text3;
        const auto chip = wideChip(t);
        CHECK(filled(dl, chip, ink));
        const auto well = gui::ChannelStrip::classicWell(t, true);
        CHECK(filled(dl, {chip.x, well.y, chip.w, well.h}, p.surface1));
        // The gap between the two lanes sits over the number, including on MIDI track 10.
        const float cx = chip.x + chip.w / 2;
        for (int side : {-1, 1})
        {
            CHECK(std::any_of(dl.commands().begin(), dl.commands().end(), [&](const auto& c) {
                return c.op == gui::DrawCmd::Op::Fill && c.argb == p.surface3 &&
                       std::abs(c.rect.h - (well.h - 2 * gui::Meter::kClassicPadding)) < 0.01f &&
                       std::abs(c.rect.x + c.rect.w / 2 - (cx + side * 5.5f * gui::touch::kToCanvas)) < 0.01f;
            }));
        }
    }
    CHECK(std::none_of(dl.commands().begin(), dl.commands().end(), [&](const auto& c)
    {
        return c.op == gui::DrawCmd::Op::Text && (dl.textOf(c) == "MUTE" || dl.textOf(c) == "SOLO");
    }));
}

TEST_CASE("snapshot.mixer: one thin outline follows the selected strip in every theme", "[snapshot][wide-mixer]")
{
    snapshot::ShellFixture fx;
    auto& state = fx.shell->state();
    state.skin = GENERATE(gui::theme::Skin::Classic, gui::theme::Skin::DriftOS,
                          gui::theme::Skin::Light, gui::theme::Skin::Dark, gui::theme::Skin::Noir,
                          gui::theme::Skin::CloudPop);
    REQUIRE(fx.shell->open("mixer"));
    fx.values.set("track.mute", state.trackScope(6), 1);
    for (int t = 1; t <= base::kTracks; ++t)
    {
        CAPTURE(state.skin, t);
        if (t == 10) // Solo the MIDI strip, then move selection to the dimmed tracks.
            fx.values.set("track.solo", state.trackScope(t), 1);
        fx.shell->selectTrack(t);
        constexpr float px = gui::touch::kToCanvas;
        auto strip = gui::ChannelStrip::mixerLayout(t, true, true).strip;
        if (state.skin == gui::theme::Skin::Classic)
        {
            // One pixel of space and one of outline around the key, above the lifted tab.
            const auto chip = wideChip(t);
            strip.x = chip.x - 2 * px;
            strip.w = chip.w + 4 * px;
            strip.h -= 4 * px;
            CHECK(strip.bottom() == Catch::Approx(chip.bottom() + 2 * px));
        }
        const bool glass = state.skin == gui::theme::Skin::CloudPop;
        if (glass)
        {
            // The glass is centred over the meter and key. It clears the lower dock.
            const auto chip = wideChip(t);
            const auto lens = gui::ChannelStrip::glassFace(t);
            CHECK(lens.x + lens.w / 2 == Catch::Approx(chip.x + chip.w / 2));
            CHECK(lens.w == Catch::Approx(chip.w + 2 * px));
            CHECK(lens.bottom() == Catch::Approx(chip.bottom() + 3 * px));
            CHECK(lens.x >= strip.x);
            CHECK(lens.right() <= strip.right());
            CHECK(lens.bottom() < strip.bottom());
            strip = lens;
        }
        int outlines = 0;
        for (const auto& c : fx.settle().commands())
        {
            if (c.op != gui::DrawCmd::Op::Stroke || std::abs(c.rect.h + c.strokeWidth - strip.h) > 0.01f)
                continue;
            ++outlines;
            if (glass)
            {
                CHECK(c.strokeWidth == 2 * px);
                CHECK(c.argb == gui::tokens::cloudPop.accent);
                CHECK(c.radius + c.strokeWidth / 2 == Catch::Approx(11 * px));
            }
            else
            {
                CHECK(c.strokeWidth == px);
                CHECK((c.argb >> 24) <= 128u);
            }
            CHECK(c.rect.x - c.strokeWidth / 2 == Catch::Approx(strip.x));
            CHECK(c.rect.y - c.strokeWidth / 2 == Catch::Approx(strip.y));
            CHECK(c.rect.w + c.strokeWidth == Catch::Approx(strip.w));
        }
        CHECK(outlines == 1);
    }
}

TEST_CASE("snapshot.mixer: horizontal pan spans left to right above each meter", "[snapshot][wide-mixer]")
{
    snapshot::ShellFixture fx;
    fx.shell->state().skin = GENERATE(gui::theme::Skin::Classic, gui::theme::Skin::DriftOS,
                                      gui::theme::Skin::Light, gui::theme::Skin::Dark, gui::theme::Skin::Noir,
                                      gui::theme::Skin::CloudPop);
    REQUIRE(fx.shell->open("mixer"));
    const auto& state = fx.shell->state();
    fx.values.set("track.pan", state.trackScope(1), -64);
    fx.values.set("track.pan", state.trackScope(3), 64);
    fx.values.set("midi.mix.pan", state.trackScope(10), 96);
    const auto& dl = fx.settle();
    constexpr float px = gui::touch::kToCanvas;
    for (const auto& [t, offset] : {std::pair{1, -14}, {2, 0}, {3, 14}, {10, 7}})
    {
        CAPTURE(t);
        const auto chip = wideChip(t);
        const float cx = chip.x + chip.w / 2;
        CHECK(std::any_of(dl.commands().begin(), dl.commands().end(), [&](const auto& c) {
            return c.op == gui::DrawCmd::Op::Fill && c.rect.w == 2 * px && c.rect.h == 6 * px &&
                   std::abs(c.rect.x + px - (cx + offset * px)) < 0.01f &&
                   std::abs(c.rect.y + c.rect.h / 2 - 141 * px) < 0.01f;
        }));
    }
}

TEST_CASE("snapshot.mixer: the touch fader covers the whole 0-127 volume range", "[snapshot]")
{
    snapshot::ShellFixture fx;
    for (const char* screen : {"mixer", "mixer.output"})
    {
        INFO(screen);
        REQUIRE(fx.shell->open(screen));
        fx.settle();
        const bool wide = std::string_view(screen) == "mixer";
        const auto r = gui::ChannelStrip::mixerLayout(3, wide, wide).meter;
        const float cx = r.x + r.w / 2;
        const float mid = r.y + r.h / 2;
        fx.shell->selectTrack(3); // a drag moves the selected track's fader, by the finger's travel
        CHECK(dragVolume(fx, 3, cx, mid, mid - r.h - 20) == 127); // the top was stuck at 113 (+3 dB, the bus meters' top)
        CHECK(dragVolume(fx, 3, cx, mid, mid + r.h + 20) == 0);
    }
    // Every step from 10 up has its own place on the strip: its marker's y reads back as itself.
    for (int i = 10; i <= 127; ++i)
    {
        INFO(i);
        const float y = gui::meterY(gui::screens::volumeDb(static_cast<float>(i)), gui::ChannelStrip::kMeterTop,
                                    gui::ChannelStrip::kMeterBottom, gui::ChannelStrip::kMeterTopDb);
        CHECK(gui::screens::volumeIndexAtY(y) == i);
    }
}

TEST_CASE("snapshot.mixer: an EXTERNAL MIDI track's fader is the MIDI mixer's, or the track's own while AUDIO IN is on",
          "[snapshot][synthInput]")
{
    snapshot::ShellFixture fx;
    const int t = 3;
    const auto scope = fx.shell->state().trackScope(t);
    fx.values.set("track.type", scope, GENERATE(2.0f, 3.0f)); // EXTERNAL MIDI
    fx.shell->state().tracks[static_cast<std::size_t>(t - 1)].typeBadge = "MIDI";
    REQUIRE(fx.shell->open("mixer"));
    fx.settle();
    const auto r = gui::ChannelStrip::mixerLayout(t, true, true).meter;
    const float cx = r.x + r.w / 2;
    const float mid = r.y + r.h / 2;
    const float volume = fx.values.get("track.volume", scope);
    fx.shell->selectTrack(t); // a drag moves the selected track's fader
    // AUDIO IN OFF: the fader sends the synth's MIDI volume; the track's own level stays.
    dragVolume(fx, t, cx, mid, mid + r.h + 20); // the fader moves by the drag, so drag the whole height
    CHECK(fx.values.get("midi.mix.volume", scope) == 0);
    CHECK(fx.values.get("track.volume", scope) == volume);
    // AUDIO IN on: the synth's audio plays through the track, so the fader is the track's level.
    fx.values.set("track.synthInput", scope, 1.0f);
    fx.settle();
    CHECK(dragVolume(fx, t, cx, mid, r.y - 20) == 127);
    CHECK(fx.values.get("midi.mix.volume", scope) == 0);
}

TEST_CASE("snapshot.mixer: a tap on FX SETTING › TYPE opens the mixer's DEVICE CHAIN", "[snapshot]")
{
    for (const float y : {400.0f, 450.0f}) // the SEND row, the MASTER row (FX MODE BOTH)
    {
        INFO(y);
        snapshot::ShellFixture fx;
        REQUIRE(fx.shell->open("mixer"));
        fx.settle();
        hal::ControlEvent e;
        e.kind = hal::ControlEvent::Kind::Touch;
        e.control = hal::Control::Screen;
        e.x = static_cast<std::int16_t>(std::lround(80 / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
        e.value = gui::touch::kDown;
        fx.shell->dispatch(e, fx.now);
        e.value = gui::touch::kUp;
        fx.shell->dispatch(e, fx.now);
        fx.settle();
        CHECK(fx.shell->current().id == "mixer.busFx"); // it was never registered: the tap did nothing
    }
}

TEST_CASE("snapshot.mixer.busFx: the mixer's DEVICE CHAIN on SEND", "[snapshot]")
{
    // MIXER's SEND row opens the DEVICE CHAIN on the send chain's first device (rackSlot), as in the app.
    snapshot::ShellFixture fx;
    fx.shell->state().rackSlot = base::FxSlot::Send;
    REQUIRE(fx.shell->open("mixer"));
    REQUIRE(fx.shell->open("mixer.busFx"));
    const auto d = fx.against("mixer_busFx");
    INFO("differing " << d.differing << " in [" << d.x0 << "," << d.y0 << " – " << d.x1 << "," << d.y1 << "]");
    CHECK(d.same());
}

TEST_CASE("snapshot.mixer: wide mixer pad gestures, faders and bus rows", "[snapshot][wide-mixer]")
{
    for (const auto skin : {gui::theme::Skin::Classic, gui::theme::Skin::DriftOS, gui::theme::Skin::Light,
                            gui::theme::Skin::Dark, gui::theme::Skin::Noir, gui::theme::Skin::CloudPop})
    {
        snapshot::ShellFixture fx;
        fx.shell->state().skin = skin;
        REQUIRE(fx.shell->open("mixer"));
        fx.settle();
        const auto layout = gui::ChannelStrip::mixerLayout(16, true, true);
        const auto scope = fx.shell->state().trackScope(16);
        const float cx = layout.strip.x + layout.strip.w / 2;
        const float chipY = layout.mute.y + layout.mute.h / 2;
        const auto touch = [&](float x, float y, int value, double elapsed = 10)
        {
            hal::ControlEvent e;
            e.kind = hal::ControlEvent::Kind::Touch;
            e.control = hal::Control::Screen;
            e.x = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
            e.y = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
            e.value = static_cast<std::int16_t>(value);
            fx.now += elapsed;
            fx.shell->dispatch(e, fx.now);
        };
        // The upper edge of the larger mute target used to be part of the fader.
        const float volume = fx.values.get("track.volume", scope);
        const float edgeY = 371 * gui::touch::kToCanvas;
        const int selected = fx.shell->state().selectedTrack;
        REQUIRE(selected != 16);
        touch(cx, edgeY, gui::touch::kDown);
        CHECK(fx.values.get("track.mute", scope) == 1); // on the touch, not the lift
        touch(cx, edgeY, gui::touch::kUp);
        CHECK(fx.values.get("track.mute", scope) == 1);
        CHECK(fx.values.get("track.volume", scope) == volume);
        touch(cx, chipY, gui::touch::kDown);
        touch(cx, chipY, gui::touch::kDrag, 900);
        touch(cx, chipY, gui::touch::kUp, 900);
        CHECK(fx.values.get("track.mute", scope) == 0); // a long hold is the same one toggle, and no solo
        CHECK(fx.values.get("track.solo", scope) == 0);
        fx.shell->state().shift = true;
        for (const float want : {1.0f, 0.0f})
        {
            touch(cx, chipY, gui::touch::kDown);
            CHECK(fx.values.get("track.solo", scope) == want);
            touch(cx, chipY, gui::touch::kUp);
            CHECK(fx.values.get("track.solo", scope) == want);
        }
        CHECK(fx.values.get("track.mute", scope) == 0);
        fx.shell->state().shift = false;
        // The finger slides over the meter: the mute stays, the fader does not move.
        touch(cx, chipY, gui::touch::kDown);
        touch(cx, chipY - 80, gui::touch::kDrag);
        touch(cx, chipY - 160, gui::touch::kDrag);
        touch(cx, chipY, gui::touch::kUp, 550);
        CHECK(fx.values.get("track.mute", scope) == 1);
        CHECK(fx.values.get("track.solo", scope) == 0);
        CHECK(fx.values.get("track.volume", scope) == volume);
        CHECK(fx.shell->state().selectedTrack == selected);
        fx.shell->selectTrack(16);
        // Track 16 is selected: a touch at the top of its meter moves nothing, the drag down carries the fader to 0.
        touch(cx, layout.meter.y + 1, gui::touch::kDown);
        CHECK(fx.values.get("track.volume", scope) == volume);
        touch(cx, layout.meter.bottom() - 1, gui::touch::kDrag);
        touch(cx, layout.meter.bottom() - 1, gui::touch::kUp);
        CHECK(fx.values.get("track.volume", scope) == 0);
        touch(180, 475, gui::touch::kDown);
        CHECK(fx.shell->current().id == "mixer.busFx");
    }
}

TEST_CASE("snapshot.mixer: wide mixer meters and solo chip outlines", "[snapshot][wide-mixer]")
{
    for (const auto skin : {gui::theme::Skin::Classic, gui::theme::Skin::DriftOS, gui::theme::Skin::Light,
                            gui::theme::Skin::Dark, gui::theme::Skin::Noir, gui::theme::Skin::CloudPop})
    {
        snapshot::ShellFixture fx;
        auto& state = fx.shell->state();
        state.skin = skin;
        state.playing = true;
        state.position.set("002:03:05");
        gui::screens::MixerView view {"DELAY", "COMPRESSOR"};
        fx.views["mixer"] = &view;
        REQUIRE(fx.shell->open("mixer"));
        fx.shell->selectTrack(2);
        gui::MeterSnapshot meters;
        meters.trackPeak[0] = {0.32f, 0.26f};
        meters.trackPeak[1] = {1.1f, 0.58f};
        meters.trackPeak[2] = {0.1f, 0.09f};
        meters.trackPeak[4] = {0.45f, 0.4f};
        meters.trackPeak[10] = {0.23f, 0.19f};
        meters.sendPeak = {0.12f, 0.10f};
        meters.masterPeak = {0.84f, 0.73f};
        meters.trackHold[0] = {0.38f, 0.31f};
        meters.trackHold[1] = {1.13f, 0.62f};
        meters.trackHold[2] = {0.14f, 0.12f};
        meters.trackHold[4] = {0.47f, 0.43f};
        meters.trackHold[10] = {0.29f, 0.24f};
        meters.sendHold = {0.15f, 0.12f};
        meters.masterHold = {0.91f, 0.80f};
        fx.shell->feeds().supply(meters, {});
        fx.values.set("track.mute", state.trackScope(6), 1);
        fx.values.set("track.volume", state.trackScope(2), 88);
        fx.values.set("send.amount", state.trackScope(2), 44);
        fx.values.set("track.pan", state.trackScope(5), -18);
        for (const bool solo : {false, true})
        {
            for (int t : {2, 11})
                fx.values.set("track.solo", state.trackScope(t), solo ? 1 : 0);
            for (int t = 1; t <= base::kTracks; ++t)
                state.tracks[t - 1].muted = t == 6 || (solo && t != 2 && t != 11); // UiSync's effective mute
            const auto& dl = fx.settle();
            const auto meter = gui::ChannelStrip::mixerLayout(2, true, true).meter;
            const auto chip = wideChip(2);
            int scales = 0, outlines = 0, rings = 0;
            bool soloTab = false;
            for (const auto& cmd : dl.commands())
            {
                if (cmd.op == gui::DrawCmd::Op::Text)
                {
                    if (dl.textOf(cmd) == "TRACK 2  ·  SOLO ×2")
                        soloTab = true;
                    if (dl.textOf(cmd) == "-20")
                    {
                        CHECK(cmd.rect.x > 1190); // only Master carries a scale
                        ++scales;
                    }
                }
                // The larger SEND ring stays on its original axis above PAN.
                if (cmd.op == gui::DrawCmd::Op::Stroke && cmd.rect.x >= meter.x && cmd.rect.right() <= meter.right() &&
                    cmd.rect.bottom() < meter.y && cmd.radius == cmd.rect.w / 2)
                {
                    CHECK(cmd.rect.x + cmd.radius == Catch::Approx(chip.x + chip.w / 2));
                    CHECK(cmd.rect.w + cmd.strokeWidth == Catch::Approx(22 * gui::touch::kToCanvas));
                    CHECK(cmd.rect.y + cmd.radius == Catch::Approx(119 * gui::touch::kToCanvas));
                    ++rings;
                }
                // A dimmed strip's chip outline sits just inside its face.
                if (cmd.op == gui::DrawCmd::Op::Stroke && cmd.rect.y > chip.y && cmd.rect.bottom() < chip.bottom() &&
                    cmd.argb == gui::theme::palette(skin).playhead)
                {
                    const float cx = cmd.rect.x + cmd.rect.w / 2;
                    for (int t : {2, 6, 11})
                    {
                        const auto r = gui::ChannelStrip::mixerLayout(t, true).strip;
                        CHECK((cx < r.x || cx > r.right()));
                    }
                    ++outlines;
                }
            }
            const auto& palette = gui::theme::mixerPalette(skin);
            for (const float db : {-12.0f, -3.0f, 0.0f})
            {
                CAPTURE(skin, solo, db);
                const auto ink = gui::Meter::trackLevelColour(palette, db) & 0xffffffu;
                CHECK(std::any_of(dl.commands().begin(), dl.commands().end(), [&](const auto& c) {
                    return c.op == gui::DrawCmd::Op::Fill && (c.argb & 0xffffffu) == ink && c.rect.x >= meter.x &&
                           c.rect.right() <= meter.right() && c.rect.y >= meter.y && c.rect.bottom() <= meter.bottom();
                }));
            }
            CHECK(scales == 1);
            CHECK(rings == 1);
            CHECK(outlines == (solo ? 13 : 0));
            CHECK(soloTab == solo);
            if (skin == gui::theme::Skin::Noir)
            {
                CHECK(filled(dl, wideChip(2), palette.text1)); // selected
                CHECK(filled(dl, wideChip(6), palette.bg)); // muted
                CHECK(filled(dl, wideChip(11), solo ? palette.text1 : palette.bg));
                CHECK(filled(dl, wideChip(1), palette.bg));
            }
            if (palette.outlined)
            {
                // Light skins have bright meter wells and distinguish the three
                // solo states: a coloured solo face, an outlined washed chip, and the explicitly muted chip.
                CHECK(filled(dl, gui::ChannelStrip::classicWell(2, true), palette.surface2));
                CHECK(filled(dl, wideChip(6), palette.borderStrong));
                if (solo)
                {
                    const auto colour = gui::theme::trackColour(palette, 2);
                    const auto face = palette.cloudPop ? gui::ChannelStrip::glassFace(2)
                                                       : gui::ChannelStrip::mixerLayout(2, true, true).strip;
                    CHECK(filled(dl, face, gui::theme::mix(palette.surface2, colour, 0.35f)));
                    CHECK(filled(dl, wideChip(1), gui::theme::mix(gui::theme::trackColour(palette, 1), palette.bg, 0.88f)));
                    const auto excludedMeter = gui::ChannelStrip::classicWell(1, true);
                    CHECK(filled(dl, excludedMeter, palette.surface1));
                    const auto dimInk = gui::theme::withOpacity(palette.meterLow, 0.4f);
                    CHECK(std::any_of(dl.commands().begin(), dl.commands().end(), [&](const auto& c)
                    {
                        return c.op == gui::DrawCmd::Op::Fill && c.argb == dimInk &&
                               c.rect.x >= excludedMeter.x && c.rect.right() <= excludedMeter.right() &&
                               c.rect.y >= excludedMeter.y && c.rect.bottom() <= excludedMeter.bottom();
                    }));
                }
            }
            if (skin == gui::theme::Skin::Dark)
            {
                CHECK(filled(dl, gui::ChannelStrip::classicWell(2, true), palette.surface1));
                CHECK(filled(dl, wideChip(6), palette.border)); // explicitly muted is not a solo-excluded chip
                if (solo)
                {
                    const auto colour = gui::theme::trackColour(palette, 2);
                    CHECK(filled(dl, gui::ChannelStrip::mixerLayout(2, true, true).strip,
                                 gui::theme::mix(palette.bg, colour, 0.14f)));
                    const auto washed = gui::theme::mix(gui::theme::trackColour(palette, 1),
                        gui::theme::mix(palette.text3, palette.text1, 0.20f), 0.82f);
                    CHECK(filled(dl, wideChip(1), washed));
                    const auto excludedMeter = gui::ChannelStrip::classicWell(1, true);
                    const auto dimInk = gui::theme::withOpacity(gui::Meter::trackLevelColour(palette, -18), 0.4f);
                    CHECK(std::any_of(dl.commands().begin(), dl.commands().end(), [&](const auto& c)
                    {
                        return c.op == gui::DrawCmd::Op::Fill && c.argb == dimInk &&
                               c.rect.x >= excludedMeter.x && c.rect.right() <= excludedMeter.right() &&
                               c.rect.y >= excludedMeter.y && c.rect.bottom() <= excludedMeter.bottom();
                    }));
                }
            }
            const auto frame = snapshot::render(dl, 800, 480);
            if (skin == gui::theme::Skin::Classic)
            {
                // Track 2 at panel resolution, including its clipped peak and solo tint.
                const auto pixel = [&](int x, int y) { return frame.px[static_cast<std::size_t>(y * frame.w + x)]; };
                const auto gap = pixel(173, 385);
                const auto edge = pixel(172, 385);
                CHECK(edge != gap);
                CHECK(pixel(206, 385) == gap);
                CHECK(pixel(190, 397) == gap);
                CHECK(pixel(207, 385) == edge);
                CHECK(pixel(190, 398) == edge);
                CHECK(pixel(190, 399) == (palette.bg & 0xffffffu));
                CHECK(pixel(173, 166) == gap);
                CHECK(pixel(206, 166) == gap);
            }
            const char* theme = skin == gui::theme::Skin::CloudPop ? "cloud-pop" :
                                skin == gui::theme::Skin::Noir ? "noir" :
                                skin == gui::theme::Skin::Light ? "light" :
                                skin == gui::theme::Skin::Dark ? "dark" :
                                skin == gui::theme::Skin::Classic ? "classic" : "driftos";
            snapshot::writePpm(frame, std::string(APP_ARTIFACT_DIR) + "/" + theme +
                                      (solo ? "-wide-mixer-solo.ppm" : "-wide-mixer.ppm"));
        }
    }
}

namespace
{
// The parts of the peak readout about x = cx, from left to right.
std::vector<const gui::DrawCmd*> readoutParts(const gui::DrawList& dl, float cx)
{
    std::vector<const gui::DrawCmd*> parts;
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Text && gui::baseTextStyle(c.style) == gui::TextStyleId::Caption &&
            std::abs(c.rect.x - cx) < 26 && dl.textOf(c).find_first_not_of("+-.0123456789\xE2\x88\x9E") == std::string_view::npos)
            parts.push_back(&c);
    std::sort(parts.begin(), parts.end(), [](const auto* a, const auto* b) { return a->rect.x < b->rect.x; });
    return parts;
}
std::string readout(const gui::DrawList& dl, float cx)
{
    std::string text;
    for (const auto* c : readoutParts(dl, cx))
        text += dl.textOf(*c);
    return text;
}
float readoutX(int track)
{
    const auto meter = gui::ChannelStrip::mixerLayout(track, true, true).meter;
    return meter.x + meter.w / 2;
}
constexpr float kSendReadoutX = 1164.8f, kMasterReadoutX = 1235.2f; // over the bus pair's wells
float amplitude(double db) { return static_cast<float>(std::pow(10.0, db / 20.0)); }
} // namespace

TEST_CASE("snapshot.mixer: a changing peak readout keeps every figure in its place", "[snapshot][wide-mixer][readout]")
{
    const auto skin = GENERATE(gui::theme::Skin::Classic, gui::theme::Skin::DriftOS, gui::theme::Skin::Light,
                               gui::theme::Skin::Dark, gui::theme::Skin::Noir, gui::theme::Skin::CloudPop);
    CAPTURE(static_cast<int>(skin));
    snapshot::ShellFixture fx;
    fx.shell->state().skin = skin;
    REQUIRE(fx.shell->open("mixer"));
    const float track = readoutX(7), master = kMasterReadoutX;
    const auto show = [&](double db) -> const gui::DrawList& {
        gui::MeterSnapshot m;
        m.trackHold[6] = {amplitude(db), 0};
        m.masterHold = {0, amplitude(db)};
        fx.shell->feeds().supply(m, gui::PlayheadSnapshot {});
        return fx.settle();
    };
    // The places, counted from the point: where the first number put them.
    std::map<int, float> places[2];
    float left = 1e9f, right = 0;
    for (int tenths = -599; tenths <= 119; tenths += tenths < -120 ? 7 : 1)
    {
        const double db = tenths / 10.0;
        char text[16];
        std::snprintf(text, sizeof text, db < 0 ? "%.1f" : "+%.1f", db);
        CAPTURE(text);
        const auto& dl = show(db);
        for (const int bus : {0, 1})
        {
            const float cx = bus ? master : track;
            REQUIRE(readout(dl, cx) == text);
            const auto parts = readoutParts(dl, cx);
            REQUIRE(parts.size() == std::strlen(text));
            const int point = static_cast<int>(std::strchr(text, '.') - text);
            for (std::size_t i = 1; i < parts.size(); ++i) // the sign stands left of the first figure
            {
                const auto [place, first] = places[bus].try_emplace(static_cast<int>(i) - point, parts[i]->rect.x);
                CHECK(parts[i]->rect.x == place->second);
                CHECK(parts[i]->rect.x > parts[i - 1]->rect.x + 5);
            }
            left = std::min(left, parts.front()->rect.x - cx);
            right = std::max(right, parts.back()->rect.x - cx);
        }
    }
    CHECK(places[0].size() == 4); // tens, units, point, tenths
    CHECK(left - 3 > -24);        // inside the 48 units of a bus column, and of a strip
    CHECK(right + 5 < 24);

    // On the panel's pixels: what two numbers share does not change, and the rest does.
    const auto pixels = [&](double db) { return snapshot::render(show(db), 800, 480); };
    const auto column = [&](int place) { return static_cast<int>(places[0].at(place) * 0.625f); };
    const int row = static_cast<int>(gui::ChannelStrip::mixerLayout(7, true, true).meter.y * 0.625f) - 14;
    const auto changed = [&](const auto& a, const auto& b, int x0, int x1) {
        int n = 0;
        for (int y = row; y < row + 13; ++y)
            for (int x = x0; x < x1; ++x)
                n += a.px[static_cast<std::size_t>(y * a.w + x)] != b.px[static_cast<std::size_t>(y * b.w + x)];
        return n;
    };
    const int start = static_cast<int>(track * 0.625f) - 17, end = start + 34;
    const auto a = pixels(-14.4), b = pixels(-14.1), c = pixels(-11.4), d = pixels(-4.4);
    const int tenth = (column(0) + column(1)) / 2 + 1, unit = (column(-1) + column(-2)) / 2 + 1;
    CHECK(changed(a, b, start, tenth) == 0);
    CHECK(changed(a, b, tenth, end) > 0);
    CHECK(changed(a, c, start, unit) == 0);
    CHECK(changed(a, c, unit, column(0) - 1) > 0);
    CHECK(changed(a, c, column(0) - 1, end) == 0);
    CHECK(changed(a, d, unit, end) == 0);
}

TEST_CASE("snapshot.mixer: the peak readouts show the engine's held peaks (freesp16)", "[snapshot]")
{
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("mixer"));
    gui::MeterSnapshot m;
    m.trackHold[0] = {0.5f, 0.25f};   // −6.0 dB (the louder channel)
    m.trackHold[1] = {0.9f, 0.9f};    // −0.9 dB: warn
    m.trackHold[2] = {1.2f, 1.0f};    // +1.6 dB: over 0 dBFS
    m.masterHold = {0.1f, 0.1f};      // −20.0 dB
    fx.shell->feeds().supply(m, gui::PlayheadSnapshot {});
    const auto& dl = fx.settle();
    CHECK(readout(dl, readoutX(1)) == "-6.0");
    CHECK(readout(dl, readoutX(2)) == "-0.9");
    CHECK(readout(dl, readoutX(3)) == "+1.6");
    CHECK(readout(dl, kMasterReadoutX) == "-20.0");
    CHECK(readout(dl, readoutX(4)) == "-\xE2\x88\x9E"); // the silent tracks and SEND
    CHECK(readout(dl, kSendReadoutX) == "-\xE2\x88\x9E");

    // A level that is no number (a faulty plug-in's) has no point to stand by.
    for (const float bad : {std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()})
    {
        m.trackHold[0] = {bad, bad};
        m.masterHold = {bad, bad};
        fx.shell->feeds().supply(m, gui::PlayheadSnapshot {});
        CHECK(fx.settle().commands().size() > 100);
    }
}

namespace
{
struct Toucher
{
    snapshot::ShellFixture& fx;
    void operator()(float x, float y, int value) const
    {
        hal::ControlEvent e;
        e.kind = hal::ControlEvent::Kind::Touch;
        e.control = hal::Control::Screen;
        e.x = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
        e.value = static_cast<std::int16_t>(value);
        fx.now += 10;
        fx.shell->dispatch(e, fx.now);
    }
};
} // namespace

TEST_CASE("snapshot.mixer: a number mutes its track and never selects it, on every pixel around it",
          "[snapshot][wide-mixer][mute-numbers]")
{
    snapshot::ShellFixture fx(false);
    REQUIRE(fx.shell->open("mixer"));
    fx.settle();
    auto& state = fx.shell->state();
    const Toucher touch {fx};
    constexpr float px = gui::touch::kToCanvas;
    fx.shell->selectTrack(3);
    // The numbers' band in panel pixels: from the meters' foot to the strips' end, tracks 1 to 16 without a gap.
    const auto first = gui::ChannelStrip::numberHit(1), last = gui::ChannelStrip::numberHit(base::kTracks);
    const auto pixel = [](float canvas) { return static_cast<int>(std::ceil(canvas / px - 0.01f)); };
    const int x0 = pixel(first.x), x1 = pixel(last.right()), y0 = pixel(first.y), y1 = pixel(first.bottom());
    REQUIRE(x1 - x0 == 36 * base::kTracks);
    REQUIRE(y1 - y0 >= 33);
    int wrongTrack = 0, selected = 0;
    for (int x = x0; x < x1; ++x)
        for (const int y : {y0, (y0 + y1) / 2, y1 - 1})
        {
            const auto scope = state.trackScope((x - x0) / 36 + 1);
            const float before = fx.values.get("track.mute", scope);
            touch(static_cast<float>(x) * px, static_cast<float>(y) * px, gui::touch::kDown);
            wrongTrack += fx.values.get("track.mute", scope) == before;
            touch(static_cast<float>(x) * px, static_cast<float>(y) * px, gui::touch::kUp);
            selected += state.selectedTrack != 3;
        }
    CHECK(wrongTrack == 0);
    CHECK(selected == 0);
    // One pixel higher is the meter: it still selects, and mutes nothing.
    const auto scope = state.trackScope(5);
    const float before = fx.values.get("track.mute", scope);
    const auto meter = gui::ChannelStrip::mixerLayout(5, true, true).meter;
    touch(meter.x + meter.w / 2, static_cast<float>(y0 - 1) * px, gui::touch::kDown);
    touch(meter.x + meter.w / 2, static_cast<float>(y0 - 1) * px, gui::touch::kUp);
    CHECK(state.selectedTrack == 5);
    CHECK(fx.values.get("track.mute", scope) == before);
}

TEST_CASE("snapshot.mixer: holding a number never solos, and TOUCH BUTTON RESPONSE ON RELEASE waits for the lift",
          "[snapshot][wide-mixer][mute-numbers]")
{
    snapshot::ShellFixture fx(false);
    const bool release = GENERATE(false, true);
    const bool wasMuted = GENERATE(false, true);
    CAPTURE(release, wasMuted);
    fx.values.set("ui.touchRelease", 0, release ? 1.0f : 0.0f);
    REQUIRE(fx.shell->open("mixer"));
    fx.settle();
    auto& state = fx.shell->state();
    const Toucher touch {fx};
    fx.shell->selectTrack(3);
    const auto scope = state.trackScope(7);
    const auto r = gui::ChannelStrip::numberHit(7);
    const float x = r.x + r.w / 2, y = r.y + r.h / 2;
    const auto mute = [&] { return fx.values.get("track.mute", scope) >= 0.5f; };
    const auto solo = [&] { return fx.values.get("track.solo", scope) >= 0.5f; };
    fx.values.set("track.mute", scope, wasMuted ? 1.0f : 0.0f);

    touch(x, y, gui::touch::kDown);
    CHECK(mute() == (release ? wasMuted : ! wasMuted));
    touch(x, y, gui::touch::kUp);
    CHECK(mute() == ! wasMuted);
    CHECK_FALSE(solo());
    fx.values.set("track.mute", scope, wasMuted ? 1.0f : 0.0f);

    touch(x, y, gui::touch::kDown);
    fx.now += 600;
    touch(x + 3, y, gui::touch::kDrag); // a finger that rests there changes nothing more
    CHECK(mute() == (release ? wasMuted : ! wasMuted));
    fx.now += 600;
    touch(x + 3, y, gui::touch::kUp);
    CHECK(mute() == ! wasMuted);
    CHECK_FALSE(solo());
    fx.values.set("track.mute", scope, wasMuted ? 1.0f : 0.0f);

    state.shift = true; // SHIFT is the solo
    touch(x, y, gui::touch::kDown);
    CHECK(solo() == ! release);
    state.shift = false; // let go of just before the finger
    touch(x, y, gui::touch::kUp);
    CHECK(solo());
    CHECK(mute() == wasMuted);
    fx.values.set("track.solo", scope, 0);

    touch(x, y, gui::touch::kDown); // sliding off: the touch's mute stays; ON RELEASE it is cancelled
    touch(x, y - 120, gui::touch::kDrag);
    touch(x, y, gui::touch::kUp);
    CHECK(mute() == (release ? wasMuted : ! wasMuted));
    CHECK_FALSE(solo());
    CHECK(state.selectedTrack == 3);
}

TEST_CASE("snapshot.mixer: the first touch on a fader selects its track, a second touch and drag moves it",
          "[snapshot][wide-mixer]")
{
    const char* screen = GENERATE("mixer", "mixer.output");
    CAPTURE(screen);
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open(screen));
    fx.settle();
    const bool wide = std::string_view(screen) == "mixer";
    auto& state = fx.shell->state();
    const Toucher touch {fx};
    const auto scope = state.trackScope(3);
    fx.values.set("track.volume", scope, 64);
    fx.shell->selectTrack(1);
    const auto r = gui::ChannelStrip::mixerLayout(3, wide, wide).meter;
    const float cx = r.x + r.w / 2, mid = r.y + r.h / 2;

    // First touch: down at the top of track 3's meter, dragged all the way down. It only selects track 3.
    touch(cx, r.y + 2, gui::touch::kDown);
    CHECK(state.selectedTrack == 3);
    touch(cx, r.bottom() - 2, gui::touch::kDrag);
    touch(cx, r.bottom() - 2, gui::touch::kUp);
    CHECK(fx.values.get("track.volume", scope) == 64);

    // Second touch: a tap, and a finger resting within the slop, change nothing; the fader never jumps to the finger.
    touch(cx, r.y + 2, gui::touch::kDown);
    touch(cx, r.y + 2, gui::touch::kUp);
    CHECK(fx.values.get("track.volume", scope) == 64);
    touch(cx, mid, gui::touch::kDown);
    touch(cx, mid - (gui::screens::FaderTouch::kSlop - 1), gui::touch::kDrag);
    CHECK(fx.values.get("track.volume", scope) == 64);
    // Past the slop the fader moves up with the finger, by the travel past the slop.
    touch(cx, mid - 40, gui::touch::kDrag);
    const float up = fx.values.get("track.volume", scope);
    CHECK(up > 64);
    CHECK(up < 127);
    // Back down through the start and below: the fader follows, below where it began.
    touch(cx, mid + 40, gui::touch::kDrag);
    touch(cx, mid + 40, gui::touch::kUp);
    const float down = fx.values.get("track.volume", scope);
    CHECK(down < 64);
    CHECK(down > 0);
    CHECK(state.selectedTrack == 3);

    // A touch on another track's meter selects it and leaves both faders alone.
    const auto other = gui::ChannelStrip::mixerLayout(5, wide, wide).meter;
    const float before5 = fx.values.get("track.volume", state.trackScope(5));
    touch(other.x + other.w / 2, other.y + 2, gui::touch::kDown);
    touch(other.x + other.w / 2, other.bottom() - 2, gui::touch::kDrag);
    touch(other.x + other.w / 2, other.bottom() - 2, gui::touch::kUp);
    CHECK(state.selectedTrack == 5);
    CHECK(fx.values.get("track.volume", state.trackScope(5)) == before5);
    CHECK(fx.values.get("track.volume", scope) == down);
}

TEST_CASE("snapshot.mixer: the fader moves by the finger's travel past the slop, from where it was", "[snapshot]")
{
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("mixer"));
    fx.settle();
    auto& state = fx.shell->state();
    const Toucher touch {fx};
    const auto scope = state.trackScope(2);
    fx.values.set("track.volume", scope, 40);
    fx.shell->selectTrack(2);
    const auto r = gui::ChannelStrip::mixerLayout(2, true, true).meter;
    const float cx = r.x + r.w / 2;
    const float travel = r.h - 2 * gui::Meter::kClassicFaderInset; // 0 … 127 over the linear fader scale
    // Down far from the marker, dragged up by the slop plus 20 volume steps' worth.
    const float y0 = r.bottom() - 4;
    touch(cx, y0, gui::touch::kDown);
    touch(cx, y0 - gui::screens::FaderTouch::kSlop - 20 * travel / 127, gui::touch::kDrag);
    touch(cx, 0, gui::touch::kUp);
    CHECK(fx.values.get("track.volume", scope) == 60);
}

TEST_CASE("snapshot.mixer: a MIDI strip's second touch moves its MIDI MIXER volume", "[snapshot][wide-mixer]")
{
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("mixer"));
    fx.settle();
    auto& state = fx.shell->state();
    const Toucher touch {fx};
    const auto scope = state.trackScope(10); // the fixture's MIDI track
    const float audio = fx.values.get("track.volume", scope);
    fx.shell->selectTrack(1);
    const auto r = gui::ChannelStrip::mixerLayout(10, true, true).meter;
    const float cx = r.x + r.w / 2, mid = r.y + r.h / 2;
    touch(cx, mid, gui::touch::kDown);
    touch(cx, mid - 60, gui::touch::kDrag);
    touch(cx, mid - 60, gui::touch::kUp);
    CHECK(state.selectedTrack == 10);
    CHECK(fx.values.get("midi.mix.volume", scope) < 0); // still unset: the first touch only selected
    touch(cx, mid, gui::touch::kDown);
    touch(cx, mid - 60, gui::touch::kDrag);
    touch(cx, mid - 60, gui::touch::kUp);
    CHECK(fx.values.get("midi.mix.volume", scope) > 100); // from the drawn 100, up
    CHECK(fx.values.get("track.volume", scope) == audio);
}

TEST_CASE("snapshot.mixer: only the selected strip's fader is drawn armed, in every theme", "[snapshot][wide-mixer]")
{
    snapshot::ShellFixture fx;
    auto& state = fx.shell->state();
    state.skin = GENERATE(gui::theme::Skin::Classic, gui::theme::Skin::DriftOS, gui::theme::Skin::Light,
                          gui::theme::Skin::Dark, gui::theme::Skin::Noir, gui::theme::Skin::CloudPop);
    REQUIRE(fx.shell->open("mixer"));
    const auto& p = gui::theme::mixerPalette(state.skin);
    constexpr float px = gui::touch::kToCanvas;
    for (const int t : {1, 4, 10, 16})
    {
        CAPTURE(state.skin, t);
        fx.shell->selectTrack(t);
        int armedLines = 0;
        for (const auto& c : fx.settle().commands())
        {
            if (c.op != gui::DrawCmd::Op::Fill || c.argb != p.accent)
                continue;
            const bool line = t == 10 ? std::abs(c.rect.w - 38.4f) < 0.01f && c.rect.h == 2
                                      : std::abs(c.rect.h - px) < 0.01f && c.rect.w > 10 * px;
            const auto meter = gui::ChannelStrip::mixerLayout(1, true, true).meter; // every strip's meter rows
            if (! line || c.rect.y < meter.y || c.rect.bottom() > meter.bottom())
                continue;
            ++armedLines;
            const auto strip = gui::ChannelStrip::mixerLayout(t, true, true).strip;
            CHECK(c.rect.x >= strip.x);
            CHECK(c.rect.right() <= strip.right());
        }
        CHECK(armedLines == 1);
    }
    // A picture of each theme with a silent track (4) selected, for a person to look at.
    fx.shell->selectTrack(4);
    const char* theme = state.skin == gui::theme::Skin::CloudPop ? "cloud-pop" :
                        state.skin == gui::theme::Skin::Noir ? "noir" :
                        state.skin == gui::theme::Skin::Light ? "light" :
                        state.skin == gui::theme::Skin::Dark ? "dark" :
                        state.skin == gui::theme::Skin::Classic ? "classic" : "driftos";
    snapshot::writePpm(snapshot::render(fx.settle()),
                       std::string(APP_ARTIFACT_DIR) + "/" + theme + "-mixer-armed-fader.ppm");
}

TEST_CASE("snapshot.mixer_output: the fader moves by the finger's travel past the slop, from where it was", "[snapshot]")
{
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("mixer.output"));
    fx.settle();
    auto& state = fx.shell->state();
    const Toucher touch {fx};
    const auto scope = state.trackScope(2);
    fx.values.set("track.volume", scope, 64);
    fx.shell->selectTrack(2);
    const auto marker = [](int v)
    {
        return gui::meterY(gui::screens::volumeDb(static_cast<float>(v)), gui::ChannelStrip::kMeterTop,
                           gui::ChannelStrip::kMeterBottom, gui::ChannelStrip::kMeterTopDb);
    };
    const auto r = gui::ChannelStrip::meterRect(2);
    const float cx = r.x + r.w / 2, y0 = r.bottom() - 4; // far below the marker: it does not jump there
    const float y1 = y0 - gui::screens::FaderTouch::kSlop - (marker(64) - marker(80));
    touch(cx, y0, gui::touch::kDown);
    touch(cx, y1, gui::touch::kDrag);
    touch(cx, 0, gui::touch::kUp);
    // The touchscreen's pixels are 1.6 canvas units, and near 80 a step is about one: read the travel as it arrived.
    const auto q = [](float y) { return std::round(y / gui::touch::kToCanvas) * gui::touch::kToCanvas; };
    const int expected = gui::screens::volumeIndexAtY(marker(64) + q(y1) - q(y0) + gui::screens::FaderTouch::kSlop);
    CHECK(expected >= 78);
    CHECK(expected <= 82);
    CHECK(fx.values.get("track.volume", scope) == expected);
}

TEST_CASE("snapshot.mixer: past a fader's end, turning back moves it at once", "[snapshot]")
{
    const char* screen = GENERATE("mixer", "mixer.output");
    CAPTURE(screen);
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open(screen));
    fx.settle();
    auto& state = fx.shell->state();
    const Toucher touch {fx};
    const auto scope = state.trackScope(4);
    fx.values.set("track.volume", scope, 120);
    fx.shell->selectTrack(4);
    const bool wide = std::string_view(screen) == "mixer";
    const auto r = gui::ChannelStrip::mixerLayout(4, wide, wide).meter;
    const float cx = r.x + r.w / 2, mid = r.y + r.h / 2;
    touch(cx, mid, gui::touch::kDown);
    touch(cx, mid - r.h, gui::touch::kDrag); // far past the top
    CHECK(fx.values.get("track.volume", scope) == 127);
    touch(cx, mid - r.h + 20, gui::touch::kDrag); // 20 back down comes off the top straight away
    touch(cx, mid - r.h + 20, gui::touch::kUp);
    CHECK(fx.values.get("track.volume", scope) < 127);
    // The same at the bottom.
    touch(cx, mid, gui::touch::kDown);
    touch(cx, mid + 2 * r.h, gui::touch::kDrag);
    CHECK(fx.values.get("track.volume", scope) == 0);
    touch(cx, mid + 2 * r.h - 40, gui::touch::kDrag);
    touch(cx, mid + 2 * r.h - 40, gui::touch::kUp);
    CHECK(fx.values.get("track.volume", scope) > 0);
}

TEST_CASE("snapshot.mixer: the clip lamp lights at full scale, not just under it", "[snapshot]")
{
    gui::EngineFeeds feeds;
    gui::MeterSnapshot m;
    m.masterPeak = {0.9999f, 1.0f}; // −0.001 and 0 dBFS
    feeds.supply(m, gui::PlayheadSnapshot {});
    feeds.poll(1000.0, nullptr);
    const auto bus = gui::Meter::bus("master", &feeds, nullptr, 1000.0);
    CHECK_FALSE(bus.clip[0]);
    CHECK(bus.clip[1]);
}

TEST_CASE("snapshot.mixer: OUTPUT SETTING's HP meter is the headphones', its marker their real gain", "[snapshot]")
{
    gui::EngineFeeds feeds;
    gui::MeterSnapshot m;
    m.masterPeak = {0.5f, 0.5f};
    m.phonesPeak = {0.1f, 0.2f};
    const auto phones = [&]
    {
        feeds.supply(m, gui::PlayheadSnapshot {});
        feeds.poll(feeds.frames() * 1000.0 + 1000.0, nullptr);
        return gui::Meter::bus("phones", &feeds, nullptr, 0.0);
    };
    CHECK(phones().db[0] == Catch::Approx(-6.02).margin(0.01)); // a device without them: the master
    m.phones = true;
    const auto own = phones();
    CHECK(own.db[0] == Catch::Approx(-20.0).margin(0.01));
    CHECK(own.db[1] == Catch::Approx(-13.98).margin(0.01));

    // The marker: HP LEVEL 127 is 0 dB there, so 100 stands 6 dB under the master's 100.
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("mixer.output"));
    const auto& dl = fx.settle();
    std::vector<float> caps; // the fader caps of the two buses: 3 lpx high, across the bars
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Fill && c.rect.h == 3 && c.rect.x > gui::Meter::kBusX && c.rect.w > 20)
            caps.push_back(c.rect.y + 1.5f);
    REQUIRE(caps.size() == 2);
    CHECK(caps[1] == Catch::Approx(gui::meterY(0.0f, gui::Meter::kBusTop, gui::Meter::kBusBottom)).margin(0.01));
    CHECK(caps[0] == Catch::Approx(gui::meterY(-6.0206f, gui::Meter::kBusTop, gui::Meter::kBusBottom)).margin(0.01));
}

TEST_CASE("snapshot.mixer: HEADPHONES opens CUE on a tap and still drags and resets", "[snapshot][cue]")
{
    snapshot::ShellFixture fx(false);
    const Toucher touch {fx};
    fx.shell->selectTrack(GENERATE(1, 10)); // audio and MIDI mixer strips
    REQUIRE(fx.shell->open("mixer"));
    fx.settle();
    const auto volume = [&] { return fx.values.get("project.headphoneVolume", 0); };
    const auto initial = volume();
    touch(748, 732, gui::touch::kDown);
    touch(748, 700, gui::touch::kDrag);
    touch(748, 700, gui::touch::kUp);
    CHECK(volume() > initial);
    CHECK(fx.shell->current().id == "mixer");
    fx.shell->state().shift = true;
    touch(748, 710, gui::touch::kDown);
    touch(748, 710, gui::touch::kUp);
    CHECK(volume() == initial);
    CHECK(fx.shell->current().id == "mixer");
    fx.shell->state().shift = false;
    fx.settle();
    touch(748, 710, gui::touch::kDown);
    touch(580, 710, gui::touch::kDrag);
    touch(748, 710, gui::touch::kDrag);
    touch(748, 710, gui::touch::kUp);
    CHECK(fx.shell->current().id == "mixer");
    touch(748, 710, gui::touch::kDown);
    touch(748, 710, gui::touch::kUp);
    REQUIRE(fx.shell->current().id == "mixer.cue");
    CHECK(volume() == initial);
    fx.settle();
    fx.shell->back();
    CHECK(fx.shell->current().id == "mixer");
}

TEST_CASE("snapshot.mixer: CUE selects pads in panel order and meters only PHONES", "[snapshot][cue]")
{
    snapshot::ShellFixture fx(false);
    gui::screens::MixerView view;
    fx.views["mixer"] = &view;
    fx.onCommand = [&](const gui::UiCommand& cmd) {
        REQUIRE(cmd.id == "mixer.setCue");
        view.cue = {static_cast<std::uint16_t>(cmd.a), static_cast<base::CueInput>(cmd.b)};
        return true;
    };
    const Toucher touch {fx};
    const auto tap = [&](float x, float y) {
        touch(x, y, gui::touch::kDown);
        touch(x, y, gui::touch::kUp);
        fx.settle();
    };
    const auto has = [&](std::string_view text) {
        for (const auto& c : fx.dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && fx.dl.textOf(c) == text)
                return true;
        return false;
    };
    const bool release = GENERATE(false, true);
    fx.values.set("ui.touchRelease", 0, release ? 1.0f : 0.0f);
    gui::MeterSnapshot m;
    m.masterPeak = {0.1f, 0.1f};
    m.phones = true;
    m.phonesPeak = {0.5f, 0.25f};
    fx.shell->feeds().supply(m, {});
    REQUIRE(fx.shell->open("mixer.cue"));
    fx.settle();
    CHECK(has("HP CUE"));
    CHECK(readout(fx.dl, 1081) == "-6.0");  // L
    CHECK(readout(fx.dl, 1227) == "-12.0"); // R
    const int selected = fx.shell->state().selectedTrack;
    if (release)
    {
        touch(110, 505, gui::touch::kDown);
        touch(325, 505, gui::touch::kDrag);
        touch(325, 505, gui::touch::kUp);
        CHECK(view.cue.pads == 0);
    }
    tap(350, 592); // IN 1 alone
    CHECK(view.cue.pads == 0);
    CHECK(view.cue.input == base::CueInput::In1);
    CHECK_FALSE(has("HP CUE"));
    tap(620, 592);
    CHECK(view.cue.input == base::CueInput::In2);
    tap(620, 592);
    CHECK_FALSE(view.cue.active());
    CHECK(has("HP CUE"));
    tap(110, 505); // pad 1 at bottom left
    tap(325, 505); // pad 2
    tap(890, 190); // pad 16 at top right
    CHECK(view.cue.pads == 0x8003);
    tap(890, 190);
    tap(340, 300); // pad 10 is MIDI only
    CHECK(view.cue.pads == 3);
    CHECK(fx.shell->state().selectedTrack == selected);
    CHECK(has("2 PADS / PRE-FADER"));
    tap(860, 592);
    CHECK(view.cue.input == base::CueInput::Stereo);
    CHECK(has("2 PADS + IN 1-2"));
    if (fx.shell->state().skin == gui::theme::Skin::Classic)
        snapshot::writePpm(snapshot::render(fx.dl, 800, 480), std::string(APP_ARTIFACT_DIR) + "/classic-cue.ppm");
    fx.shell->back();
    fx.settle();
    REQUIRE(fx.shell->open("mixer.cue"));
    fx.settle();
    CHECK(has("2 PADS + IN 1-2"));
    tap(110, 505);
    CHECK(has("1 PAD + IN 1-2"));
    tap(1140, 592);
    CHECK_FALSE(view.cue.active());
    CHECK(has("HP CUE"));
    m.phones = false;
    fx.shell->feeds().supply(m, {});
    fx.settle();
    CHECK(has("NO PHONES OUTPUT"));
    CHECK_FALSE(has("-20.0"));
}
