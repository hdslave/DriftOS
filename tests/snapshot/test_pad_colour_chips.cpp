// A track's colour is its PAD COLOR (track.colour), not its number: the header's track chip on track screens, the
// crossfader's group chips, the DUCKER's SOURCE chip and the MIDI channel map's track stripes follow it in every theme,
// as HOME, TRACK SETTING and MIXER already did. Each case gives a track a PAD COLOR other than its own number's.
#include "gui/screens/effects/FxView.h"
#include "gui/screens/xfader/XfaderView.h"
#include "gui/theme/ClassicMixer.h"
#include "gui/theme/Theme.h"
#include "snapshot/Fixture.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cstdint>
#include <string_view>
#include <vector>

namespace
{
using gui::theme::Skin;

constexpr Skin kSkins[] = {Skin::Dark, Skin::Light, Skin::DriftOS, Skin::Classic};

// A fill of exactly w × h in `ink` anywhere on the frame (and, with x >= 0, at that left edge).
bool filled(const gui::DrawList& dl, float w, float h, std::uint32_t ink, float x = -1)
{
    return std::any_of(dl.commands().begin(), dl.commands().end(),
                       [&](const auto& c)
                       {
                           return c.op == gui::DrawCmd::Op::Fill && c.argb == ink && c.rect.w == w && c.rect.h == h &&
                                  (x < 0 || c.rect.x == x);
                       });
}

// How many fills of exactly w × h in `ink` the frame has.
long fills(const gui::DrawList& dl, float w, float h, std::uint32_t ink)
{
    return std::count_if(dl.commands().begin(), dl.commands().end(), [&](const auto& c)
                         { return c.op == gui::DrawCmd::Op::Fill && c.argb == ink && c.rect.w == w && c.rect.h == h; });
}

// Track t with PAD COLOR `colour` (1–16), in the fixture's current scene.
void setPadColour(snapshot::ShellFixture& fx, int t, int colour)
{
    fx.values.set("track.colour", fx.shell->state().trackScope(t), static_cast<float>(colour - 1));
}
} // namespace

TEST_CASE("snapshot.pad colour: the header's track chip takes the track's PAD COLOR in every theme",
          "[snapshot][pad-colour]")
{
    constexpr int kTrack = 11, kOrange = 3; // track 11 set to ORANGE (its own number's colour is SKY BLUE)
    for (const auto skin : kSkins)
    {
        CAPTURE(static_cast<int>(skin));
        snapshot::ShellFixture fx;
        fx.shell->state().skin = skin;
        fx.shell->state().selectedTrack = kTrack;
        setPadColour(fx, kTrack, kOrange);
        REQUIRE(fx.shell->open("track.playback"));
        const auto& dl = fx.settle();
        const auto& p = gui::theme::screenPalette(skin, "track.playback");
        CHECK(filled(dl, 40, 40, gui::theme::trackIndicator(p, kOrange)));
        CHECK_FALSE(filled(dl, 40, 40, gui::theme::trackIndicator(p, kTrack)));
    }
}

TEST_CASE("snapshot.pad colour: the crossfader's group chips take each track's PAD COLOR in every theme",
          "[snapshot][pad-colour]")
{
    for (const auto skin : kSkins)
    {
        CAPTURE(static_cast<int>(skin));
        snapshot::ShellFixture fx;
        fx.shell->state().skin = skin;
        gui::screens::XfaderView view;
        fx.views[std::string(gui::screens::kXfaderView)] = &view;
        // Track t takes PAD COLOR t + 5 (wrapping), so no chip's colour is its own number's, its neighbour's or the
        // selected track's.
        const auto colourOf = [](int t) { return (t - 1 + 5) % base::kTracks + 1; };
        for (int t = 1; t <= base::kTracks; ++t)
            setPadColour(fx, t, colourOf(t));
        REQUIRE(fx.shell->open("xfader"));
        const auto& dl = fx.settle();
        const auto& p = gui::theme::screenPalette(skin, "xfader");
        // The 30 × 26 number chips in a track ink, in drawing order: track 1's first (the A/B badges are washes).
        std::vector<std::uint32_t> chips;
        for (const auto& c : dl.commands())
            for (int n = 1; n <= base::kTracks; ++n)
                if (c.op == gui::DrawCmd::Op::Fill && c.rect.w == 30 && c.rect.h == 26 &&
                    c.argb == gui::theme::trackIndicator(p, n))
                {
                    chips.push_back(c.argb);
                    break;
                }
        REQUIRE(chips.size() == base::kTracks);
        for (int t = 1; t <= base::kTracks; ++t)
        {
            CAPTURE(t);
            CHECK(chips[static_cast<std::size_t>(t - 1)] == gui::theme::trackIndicator(p, colourOf(t)));
        }
    }
}

TEST_CASE("snapshot.pad colour: the DUCKER's SOURCE chip takes the source track's PAD COLOR in every theme",
          "[snapshot][pad-colour][fx]")
{
    // SOURCE track 4, set to PINK, on track 1's FX1: not the slot's own track (RED), not track 4's number (AMBER), not
    // track 3's colour (ORANGE, an index without its + 1).
    constexpr int kSource = 4, kPink = 15;
    for (const auto skin : kSkins)
    {
        CAPTURE(static_cast<int>(skin));
        snapshot::ShellFixture fx;
        fx.shell->state().skin = skin;
        gui::screens::FxSlotsView slots;
        auto& s = slots.slots[0];
        s.effect = "ducker";
        s.name = "ducker";
        s.visual = "duckEnvelope";
        // The app registers fx1.ducker.type1 at run time; the snapshot catalogue has no such key, so a Track-scope
        // integer parameter stands in for the SOURCE option (the screen reads whatever key the slot's option names).
        s.options[1] = {"midi.note", gui::screens::FxOptionView::Control::Selector, 1};
        slots.changes = 1;
        fx.views["fx.slots"] = &slots;
        fx.values.set("midi.note", fx.shell->state().trackScope(1), kSource - 1);
        setPadColour(fx, kSource, kPink);
        REQUIRE(fx.shell->open("track.fx1"));
        const auto& dl = fx.settle();
        const auto& p = gui::theme::palette(skin);
        CHECK(filled(dl, 40, 40, gui::theme::trackIndicator(p, kPink), 100));
        for (const int other : {1, 3, kSource}) // had the option not reached the screen, SOURCE would be track 1
            CHECK_FALSE(filled(dl, 40, 40, gui::theme::trackIndicator(p, other), 100));
    }
}

TEST_CASE("snapshot.pad colour: the MIDI channel map's track stripes take each track's PAD COLOR in every theme",
          "[snapshot][pad-colour]")
{
    constexpr int kTrack = 2, kOrange = 3; // TRACK 2 set to ORANGE
    for (const auto skin : kSkins)
        for (const std::string_view page : {"utility.channelMapIn", "utility.channelMapOut"})
        {
            CAPTURE(static_cast<int>(skin), page);
            snapshot::ShellFixture fx;
            fx.shell->state().skin = skin;
            setPadColour(fx, kTrack, kOrange);
            REQUIRE(fx.shell->open(page));
            const auto& dl = fx.settle();
            const auto& p = gui::theme::screenPalette(skin, page);
            CHECK(fills(dl, 4, 20, gui::theme::trackColour(p, kOrange)) == 2); // TRACK 2 and TRACK 3
            CHECK(fills(dl, 4, 20, gui::theme::trackColour(p, kTrack)) == 0);  // track 2's own VERMILION
            CHECK(fills(dl, 4, 20, gui::theme::trackColour(p, 1)) == 1);       // TRACK 1 keeps its own RED
        }
}
