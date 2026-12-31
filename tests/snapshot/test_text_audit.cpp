// A measuring aid for layout work (hidden: run it by its tag, `tests_snapshot '[text-audit]'`): every text of every
// registered screen and popup, in each skin at the unit's 800 × 480, with the panel it stands on, how far its ink is
// from that panel's centre and how much room it keeps, written as <artifacts>/text-audit-<skin>.tsv (TextAudit.h has
// the columns). It checks only that the atlas loads; the numbers are for a person to read.
//
// The states this test does not open (a loaded effect, a long name, a dialog) are in the other tests: run the whole
// suite with SNAPSHOT_TEXT_AUDIT set (Fixture.h) to measure every frame they settle.
#include "snapshot/Screens.h"
#include "snapshot/TextAudit.h"

#include "gui/core/Layout.h"
#include "gui/render/GlyphAtlas.h"
#include "gui/widgets/ListRow.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cstdio>
#include <string>

TEST_CASE("snapshot.text audit: where every text stands on its panel", "[.][text-audit]")
{
    using gui::theme::Skin;
    gui::GlyphAtlas atlas;
    std::string error;
    REQUIRE(atlas.loadFrom(std::string(APP_SOURCE_DIR) + "/resources/atlas", snapshot::textaudit::kScale, error));
    const std::pair<Skin, std::string_view> skins[] = {
        {Skin::Dark, "dark"}, {Skin::Light, "light"}, {Skin::DriftOS, "driftos"}, {Skin::Classic, "classic"},
        {Skin::Noir, "noir"}, {Skin::CloudPop, "cloud-pop"}};
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    gui::screens::registerAll(screens, bodies);
    gui::screens::registerPopups(popups);
    for (const auto& [skin, name] : skins)
    {
        const auto path = std::string(APP_ARTIFACT_DIR) + "/text-audit-" + std::string(name) + ".tsv";
        std::FILE* f = std::fopen(path.c_str(), "w");
        REQUIRE(f != nullptr);
        snapshot::textaudit::header(f);
        for (const auto& spec : screens.all())
        {
            snapshot::ShellFixture fx;
            fx.shell->state().skin = skin;
            snapshot::selectFixtureTrack(fx, spec.id);
            if (spec.id != "home" && ! fx.shell->open(spec.id))
                continue;
            snapshot::textaudit::rows(f, atlas, spec.id, fx.settle());
        }
        for (const auto& spec : popups.all())
        {
            snapshot::ShellFixture fx;
            fx.shell->state().skin = skin;
            if (! fx.shell->open(spec.id))
                continue;
            const auto& dl = fx.settle();
            snapshot::textaudit::rows(f, atlas, "popup-" + std::string(spec.id), dl);
            snapshot::writePpm(snapshot::render(dl, 800, 480), std::string(APP_ARTIFACT_DIR) + "/theme-" +
                                                                   std::string(name) + "-popup-" +
                                                                   std::string(spec.id) + ".ppm");
        }
        std::fclose(f);
    }
}

// No text may stand on another: every registered screen and popup as it opens, in each theme. (The states a screen
// reaches later are measured by hand: SNAPSHOT_TEXT_AUDIT, Fixture.h.)
TEST_CASE("snapshot.text: no two texts share pixels on any screen or popup", "[snapshot]")
{
    using gui::theme::Skin;
    gui::GlyphAtlas atlas;
    std::string error;
    REQUIRE(atlas.loadFrom(std::string(APP_SOURCE_DIR) + "/resources/atlas", snapshot::textaudit::kScale, error));
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    gui::screens::registerAll(screens, bodies);
    gui::screens::registerPopups(popups);
    int frames = 0;
    for (const auto skin : {Skin::Dark, Skin::Light, Skin::DriftOS, Skin::Classic, Skin::Noir, Skin::CloudPop})
    {
        const auto check = [&](std::string_view id, bool popup)
        {
            snapshot::ShellFixture fx;
            fx.shell->state().skin = skin;
            snapshot::selectFixtureTrack(fx, id);
            if (id != "home" && ! fx.shell->open(id))
                return; // a screen that needs a context the fixture lacks
            std::string first;
            const int overlapping = snapshot::textaudit::pairs(nullptr, atlas, id, fx.settle(), {}, nullptr, &first);
            CAPTURE(static_cast<int>(skin), id, popup, first);
            CHECK(overlapping == 0);
            ++frames;
        };
        for (const auto& spec : screens.all())
            check(spec.id, false);
        for (const auto& spec : popups.all())
            check(spec.id, true);
    }
    CHECK(frames > 300); // the check looked at the screens (about 110 a theme)
}

TEST_CASE("snapshot.text: adjacent locked encoders fit their captions, badges and second lines on the panel",
          "[snapshot][theme]")
{
    namespace audit = snapshot::textaudit;
    gui::GlyphAtlas atlas;
    std::string error;
    REQUIRE(atlas.loadFrom(std::string(APP_SOURCE_DIR) + "/resources/atlas", audit::kScale, error));
    const gui::ColumnSpec spec{.label = "RETRIGGER COUNT", .lockable = true};
    gui::ParamColumnModel column{.spec = &spec, .locked = true, .touched = true, .fine = true,
                                 .subReadout = "USB · External performance controller",
                                 .valueText = "ONE SHOT", .motion = 1};
    for (const auto skin : {gui::theme::Skin::Dark, gui::theme::Skin::Light, gui::theme::Skin::DriftOS,
                            gui::theme::Skin::Classic, gui::theme::Skin::Noir, gui::theme::Skin::CloudPop})
    {
        CAPTURE(static_cast<int>(skin));
        gui::DrawList dl;
        const auto face = gui::textFace(gui::theme::palette(skin));
        dl.setTextFace(face);
        const gui::TextMeasure measure = [&](gui::TextStyleId s, std::string_view text) {
            return atlas.measure(gui::faceTextStyle(face, s), text) / audit::kScale;
        };
        gui::FocusState focus;
        const gui::UiContext ctx{gui::theme::palette(skin), measure, 0, focus};
        const audit::Box strip{0, 405, 800, 480};
        for (int i = 0; i < base::kKnobs; ++i)
            gui::ParamColumn::draw(dl, ctx, i, column);
        for (const auto& c : dl.commands())
        {
            if (c.op != gui::DrawCmd::Op::Text)
            {
                CHECK(c.rect.y >= gui::layout::columnTop);
                CHECK(c.rect.bottom() <= gui::layout::canvasH);
                continue;
            }
            audit::Box ink, glyphs;
            REQUIRE(audit::inkBox(atlas, c, dl.textOf(c), ink, glyphs));
            CHECK(strip.holds(glyphs, 0));
        }
        std::string first;
        const auto overlaps = audit::pairs(nullptr, atlas, "encoder strip", dl, {}, nullptr, &first);
        INFO(first);
        CHECK(overlaps == 0);
    }
}

TEST_CASE("snapshot.text: long labels and details fit in their list columns", "[snapshot][theme]")
{
    namespace audit = snapshot::textaudit;
    using gui::theme::Skin;
    gui::GlyphAtlas atlas;
    std::string error;
    REQUIRE(atlas.loadFrom(std::string(APP_SOURCE_DIR) + "/resources/atlas", audit::kScale, error));
    for (const auto skin : {Skin::Dark, Skin::Light, Skin::DriftOS, Skin::Classic, Skin::Noir, Skin::CloudPop})
    {
        CAPTURE(static_cast<int>(skin));
        const auto face = gui::textFace(gui::theme::palette(skin));
        const gui::TextMeasure measure = [&](gui::TextStyleId style, std::string_view text) {
            return atlas.measure(gui::faceTextStyle(face, style), text) / audit::kScale;
        };
        gui::FocusState focus;
        gui::UiContext ctx {gui::theme::palette(skin), measure, 0, focus};
        gui::DrawList dl;
        dl.setTextFace(face);
        const gui::ListRowModel row {.label = "Édition Montréal — External Performance Controller",
                                    .value = "External USB Audio Interface, Channels 15 and 16",
                                    .valueX = 292, .focused = true, .current = true};
        gui::ListRow::draw(dl, ctx, {80, 80, 480, 44}, row);
        int texts = 0;
        for (const auto& c : dl.commands())
        {
            if (c.op != gui::DrawCmd::Op::Text)
                continue;
            const auto text = dl.textOf(c);
            CHECK(text.find("…") != text.npos);
            CHECK(c.textClip.active());
            CHECK(measure(c.style, text) + c.tracking * gui::textGaps(text) <= c.textClip.right - c.textClip.left + 0.01f);
            ++texts;
        }
        CHECK(texts == 2);
        CHECK(audit::pairs(nullptr, atlas, "long list row", dl) == 0);
    }
}

TEST_CASE("snapshot.text: a long encoder value uses the name marquee inside its column", "[snapshot][scroll][strip]")
{
    constexpr auto name = "F03 Vowels A E O U with a long filter name";
    gui::ColumnSpec spec{.label = "Filter"};
    spec.format = [](const void* ctx, float, char* buf, int size) noexcept
    { return std::snprintf(buf, static_cast<std::size_t>(size), "%s", static_cast<const char*>(ctx)); };
    spec.ctx = name;
    gui::ParamColumnModel column{.spec = &spec, .motion = 1};
    gui::FocusState focus;
    const gui::TextMeasure measure = [](gui::TextStyleId, std::string_view text)
    { return 12.0f * static_cast<float>(text.size()); };
    gui::UiContext ctx{gui::theme::palette(gui::theme::Skin::Classic), measure, 0, focus};
    std::uint64_t wake = UINT64_MAX;
    ctx.scrollNames = true;
    ctx.trackTextHoldSteps = 36;
    ctx.trackTextWakeStep = &wake;
    gui::DrawList dl;
    auto value = [&]() -> const gui::DrawCmd&
    {
        dl.clear();
        gui::ParamColumn::draw(dl, ctx, 4, column);
        const auto cmds = dl.commands();
        const auto it = std::find_if(cmds.begin(), cmds.end(), [&](const auto& c)
                                     { return c.op == gui::DrawCmd::Op::Text && dl.textOf(c).starts_with("F0"); });
        REQUIRE(it != cmds.end());
        return *it;
    };

    const auto start = value();
    CHECK(dl.textOf(start) == name); // includes the part past the old formatting buffer
    CHECK(start.marquee);
    CHECK(start.style == gui::TextStyleId::Value);
    CHECK(start.scrollPixels == 0);
    CHECK(wake == 37);
    CHECK(start.textClip.right <= gui::ParamColumn::motionBadge(4, ctx.palette).x);
    ctx.trackTextStep = 46;
    CHECK(value().scrollPixels == 10);

    ctx.trackTextStep = 0;
    ctx.trackTextWakeStep = nullptr; // REDUCE MOTION
    const auto still = value();
    CHECK(dl.textOf(still) == name);
    CHECK(still.scrollPixels == 0);
    CHECK_FALSE(still.marquee);

    ctx.scrollNames = false;
    const auto shortened = value();
    CHECK(dl.textOf(shortened).find("…") != std::string_view::npos);
    CHECK(shortened.align == gui::Align::Centre);

    ctx.scrollNames = true;
    ctx.trackTextWakeStep = &wake;
    wake = UINT64_MAX;
    column.valueText = "F05";
    const auto shortName = value();
    CHECK(dl.textOf(shortName) == "F05");
    CHECK(shortName.align == gui::Align::Centre);
    CHECK_FALSE(shortName.marquee);
    CHECK(wake == UINT64_MAX);
}
