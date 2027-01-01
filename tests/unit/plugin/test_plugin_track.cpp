// A CLAP plug-in as a PLUGIN track in the engine (plugin/adapters/PluginInstrument): installed through the bridge,
// played by live notes routed to the track, heard on MAIN, retired when replaced and destroyed with the last
// reference on the message thread (PR #16's "renders audio on triggers and retires cleanly", re-hosted on v2's
// InstrumentSource).
#include "PluginTestUtil.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "params/MidiFx.h"
#include "plugin/adapters/PluginInstrument.h"
#include "plugin/clap/DsoRegistry.h"

#include <catch_amalgamated.hpp>

#include <vector>

using plugin::adapters::PluginInstrument;
using plugin::clap::DsoRegistry;
using plugin::clap::Instance;
using plugin::clap::Role;

namespace
{
struct EngineRig
{
    plugintest::AudioThread audio;
    std::unique_ptr<engine::Engine> e = std::make_unique<engine::Engine>();
    std::unique_ptr<engine::bridge::EngineBridge> bridge;
    std::vector<float> l = std::vector<float>(engine::kBlockFrames), r = std::vector<float>(engine::kBlockFrames);

    EngineRig()
    {
        e->prepare(engine::EngineConfig {});
        bridge = std::make_unique<engine::bridge::EngineBridge>(*e);
    }
    float block(const float* const* input = nullptr)
    {
        std::array<float*, engine::Engine::kOutputs> out {};
        out[0] = l.data();
        out[1] = r.data();
        engine::AudioIO io;
        io.in = input;
        io.numIn = input ? 2 : 0;
        io.out = out.data();
        io.numOut = engine::Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        audio.run([&] { e->process(io); });
        float p = 0.0f;
        for (float v : l)
            p = std::max(p, std::fabs(v));
        return p;
    }
    void note(int track, int velocity)
    {
        engine::notes::LiveNote n;
        n.track = static_cast<std::uint8_t>(track);
        n.velocity = static_cast<std::uint8_t>(velocity);
        n.key = 64;
        REQUIRE(bridge->postNote(n));
    }
};
} // namespace

TEST_CASE("plugin track: a CLAP instrument plays on a PLUGIN track and retires cleanly", "[plugin][engine]")
{
    DsoRegistry reg;
    EngineRig rig;
    auto made = Instance::create(reg, plugintest::behaviourFixture(), "test.synth.clap", Role::Instrument);
    REQUIRE(made);
    REQUIRE(made.value()->activate(44100.0));
    auto* node = new PluginInstrument(std::move(made.value()));
    auto& fx = plugintest::introspect(node->instance());
    fx.reset();
    fx.statusMode = 1; // CONTINUE_IF_NOT_QUIET

    rig.e->router().setTrackParam(0, 2, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Plugin));
    REQUIRE(node->installInto(*rig.bridge, 0, 2));
    CHECK(node->refs() == 2);
    rig.note(2, 127);
    rig.block();
    CHECK(fx.noteOns == 1);
    CHECK(fx.lastKey == 64);
    CHECK(rig.block() > 0.1f);
    CHECK((rig.e->buffers().activeTracks & (1u << 2)) != 0);

    rig.note(2, 0); // release: the router pairs the off with the note's id
    rig.block();
    CHECK(fx.noteOffs == 1);
    for (int k = 0; k < 6; ++k)
        rig.block();
    CHECK_FALSE(node->instance().processingNow()); // asleep after the release
    CHECK(rig.block() == 0.0f);

    // Unmount: detach first (the audio thread stops processing), then install nothing; the engine's reference is
    // retired and released by collect() on this thread.
    rig.note(2, 127);
    rig.block();
    REQUIRE(node->instance().processingNow());
    while (! node->instance().detach())
        rig.block();
    REQUIRE(rig.bridge->installRaw(engine::bridge::InstallKind::Instrument, 0, 2, nullptr, nullptr));
    rig.block();
    rig.block();
    rig.block();
    rig.bridge->collect();
    CHECK(node->refs() == 1);
    CHECK(fx.wrongThread == 0);
    CHECK(node->instance().hostThreadViolations() == 0);
    node->release(); // destroyed here, on the message thread
    CHECK(rig.block() == 0.0f);
}

TEST_CASE("plugin track: a plug-in dropped asleep wakes with the transport when it is heard again",
          "[plugin][engine][mute]")
{
    DsoRegistry reg;
    plugintest::AudioThread audio;
    auto made = Instance::create(reg, plugintest::behaviourFixture(), "test.synth.clap", Role::Instrument);
    REQUIRE(made);
    REQUIRE(made.value()->activate(44100.0));
    auto* node = new PluginInstrument(std::move(made.value()));
    auto& fx = plugintest::introspect(node->instance());
    fx.reset();
    fx.statusMode = 1; // CONTINUE_IF_NOT_QUIET
    std::array<float, engine::kBlockFrames> l {}, r {};
    engine::BlockContext ctx {};
    ctx.playing = true;
    const auto block = [&] { audio.run([&] { node->render(ctx, l.data(), r.data()); }); };
    for (int k = 0; k < 8; ++k)
        block();
    REQUIRE(fx.starts == 1);
    REQUIRE_FALSE(node->instance().processingNow()); // asleep while the song plays on
    block();
    CHECK(fx.starts == 1);
    audio.run([&] {
        auto left = ctx; // its muted track went to another scene
        left.playing = false;
        node->drop(left);
    });
    CHECK(fx.starts == 1); // not woken to be told
    block();               // its scene is back, in the same PLAY
    CHECK(fx.starts == 2);
    CHECK(fx.wrongThread == 0);
    CHECK(node->instance().hostThreadViolations() == 0);
    node->release();
}

TEST_CASE("plugin track: the bridge's destructor releases an installed instrument", "[plugin][engine]")
{
    DsoRegistry reg;
    auto rig = std::make_unique<EngineRig>();
    auto made = Instance::create(reg, plugintest::effectFixture(), "test.instrument", Role::Instrument);
    REQUIRE(made);
    REQUIRE(made.value()->activate(44100.0));
    auto* node = new PluginInstrument(std::move(made.value()));
    REQUIRE(node->installInto(*rig->bridge, 3, 0));
    rig->block();
    CHECK(rig->e->instrument(3, 0) == node);
    CHECK(node->refs() == 2);
    rig->bridge.reset();
    CHECK(node->refs() == 1);
    node->release();
}

TEST_CASE("First STOP lets a plug-in release ring and the second cuts it", "[plugin][engine][stop-tails]")
{
    DsoRegistry reg;
    EngineRig rig;
    const bool midi = GENERATE(false, true);
    auto made = Instance::create(reg, plugintest::behaviourFixture(), midi ? "test.synth.midi" : "test.synth.both",
                                 Role::Instrument);
    REQUIRE(made);
    REQUIRE(made.value()->activate(44100.0));
    auto* node = new PluginInstrument(std::move(made.value()));
    auto& seen = plugintest::introspect(node->instance());
    seen.reset();
    seen.releaseFrames = 44100;
    rig.e->router().setTrackParam(0, 2, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Plugin));
    REQUIRE(node->installInto(*rig.bridge, 0, 2));
    using Kind = engine::TransportCmd::Kind;
    REQUIRE(rig.bridge->transport(Kind::Play));
    rig.note(2, 127);
    rig.block();
    REQUIRE(rig.block() > 0.1f);
    SECTION("while the key and sustain pedal are held")
    {
        engine::midi_rt::MidiInEvent pedal;
        pedal.size = 3;
        pedal.bytes = {0xb2, 64, 127};
        rig.e->midi().injectAt(pedal, static_cast<double>(rig.e->blocks() * engine::kBlockFrames + 3));
        rig.block();
        REQUIRE(seen.lastMidiData1 == 64);
    }
    SECTION("after the key was released")
    {
        rig.note(2, 0);
        rig.block();
        REQUIRE(rig.block() > 0.1f);
    }
    SECTION("an outgoing scene's instrument is still ringing")
    {
        rig.note(2, 0);
        rig.block();
        REQUIRE(rig.bridge->transport(Kind::Pause));
        rig.block();
        rig.e->switcher().request(1, 0);
        for (int i = 0; i < 64 && rig.e->switcher().state().scene == 0; ++i)
            rig.block();
        REQUIRE(rig.e->switcher().state().scene == 1);
        REQUIRE(rig.block() > 0.01f);
    }
    SECTION("after a pause that lets the release play")
    {
        rig.note(2, 0);
        REQUIRE(rig.bridge->transport(Kind::Pause));
        rig.block();
        REQUIRE(rig.block() > 0.1f);
        CHECK(seen.chokes == 0);
    }
    REQUIRE(rig.bridge->transport(Kind::Stop, 1));
    rig.block();
    CHECK(seen.chokes == 0);
    if (midi)
        CHECK(seen.lastMidiData1 == 123);
    else
    {
        CHECK(seen.noteOffs > 0);
        CHECK(seen.lastOffKey == -1);
        CHECK(seen.lastOffNoteId == -1);
    }
    REQUIRE(rig.block() > 0.01f);
    REQUIRE(rig.bridge->transport(Kind::Stop, 1));
    rig.block();
    if (midi)
        CHECK(seen.lastMidiData1 == 120);
    else
    {
        CHECK(seen.chokes == 1);
        CHECK(seen.lastOffKey == -1);
        CHECK(seen.lastOffNoteId == -1);
    }
    for (int k = 0; k < 8; ++k)
        rig.block();
    CHECK(rig.block() == 0.0f);
    if (rig.e->switcher().state().scene == 0)
    {
        rig.note(2, 0);
        rig.block();
        rig.note(2, 127);
        rig.block();
        CHECK(rig.block() > 0.1f);
    }
    for (int k = 0; k < 8 && ! node->instance().detach(); ++k)
        rig.block();
    CHECK(node->instance().detach());
    node->release();
}

TEST_CASE("Keyboard MIDI reaches the installed instrument in its supported note dialect", "[plugin][keyboard]")
{
    DsoRegistry reg;
    EngineRig rig;
    const char* id = "test.synth.both";
    SECTION("CLAP notes and MIDI controllers") {}
    SECTION("MIDI only") { id = "test.synth.midi"; }
    SECTION("CLAP only") { id = "test.synth.clap"; }
    auto made = Instance::create(reg, plugintest::behaviourFixture(), id, Role::Instrument);
    REQUIRE(made);
    REQUIRE(made.value()->activate(44100.0));
    auto* node = new PluginInstrument(std::move(made.value()));
    auto& inst = node->instance();
    auto& seen = plugintest::introspect(inst);
    seen.reset();
    const bool nativeNotes = inst.noteDialect() == plugin::clap::NoteDialect::Clap;
    rig.e->router().setTrackParam(0, 2, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Plugin));
    REQUIRE(node->installInto(*rig.bridge, 0, 2));
    rig.block();
    const auto input = [&](std::uint8_t status, std::uint8_t d1, std::uint8_t d2, int frame) {
        engine::midi_rt::MidiInEvent event;
        event.size = (status & 0xf0) == 0xd0 ? 2 : 3;
        event.bytes = {status, d1, d2};
        rig.e->midi().injectAt(event, static_cast<double>(rig.e->blocks() * engine::kBlockFrames + frame));
    };
    std::array<std::int32_t, 8> ids {};
    for (std::uint8_t i = 0; i < ids.size(); ++i)
    {
        input(0x92, 80 + i, 90 + i, i + 5);
        rig.block();
        CHECK(seen.lastChannel == 2);
        CHECK(seen.lastKey == 80 + i);
        CHECK(seen.lastEventTime == i + 5u);
        ids[i] = seen.lastNoteId;
    }
    CHECK(seen.noteOns == (nativeNotes ? 8 : 0));
    CHECK(seen.midiNoteOns == (nativeNotes ? 0 : 8));
    input(0x82, 83, 19, 11);
    rig.block();
    if (nativeNotes)
    {
        CHECK(seen.lastOffKey == 83);
        CHECK(seen.lastOffNoteId == ids[3]);
        CHECK(seen.noteOffs == 1);
    }
    else
        CHECK(seen.midiNoteOffs == 1);

    input(0xe2, 19, 99, 17);
    input(0xd2, 78, 0, 18);
    input(0xa2, 85, 50, 19);
    rig.block();
    if (inst.acceptsMidi())
    {
        CHECK(seen.midiBends == 1);
        CHECK(seen.lastMidiStatus == 0xa2);
        input(0xb2, 64, 127, 31);
        rig.block();
        CHECK(seen.midiCcs == 1);
        CHECK(seen.lastEventTime == 31);
    }
    else
        CHECK(seen.expressions == 3);
    input(0xb2, 120, 0, 40);
    rig.block();
    if (nativeNotes)
        CHECK(seen.chokes == 1);
    else
        CHECK(seen.midiCcs == 2);
    while (! inst.detach())
        rig.block();
    node->release();
}

TEST_CASE("A sustain pedal held down is lifted on a PLUGIN track's instrument when a scene switch leaves it",
          "[plugin][keyboard]")
{
    DsoRegistry reg;
    EngineRig rig;
    auto made = Instance::create(reg, plugintest::behaviourFixture(), "test.synth.both", Role::Instrument);
    REQUIRE(made);
    REQUIRE(made.value()->activate(44100.0));
    auto* node = new PluginInstrument(std::move(made.value()));
    auto& inst = node->instance();
    auto& seen = plugintest::introspect(inst);
    seen.reset();
    rig.e->router().setTrackParam(0, 2, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Plugin));
    REQUIRE(node->installInto(*rig.bridge, 0, 2));
    rig.block();
    const auto pedal = [&](std::uint8_t value) {
        engine::midi_rt::MidiInEvent m;
        m.size = 3;
        m.bytes = {0xb2, 64, value};
        rig.e->midi().injectAt(m, static_cast<double>(rig.e->blocks() * engine::kBlockFrames + 3));
    };
    const auto liftSeen = [&] {
        return seen.lastMidiStatus == 0xb2 && seen.lastMidiData1 == 64 && seen.lastMidiData2 == 0;
    };
    SECTION("no pedal: nothing is sent")
    {
        rig.e->switcher().request(1, 0); // stopped: immediate
        rig.block();
        rig.block();
        REQUIRE(rig.e->switcher().state().scene == 1);
        CHECK(seen.midiCcs == 0);
    }
    SECTION("the pedal is down: lifted on the instrument left")
    {
        pedal(127);
        rig.block();
        REQUIRE(seen.midiCcs == 1);
        rig.e->switcher().request(1, 0);
        rig.block();
        rig.block();
        REQUIRE(rig.e->switcher().state().scene == 1);
        CHECK(seen.midiCcs == 2);
        CHECK(liftSeen());
    }
    SECTION("the pedal's own lift comes in the block of the switch: it still reaches the instrument left")
    {
        pedal(127);
        rig.block();
        pedal(0); // queued by the MIDI stage, applied after the scene's instruments changed
        rig.e->switcher().request(1, 0);
        rig.block();
        rig.block();
        REQUIRE(rig.e->switcher().state().scene == 1);
        CHECK(seen.midiCcs == 2);
        CHECK(liftSeen());
    }
    SECTION("the playing scene is installed again (an edit): the pedal stays down")
    {
        pedal(127);
        rig.block();
        rig.audio.run([&] { rig.e->activateScene(0); }); // what Engine::installScene does for the current scene
        rig.block();
        rig.block();
        CHECK(seen.midiCcs == 1);
        CHECK(seen.lastMidiData2 == 127);
    }
    SECTION("BYPASS on: the pedal's lift still reaches the plug-in")
    {
        pedal(127);
        rig.block();
        node->setBypass(true);
        rig.block();
        pedal(0);
        rig.block();
        rig.block();
        CHECK(seen.midiCcs == 2);
        CHECK(liftSeen());
    }
    while (! inst.detach())
        rig.block();
    node->release();
}

TEST_CASE("plugin track: an idle HALF plays a note with or without MIDI FX",
          "[plugin][engine]")
{
    const bool diverted = GENERATE(false, true);
    CAPTURE(diverted);
    DsoRegistry reg;
    EngineRig rig;
    auto made = Instance::create(reg, plugintest::behaviourFixture(), "test.synth.clap", Role::Instrument);
    REQUIRE(made);
    REQUIRE(made.value()->activate(44100.0));
    auto* node = new PluginInstrument(std::move(made.value()));
    auto& inst = node->instance();
    auto& seen = plugintest::introspect(inst);
    seen.reset();
    rig.e->router().setTrackParam(0, 2, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Plugin));
    REQUIRE(node->installInto(*rig.bridge, 0, 2));
    if (diverted)
    {
        namespace fxp = params::midifx;
        auto image = rig.e->midiFx().trackSettings(0, 2);
        image[0].type = static_cast<std::uint8_t>(fxp::Type::Velocity);
        const auto values = fxp::defaults(fxp::Type::Velocity);
        for (int k = 0; k < fxp::kValues; ++k)
            image[0].values[static_cast<std::size_t>(k)] = values[static_cast<std::size_t>(k)];
        rig.e->midiFx().setTrack(0, 2, image);
    }
    rig.block();
    auto half = plugintest::note(engine::notes::NoteKind::Half, 7, 64, 100, 1);
    half.track = 2;
    half.channel = 2;
    half.source = engine::notes::NoteSource::Sequencer;
    REQUIRE(rig.e->router().push(half));
    rig.block();
    CHECK(seen.noteOns == 1);
    CHECK(seen.lastEventTime == 7);
    auto off = half;
    off.kind = engine::notes::NoteKind::Off;
    REQUIRE(rig.e->router().push(off));
    rig.block();
    CHECK(seen.noteOffs == 1);
    while (! inst.detach())
        rig.block();
    node->release();
}

TEST_CASE("plugin track: LINE IN and live notes reach an opted-in instrument together", "[plugin][engine]")
{
    DsoRegistry reg;
    EngineRig rig;
    auto made = Instance::create(reg, plugintest::behaviourFixture(), "test.live.clap", Role::Instrument);
    REQUIRE(made);
    REQUIRE(made.value()->activate(44100.0));
    auto* node = new PluginInstrument(std::move(made.value()));
    auto& fx = plugintest::introspect(node->instance());
    fx.reset();
    fx.statusMode = 1;
    rig.e->router().setTrackParam(0, 2, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Plugin));
    REQUIRE(node->installInto(*rig.bridge, 0, 2));
    node->release(); // owned by the bridge
    std::array<float, engine::kBlockFrames> line {};
    line.fill(0.18f);
    const float* inputs[] = {line.data(), nullptr};
    for (int i = 0; i < 8; ++i)
        CHECK(rig.block(inputs) == 0.0f);
    CHECK(fx.processes > 0); // audio alone woke it
    rig.note(2, 127);
    for (int i = 0; i < 6; ++i)
        rig.block(inputs);
    CHECK(rig.block(inputs) > 0.05f);
    CHECK(fx.noteOns == 1);
    CHECK(fx.lastKey == 64);
    rig.note(2, 0);
    for (int i = 0; i < 10; ++i)
        rig.block(inputs);
    CHECK(rig.block(inputs) == 0.0f);
    CHECK(fx.wrongThread == 0);
}
