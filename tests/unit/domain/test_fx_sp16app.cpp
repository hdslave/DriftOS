// domain/FxEdits for the effects from tristantinus's SP-16 APP: SELECT FX offers them on FX1 / FX2 only (SEND and
// MASTER refuse them), a new slot takes the knob set's defaults, TAPE ECHO starts with SYNC on and TIME on the SYNC
// grid (1/8D, the original's default; an effect whose SYNC starts off keeps its free default), and TRANSIENT's CLIP
// is the model's type1, kept with the slot and undoable.
#include "domain/FxEdits.h"

#include "edit/CommandBus.h"
#include "fx/Knobs.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <string>

TEST_CASE("domain: the SP-16 APP effects on FX1 and FX2, never on SEND or MASTER", "[domain][fx]")
{
    for (auto t : {model::EffectType::RingMod, model::EffectType::Tremolo, model::EffectType::AutoPan,
                   model::EffectType::AutoWah, model::EffectType::Limiter, model::EffectType::ChannelEq,
                   model::EffectType::Transient, model::EffectType::TapeEcho})
    {
        INFO("type " << static_cast<int>(t));
        CHECK(domain::fxTypeAllowed(0, t));
        CHECK(domain::fxTypeAllowed(1, t));
        CHECK_FALSE(domain::fxTypeAllowed(2, t));
        CHECK_FALSE(domain::fxTypeAllowed(3, t));
        edit::CommandBus bus;
        CHECK(domain::selectFxType(bus, 1, 0, 3, t));
        CHECK(domain::fxSlotOf(bus.project(), 1, 0, 3).type == t);
        CHECK_FALSE(domain::selectFxType(bus, 2, 0, 3, t));
        CHECK(domain::fxSlotOf(bus.project(), 2, 0, 3).type == model::EffectType::Off);
    }
}

TEST_CASE("domain: a new TAPE ECHO starts synced at 1/8D; a free-running effect keeps its free default", "[domain][fx]")
{
    const auto te = domain::withFxType({}, model::EffectType::TapeEcho, 0, 0);
    REQUIRE(te.type == model::EffectType::TapeEcho);
    CHECK(te.sync);
    const fx::Grid sync = fx::syncGrid(fx::Family::TapeEcho);
    CHECK(fx::stepIndex(static_cast<float>(te.params[0]), sync) == 7); // 1/8D of 1/32 … 1BAR
    char text[16];
    fx::format(fx::Family::TapeEcho, static_cast<float>(te.params[0]), true, text, sizeof text);
    CHECK(std::string(text) == "1/8D");
    CHECK(te.params[1] == Catch::Approx(0.4)); // FEEDBACK 40
    CHECK(te.params[5] == Catch::Approx(0.3)); // MIX 30 %
    // TREMOLO's SYNC starts off: RATE is the free default (1.82 Hz), not converted
    const auto tr = domain::withFxType({}, model::EffectType::Tremolo, 1, 0);
    CHECK_FALSE(tr.sync);
    CHECK(tr.params[0] == Catch::Approx(0.6));
    // and switching SYNC off brings TAPE ECHO's TIME back to the free grid (FX-073)
    edit::CommandBus bus;
    REQUIRE(domain::selectFxType(bus, 0, 0, 0, model::EffectType::TapeEcho));
    REQUIRE(domain::setFxOption(bus, 0, 0, 0, "sync", 0));
    const auto& free = domain::fxSlotOf(bus.project(), 0, 0, 0);
    CHECK_FALSE(free.sync);
    fx::format(fx::Family::TapeEcho, static_cast<float>(free.params[0]), false, text, sizeof text);
    CHECK(std::string(text) == "381 ms"); // 1/8D (375 ms at 120 BPM) on the nearest free step: the free default
}

TEST_CASE("domain: TRANSIENT's CLIP is the model's type1", "[domain][fx]")
{
    edit::CommandBus bus;
    REQUIRE(domain::selectFxType(bus, 0, 0, 2, model::EffectType::Transient));
    const auto& s = domain::fxSlotOf(bus.project(), 0, 0, 2);
    CHECK(s.type1 == 0); // CLIP off by default
    REQUIRE(domain::setFxOption(bus, 0, 0, 2, "type1", 1));
    CHECK(s.type1 == 1);
    CHECK(domain::fxOptionValue(s, "type1") == 1);
    REQUIRE(bus.undo());
    CHECK(s.type1 == 0);
}
