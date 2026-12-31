// The popup goldens (tests/snapshot/v1/popup-<id>.dl): each popup opened over HOME by id (shell->open(id), as v1's
// capture did), two settle frames, compared with the reference frame pixel for pixel. The references were v1's frames
// until the larger text styles; they are v2's own frames since (tests/snapshot/v1/README.md).
//
// BANK MSB / LSB / PROG differ from v1 by design (plan Appendix A.4: 0–127, default 0, always sent; v1: −1 = OFF):
// - AS-1: v1's default (−1, no AS-1 bank or program chosen) is the v2 state "MSB not 0 / program past P99", which
//   draws the same list without a current row.
// - MIDI: v2 shows "000" where v1 showed "---".
// - TRACK TYPE lists v1's types, PLUGIN (a CLAP instrument, freesp16 PR #16) and DECK in hdslave's order; the rows are
//   also checked by name.
#include "gui/core/Layout.h"
#include "gui/core/PluginLabel.h"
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

// What the plug-in pickers list: CLAP and LV2, a build in the version, a name and a description too long for their
// room, no version, no description.
constexpr std::string_view kLongNote =
    "A generative instrument whose eight voices read one shared wavetable at eight speeds, through a filter each, "
    "two delays and a reverb";
constexpr gui::popups::PluginChoice kInstruments[] = {
    {"com.hdslave.foundry", "Foundry", "hdslave", "0.7.2-sp16.4", "16-voice analog-style drum machine"},
    {"lv2:urn:test:tone", "LV2 Tone", "LV2", "2.4"},
    {"com.hdslave.mist", "Mist", "hdslave", "0.6.5", "Eight-voice Super Saw synth"},
    {"org.test.long", "Polyphonic Granular Wavetable Workstation", "Long Name Instruments", "1.12.0-beta.3", kLongNote},
    {"com.hdslave.reverie", "Reverie", "hdslave", "0.4.4-sp16.29", "Pad and chord synth"},
    {"org.test.bare", "Unversioned", "test", "", "Says what it is"},
    {"com.hdslave.zilla", "Zilla", "hdslave", "0.4.5", "Vocal harmony and vocoder"}};
constexpr gui::popups::FxPluginChoice kEffects[] = {
    {"com.hdslave.cortex-filter", "Cortex Filter", "hdslave", "CLAP", "0.4.2", "Morphing stereo filter"},
    {"lv2:urn:test:gain", "LV2 Gain", "LV2", "LV2", "2.4"},
    {"org.test.long", "Multiband Spectral Transient Processor", "Long Name Effects", "CLAP", "0.4.4-sp16.29",
     kLongNote},
    {"org.test.bare", "Unversioned", "test", "CLAP", "", "Says what it is"},
    {"com.hdslave.zilla", "Zilla", "hdslave", "CLAP", "0.4.5", "Vocal harmony and vocoder"}};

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

// The plug-ins the stick brings, by the names they show, each with DriftOS's words for it.
std::vector<gui::popups::PluginChoice> bundledPlugins(std::string_view version)
{
    constexpr std::array<std::string_view, 15> names {"Anvil", "Cortex Filter", "Echelon", "Fonic",    "Foundry",
                                                      "Kerf",  "Machine",       "Mist",    "MoonBass", "Mystik",
                                                      "Nexus", "re:encode",     "Reverie", "Slink",    "Zilla"};
    static_assert(names.size() == gui::kPluginSummaries.size());
    std::vector<gui::popups::PluginChoice> plugins;
    for (std::size_t i = 0; i < names.size(); ++i)
        plugins.push_back(
            {gui::kPluginSummaries[i].first, names[i], "hdslave", version, gui::kPluginSummaries[i].second});
    return plugins;
}

// The instruments the stick brings, with the categories the app gives them.
constexpr gui::popups::PluginChoice bundled(std::string_view name, std::string_view version,
                                            std::string_view description, gui::PluginCategory category)
{
    return {name, name, "hdslave", version, description, category};
}
constexpr gui::popups::PluginChoice kSorted[] = {
    bundled("Anvil", "0.11.12", "Morphing percussion synthesizer", gui::PluginCategory::Drum),
    bundled("Cirrus", "0.1.0", "Granular texture", gui::PluginCategory::SynthFx),
    bundled("Echelon", "0.4.14", "Eight-oscillator synth and sequencer", gui::PluginCategory::Poly),
    bundled("Fonic", "0.2.2", "Monophonic drum synth", gui::PluginCategory::Drum),
    bundled("Foundry", "0.8.0-sp16.4", "16-voice analog-style drum machine", gui::PluginCategory::Drum),
    bundled("Kerf", "0.6.8", "Monophonic subtractive synth", gui::PluginCategory::Mono),
    bundled("Late Night FM", "0.2.4", "Eight-voice FM synth", gui::PluginCategory::Poly),
    bundled("Mist", "0.7.0", "Eight-voice Super Saw synth", gui::PluginCategory::Poly),
    bundled("Reverie", "0.4.4-sp16.36", "Pad and chord synth", gui::PluginCategory::Poly),
    bundled("Slink", "0.9.34", "Acid bass synth and step sequencer", gui::PluginCategory::Mono),
    {"org.test.any", "Someone's Synth", "test", "1.0", "Says what it is", gui::PluginCategory::Other},
    bundled("Zilla", "0.4.7", "Vocal harmony and vocoder", gui::PluginCategory::SynthFx)};

void showSorted(snapshot::ShellFixture& fx, gui::popups::PluginSelectView& view)
{
    view.plugins = kSorted;
    view.current = 8; // Reverie
    fx.views["plugin.select"] = &view;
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

TEST_CASE("snapshot.popup track.type: SAMPLE, PLUGIN, EXTERNAL MIDI, THRU, DECK", "[snapshot][popup]")
{
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("track.type"));
    const auto& mine = fx.settle();
    std::vector<std::string> rows;
    for (const auto& c : mine.commands())
        if (c.op == gui::DrawCmd::Op::Text)
            for (const char* want : {"SAMPLE", "THRU", "MIDI", "EXTERNAL MIDI", "EXTERNAL SYNTH", "PLUGIN", "DECK"})
                if (mine.textOf(c) == want)
                    rows.emplace_back(want);
    REQUIRE(rows.size() >= 5); // HOME behind the popup draws type badges too: the popup's rows come last
    CHECK(std::vector<std::string>(rows.end() - 5, rows.end()) ==
          std::vector<std::string> {"SAMPLE", "PLUGIN", "EXTERNAL MIDI", "THRU", "DECK"});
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
    send(hal::Control::Selector, hal::ControlEvent::Kind::Turn, 1); // SAMPLE → PLUGIN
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

TEST_CASE("snapshot.popup plugin.select: the categories and a category's list match their reference frames",
          "[snapshot][popup][plugin][plugin-categories]")
{
    snapshot::ShellFixture fx;
    gui::popups::PluginSelectView view;
    showSorted(fx, view);
    REQUIRE(fx.shell->open("plugin.select"));
    check(fx.against("popup-plugin.select-categories"));
    fx.shell->dispatch({hal::ControlEvent::Kind::Press, hal::Control::SelectorPush, 1}, ++fx.now); // POLY SYNTH
    check(fx.against("popup-plugin.select-category"));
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

namespace
{
constexpr auto kSkins = {gui::theme::Skin::DriftOS, gui::theme::Skin::Noir, gui::theme::Skin::Classic,
                         gui::theme::Skin::Dark, gui::theme::Skin::Light};

// The last text of the frame that is `text` (HOME behind the popup comes first).
const gui::DrawCmd* lastText(const gui::DrawList& dl, std::string_view text)
{
    const gui::DrawCmd* found = nullptr;
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == text)
            found = &c;
    return found;
}

// A picker on the unit's panel, drawn at the 60 Hz display's own steps from `start` on.
struct ScrollingPicker
{
    PluginLists lists;
    snapshot::ShellFixture fx;
    gui::TextScrollCadence cadence {60.0};
    std::uint64_t display = 0;

    explicit ScrollingPicker(gui::theme::Skin skin = gui::theme::Skin::Classic)
    {
        lists.instruments.current = 2; // Mist: the row before the long one
        lists.show(fx);
        fx.shell->state().skin = skin;
        REQUIRE(fx.shell->open("plugin.select"));
        display = 60 * 20;
        after(0);
        after(60); // open
    }
    double nowMs() const { return fx.now + static_cast<double>(display) * 1000.0 / 60.0; }
    const gui::DrawCmd* after(std::uint64_t refreshes)
    {
        display += refreshes;
        fx.dl.clear();
        fx.shell->frame(fx.dl, nowMs(), 0.625f, cadence.atFrame(display));
        return lastText(fx.dl, kLongNote);
    }
    bool dirtyAfter(std::uint64_t refreshes) const
    {
        return fx.shell->dirty(fx.now + static_cast<double>(display + refreshes) * 1000.0 / 60.0,
                               cadence.atFrame(display + refreshes));
    }
    void turn(int steps)
    {
        fx.shell->dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Selector, static_cast<std::int16_t>(steps)},
                           nowMs());
    }
};
} // namespace

TEST_CASE("snapshot.popup plugin.select and fx.pluginSelect: what a plug-in is stands after its name, in one quiet "
          "column, in every skin",
          "[snapshot][popup][plugin]")
{
    const auto skin = GENERATE(values(kSkins));
    CAPTURE(static_cast<int>(skin));
    const auto& palette = gui::theme::palette(skin);
    PluginLists lists;
    lists.effects.current.fill(0); // Cortex Filter
    struct Row
    {
        std::string_view label, note, detail;
        bool focused = false;
    };
    const auto run = [&](std::string_view id, std::initializer_list<Row> rows)
    {
        CAPTURE(id);
        snapshot::ShellFixture fx;
        lists.show(fx);
        fx.shell->state().skin = skin;
        REQUIRE(fx.shell->open(id));
        const auto& dl = fx.settle();
        float column = 0;
        for (const auto& row : rows)
        {
            CAPTURE(row.label, row.note);
            const auto* label = lastText(dl, row.label);
            const auto* note = lastText(dl, row.note);
            REQUIRE(label != nullptr);
            REQUIRE(note != nullptr); // the whole text
            CHECK(note->rect.x >= label->rect.x + snapshot::measure(label->style, row.label) + 16);
            CHECK((column == 0 || note->rect.x == column));
            column = note->rect.x;
            CHECK(note->argb == (row.focused ? palette.text2 : palette.text3)); // darker than the name
            if (const auto* detail = row.detail.empty() ? nullptr : lastText(dl, row.detail); detail != nullptr)
                CHECK(column + snapshot::measure(note->style, row.note) <= detail->rect.x - 16);
        }
        // One that is too long for its room ends in "…" there, and never runs into the version.
        CHECK(lastText(dl, kLongNote) == nullptr);
        CHECK(std::ranges::any_of(dl.commands(), [&](const auto& c) {
            return c.op == gui::DrawCmd::Op::Text && c.rect.x == column &&
                   dl.textOf(c).starts_with("A generative instrument") && dl.textOf(c).ends_with("\xE2\x80\xA6") &&
                   column + snapshot::measure(c.style, dl.textOf(c)) <= c.textClip.right;
        }));
        CHECK_FALSE(fx.shell->textScrollPending());
    };
    run("plugin.select",
        {{"Foundry \xC2\xB7 hdslave", "16-voice analog-style drum machine", "0.7.2-sp16.4"},
         {"Mist \xC2\xB7 hdslave", "Eight-voice Super Saw synth", "0.6.5"},
         {"Reverie \xC2\xB7 hdslave", "Pad and chord synth", "0.4.4-sp16.29", true},
         {"Unversioned \xC2\xB7 test", "Says what it is", {}},
         {"Zilla \xC2\xB7 hdslave", "Vocal harmony and vocoder", "0.4.5"}});
    run("fx.pluginSelect",
        {{"Cortex Filter \xC2\xB7 hdslave", "Morphing stereo filter", "0.4.2 \xC2\xB7 CLAP", true},
         {"Unversioned \xC2\xB7 test", "Says what it is", "CLAP"},
         {"Zilla \xC2\xB7 hdslave", "Vocal harmony and vocoder", "0.4.5 \xC2\xB7 CLAP"}});
}

TEST_CASE("snapshot.popup plugin.select: the words for every bundled plug-in fit their row",
          "[snapshot][popup][plugin]")
{
    const auto plugins = bundledPlugins("0.4.4-sp16.29");
    gui::popups::PluginSelectView view;
    view.plugins = plugins;
    for (std::size_t i = 0; i < plugins.size(); ++i)
    {
        CAPTURE(plugins[i].id);
        view.current = static_cast<int>(i);
        snapshot::ShellFixture fx;
        fx.views["plugin.select"] = &view;
        REQUIRE(fx.shell->open("plugin.select"));
        CHECK(lastText(fx.settle(), plugins[i].description) != nullptr);
        CHECK_FALSE(fx.shell->textScrollPending()); // the focused row's words stand still
    }
}

TEST_CASE("snapshot.popup plugin.select: a long description scrolls while selected, from its start each time",
          "[snapshot][popup][plugin]")
{
    ScrollingPicker p(GENERATE(values(kSkins)));
    CHECK(p.after(200) == nullptr); // Mist is selected: the row after it is cut with "…"
    CHECK_FALSE(p.fx.shell->textScrollPending());
    CHECK_FALSE(p.dirtyAfter(600)); // and the list stands still

    p.turn(1);
    const auto* note = p.after(1);
    REQUIRE(note != nullptr);
    CHECK(note->marquee);
    CHECK(note->scrollPixels == 0);
    CHECK(note->argb == gui::theme::palette(p.fx.shell->state().skin).text2);
    CHECK(p.fx.shell->textScrollPending());
    note = p.after(60); // it rests 1.2 s first
    CHECK(note->scrollPixels == 0);
    CHECK_FALSE(p.dirtyAfter(1));
    CHECK(p.dirtyAfter(60));
    note = p.after(60);
    REQUIRE(note != nullptr);
    const int early = note->scrollPixels;
    CHECK(early > 0);
    CHECK(p.dirtyAfter(2)); // the next pixel
    note = p.after(20);
    CHECK(note->scrollPixels == early + 10); // 30 pixels a second
    // The version it scrolls beside stays whole and still, and the panel can redraw the moving words alone.
    const auto* version = lastText(p.fx.dl, "1.12.0-beta.3");
    REQUIRE(version != nullptr);
    CHECK_FALSE(version->marquee);
    CHECK(note->textClip.right <= version->rect.x - 16);
    const auto names = snapshot::namesOnTop(p.fx.dl);
    CHECK(names.names == 1);
    CHECK(names.onTop == 1);
    // It goes to its end, and no further.
    const int travel = static_cast<int>(
        std::ceil((snapshot::measure(note->style, kLongNote) - (note->textClip.right - note->textClip.left)) * 0.625f));
    note = p.after(static_cast<std::uint64_t>(2 * (travel - note->scrollPixels) + 20));
    CHECK(note->scrollPixels == travel);

    p.turn(1); // Reverie, whose words fit
    CHECK(p.after(1) == nullptr);
    CHECK_FALSE(p.fx.shell->textScrollPending());
    p.turn(-1);
    note = p.after(1);
    REQUIRE(note != nullptr);
    CHECK(note->scrollPixels == 0);
}

TEST_CASE("snapshot.popup plugin.select: a description never scrolls with SCROLL NAMES off or REDUCE MOTION on, nor "
          "the names behind the list",
          "[snapshot][popup][plugin]")
{
    ScrollingPicker p;
    p.fx.shell->state().tracks[0].name = "Analog percussion overdub from the second rehearsal.wav";
    p.turn(1);
    p.after(1);
    p.after(200);
    const auto moving = [&]
    {
        return std::ranges::count_if(p.fx.dl.commands(), [](const auto& c) { return c.marquee; });
    };
    CHECK(moving() == 1);
    const bool setting = GENERATE(true, false);
    CAPTURE(setting);
    if (setting)
        p.fx.values.set("ui.scrollNames", 0, 0);
    else
        p.fx.shell->state().reduceMotion = true;
    p.after(1);
    p.turn(-1);
    p.after(1);
    p.turn(1);
    CHECK(p.after(200) == nullptr); // cut with "…"
    CHECK(moving() == 0);
    CHECK_FALSE(p.fx.shell->textScrollPending());
}

// For a person to judge (hidden: `tests_snapshot '[plugin-gallery]'`): both plug-in pickers in each skin, and the
// bundled plug-ins, written as <artifacts>/plugins-<picker>-<skin>.ppm.
TEST_CASE("snapshot.popup: the plug-in pickers in every skin", "[.][plugin-gallery]")
{
    using gui::theme::Skin;
    const std::pair<Skin, std::string_view> skins[] = {{Skin::Dark, "dark"},
                                                       {Skin::Light, "light"},
                                                       {Skin::DriftOS, "driftos"},
                                                       {Skin::Noir, "noir"},
                                                       {Skin::Classic, "classic"}};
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
    for (const auto& [skin, name] : skins)
    {
        snapshot::ShellFixture fx;
        gui::popups::PluginSelectView sorted;
        showSorted(fx, sorted);
        fx.shell->state().skin = skin;
        REQUIRE(fx.shell->open("plugin.select"));
        const auto write = [&](std::string_view what) {
            snapshot::writePpm(snapshot::render(fx.settle(), 1280, 768), std::string(APP_ARTIFACT_DIR) + "/plugins-" +
                                                                             std::string(what) + "-" +
                                                                             std::string(name) + ".ppm");
        };
        write("categories");
        fx.shell->dispatch({hal::ControlEvent::Kind::Press, hal::Control::SelectorPush, 1}, ++fx.now);
        write("category");
    }
    const auto all = bundledPlugins("1.0.0");
    gui::popups::PluginSelectView view;
    view.plugins = all;
    view.current = 0;
    for (const auto& [skin, name] : skins)
    {
        snapshot::ShellFixture fx;
        fx.views["plugin.select"] = &view;
        fx.shell->state().skin = skin;
        REQUIRE(fx.shell->open("plugin.select"));
        // The panel's own 800 x 480, where the quiet text has to be readable.
        snapshot::writePpm(snapshot::render(fx.settle(), 800, 480),
                           std::string(APP_ARTIFACT_DIR) + "/plugins-bundled-" + std::string(name) + ".ppm");
    }
}
