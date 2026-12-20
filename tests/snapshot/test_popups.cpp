// The popup goldens (tests/snapshot/v1/popup-<id>.dl): each popup opened over HOME by id (shell->open(id), as v1's
// capture did), two settle frames, compared with the reference frame pixel for pixel. The references were v1's frames
// until the larger text styles; they are v2's own frames since (tests/snapshot/v1/README.md).
//
// BANK MSB / LSB / PROG differ from v1 by design (plan Appendix A.4: 0–127, default 0, always sent; v1: −1 = OFF):
// - AS-1: v1's default (−1, no AS-1 bank or program chosen) is the v2 state "MSB not 0 / program past P99", which
//   draws the same list without a current row.
// - MIDI: v2 shows "000" where v1 showed "---".
// - TRACK TYPE lists v1's four types and PLUGIN (a CLAP instrument, freesp16 PR #16) last; the rows are also checked
//   by name.
#include "gui/core/Touch.h"
#include "gui/popups/FxSelectView.h"
#include "snapshot/Fixture.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <functional>
#include <string>
#include <vector>

namespace
{
using Prepare = std::function<void(snapshot::ShellFixture&)>;

snapshot::Diff popupDiff(std::string_view id, const Prepare& prepare = {})
{
    snapshot::ShellFixture fx;
    if (prepare)
        prepare(fx);
    REQUIRE(fx.shell->open(id));
    return fx.against("popup-" + std::string(id));
}

void check(const snapshot::Diff& d)
{
    INFO("differing " << d.differing << " in [" << d.x0 << "," << d.y0 << " – " << d.x1 << "," << d.y1 << "]");
    CHECK(d.same());
}
} // namespace

TEST_CASE("snapshot.popup track.type: the picker matches its reference frame", "[snapshot][popup]")
{
    check(popupDiff("track.type"));
}

TEST_CASE("snapshot.popup track.type: v1's rows in v1's order, then PLUGIN", "[snapshot][popup]")
{
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("track.type"));
    const auto& mine = fx.settle();
    std::vector<std::string> rows;
    for (const auto& c : mine.commands())
        if (c.op == gui::DrawCmd::Op::Text)
            for (const char* want : {"SAMPLE", "THRU", "MIDI", "EXTERNAL SYNTH", "PLUGIN"})
                if (mine.textOf(c) == want)
                    rows.emplace_back(want);
    REQUIRE(rows.size() >= 5); // HOME behind the popup draws type badges too: the popup's rows come last
    CHECK(std::vector<std::string>(rows.end() - 5, rows.end()) ==
          std::vector<std::string> {"SAMPLE", "THRU", "MIDI", "EXTERNAL SYNTH", "PLUGIN"});
    CHECK(std::count(rows.begin(), rows.end(), "PLUGIN") == 1);
}

TEST_CASE("snapshot.popup track.type: choosing PLUGIN makes the track a PLUGIN track", "[snapshot][popup]")
{
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("track.type"));
    fx.settle();
    const auto send = [&](hal::Control c, hal::ControlEvent::Kind k, int v)
    {
        hal::ControlEvent e;
        e.control = c;
        e.kind = k;
        e.value = static_cast<std::int16_t>(v);
        fx.shell->dispatch(e, fx.now);
        fx.settle();
    };
    send(hal::Control::Selector, hal::ControlEvent::Kind::Turn, 4); // SAMPLE → … → PLUGIN
    send(hal::Control::SelectorPush, hal::ControlEvent::Kind::Press, 0);
    CHECK(fx.values.get("track.type", fx.shell->state().trackScope()) == 4.0f);
    CHECK(fx.shell->popupDepth() == 0);
}

TEST_CASE("snapshot.popup track.midiChannel: v1's frame pixel for pixel", "[snapshot][popup]")
{
    check(popupDiff("track.midiChannel"));
}

TEST_CASE("snapshot.popup as1.bankSelect: v1's frame pixel for pixel (no AS-1 bank chosen)", "[snapshot][popup]")
{
    check(popupDiff("as1.bankSelect", [](auto& fx) { fx.values.set("midi.bankMsb", fx.shell->state().trackScope(), 1); }));
}

TEST_CASE("snapshot.popup as1.progChange: v1's frame pixel for pixel (no AS-1 program chosen)", "[snapshot][popup]")
{
    check(popupDiff("as1.progChange", [](auto& fx) { fx.values.set("midi.program", fx.shell->state().trackScope(), 99); }));
}

TEST_CASE("snapshot.popup midi.bankSelect: v1's frame pixel for pixel", "[snapshot][popup]")
{
    check(popupDiff("midi.bankSelect")); // "000", not v1's "---" (plan Appendix A.4)
}

TEST_CASE("snapshot.popup midi.progChange: v1's frame pixel for pixel", "[snapshot][popup]")
{
    check(popupDiff("midi.progChange")); // "000", not v1's "---" (plan Appendix A.4)
}

TEST_CASE("snapshot.popup utility.touchStrip.pitchRange: v1's frame pixel for pixel", "[snapshot][popup]")
{
    check(popupDiff("utility.touchStrip.pitchRange"));
}

TEST_CASE("snapshot.popup bpmQuantize: the tempo and swing controls match their reference frame", "[snapshot][popup]")
{
    check(popupDiff("bpmQuantize", [](auto& fx) { fx.values.set("project.retriggerSwing", 0, 1); }));
}

TEST_CASE("snapshot.popup fx.select: the groups STOCK, NEW and PLUGIN match their reference frame", "[snapshot][popup]")
{
    // The insert list (the reference effects in SELECT FX order, UID-831, each with its place in STOCK, then VINTAGE
    // PITCH and PLUGIN); FX1 of track 1 holds NONE, so no group is current. The cards say "11 EFFECTS" and "1 EFFECT".
    using gui::popups::FxChoice;
    static constexpr FxChoice inserts[] = {{"NONE", "none"},
                                           {"CHORUS", "chorus", false, 0},
                                           {"FLANGER", "flanger", false, 1},
                                           {"2 BAND EQ", "eq2", false, 2},
                                           {"MULTI MODE FILTER", "filter", false, 3},
                                           {"DELAY", "delay", false, 4},
                                           {"LO-FI", "lofi", false, 6},
                                           {"COMPRESSOR", "compressor", false, 8},
                                           {"DISTORTION", "distortion", false, 7},
                                           {"PHASER", "phaser", false, 9},
                                           {"DUCKER", "ducker", false, 10},
                                           {"REVERB", "reverb", false, 5},
                                           {"VINTAGE PITCH", "vpitch"},
                                           {"PLUGIN", "ext", true}};
    static const gui::popups::FxSelectView view {inserts, {}, {}, {0, 0, 0, 0}};
    check(popupDiff("fx.select", [](auto& fx) { fx.views["fx.select"] = &view; }));
}

TEST_CASE("snapshot.popup fx.select: a list without groups opens as one grid", "[snapshot][popup]")
{
    // No view: NONE alone, with no group to show.
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("fx.select"));
    const auto& dl = fx.settle();
    const auto shown = [&](std::string_view label) {
        return std::ranges::count_if(dl.commands(), [&](const auto& c) {
            return c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == label;
        });
    };
    CHECK(shown("SELECT FX") == 1);
    CHECK(shown("NONE") >= 1);
    CHECK(shown("STOCK") == 0);
    CHECK(shown("NEW") == 0);
    fx.shell->dispatch({hal::ControlEvent::Kind::Press, hal::Control::SelectorPush, 1}, ++fx.now); // NONE
    fx.settle();
    CHECK(fx.shell->popupDepth() == 0);
}

TEST_CASE("snapshot.popup fx.select: footer arrows browse pages without choosing an effect", "[snapshot][popup]")
{
    // STOCK of a long list: NONE and 31 effects, three pages; PLUGIN is its own group.
    std::array<gui::popups::FxChoice, 33> choices;
    choices.fill({"DELAY", "delay", false, 4});
    choices.front() = {"FIRST EFFECT", "delay"};
    choices[15] = {"SECOND PAGE", "delay", false, 4};
    choices[31] = {"LAST PAGE", "delay", false, 4};
    choices.back() = {"PLUGIN", "ext", true};
    const gui::popups::FxSelectView view{choices, {}, {}, {}};
    snapshot::ShellFixture fx;
    fx.views["fx.select"] = &view;
    REQUIRE(fx.shell->open("fx.select"));
    fx.settle();
    fx.shell->dispatch({hal::ControlEvent::Kind::Press, hal::Control::SelectorPush, 1}, ++fx.now); // STOCK
    fx.settle();
    const auto tap = [&](std::int16_t x, std::int16_t y) {
        using Kind = hal::ControlEvent::Kind;
        for (const auto phase : {gui::touch::kDown, gui::touch::kUp})
            fx.shell->dispatch({Kind::Touch, hal::Control::Screen, phase, 0, 0, x, y}, ++fx.now);
        fx.settle();
    };
    const auto checkPage = [&](std::string_view count, std::string_view effect) {
        REQUIRE(fx.shell->popupDepth() == 1);
        const auto shown = [&](std::string_view label) {
            return std::ranges::count_if(fx.dl.commands(), [&](const auto& c) {
                return c.op == gui::DrawCmd::Op::Text && fx.dl.textOf(c) == label;
            });
        };
        CHECK(shown(count) == 1);
        CHECK(shown(effect) == 1);
        CHECK(shown("EXT") == 0);
    };
    checkPage("1 / 3", "FIRST EFFECT");
    tap(626, 425); // previous on the first page
    checkPage("1 / 3", "FIRST EFFECT");
    tap(731, 425);
    checkPage("2 / 3", "SECOND PAGE");
    tap(731, 425);
    checkPage("3 / 3", "LAST PAGE");
    tap(731, 425); // next on the partial last page
    checkPage("3 / 3", "LAST PAGE");
    tap(626, 425);
    checkPage("2 / 3", "SECOND PAGE");
    tap(626, 425);
    checkPage("1 / 3", "FIRST EFFECT");
    tap(100, 120); // only tapping a cell chooses and closes
    CHECK(fx.shell->popupDepth() == 0);
}
