#include "snapshot/Fixture.h"
#include "gui/render/GlesRenderer.h"
#include "unit/gui/FakeGles.h"
#include "unit/gui/RenderFixtures.h"

#include <catch_amalgamated.hpp>

#include <vector>

namespace
{
using gui::theme::Skin;
using gui::TextStyleId;

void advance(snapshot::ShellFixture& fx, double ms)
{
    fx.now += ms;
    fx.dl.clear();
    fx.shell->frame(fx.dl, fx.now);
}

bool entering(const gui::DrawList& dl, TextStyleId style, std::string_view value)
{
    return std::any_of(dl.commands().begin(), dl.commands().end(), [&](const gui::DrawCmd& c)
                       { return c.op == gui::DrawCmd::Op::Text && c.style == style && dl.textOf(c) == value &&
                                (c.argb >> 24) < 255; });
}
} // namespace

TEST_CASE("NOIR numbers: the header and encoder strip settle and forget hidden values", "[snapshot][theme][noir]")
{
    snapshot::ShellFixture fx;
    auto& shell = *fx.shell;
    auto& state = shell.state();
    state.skin = GENERATE(Skin::Noir, Skin::Classic, Skin::Dark, Skin::Light, Skin::DriftOS);
    const bool noir = state.skin == Skin::Noir;
    fx.settle();
    CHECK_FALSE(shell.contextBar().dirty(fx.now));
    CHECK_FALSE(shell.strip().dirty(fx.now));

    state.bpm.set("121.0");
    fx.values.set("track.volume", state.trackScope(), 101);
    advance(fx, 10);
    CHECK(shell.contextBar().dirty(fx.now) == noir);
    CHECK(shell.strip().dirty(fx.now) == noir);
    CHECK(entering(fx.dl, TextStyleId::NoirValue, "1") == noir);
    if (noir)
        CHECK(shell.dirty(fx.now + 1000)); // even after a stall, draw the last frame at full opacity
    advance(fx, gui::tokens::motionBaseMs);
    CHECK_FALSE(shell.contextBar().dirty(fx.now));
    CHECK_FALSE(shell.strip().dirty(fx.now));

    state.playing = true;
    advance(fx, 10);
    state.position.set("001:01:02");
    advance(fx, 10);
    CHECK(shell.contextBar().dirty(fx.now) == noir);
    advance(fx, gui::tokens::motionFastMs);
    CHECK_FALSE(shell.contextBar().dirty(fx.now));

    state.pattern = 2;
    fx.values.set("track.volume", state.trackScope(), 102);
    advance(fx, 10);
    CHECK(shell.contextBar().dirty(fx.now) == noir);
    CHECK(shell.strip().dirty(fx.now) == noir);
    shell.selectTrack(2);
    advance(fx, 10);
    CHECK_FALSE(shell.strip().dirty(fx.now));
    state.reduceMotion = true;
    state.pattern = 3;
    fx.values.set("track.volume", state.trackScope(), 104);
    advance(fx, 10);
    CHECK_FALSE(shell.contextBar().dirty(fx.now));
    CHECK_FALSE(shell.strip().dirty(fx.now));
    state.reduceMotion = false;
    advance(fx, 10);
    CHECK_FALSE(shell.contextBar().dirty(fx.now));
    CHECK_FALSE(shell.strip().dirty(fx.now));
}

TEST_CASE("NOIR numbers: BPM tenths and swing occupy the foreground during editing", "[snapshot][theme][noir]")
{
    snapshot::ShellFixture fx;
    auto& state = fx.shell->state();
    state.skin = Skin::Noir;
    REQUIRE(fx.shell->open("bpmQuantize"));
    fx.settle();
    fx.values.set("project.tempo", 0, 121.5f);
    fx.values.set("project.swing", 0, 6);
    advance(fx, 10);
    CHECK(entering(fx.dl, TextStyleId::NoirDisplay, "1"));
    CHECK(entering(fx.dl, TextStyleId::NoirValueL, "5"));
    CHECK(entering(fx.dl, TextStyleId::NoirDisplay, "6"));
    CHECK_FALSE(fx.shell->contextBar().dirty(fx.now));
    CHECK_FALSE(fx.shell->strip().dirty(fx.now));
    state.reduceMotion = true;
    advance(fx, 10);
    CHECK_FALSE(entering(fx.dl, TextStyleId::NoirDisplay, "6"));
    CHECK_FALSE(entering(fx.dl, TextStyleId::NoirValueL, "5"));
}

TEST_CASE("NOIR numbers: a burst shares one glide and only new digits move", "[snapshot][theme][noir]")
{
    for (const float scale : gui::GlyphAtlas::kScales)
    {
        CAPTURE(scale);
        const auto& atlas = rendertest::atlas(scale);
        const auto face = gui::TextFace::Noir;
        const gui::TextMeasure measure = [&](TextStyleId style, std::string_view text)
        { return atlas.measure(gui::faceTextStyle(face, style), text) / scale; };
        gui::FocusState focus;
        gui::UiContext ctx{gui::tokens::noir, measure, 0, focus};
        gui::noir::Number number;
        gui::DrawList dl;
        dl.setTextFace(face);
        const auto draw = [&](double ms, std::string_view value)
        {
            ctx.nowMs = ms;
            dl.clear();
            number.centred(dl, ctx, 204.5f, gui::CapMid{100}, TextStyleId::Value, ctx.palette.text1, value, true);
            return dl.commands();
        };
        // Compare actual atlas positions when the value is split and when it returns to a single text run.
        const auto pixels = [&]
        {
            std::vector<int> out;
            for (const auto& c : dl.commands())
            {
                const auto text = dl.textOf(c);
                const float centre = c.align == gui::Align::Centre ? atlas.measure(c.style, text) / 2 : 0;
                const float pen = c.rect.x * scale - centre;
                atlas.layout(c.style, text, pen, 0, [&](const auto&, int x) { out.push_back(x); });
            }
            return out;
        };
        REQUIRE(draw(0, "120.0").size() == 1);
        const auto start = draw(10, "121.0");
        REQUIRE(start.size() == 3);
        CHECK(dl.textOf(start[0]) == "12");
        CHECK(dl.textOf(start[1]) == "1");
        CHECK(dl.textOf(start[2]) == ".0");
        const auto baseline = start[0].rect.y;
        const auto first = start[1];
        CHECK(start[2].rect.y == baseline);
        CHECK(first.rect.y > baseline);
        CHECK(first.argb < ctx.palette.text1);
        const auto next = draw(60, "122.0");
        REQUIRE(next.size() == 3);
        CHECK(dl.textOf(next[1]) == "2");
        CHECK(next[1].rect.y < first.rect.y);
        CHECK(next[1].argb > first.argb);
        const auto x = pixels();
        REQUIRE(draw(10 + gui::tokens::motionBaseMs, "122.0").size() == 1);
        CHECK(x == pixels());
        CHECK_FALSE(number.dirty());

        const auto down = draw(300, "121.0");
        REQUIRE(down.size() == 3);
        CHECK(down[1].rect.y < baseline);
        CHECK(draw(320, "OFF").size() == 1);
        CHECK_FALSE(number.dirty());
        CHECK(draw(330, "1/16").size() == 1);
        const auto division = draw(340, "1/8");
        REQUIRE(division.size() == 2);
        CHECK(dl.textOf(division[0]) == "1/");
        CHECK(dl.textOf(division[1]) == "8");

        // A new field must not inherit the timing of the value that previously occupied it.
        number.reset();
        REQUIRE(draw(500, "10").size() == 1);
        const auto firstEntry = draw(510, "11");
        REQUIRE(firstEntry.size() == 2);
        const auto firstY = firstEntry[1].rect.y;
        number.reset();
        REQUIRE(draw(520, "20").size() == 1);
        const auto newEntry = draw(530, "21");
        REQUIRE(newEntry.size() == 2);
        CHECK(newEntry[1].rect.y == firstY);
        CHECK(number.dirty());
    }
}

TEST_CASE("NOIR numbers: a moving readout costs the same glyphs and batches as the settled value",
          "[snapshot][theme][noir][gles-uploads]")
{
    snapshot::ShellFixture fx;
    auto& state = fx.shell->state();
    state.skin = Skin::Noir;
    fakegles::Surface surface({800, 480});
    std::string error;
    auto renderer = gui::makeGlesRenderer(surface, rendertest::atlas(0.625f), error);
    INFO(error);
    REQUIRE(renderer);
    renderer->setDamageTracking(false);
    gui::FrameTiming warm;
    REQUIRE(renderer->render(fx.settle(), warm));

    const auto render = [&](double ms)
    {
        advance(fx, ms);
        fakegles::record().reset();
        gui::FrameTiming timing;
        REQUIRE(renderer->render(fx.dl, timing));
        CHECK(timing.textureBytes == 0);
        CHECK(fakegles::record().texturesMade == 0);
        return std::pair{timing.vertexBytes, fakegles::record().imageAtDraw.size()};
    };
    state.bpm.set("121.0");
    fx.values.set("track.volume", state.trackScope(), 101);
    const auto changing = render(10);
    REQUIRE(fx.shell->contextBar().dirty(fx.now));
    REQUIRE(fx.shell->strip().dirty(fx.now));
    const auto settled = render(gui::tokens::motionBaseMs);
    CHECK(changing == settled);
}
