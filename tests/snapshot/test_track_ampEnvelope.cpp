// AMP ENVELOPE on the default sample track. ENV DEST starts at NONE.
#include "snapshot/Screens.h"

#include "gui/core/Touch.h"

TEST_CASE("snapshot.track_ampEnvelope: the default envelope and its destination", "[snapshot][envmod]")
{
    snapshot::ShellFixture fx;
    snapshot::checkScreen(fx, "track.ampEnvelope", "track_ampEnvelope");
    const auto& knob = fx.shell->strip().model().columns.back();
    REQUIRE(knob.spec != nullptr);
    CHECK(knob.spec->label == "ENV DEST");
    CHECK(knob.valueText == "NONE");
    CHECK(fx.shell->current().rail.front().label == "ENV DEST");
}

TEST_CASE("AMP ENVELOPE SHIFT turns decay and sustain on the selected track", "[snapshot][ampenv]")
{
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("track.ampEnvelope"));
    fx.settle();
    using Kind = hal::ControlEvent::Kind;
    fx.shell->dispatch({.kind = Kind::Press, .control = hal::Control::Shift}, fx.now);
    fx.shell->dispatch({.kind = Kind::Turn, .control = hal::Control::Knob3, .value = 5}, fx.now);
    fx.shell->dispatch({.kind = Kind::Turn, .control = hal::Control::Knob4, .value = 40}, fx.now);
    const auto scope = fx.shell->state().trackScope();
    CHECK(fx.values.get("env.decay", scope) == 5.0f);
    CHECK(fx.values.get("env.sustain", scope) == 40.0f);
}

TEST_CASE("AMP SHIFT drags the modulation attack and cancels a drag on page or scene change", "[snapshot][envmod]")
{
    snapshot::ShellFixture fx(false);
    REQUIRE(fx.shell->open("track.ampEnvelope"));
    using Kind = hal::ControlEvent::Kind;
    const auto scope = fx.shell->state().trackScope();
    const auto touch = [&](std::int16_t kind, int x) {
        hal::ControlEvent e;
        e.kind = Kind::Touch;
        e.control = hal::Control::Screen;
        e.x = static_cast<std::int16_t>(x / gui::touch::kToCanvas);
        e.y = 126;
        e.value = kind;
        fx.shell->dispatch(e, fx.now);
    };
    fx.shell->dispatch({.kind = Kind::Press, .control = hal::Control::Shift}, fx.now);
    fx.settle();
    CHECK(fx.shell->strip().model().tab == "MOD ENVELOPE");

    // A scene switch during a drag must not write to the same pad in the next scene.
    touch(gui::touch::kDown, 272);
    fx.shell->state().scene = 2;
    touch(gui::touch::kDrag, 480);
    touch(gui::touch::kUp, 480);
    CHECK(fx.values.get("lfo.envelopeAttack", fx.shell->state().trackScope()) == 0);
    fx.shell->state().scene = 1;
    fx.settle();

    touch(gui::touch::kDown, 272);
    touch(gui::touch::kDrag, 480);
    const auto attack = fx.values.get("lfo.envelopeAttack", scope);
    CHECK(attack > 0);
    fx.shell->dispatch({.kind = Kind::Release, .control = hal::Control::Shift}, fx.now);
    touch(gui::touch::kDrag, 800);
    touch(gui::touch::kUp, 800);
    CHECK(fx.values.get("env.attack", scope) == 0);
    CHECK(fx.values.get("env.velocity", scope) == 127);
    CHECK(fx.values.get("lfo.envelopeAttack", scope) == attack);

    fx.shell->dispatch({.kind = Kind::Press, .control = hal::Control::Shift}, fx.now);
    fx.shell->dispatch({.kind = Kind::Turn, .control = hal::Control::Knob5, .value = -64}, fx.now);
    fx.settle();
    CHECK(fx.shell->strip().model().tab == "AMP FOLLOW");
    CHECK(fx.shell->strip().model().columns[0].inactive);
    touch(gui::touch::kDown, 272);
    touch(gui::touch::kDrag, 480);
    touch(gui::touch::kUp, 480);
    CHECK(fx.values.get("env.attack", scope) == 0);
    CHECK(fx.values.get("lfo.envelopeAttack", scope) == attack);
}
