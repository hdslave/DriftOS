// Muted PLUGIN tracks in the engine. MUTE MODE = STOP STEPS: the plug-in plays with the transport stopped, so that a
// sequence of its own stops with the track's steps, and starts again at the song position (engine/sources/SourceBank
// setStepsMuted). A scene change away from a track nobody hears: the plug-in it leaves, and the ones still ringing out
// under it, let go unheard instead of fading out in the new scene (SourceBank::setInstrument).
#include "base/rt/RealtimeContract.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/sources/InstrumentSource.h"
#include "engine/sources/SourceBank.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

using engine::Engine;
using engine::bridge::EngineBridge;
using engine::bridge::SwitchMsg;
using engine::bridge::SwitchOp;
using engine::notes::NoteEvent;
using engine::notes::NoteKind;

namespace
{
// A plug-in with a sequence of its own and one voice: 0.25 while the transport it is given plays or a note is held,
// then `ring` blocks of the same as it rings out.
class Synth final : public engine::sources::InstrumentSource
{
public:
    void push(const NoteEvent& e) noexcept override
    {
        if (e.kind == NoteKind::On)
        {
            ++ons;
            held = true;
        }
        else if (e.kind == NoteKind::Off)
            release();
    }
    void allNotesOff(int) noexcept override
    {
        ++allOffs;
        release();
    }
    bool render(const engine::BlockContext& ctx, float* l, float* r) noexcept override
    {
        ++renders;
        last = ctx;
        starts += ctx.startedThisBlock || (ctx.playing && ! playing_) ? 1 : 0;
        if (ctx.playing && ! playing_)
            startPpq = ctx.ppqStart;
        stops += ctx.stoppedThisBlock ? 1 : 0;
        hardStops += ctx.hardStopThisBlock ? 1 : 0;
        if (playing_ && ! ctx.playing)
            left_ = std::max(left_, ring);
        playing_ = ctx.playing;
        const bool on = held || playing_ || left_ > 0;
        if (left_ > 0 && ! held && ! playing_)
            --left_;
        if (! on)
            return false;
        std::fill_n(l, ctx.frames, 0.25f);
        std::fill_n(r, ctx.frames, 0.25f);
        return true;
    }
    bool sounding() const noexcept override { return held || playing_ || left_ > 0; }
    void drop(const engine::BlockContext&) noexcept override
    {
        ++drops;
        held = playing_ = false;
        left_ = 0;
    }
    int ons = 0, allOffs = 0, drops = 0, renders = 0, starts = 0, stops = 0, hardStops = 0, ring = 0;
    double startPpq = -1.0;
    bool held = false;
    engine::BlockContext last {};

private:
    void release() noexcept
    {
        if (held)
            left_ = ring;
        held = false;
    }
    bool playing_ = false;
    int left_ = 0;
};

constexpr int kTrack = 3;

struct Rig
{
    std::unique_ptr<Engine> e = [] {
        auto made = std::make_unique<Engine>();
        made->prepare(engine::EngineConfig {});
        return made;
    }();
    EngineBridge bridge {*e};
    std::array<Synth, 3> synths; // of scenes 1–3
    std::vector<float> l = std::vector<float>(engine::kBlockFrames), r = std::vector<float>(engine::kBlockFrames);

    Rig()
    {
        for (int s = 0; s < static_cast<int>(synths.size()); ++s)
        {
            e->router().setTrackParam(s, kTrack, engine::notes::TrackField::Type,
                                      static_cast<float>(model::TrackType::Plugin));
            e->setInstrument(s, kTrack, &synths[static_cast<std::size_t>(s)]);
        }
        e->transport().setTempo(120.0);
    }
    ~Rig()
    {
        for (int s = 0; s < static_cast<int>(synths.size()); ++s)
            e->setInstrument(s, kTrack, nullptr);
    }
    // The peak of MAIN L over `count` blocks.
    float blocks(int count = 1)
    {
        float p = 0.0f;
        for (int k = 0; k < count; ++k)
        {
            std::array<float*, Engine::kOutputs> out {};
            out[0] = l.data();
            out[1] = r.data();
            engine::AudioIO io;
            io.out = out.data();
            io.numOut = Engine::kOutputs;
            io.frames = engine::kBlockFrames;
            {
                base::rt::ScopedRealtimeThread rt;
                e->process(io);
            }
            for (const float v : l)
                p = std::max(p, std::fabs(v));
        }
        return p;
    }
    void play() { e->transport().command(engine::TransportCmd {engine::TransportCmd::Play, 0.0}); }
    void stop() { e->transport().command(engine::TransportCmd {engine::TransportCmd::Stop, 0.0}); }
    void hardStop() { e->transport().command(engine::TransportCmd {engine::TransportCmd::HardStop, 0.0}); }
    void note(int velocity)
    {
        engine::notes::LiveNote n;
        n.track = kTrack;
        n.key = 60;
        n.velocity = static_cast<std::uint8_t>(velocity);
        REQUIRE(bridge.postNote(n));
    }
    void strip(int scene, int track, bool mute, bool solo, bool stopSteps)
    {
        engine::mix::StripParams p;
        p.mute = mute;
        p.solo = solo;
        p.stopSteps = stopSteps;
        e->mixer().setStrip(scene, track, p, 0);
    }
    // Asks for a scene and renders up to and with the block it lands in; that block's peak.
    float switchTo(int scene)
    {
        REQUIRE(bridge.post(SwitchMsg {SwitchOp::Request, static_cast<std::uint8_t>(scene), 0}));
        float p = 0.0f;
        for (int k = 0; k < 4 && e->currentScene() != scene; ++k)
            p = blocks();
        REQUIRE(e->currentScene() == scene);
        return p;
    }
};
} // namespace

TEST_CASE("instrument: STOP STEPS mutes a plug-in's own sequence: the transport it is given stops, and comes back in "
          "time",
          "[engine][plugin][mute]")
{
    Rig rig;
    auto& synth = rig.synths[0];
    const bool solo = GENERATE(false, true); // muted itself, or by another track's SOLO
    CAPTURE(solo);
    rig.strip(0, kTrack, false, false, true);
    const auto mute = [&](bool on)
    {
        if (solo)
            rig.strip(0, kTrack + 1, false, on, false);
        else
            rig.strip(0, kTrack, on, false, true);
    };
    rig.play();
    CHECK(rig.blocks(8) > 0.01f);
    REQUIRE(synth.last.playing);
    CHECK(synth.starts == 1);
    CHECK(synth.startPpq == 0.0);

    mute(true);
    rig.blocks(16); // (its strip stays open: what rings goes on)
    CHECK_FALSE(synth.last.playing);
    CHECK(synth.last.ppqEnd == synth.last.ppqStart);
    CHECK(synth.stops == 0); // no STOP: the notes it holds are not released
    CHECK(synth.allOffs == 0);
    CHECK(rig.blocks() == 0.0f);

    rig.note(100); // played live it still sounds
    CHECK(rig.blocks(16) > 0.01f);
    CHECK(synth.ons == 1);
    CHECK_FALSE(synth.last.playing);
    rig.note(0);
    rig.blocks(16);

    mute(false);
    const double at = rig.e->transport().ppq();
    CHECK(rig.blocks() > 0.0f);
    CHECK(synth.last.playing);
    CHECK(synth.starts == 2);
    CHECK(synth.startPpq == Catch::Approx(at)); // where the song is, not where the mute stopped it
    CHECK(synth.last.ppqEnd > synth.last.ppqStart);
}

TEST_CASE("instrument: PLAY, STOP and the second STOP reach a plug-in that STOP STEPS mutes", "[engine][plugin][mute]")
{
    Rig rig;
    auto& synth = rig.synths[0];
    rig.strip(0, kTrack, true, false, true);
    rig.play();
    rig.blocks(8);
    CHECK_FALSE(synth.last.playing);
    CHECK(synth.starts == 0); // PLAY starts nothing on a muted track
    rig.stop();
    rig.blocks(2);
    CHECK(synth.stops == 1); // releases what a pad holds on it
    CHECK(synth.hardStops == 0);
    rig.hardStop();
    rig.blocks(2);
    CHECK(synth.hardStops == 1);
    rig.strip(0, kTrack, false, false, true);
    rig.blocks(2);
    CHECK_FALSE(synth.last.playing);
    CHECK(synth.starts == 0); // unmuted while stopped: nothing plays
    rig.play();
    rig.blocks(2);
    CHECK(synth.starts == 1);
    CHECK(synth.startPpq == 0.0);
}

TEST_CASE("instrument: MUTE MODE STOP SOUND leaves a plug-in's transport alone and silences the track",
          "[engine][plugin][mute]")
{
    Rig rig;
    auto& synth = rig.synths[0];
    rig.play();
    CHECK(rig.blocks(8) > 0.01f);
    rig.strip(0, kTrack, true, false, false);
    rig.blocks(16);
    CHECK(rig.blocks(16) == 0.0f);
    CHECK(synth.last.playing);
    CHECK(synth.starts == 1);
}

TEST_CASE("instrument: a scene change away from a muted track does not let its plug-in be heard",
          "[engine][plugin][mute][scene]")
{
    enum class By
    {
        Track,
        Pattern,
        Solo
    };
    const auto by = GENERATE(By::Track, By::Pattern, By::Solo);
    CAPTURE(static_cast<int>(by));
    Rig rig;
    auto& old = rig.synths[0];
    old.ring = 100000; // a drone, or a long release
    rig.note(100);
    REQUIRE(rig.blocks(8) > 0.01f);
    switch (by)
    {
        case By::Track: rig.strip(0, kTrack, true, false, false); break;
        case By::Pattern: rig.e->switcher().setPatternMuteSolo(0, 0, 1u << kTrack, 0); break;
        case By::Solo: rig.strip(0, kTrack + 1, false, true, false); break;
    }
    if (by == By::Pattern) // (the switcher hands the pattern's masks over as it plays: here by hand, as Engine does)
        rig.e->mixer().setPatternMuteSolo(1u << kTrack, 0);
    rig.blocks(16);
    REQUIRE(rig.blocks(16) == 0.0f);
    REQUIRE(old.held);

    CHECK(rig.switchTo(1) == 0.0f);
    CHECK(rig.blocks(64) == 0.0f);
    CHECK(old.drops == 1);
    CHECK(old.allOffs == 0); // not released: its release is what would be heard
    CHECK_FALSE(old.sounding());
    CHECK(rig.e->sources().fadingInstruments(kTrack) == 0);
    CHECK(rig.e->sources().instrument(kTrack) == &rig.synths[1]);

    rig.note(100); // the new scene's plays as ever
    CHECK(rig.blocks(8) > 0.01f);
    CHECK(rig.synths[1].ons == 1);
}

TEST_CASE("instrument: a tail that a muted scene held back is not heard after the next scene change",
          "[engine][plugin][mute][scene]")
{
    Rig rig;
    auto& first = rig.synths[0];
    first.ring = 100000;
    rig.strip(1, kTrack, true, false, false); // scene 2 has the track muted
    rig.note(100);
    REQUIRE(rig.blocks(8) > 0.01f);
    rig.switchTo(1);
    rig.blocks(16);
    REQUIRE(rig.blocks(16) == 0.0f);
    CHECK(first.allOffs == 1);
    CHECK(first.sounding()); // rings on under the mute, as scene 2 can still be unmuted
    CHECK(rig.switchTo(2) == 0.0f);
    CHECK(rig.blocks(64) == 0.0f);
    CHECK(first.drops == 1);
    CHECK(rig.e->sources().fadingInstruments(kTrack) == 0);
}

TEST_CASE("instrument: a scene change away from a track STOP STEPS mutes still lets its plug-in ring out",
          "[engine][plugin][mute][scene]")
{
    Rig rig;
    auto& old = rig.synths[0];
    old.ring = 32;
    rig.strip(0, kTrack, true, false, true);
    rig.note(100);
    REQUIRE(rig.blocks(8) > 0.01f); // heard: only its steps are muted
    CHECK(rig.switchTo(1) > 0.01f);
    CHECK(old.allOffs == 1);
    CHECK(old.drops == 0);
    CHECK(rig.blocks(8) > 0.01f);
    rig.blocks(64);
    CHECK(rig.blocks(8) == 0.0f);
    CHECK(rig.e->sources().fadingInstruments(kTrack) == 0);
    CHECK(old.drops == 0);
}
