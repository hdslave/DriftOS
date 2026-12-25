// The popup goldens (tests/snapshot/v1/popup-<id>.dl): each popup opened over HOME by id (shell->open(id), as v1's
// capture did), two settle frames, compared with the reference frame pixel for pixel. The references were v1's frames
// until the larger text styles; they are v2's own frames since (tests/snapshot/v1/README.md).
//
// BANK MSB / LSB / PROG differ from v1 by design (plan Appendix A.4: 0–127, default 0, always sent; v1: −1 = OFF):
// - AS-1: v1's default (−1, no AS-1 bank or program chosen) is the v2 state "MSB not 0 / program past P99", which
//   draws the same list without a current row.
// - MIDI: v2 shows "000" where v1 showed "---".
// - TRACK TYPE lists v1's four types, then PLUGIN (a CLAP instrument, freesp16 PR #16) and DECK (a song played from its
//   file); the rows are also checked by name.
#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/popups/FxSelectView.h"
#include "gui/popups/PluginSelectView.h"
#include "gui/widgets/ListPopup.h"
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

// What the plug-in pickers list: CLAP and LV2, a build in the version, a name too long for its room, no version.
constexpr gui::popups::PluginChoice kInstruments[] = {
    {"com.hdslave.foundry", "Foundry", "hdslave", "0.7.2-sp16.4"},
    {"lv2:urn:test:tone", "LV2 Tone", "LV2", "2.4"},
    {"com.hdslave.riptide", "Mist", "hdslave", "0.6.5"},
    {"org.test.long", "Polyphonic Granular Wavetable Workstation", "Long Name Instruments", "1.12.0-beta.3"},
    {"com.hdslave.reverie", "Reverie", "hdslave", "0.4.4-sp16.29"},
    {"org.test.bare", "Unversioned", "test"},
    {"com.hdslave.syllable", "Zilla", "hdslave", "0.4.5"}};
constexpr gui::popups::FxPluginChoice kEffects[] = {
    {"com.hdslave.cortex", "Cortex Filter", "hdslave", "CLAP", "0.4.2"},
    {"lv2:urn:test:gain", "LV2 Gain", "LV2", "LV2", "2.4"},
    {"org.test.long", "Multiband Spectral Transient Processor", "Long Name Effects", "CLAP", "0.4.4-sp16.29"},
    {"org.test.bare", "Unversioned", "test", "CLAP"},
    {"com.hdslave.syllable", "Zilla", "hdslave", "CLAP", "0.4.5"}};

struct PluginLists
{
    gui::popups::PluginSelectView instruments;
    gui::popups::FxPluginSelectView effects;
    PluginLists()
    {
        instruments.plugins = kInstruments;
        instruments.current = 4; // Reverie: its version shares the row with the ✓
        effects.plugins = kEffects;
        effects.current.fill(2);
        effects.scanned = true;
    }
    void show(snapshot::ShellFixture& fx) const
    {
        fx.views["plugin.select"] = &instruments;
        fx.views["fx.pluginSelect"] = &effects;
    }
};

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

TEST_CASE("snapshot.popup track.type: v1's rows in v1's order, then PLUGIN and DECK", "[snapshot][popup]")
{
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("track.type"));
    const auto& mine = fx.settle();
    std::vector<std::string> rows;
    for (const auto& c : mine.commands())
        if (c.op == gui::DrawCmd::Op::Text)
            for (const char* want : {"SAMPLE", "THRU", "MIDI", "EXTERNAL SYNTH", "PLUGIN", "DECK"})
                if (mine.textOf(c) == want)
                    rows.emplace_back(want);
    REQUIRE(rows.size() >= 6); // HOME behind the popup draws type badges too: the popup's rows come last
    CHECK(std::vector<std::string>(rows.end() - 6, rows.end()) ==
          std::vector<std::string> {"SAMPLE", "THRU", "MIDI", "EXTERNAL SYNTH", "PLUGIN", "DECK"});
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

TEST_CASE("snapshot.popup plugin.select and fx.pluginSelect: the versions match their reference frames",
          "[snapshot][popup][plugin]")
{
    const PluginLists lists;
    check(popupDiff("plugin.select", [&](auto& fx) { lists.show(fx); }));
    check(popupDiff("fx.pluginSelect", [&](auto& fx) { lists.show(fx); }));
}

TEST_CASE("snapshot.popup plugin.select and fx.pluginSelect: every version shows in full, in one column, in every skin",
          "[snapshot][popup][plugin]")
{
    using gui::theme::Skin;
    const auto skin = GENERATE(Skin::DriftOS, Skin::Noir, Skin::Classic, Skin::Dark, Skin::Light);
    CAPTURE(static_cast<int>(skin));
    const PluginLists lists;
    struct Row
    {
        std::string_view label, detail;
    };
    const auto run = [&](std::string_view id, std::initializer_list<Row> rows) {
        CAPTURE(id);
        snapshot::ShellFixture fx;
        lists.show(fx);
        fx.shell->state().skin = skin;
        REQUIRE(fx.shell->open(id));
        const auto& dl = fx.settle();
        const auto box = fx.shell->topPopup()->bounds();
        CHECK(box.w == gui::layout::pluginPopupW); // both pickers alike, wider than the other lists
        const auto find = [&](std::string_view text) {
            const gui::DrawCmd* found = nullptr; // HOME behind the popup comes first
            for (const auto& c : dl.commands())
                if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == text)
                    found = &c;
            return found;
        };
        float column = 0;
        for (const auto& row : rows)
        {
            CAPTURE(row.label, row.detail);
            const auto* label = find(row.label);
            REQUIRE(label != nullptr);
            if (row.detail.empty())
                continue;
            const auto* detail = find(row.detail);
            REQUIRE(detail != nullptr); // the whole text: a shortened one would not be found
            CHECK((column == 0 || detail->rect.x == column));
            column = detail->rect.x;
            // Clear of the ✓ and the scrollbar.
            CHECK(column + snapshot::measure(detail->style, row.detail) <= box.right() - 48);
        }
        // The long name gives way to the version, never the other way round.
        const auto shortened = std::ranges::any_of(dl.commands(), [&](const auto& c) {
            return c.op == gui::DrawCmd::Op::Text && dl.textOf(c).find("\xE2\x80\xA6") != std::string_view::npos &&
                   c.rect.x + snapshot::measure(c.style, dl.textOf(c)) <= column - 16;
        });
        CHECK(shortened);
    };
    run("plugin.select", {{"NONE", {}},
                          {"Foundry \xC2\xB7 hdslave", "0.7.2-sp16.4"},
                          {"LV2 Tone \xC2\xB7 LV2", "2.4"},
                          {"Mist \xC2\xB7 hdslave", "0.6.5"},
                          {"Reverie \xC2\xB7 hdslave", "0.4.4-sp16.29"},
                          {"Unversioned \xC2\xB7 test", {}},
                          {"Zilla \xC2\xB7 hdslave", "0.4.5"}});
    run("fx.pluginSelect", {{"NONE", {}},
                            {"Cortex Filter \xC2\xB7 hdslave", "0.4.2 \xC2\xB7 CLAP"},
                            {"LV2 Gain \xC2\xB7 LV2", "2.4 \xC2\xB7 LV2"},
                            {"Unversioned \xC2\xB7 test", "CLAP"},
                            {"Zilla \xC2\xB7 hdslave", "0.4.5 \xC2\xB7 CLAP"}});
}

TEST_CASE("snapshot.popup plugin.select: a version too long for half the list keeps its start and its end",
          "[snapshot][popup][plugin]")
{
    static constexpr gui::popups::PluginChoice plugins[] = {
        {"org.test.hash", "Hash", "test", "10.20.30-nightly.20261223+0123456789abcdef0123456789abcdef01234567"}};
    gui::popups::PluginSelectView view;
    view.plugins = plugins;
    snapshot::ShellFixture fx;
    fx.views["plugin.select"] = &view;
    REQUIRE(fx.shell->open("plugin.select"));
    const auto& dl = fx.settle();
    const auto shows = [&](auto&& wanted) {
        return std::ranges::any_of(dl.commands(), [&](const auto& c) {
            return c.op == gui::DrawCmd::Op::Text && wanted(dl.textOf(c));
        });
    };
    CHECK(shows([](std::string_view t) { return t == "Hash \xC2\xB7 test"; }));
    CHECK(shows([](std::string_view t) { return t.starts_with("10.20.30-") && t.ends_with("01234567"); }));
}

// For a person to judge (hidden: `tests_snapshot '[plugin-gallery]'`): both plug-in pickers in each skin, written as
// <artifacts>/plugins-<picker>-<skin>.ppm.
TEST_CASE("snapshot.popup: the plug-in pickers in every skin", "[.][plugin-gallery]")
{
    using gui::theme::Skin;
    const std::pair<Skin, std::string_view> skins[] = {
        {Skin::Dark, "dark"}, {Skin::Light, "light"}, {Skin::DriftOS, "driftos"}, {Skin::Noir, "noir"}, {Skin::Classic, "classic"}};
    const PluginLists lists;
    for (const auto& [skin, name] : skins)
        for (const auto& [id, picker] : {std::pair{"plugin.select", "instrument"}, {"fx.pluginSelect", "effect"}})
        {
            CAPTURE(name, id);
            snapshot::ShellFixture fx;
            lists.show(fx);
            fx.shell->state().skin = skin;
            REQUIRE(fx.shell->open(id));
            const auto file = std::string(APP_ARTIFACT_DIR) + "/plugins-" + picker + "-" + std::string(name) + ".ppm";
            snapshot::writePpm(snapshot::render(fx.settle(), 1280, 768), file);
        }
}
