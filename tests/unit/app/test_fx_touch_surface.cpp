// Touch the actual device chain through the panel's 800 x 480 coordinate transform.
#include "app/GuiHost.h"
#include "domain/FxEdits.h"
#include "edit/CommandBus.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/Knobs.h"
#include "gui/core/Touch.h"
#include "gui/render/OffscreenRenderer.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/effects/visuals/VisualDraw.h"
#include "model/Project.h"
#include "platform/shared/display/MemorySurface.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace
{
using base::FxSlot;
using Type = model::EffectType;
using Phase = hal::TouchEvent::Kind;
using Kind = hal::ControlEvent::Kind;
using Key = hal::Control;

constexpr Type stock[] = {Type::Chorus,      Type::Flanger, Type::ParametricEq2, Type::MultiModeFilter,
                          Type::InsertDelay, Type::Reverb,  Type::LoFi,          Type::Distortion,
                          Type::Compressor,  Type::Phaser,  Type::Ducker};

struct Rack
{
    edit::CommandBus bus;
    app::GuiHost host{bus, nullptr, APP_SOURCE_DIR "/resources/atlas"};
    gui::Shell& shell = host.shell();
    gui::DrawList dl;
    double now = 1000;
    int address = 0;

    void draw()
    {
        dl.clear();
        shell.frame(dl, now += 300);
    }
    void open(Type type, FxSlot slot = FxSlot::Fx1)
    {
        address = static_cast<int>(slot);
        REQUIRE(domain::selectFxType(bus, address, 0, 0, type));
        shell.state().rackSlot = slot;
        REQUIRE(shell.open(base::insertFxUnit(slot) >= 0 ? "track.rack" : "mixer.busFx"));
        for (int i = 0; i < 4; ++i)
            draw();
    }
    const auto& model() const { return domain::fxSlotOf(bus.project(), address, 0, 0); }
    const auto& view() const { return shell.viewAs<gui::screens::FxSlotsView>("fx.slots")->slots[address]; }
    double column(int i)
    {
        return static_cast<double>(host.router().values().get(view().columns[i], shell.state().trackScope()));
    }
    void touch(Phase phase, float x, float y)
    {
        const auto px = [](float c) { return static_cast<int>(std::lround(c / gui::touch::kToCanvas)); };
        host.touch({phase, px(x), px(y)}, ++now);
    }
    void drag(float x, float y, float dx, float dy)
    {
        touch(Phase::Down, x, y);
        touch(Phase::Move, x + dx / 2, y + dy / 2);
        draw();
        touch(Phase::Move, x + dx, y + dy);
        touch(Phase::Up, x + dx, y + dy);
        draw();
    }
    gui::RectF graphPoint(std::string_view label) const
    {
        for (const auto& cmd : dl.commands())
            if (cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd) == label && cmd.rect.y > 340 && cmd.rect.y < 608)
                return cmd.rect;
        FAIL("Missing graph point " << label);
        return {};
    }
    bool dials() const
    {
        return std::ranges::any_of(dl.commands(),
                                   [](const auto& c)
                                   {
                                       return c.op == gui::DrawCmd::Op::Fill && c.rect.y >= 376 &&
                                              (c.radius == 26 || c.radius == 39) && c.rect.w == 2 * c.radius &&
                                              c.rect.h == c.rect.w;
                                   });
    }
};
} // namespace

TEST_CASE("STOCK follows the picker on inserts and buses while NEW keeps its rotaries", "[app][fx-touch-surface]")
{
    REQUIRE(std::size(stock) == fx::stockStyleIds().size());
    for (auto type : stock)
    {
        Rack r;
        r.open(type);
        CAPTURE(r.view().effect);
        CHECK(r.view().stock);
        CHECK_FALSE(r.dials());
        const auto before = r.model().params;
        r.drag(250, 456, 0, 0);
        CHECK(r.model().params == before);
        if (type == Type::ParametricEq2 || type == Type::MultiModeFilter)
            r.drag(100, 575, 160, 0); // below the handles, still inside the graph
        else
            r.drag(250, 456, -128, 72);
        if (r.model().params == before)
            r.drag(250, 456, 128, -72);
        CHECK(r.model().params != before);
    }
    Rack other;
    other.open(Type::TapeEcho);
    CHECK_FALSE(other.view().stock);
    CHECK(other.dials());
}

TEST_CASE("STOCK exposes every catalogue parameter and option on each chain", "[app][fx-touch-surface]")
{
    for (const auto slot : {FxSlot::Fx1, FxSlot::Send, FxSlot::Master})
        for (const auto type : stock)
        {
            Rack r;
            const bool insert = base::insertFxUnit(slot) >= 0;
            r.open(! insert && type == Type::InsertDelay ? Type::SendDelay : type, slot);
            const auto view = r.view();
            CAPTURE(view.effect, r.address);
            REQUIRE(view.stock);
            const auto* set = fx::effectParams(view.effect, domain::fxSlotBit(r.address));
            REQUIRE(set);
            auto& values = r.host.router().values();
            const auto scope = r.shell.state().trackScope();
            const auto prefix = std::string(base::effectSlotPrefix(slot)) + "." + std::string(view.effect) + ".";
            for (const auto& parameter : set->params)
            {
                const auto key = prefix + std::string(parameter.key);
                CAPTURE(key);
                const bool shifted = std::ranges::find(view.columns, key) == view.columns.end();
                const auto& page = shifted ? view.shiftColumns : view.columns;
                const auto it = std::ranges::find(page, key);
                REQUIRE(it != page.end());
                const int column = static_cast<int>(it - page.begin());
                if (shifted)
                {
                    r.host.control({Kind::Press, Key::Shift}, ++r.now);
                    r.draw();
                }
                const auto start = values.get(key, scope);
                const float x = 120 + 208 * column;
                r.drag(x, start < 0.5f ? 731 : 680, 0, start < 0.5f ? -70 : 70);
                const auto swiped = values.get(key, scope);
                CHECK(swiped != start);
                const std::int16_t turn = swiped < 0.5f ? 1 : -1;
                r.host.control({Kind::Turn, hal::knob(column + 1), turn}, ++r.now);
                r.draw();
                CHECK(values.get(key, scope) != swiped);
                if (shifted)
                {
                    r.host.control({Kind::Release, Key::Shift}, ++r.now);
                    r.draw();
                }
            }
            // Tap the actual legend, so a missing label or another control covering it fails too.
            const auto tap = [&](std::string_view label)
            {
                CAPTURE(label);
                for (const auto& cmd : r.dl.commands())
                    if (cmd.op == gui::DrawCmd::Op::Text && cmd.rect.y >= 280 && cmd.rect.y < 344 &&
                        r.dl.textOf(cmd) == label)
                    {
                        const auto rect = cmd.rect;
                        r.touch(Phase::Down, rect.x, rect.y);
                        r.touch(Phase::Up, rect.x, rect.y);
                        r.draw();
                        return;
                    }
                FAIL("Missing STOCK option");
            };
            for (const auto& option : set->options)
            {
                const auto key = prefix + std::string(option.key);
                CAPTURE(key);
                const auto it = std::ranges::find(view.options, key, &gui::screens::FxOptionView::key);
                REQUIRE(it != view.options.end());
                CHECK(it->momentary == option.momentary);
                const auto before = values.get(key, scope);
                if (option.enumLabels.empty())
                {
                    tap(option.label);
                    CHECK(values.get(key, scope) != before);
                }
                else if (option.enumLabels.size() <= 4)
                {
                    for (std::size_t i = 0; i < option.enumLabels.size(); ++i)
                    {
                        tap(option.enumLabels[i]);
                        CHECK(values.get(key, scope) == static_cast<float>(i));
                    }
                }
                else
                {
                    tap(view.effect == "eq2" ? (option.key == "type1" ? "B1" : "B2") : option.label);
                    REQUIRE(r.shell.popupOpen());
                    r.shell.back();
                    r.draw();
                    CHECK(values.get(key, scope) == before);
                }
            }
        }
}

TEST_CASE("STOCK reports bypass and zero mix without repeating the device title", "[app][fx-touch-surface]")
{
    Rack r;
    r.open(Type::Chorus);
    const auto shown = [&](std::string_view text)
    {
        return std::ranges::any_of(r.dl.commands(), [&](const auto& c)
        {
            return c.op == gui::DrawCmd::Op::Text && r.dl.textOf(c) == text;
        });
    };
    CHECK(shown("DRY ONLY"));
    REQUIRE(domain::setFxBypass(r.bus, r.address, 0, 0, true));
    r.draw();
    CHECK(shown("BYPASSED"));
    CHECK_FALSE(shown("DRY ONLY"));
    REQUIRE(domain::setFxBypass(r.bus, r.address, 0, 0, false));
    r.drag(1178, 731, 0, -64);
    CHECK_FALSE(shown("DRY ONLY"));
    CHECK_FALSE(shown("BYPASSED"));
}

TEST_CASE("STOCK graph pairs pick up without jumping and undo as a stroke", "[app][fx-touch-surface]")
{
    Rack r;
    r.open(Type::Chorus);
    r.bus.checkpoint();
    const auto start = r.model().params;
    const auto depth = r.bus.history().undoDepth();
    r.drag(480, 478, 4, 3);
    CHECK(r.bus.history().undoDepth() == depth);
    r.drag(480, 478, 160, 54);
    CHECK(r.column(0) > start[0]);
    CHECK(r.column(1) < start[1]);
    CHECK(r.bus.history().undoDepth() == depth + 1);
    REQUIRE(r.bus.undo());
    CHECK(r.model().params == start);
    r.drag(480, 478, 156, 4);
    CHECK(r.column(0) > start[0]);
    CHECK(r.model().params[1] == start[1]);
}

TEST_CASE("STOCK has one readout per control and just two direction indicators", "[app][fx-touch-surface]")
{
    Rack r;
    r.open(Type::Chorus);
    const auto count = [&](std::string_view text)
    {
        return std::ranges::count_if(r.dl.commands(), [&](const auto& c)
        {
            return c.op == gui::DrawCmd::Op::Text && r.dl.textOf(c) == text;
        });
    };
    CHECK(count("RATE") == 1);
    CHECK(count("WIDTH") == 1);
    CHECK(count("X") == 1);
    CHECK(count("Y") == 1);
    CHECK(count("DRAG GRAPH") == 0);
    const auto start = r.model().params;
    r.drag(750, 684, 0, 0); // tapping another caption cannot reassign the graph
    r.drag(450, 520, 110, 4);
    CHECK(r.column(0) > start[0]);
    CHECK(r.model().params[3] == start[3]);
}

TEST_CASE("STOCK alternate views switch in one tap without changing the sound or undo history", "[app][fx-touch-surface]")
{
    for (const auto type : {Type::LoFi, Type::Distortion, Type::Reverb, Type::Compressor, Type::ParametricEq2})
    {
        Rack r;
        r.open(type);
        CAPTURE(r.view().effect);
        const auto params = r.model().params;
        const auto depth = r.bus.history().undoDepth();
        r.drag(285, 334, 12, 145); // starting on a view never leaks through to the plot
        CHECK(r.bus.history().undoDepth() == depth);
        CHECK(r.model().params == params);
        const int x = type == Type::LoFi ? 3 : type == Type::Reverb ? 0 : type == Type::ParametricEq2 ? 4 : 1;
        const double start = r.column(x);
        r.drag(294, 500, start < 0.5 ? 146 : -146, 3);
        CHECK(r.column(x) != Catch::Approx(start));
        CHECK(r.bus.history().undoDepth() == depth + 1);
        const auto after = r.model().params;
        r.drag(120, 282, 0, 0);
        CHECK(r.model().params == after);
        CHECK(r.bus.history().undoDepth() == depth + 1);
    }
}

TEST_CASE("STOCK EQ Q meter follows the band switch and the last grabbed graph point", "[app][fx-touch-surface]")
{
    Rack r;
    r.open(Type::ParametricEq2);
    const auto start = r.model().params;
    const auto q1 = r.column(0), q2 = r.column(3);
    r.drag(460, 308, 3, 64);
    REQUIRE(r.model().params == start);
    r.drag(458, 308, 140, 52);
    CHECK(r.column(0) > q1);
    CHECK(r.column(3) == q2);
    const auto after = r.model().params;
    r.drag(284, 308, 0, 0);
    CHECK(r.model().params == after);
    r.drag(475, 308, 72, -30);
    CHECK(r.column(3) > q2);
    CHECK(r.model().params[2] == after[2]);
    for (const int index : {0, 1, 3, 4})
        CHECK(r.model().params[index] == start[index]);
    REQUIRE(r.bus.undo());
    REQUIRE(r.bus.undo());
    r.draw();
    REQUIRE(r.model().params == start);
    const auto first = r.graphPoint("1");
    r.drag(first.x, first.y, 0, 0);
    r.drag(468, 309, 88, 0);
    CHECK(r.column(0) > q1);
    CHECK(r.column(3) == q2);
}

TEST_CASE("STOCK EQ Q meter edits the selected band's step lock only", "[app][fx-touch-surface]")
{
    Rack r;
    r.open(Type::ParametricEq2);
    r.drag(284, 308, 0, 0);
    const auto start = r.model().params;
    r.host.control({Kind::Press, Key::Step2}, ++r.now);
    r.draw();
    r.drag(453, 307, 181, 67);
    CHECK(r.model().params == start);
    float v = 0;
    auto& values = r.host.router().values();
    const auto scope = r.shell.state().trackScope();
    REQUIRE(values.lockOf(r.view().columns[3], scope, 2, v));
    CHECK(v > 0.5f);
    for (const int column : {0, 1, 2, 4, 5})
        CHECK_FALSE(values.lockOf(r.view().columns[column], scope, 2, v));
}

TEST_CASE("STOCK high-pass EQ uses Q on the open graph and restores gain on a shelf", "[app][fx-touch-surface]")
{
    Rack r;
    r.open(Type::ParametricEq2);
    REQUIRE(domain::setFxOption(r.bus, r.address, 0, 0, "type1", 0));
    r.draw();
    const auto gain = r.column(2), q = r.column(0);
    r.drag(120, 540, 0, q < 0.5 ? -60 : 60);
    CHECK(r.column(0) != Catch::Approx(q));
    CHECK(r.column(2) == gain);
    REQUIRE(domain::setFxOption(r.bus, r.address, 0, 0, "type1", 4));
    r.draw();
    const auto current = r.column(0);
    r.drag(120, 540, 0, -60);
    CHECK(r.column(2) > gain);
    CHECK(r.column(0) == current);
}

TEST_CASE("STOCK pad captures the space freed by both rows", "[app][fx-touch-surface]")
{
    Rack r;
    r.open(Type::LoFi);
    const auto start = r.column(1);
    r.drag(240, 352, -100, 0); // previously inside the switch
    CHECK(r.column(1) < start);
    const auto after = r.column(1);
    r.drag(280, 602, -100, 0); // previously inside the indicator
    CHECK(r.column(1) < after);
}

TEST_CASE("STOCK reverses immediately after dragging past a limit", "[app][fx-touch-surface]")
{
    Rack r;
    r.open(Type::LoFi);
    const auto y = r.column(2);
    r.touch(Phase::Down, 400, 480);
    r.touch(Phase::Move, 800, 483);
    r.draw();
    const auto edge = r.column(1);
    r.touch(Phase::Move, 730, 480);
    r.touch(Phase::Up, 730, 480);
    r.draw();
    CHECK(r.column(1) < edge);
    CHECK(r.column(2) == y);
}

TEST_CASE("STOCK rack sends and master edit only the chosen device", "[app][fx-touch-surface]")
{
    for (auto slot : {FxSlot::Send, FxSlot::Master})
    {
        CAPTURE(static_cast<int>(slot));
        Rack r;
        r.open(Type::SendDelay, slot);
        CHECK(r.view().stock);
        CHECK_FALSE(r.dials());
        const auto start = r.model().params;
        r.host.control({Kind::Press, Key::Step2}, ++r.now);
        r.drag(460, 450, 158, 64);
        REQUIRE(r.model().params == start);
        r.host.control({Kind::Release, Key::Step2}, ++r.now);
        r.drag(460, 450, 158, 64);
        CHECK(r.column(0) > start[0]);
        CHECK(r.column(1) < start[1]);
        const auto echo = r.model().params;
        r.drag(285, 308, 0, 0);
        r.drag(440, 456, -128, 80);
        CHECK(r.column(2) < echo[2]);
        CHECK(r.column(5) < echo[5]);
        REQUIRE(r.bus.undo());
        CHECK(r.model().params == echo);
        CHECK(domain::fxSlotOf(r.bus.project(), 0, 0, 0).type == Type::Off);
    }
}

TEST_CASE("STOCK graph writes both axes to the held steps in one undo", "[app][fx-touch-surface]")
{
    Rack r;
    r.open(Type::Chorus);
    const auto scope = r.shell.state().trackScope();
    const auto start = r.model().params;
    auto& values = r.host.router().values();
    r.host.control({Kind::Press, Key::Step2}, ++r.now);
    r.host.control({Kind::Press, Key::Step4}, ++r.now);
    r.draw();
    r.bus.checkpoint();
    const auto depth = r.bus.history().undoDepth();
    r.drag(480, 460, 144, 65);
    CHECK(r.model().params == start);
    CHECK(r.bus.history().undoDepth() == depth + 1);
    float v = 0;
    for (int i : {0, 1})
    {
        const auto key = r.view().columns[i];
        REQUIRE(values.lockOf(key, scope, 2, v));
        CHECK(v != Catch::Approx(start[i]));
        const auto second = v;
        CHECK_FALSE(values.lockOf(key, scope, 3, v));
        REQUIRE(values.lockOf(key, scope, 4, v));
        CHECK(v == second);
    }
    REQUIRE(r.bus.undo());
    for (int i : {0, 1})
        for (int step : {2, 4})
            CHECK_FALSE(values.lockOf(r.view().columns[i], scope, step, v));
}

TEST_CASE("STOCK graph yields to a conflicting encoder and a changed binding", "[app][fx-touch-surface]")
{
    Rack r;
    r.open(Type::Chorus);
    r.touch(Phase::Down, 480, 460);
    r.touch(Phase::Move, 600, 510);
    r.draw();
    const auto moved = r.model().params;
    SECTION("encoder")
    {
        r.host.control({Kind::Turn, Key::Knob1, 4}, ++r.now);
        CHECK(r.model().params != moved);
    }
    SECTION("popup")
    {
        ++r.shell.state().popupSerial;
    }
    SECTION("change of step selection")
    {
        r.host.control({Kind::Press, Key::Step3}, ++r.now);
    }
    const auto taken = r.model().params;
    r.touch(Phase::Move, 850, 550);
    r.touch(Phase::Up, 850, 550);
    r.draw();
    CHECK(r.model().params == taken);
    float lock = 0;
    CHECK_FALSE(r.host.router().values().lockOf(r.view().columns[0], r.shell.state().trackScope(), 3, lock));
}

TEST_CASE("STOCK Band responds immediately above 50 Hz and either dot slides independently",
          "[app][driftmix][fx-touch-surface]")
{
    Rack r;
    r.open(Type::Distortion);
    r.drag(284, 309, 0, 0);
    const auto start = r.model().params;
    r.drag(258, 372, 40, 85); // Low dot with vertical drift.
    CHECK(r.column(1) > 0.15);
    CHECK(r.column(2) == 1);
    const auto low = r.column(1);
    r.drag(1224, 572, -150, -92); // High dot.
    CHECK(r.column(1) == low);
    CHECK(r.column(2) == Catch::Approx(0.873).margin(0.003));
    REQUIRE(r.bus.undo());
    REQUIRE(r.bus.undo());
    r.draw();
    CHECK(r.model().params == start);
    r.drag(490, 510, 74, -62); // Background right and up narrows the band.
    CHECK(r.column(1) > 0.2);
    CHECK(r.column(2) < 0.85);
    r.drag(600, 420, -130, 92);
    CHECK(r.model().params == start);
}

TEST_CASE("STOCK timing pickup preserves every attack and release step", "[app][driftmix][fx-touch-surface]")
{
    using gui::screens::fxvis::TimingPoints;
    for (bool release : {false, true})
    {
        const int steps = release ? 3990 : 1018;
        const float count = static_cast<float>(steps);
        float last = -1;
        for (int i = 0; i <= steps; ++i)
        {
            const float pos = TimingPoints::position(static_cast<float>(i) / count, release);
            REQUIRE(pos > last);
            REQUIRE(std::lround(TimingPoints::value(pos, release) * count) == i);
            last = pos;
        }
        CHECK(last == 1);
    }
}

TEST_CASE("STOCK compressor leaves most of each timing gesture for up to 400 ms",
          "[app][driftmix][fx-touch-surface]")
{
    Rack r;
    r.open(Type::Compressor);
    r.drag(284, 309, 0, 0);
    const auto a = r.graphPoint("A"), release = r.graphPoint("R");
    r.drag(260, 578, 848, -211);
    CHECK(r.column(1) * 1018 - 18 == Catch::Approx(400).margin(3));
    CHECK(r.column(2) * 3990 + 10 == Catch::Approx(400).margin(4));
    CHECK(r.graphPoint("A").x - a.x > 360);
    CHECK(r.graphPoint("R").x - release.x > 380);
    r.drag(440, 536, 320, -110);
    CHECK(r.column(1) == 1);
    CHECK(r.column(2) == 1);
    r.drag(1100, 352, -1060, 264); // Clear of R even at its maximum.
    CHECK(r.column(1) == 0);
    CHECK(r.column(2) == 0);
}

TEST_CASE("STOCK compressor timing lets either handle move sideways without editing the other",
          "[app][fx-touch-surface]")
{
    for (const int column : {1, 2})
    {
        Rack r;
        r.open(Type::Compressor);
        r.drag(284, 309, 0, 0);
        const auto handle = [&] { return r.graphPoint(column == 1 ? "A" : "R"); };
        const auto start = r.model().params;
        const double before[] = {r.column(0), r.column(1), r.column(2), r.column(3), r.column(4), r.column(5)};
        const auto point = handle();
        r.drag(point.x, point.y, 2, column == 1 ? -90 : 90);
        CHECK(r.model().params == start);
        r.bus.checkpoint();
        const auto depth = r.bus.history().undoDepth();
        r.drag(point.x, point.y, 124, column == 1 ? -75 : 75);
        CHECK(r.column(column) > before[column]);
        for (int i = 0; i < 6; ++i)
            if (i != column)
                CHECK(r.column(i) == before[i]);
        CHECK(handle().x - point.x == Catch::Approx(116).margin(5));
        CHECK(r.bus.history().undoDepth() == depth + 1);
        REQUIRE(r.bus.undo());
        r.draw();
        REQUIRE(r.model().params == start);
        // Nine panel pixels include five of pickup slop. The shortest times must already respond.
        r.drag(point.x, point.y, 14.4f, 0);
        CHECK(r.column(column) > before[column]);
        CHECK(handle().x - point.x == Catch::Approx(6.4).margin(4));
    }
}

TEST_CASE("STOCK compressor timing sweeps both times off the points and locks release independently",
          "[app][fx-touch-surface]")
{
    Rack r;
    r.open(Type::Compressor);
    r.drag(284, 309, 0, 0);
    const auto start = r.model().params;
    r.drag(568, 505, 210, -84);
    CHECK(r.column(1) > 0);
    CHECK(r.column(2) > 0);
    REQUIRE(r.bus.undo());
    r.draw();
    REQUIRE(r.model().params == start);
    r.host.control({Kind::Press, Key::Step2}, ++r.now);
    r.draw();
    const auto release = r.graphPoint("R");
    r.drag(release.x, release.y, 130, 82);
    CHECK(r.model().params == start);
    float value = 0;
    auto& values = r.host.router().values();
    const auto scope = r.shell.state().trackScope();
    REQUIRE(values.lockOf(r.view().columns[2], scope, 2, value));
    CHECK(value > 0);
    CHECK_FALSE(values.lockOf(r.view().columns[1], scope, 2, value));
}

TEST_CASE("STOCK crush edits rate and bit depth independently when starting on the wave",
          "[app][fx-touch-surface]")
{
    Rack r;
    r.open(Type::LoFi);
    const auto start = r.model().params;
    r.drag(850, 428, -312, 2);
    CHECK(r.column(1) < 1);
    CHECK(r.column(2) == 1);
    const auto rate = r.column(1);
    r.drag(648, 400, 1, 155);
    CHECK(r.column(1) == rate);
    CHECK(r.column(2) < 0.5);
    REQUIRE(r.bus.undo());
    CHECK(r.column(1) == rate);
    CHECK(r.column(2) == 1);
    REQUIRE(r.bus.undo());
    CHECK(r.model().params == start);
}

TEST_CASE("STOCK compressor moves ratio horizontally and threshold vertically", "[app][fx-touch-surface]")
{
    Rack r;
    r.open(Type::Compressor);
    const auto ratio = r.column(0), threshold = r.column(3);
    r.drag(380, 440, 140, 0);
    CHECK(r.column(0) > ratio);
    CHECK(r.column(3) == threshold);
    const auto after = r.column(0);
    r.drag(400, 440, 0, 70);
    CHECK(r.column(0) == after);
    CHECK(r.column(3) < threshold);
}

TEST_CASE("STOCK compressor spreads common ratios and picks up the fast end without a jump", "[app][fx-touch-surface]")
{
    Rack r;
    r.open(Type::Compressor);
    const auto ratio = [&] { return 1 + 29 * r.column(0); };
    const auto threshold = r.column(3);
    REQUIRE(ratio() == Catch::Approx(1));
    r.touch(Phase::Down, 80, 480);
    r.touch(Phase::Move, 211, 480); // 77 display pixels beyond the dead zone.
    r.draw();
    CHECK(ratio() == Catch::Approx(2).margin(0.05));
    r.touch(Phase::Move, 702, 480);
    r.touch(Phase::Up, 702, 480);
    r.draw();
    CHECK(ratio() == Catch::Approx(6).margin(0.05));
    r.drag(480, 480, 110, 0);
    const auto higher = ratio();
    CHECK(higher > 6);
    CHECK(higher < 10);
    r.drag(590, 480, -110, 0);
    CHECK(ratio() == Catch::Approx(6).margin(0.1));
    r.touch(Phase::Down, 120, 480);
    r.touch(Phase::Move, 1100, 480);
    r.draw();
    CHECK(ratio() == Catch::Approx(30));
    r.touch(Phase::Move, 1092, 480);
    r.touch(Phase::Up, 1092, 480);
    r.draw();
    CHECK(ratio() < 30);
    CHECK(r.column(3) == threshold);
}

TEST_CASE("STOCK ducker bends each slope independently on a vertical drag", "[app][fx-touch-surface]")
{
    for (const int column : {1, 3})
    {
        Rack r;
        r.open(Type::Ducker);
        const auto start = r.model().params;
        const float x = column == 1 ? 338 : 508;
        r.drag(x, 476, 90, 2); // moving horizontally on a bend must never edit time
        CHECK(r.model().params == start);
        r.bus.checkpoint();
        const auto depth = r.bus.history().undoDepth();
        r.drag(x, 476, 92, column == 1 ? -50 : 50);
        CAPTURE(column);
        CHECK(r.column(column) > 0.5);
        for (int i : {0, 1, 2, 3, 5})
            if (i != column)
                CHECK(r.column(i) == start[i]);
        CHECK(r.bus.history().undoDepth() == depth + 1);
        REQUIRE(r.bus.undo());
        CHECK(r.model().params == start);
    }
}

TEST_CASE("STOCK ducker curve handles stay distinct at zero depth and lock only their own column",
          "[app][fx-touch-surface]")
{
    Rack r;
    r.open(Type::Ducker);
    r.drag(880, 570, 0, -250);
    REQUIRE(r.column(5) == 0);
    const auto start = r.model().params;
    const auto scope = r.shell.state().trackScope();
    auto& values = r.host.router().values();
    r.host.control({Kind::Press, Key::Step2}, ++r.now);
    r.host.control({Kind::Press, Key::Step4}, ++r.now);
    r.draw();
    r.drag(508, 365, -75, 48);
    CHECK(r.model().params == start);
    float v = 0;
    for (int step : {2, 4})
    {
        REQUIRE(values.lockOf(r.view().columns[3], scope, step, v));
        CHECK(v > 0.5f);
        for (int i : {0, 1, 2, 5})
            CHECK_FALSE(values.lockOf(r.view().columns[i], scope, step, v));
    }
}

TEST_CASE("STOCK ducker selects either endpoint and moves depth down the graph", "[app][fx-touch-surface]")
{
    Rack r;
    r.open(Type::Ducker);
    const auto handle = [&](std::string_view name)
    {
        for (const auto& cmd : r.dl.commands())
            if (cmd.op == gui::DrawCmd::Op::Text && r.dl.textOf(cmd) == name && cmd.rect.x > 240)
                return cmd.rect;
        FAIL("Ducker handle missing");
        return gui::RectF{};
    };
    const auto a = handle("A");
    const auto attack = r.column(0), release = r.column(2);
    r.drag(a.x, a.y, attack > 0.5 ? -78 : 78, 0);
    CHECK(r.column(0) != attack);
    CHECK(r.column(2) == release);
    const auto after = r.column(0);
    const auto b = handle("R");
    r.drag(b.x, b.y, release > 0.5 ? -88 : 88, 0);
    CHECK(r.column(0) == after);
    CHECK(r.column(2) != release);
    r.drag(800, 450, 0, -70);
    const auto less = r.column(5);
    r.drag(800, 450, 0, 70);
    CHECK(r.column(5) > less);
}

TEST_CASE("STOCK compressor follows the SHIFT encoder assignment and drops stale strokes", "[app][fx-touch-surface]")
{
    Rack r;
    r.open(Type::Compressor);
    const auto start = r.model().params;
    r.host.control({Kind::Press, Key::Shift}, ++r.now);
    r.draw();
    const auto key = r.view().shiftColumns[0];
    REQUIRE_FALSE(key.empty());
    r.touch(Phase::Down, 480, 460);
    r.touch(Phase::Move, 650, 460);
    r.draw();
    const auto shifted = r.host.router().values().get(key, r.shell.state().trackScope());
    CHECK(shifted > 0);
    CHECK(r.model().params == start);
    r.host.control({Kind::Release, Key::Shift}, ++r.now);
    r.touch(Phase::Move, 360, 380);
    r.touch(Phase::Up, 360, 380);
    CHECK(r.model().params == start);
    CHECK(r.host.router().values().get(key, r.shell.state().trackScope()) == shifted);
}

TEST_CASE("STOCK vertical swipes preserve the axes and the strip's SHIFT reset", "[app][fx-touch-surface]")
{
    Rack r;
    r.open(Type::Chorus);
    const auto before = r.model().params;
    r.drag(1178, 731, 0, -64);
    CHECK(r.column(5) > 0);
    r.host.control({Kind::Press, Key::Shift}, ++r.now);
    r.drag(1160, 710, 0, 0);
    r.host.control({Kind::Release, Key::Shift}, ++r.now);
    CHECK(r.model().params == before);
    r.drag(480, 460, 155, 0);
    CHECK(r.column(0) > before[0]);
    CHECK(r.column(3) == Catch::Approx(before[3]));
}

TEST_CASE("STOCK delay Tone separates the cutoff point, mix bars and two-axis background",
          "[app][fx-touch-surface]")
{
    Rack r;
    r.open(Type::InsertDelay);
    const auto start = r.model().params;
    r.drag(285, 308, 0, 0);
    REQUIRE(r.model().params == start);
    const auto marker = [&]
    {
        for (const auto& cmd : r.dl.commands())
            if (cmd.op == gui::DrawCmd::Op::Fill && cmd.radius == 15 && cmd.rect.w == 30 &&
                cmd.rect.y > 344 && cmd.rect.y < 608)
                return cmd.rect.x + 15;
        FAIL("Missing cutoff point");
        return 0.0f;
    };
    const auto x = marker();
    r.drag(x, 405, 0, -46);
    CHECK(r.model().params == start);
    r.drag(x, 405, -280, -46);
    CHECK(r.column(2) < start[2]);
    CHECK(r.column(5) == start[5]);
    CHECK(marker() == Catch::Approx(x - 272).margin(12));
    const auto high = r.column(2);
    r.drag(1174, 565, -285, -110);
    CHECK(r.column(5) > start[5]);
    CHECK(r.column(2) == high);
    const auto mix = r.column(5);
    r.drag(350, 530, -128, -64);
    CHECK(r.column(2) < high);
    CHECK(r.column(5) > mix);
    CHECK(r.model().params[0] == start[0]);
    CHECK(r.model().params[1] == start[1]);
    REQUIRE(r.bus.undo());
    CHECK(r.column(5) == mix);
    CHECK(r.column(2) == high);
    REQUIRE(r.bus.undo());
    REQUIRE(r.bus.undo());
    CHECK(r.model().params == start);
}

TEST_CASE("STOCK synced delay follows the division grid and isolates the other axes", "[app][fx-touch-surface]")
{
    Rack r;
    r.open(Type::InsertDelay);
    REQUIRE(domain::setFxOption(r.bus, r.address, 0, 0, "sync", 1));
    r.draw();
    const auto time = r.view().columns[0];
    REQUIRE(time.ends_with(".div"));
    const auto* spec = r.host.router().values().spec(time);
    REQUIRE(spec);
    const auto start = r.model().params;
    r.drag(480, 460, start[0] < 0.5 ? 204 : -204, 3);
    const auto grid = r.column(0) / static_cast<double>(spec->fineStep);
    CHECK(grid == Catch::Approx(std::round(grid)).margin(0.0001));
    CHECK(r.column(0) != Catch::Approx(start[0]));
    CHECK(r.model().params[1] == start[1]);
    const auto after = r.model().params;
    r.drag(285, 308, 0, 0); // TONE keeps HI CUT and MIX on the pad across SYNC changes.
    REQUIRE(domain::setFxOption(r.bus, r.address, 0, 0, "sync", 0));
    r.draw();
    REQUIRE(domain::setFxOption(r.bus, r.address, 0, 0, "sync", 1));
    r.draw();
    const auto synced = r.model().params;
    r.drag(480, 460, -155, -50);
    CHECK(r.column(2) < after[2]);
    CHECK(r.column(5) > after[5]);
    CHECK(r.model().params[0] == synced[0]);
    CHECK(r.model().params[1] == synced[1]);
}

TEST_CASE("STOCK touch review at panel resolution", "[.][touch-gallery]")
{
    gui::render::OffscreenRenderer renderer;
    std::string error;
    REQUIRE(renderer.open(800, 480, APP_SOURCE_DIR "/resources/atlas", error));
    renderer.setDamageTracking(false);
    for (auto type : stock)
    {
        Rack r;
        platform::shared::MemorySurface surface({800, 480});
        r.host.router().values().set("ui.theme", 0, 2);
        r.shell.state().skin = gui::theme::Skin::DriftOS;
        REQUIRE(r.host.frame(surface, r.now));
        r.open(type);
        const auto capture = [&](const char* suffix)
        {
            const auto pixels = renderer.draw(r.dl);
            REQUIRE(pixels.size() == 800 * 480);
            const auto name = std::string(APP_ARTIFACT_DIR "/stock-") + std::string(r.view().effect) + suffix + ".ppm";
            auto* file = std::fopen(name.c_str(), "wb");
            REQUIRE(file);
            std::fprintf(file, "P6\n800 480\n255\n");
            for (auto pixel : pixels)
            {
                const unsigned char rgb[]{static_cast<unsigned char>(pixel >> 16),
                                          static_cast<unsigned char>(pixel >> 8), static_cast<unsigned char>(pixel)};
                std::fwrite(rgb, 1, 3, file);
            }
            REQUIRE(std::fclose(file) == 0);
        };
        capture("");
        const bool horizontal = type == Type::ParametricEq2 || type == Type::MultiModeFilter;
        const bool left = type == Type::LoFi;
        const bool up = type == Type::Reverb;
        const auto y = horizontal ? 578.f : 448.f;
        r.touch(Phase::Down, 258, y);
        r.touch(Phase::Move, left ? 100 : 436, y + (horizontal ? 0 : up ? -60 : 74));
        r.draw();
        capture("-drag");
    }
}
