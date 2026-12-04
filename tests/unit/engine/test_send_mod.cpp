// SEND AMOUNT as a modulation destination reaches the send bus (the send hint, domain/SendHint.h, assumes it): the
// engine's track sink hands an LFO / ENV / AT offset or a touch strip USER value to the mixer, whose strip applies it
// on the stored (or locked) SEND, clamped to 0–127, and ramps the send tap to it. The stored value never changes.
#include "NoteRig.h"

#include "dsp/GainLaw.h"
#include "engine/BlockBuffers.h"
#include "engine/mod/LfoStage.h"
#include "engine/mod/ModMatrix.h"

#include <catch_amalgamated.hpp>

#include <memory>

using engine::mod::ModValue;
using params::ParamId;

TEST_CASE("mod.sink: SEND AMOUNT modulation reaches the send bus", "[mod][send]")
{
    auto rig = notetest::makeRig();
    engine::mod::TrackModSink sink;
    sink.attach(&rig->sources, &rig->mixer);
    constexpr int track = 1;
    auto strip = rig->mixer.strip(0, track);
    strip.send = 40;
    rig->mixer.setStrip(0, track, strip, 0);

    auto b = std::make_unique<engine::BlockBuffers>(); // ~10 KB: not on the stack
    const engine::mix::Hooks hooks {};
    // The send bus's last frame after two blocks of DC 1.0 on the track (the 100-sample send ramp has settled).
    const auto sendLevel = [&] {
        for (int n = 0; n < 2; ++n)
        {
            b->activeTracks = 1u << track;
            auto& in = b->track[static_cast<std::size_t>(track)];
            for (int i = 0; i < engine::kBlockFrames; ++i)
                in.l[i] = in.r[i] = 1.0f;
            rig->mixer.process(*b, hooks);
        }
        return rig->mixer.sendBusUsed() ? b->sendBus.l[engine::kBlockFrames - 1] : 0.0f;
    };
    const auto tap = [](int send) { return dsp::GainLaw::gain(send) * 0.5f; }; // the pre-fader send law
    REQUIRE(sendLevel() == Catch::Approx(tap(40)));

    ModValue lfo; // a quarter of the range up: 40 + 31.75
    lfo.offset01 = 0.25f;
    REQUIRE(sink.modulate(track, ParamId::SendAmount, lfo));
    CHECK(rig->mixer.applied(track).send == 72);
    CHECK(rig->mixer.strip(0, track).send == 40); // the stored value stays
    CHECK(sendLevel() == Catch::Approx(tap(72)));

    lfo.offset01 = 1.0f; // clamped at the top
    sink.modulate(track, ParamId::SendAmount, lfo);
    CHECK(rig->mixer.applied(track).send == 127);
    CHECK(sendLevel() == Catch::Approx(tap(127)));

    ModValue user; // a touch strip USER row at its bottom: absolute, whatever the stored value
    user.hasOverride = true;
    user.override01 = 0.0f;
    sink.modulate(track, ParamId::SendAmount, user);
    CHECK(rig->mixer.applied(track).send == 0);
    CHECK(sendLevel() == 0.0f);

    sink.release(track, ParamId::SendAmount);
    CHECK(rig->mixer.applied(track).send == 40);
    CHECK(sendLevel() == Catch::Approx(tap(40)));
}
