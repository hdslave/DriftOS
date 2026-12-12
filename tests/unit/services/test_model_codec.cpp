// The native model codec: round trips of random projects, sparse defaults, unknown fields kept, damaged values
// reported with their paths.
#include "services/store/ModelCodec.h"

#include <catch_amalgamated.hpp>

#include <random>

using namespace services::store;
namespace cbor = services::store::cbor;

namespace
{
// Sets random values in a share of the fields of the whole tree (reflection-driven, so every field is covered).
struct Randomizer
{
    std::mt19937 rng;
    double density;

    bool pick() { return std::uniform_real_distribution<double>(0, 1)(rng) < density; }
    int number(int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); }

    template <typename T>
    void fill(T& v)
    {
        if constexpr (std::is_same_v<T, bool>)
            v = number(0, 1) == 1;
        else if constexpr (std::is_enum_v<T>)
            v = static_cast<T>(number(0, 3));
        else if constexpr (std::is_integral_v<T>)
            v = static_cast<T>(number(std::is_signed_v<T> ? -100 : 0, 120));
        else if constexpr (std::is_floating_point_v<T>)
            v = static_cast<T>(number(-1000, 1000)) / static_cast<T>(number(1, 64));
        else if constexpr (std::is_same_v<T, std::string>)
            v = "s" + std::to_string(number(0, 99999));
        else if constexpr (codec::IsOptional<T>::value)
        {
            if (number(0, 2) == 0)
                v.reset();
            else
                fill(v.emplace());
        }
        else if constexpr (codec::IsStdArray<T>::value)
        {
            for (auto& e : v)
                if (pick())
                    fill(e);
        }
        else if constexpr (codec::IsVector<T>::value)
        {
            v.resize(static_cast<std::size_t>(number(0, 3)));
            for (auto& e : v)
                fill(e);
        }
        else
            model::forEachField<T>([&](const auto& f) { if (pick()) fill(v.*(f.member)); });
    }
};

std::unique_ptr<model::Project> randomProject(unsigned seed, double density)
{
    auto p = model::newProject();
    Randomizer r {std::mt19937(seed), density};
    r.fill(*p);
    for (auto& s : p->scenes)
        for (auto& pattern : s.patterns)
            for (auto& track : pattern.cells)
                for (auto& cell : track)
                    if (r.number(0, 40) == 0)
                        cell = {model::Trig::Full, static_cast<std::uint8_t>(r.number(1, 127)), 0, 0};
    return p;
}

std::unique_ptr<model::Project> roundTrip(const model::Project& p, DecodeReport& report)
{
    const auto bytes = cbor::encode(toCbor(p));
    auto decoded = cbor::decode(bytes);
    REQUIRE(decoded.ok());
    // Match the bundle loader's defaults for fields omitted by the sparse encoding.
    auto out = std::make_unique<model::Project>();
    fromCbor(decoded.value(), *out, report);
    return out;
}
} // namespace

TEST_CASE("model codec: a new project is almost empty on disk", "[services][codec]")
{
    // Every value at its member's default: an empty map.
    const auto empty = std::make_unique<model::Project>();
    CHECK(cbor::encode(toCbor(*empty)).size() == 1);
    // A new project differs only by the palette colours of its 16 scenes and 256 tracks.
    const auto p = model::newProject();
    const auto bytes = cbor::encode(toCbor(*p));
    CHECK(bytes.size() < 1200);
    auto back = std::make_unique<model::Project>();
    DecodeReport report;
    fromCbor(cbor::decode(bytes).value(), *back, report, "project");
    CHECK(report.warnings.empty());
    CHECK(*back == *p);
}

TEST_CASE("model codec: plain Euclidean defaults and legacy Woggle depth", "[services][codec][generative]")
{
    DecodeReport report;
    model::SequencerSettings seq;
    fromCbor(cbor::Value(cbor::Map{}), seq, report);
    CHECK(seq.gen.woggle == 0);
    CHECK(toCbor(seq).find(7) == nullptr);

    // Before plain Euclidean became the default, a saved GEN ON with WOGGLE at 40% omitted tag 6.
    cbor::Value legacy(cbor::Map{});
    legacy.map().emplace_back(1, cbor::Value(true));
    fromCbor(legacy, seq.gen, report);
    CHECK(seq.gen.enabled);
    CHECK(seq.gen.woggle == 40);

    for (int depth : {0, 40, 79})
    {
        seq.gen.woggle = depth;
        const auto saved = toCbor(seq);
        REQUIRE(saved.find(7) != nullptr);
        REQUIRE(saved.find(7)->find(6) != nullptr);
        CHECK(saved.find(7)->find(6)->asInt() == depth);
        model::SequencerSettings copy;
        fromCbor(saved, copy, report);
        CHECK(copy == seq);
    }
    CHECK(report.warnings.empty());
}

TEST_CASE("model codec: random projects round-trip exactly and deterministically", "[services][codec]")
{
    for (unsigned seed = 1; seed <= 6; ++seed)
    {
        INFO("seed " << seed);
        const auto p = randomProject(seed, seed <= 3 ? 0.05 : 0.4);
        DecodeReport report;
        const auto back = roundTrip(*p, report);
        CHECK(report.warnings.empty());
        CHECK(report.unknownFields == 0);
        CHECK(*back == *p);
        CHECK(cbor::encode(toCbor(*back)) == cbor::encode(toCbor(*p)));
    }
}

TEST_CASE("model codec: a PLUGIN FX slot's plug-in round-trips (EffectSlot tag 9)", "[services][codec][plugin]")
{
    auto p = model::newProject();
    auto& fx = p->scenes[3].tracks[7].insertFx[1];
    fx.type = model::EffectType::Plugin;
    fx.params[5] = 0.4;
    fx.bypass = true;
    fx.plugin = {"org.example.gain", "Gain", "/media/usb/Plugins/gain.clap", "sha256:0123", {}, {}};
    p->scenes[0].masterFx.type = model::EffectType::Chorus; // a PLUGIN kept while the slot holds another type
    p->scenes[0].masterFx.plugin.id = "org.example.verb";
    DecodeReport report;
    const auto back = roundTrip(*p, report);
    CHECK(report.warnings.empty());
    CHECK(back->scenes[3].tracks[7].insertFx[1] == fx);
    CHECK(back->scenes[3].tracks[7].insertFx[1].type == model::EffectType::Plugin);
    CHECK(back->scenes[3].tracks[7].insertFx[1].plugin.path == "/media/usb/Plugins/gain.clap");
    CHECK(back->scenes[0].masterFx.plugin.id == "org.example.verb");
    CHECK(*back == *p);
    const auto slot = toCbor(fx);
    REQUIRE(slot.find(9) != nullptr);
    CHECK(slot.find(9)->find(4)->asText() == "sha256:0123");
    CHECK(slot.find(9)->find(7) == nullptr); // an older project has no XY assignments
    CHECK(slot.find(9)->find(8) == nullptr);
    CHECK(back->scenes[3].tracks[7].insertFx[1].plugin.xyParams == std::array<std::uint32_t, 2>{UINT32_MAX, UINT32_MAX});
    fx.plugin.xyParams = {0xF1234567u, 0};
    CHECK(roundTrip(*p, report)->scenes[3].tracks[7].insertFx[1].plugin.xyParams == fx.plugin.xyParams);
    CHECK(toCbor(fx).find(9)->find(8) == nullptr);
    fx.plugin.id = "lv2:urn:example:gain";
    fx.plugin.xyParams = {UINT32_MAX, 4};
    fx.plugin.xySymbols = {"", "gain"};
    const auto lv2 = roundTrip(*p, report);
    CHECK(lv2->scenes[3].tracks[7].insertFx[1] == fx);
    CHECK(report.warnings.empty());
}

TEST_CASE("old native scenes keep their rack, send and master fields at their original tags", "[services][codec][device-rack]")
{
    using model::EffectType;
    const auto device = [](int index, EffectType type) -> cbor::Value {
        return cbor::Map{{index, cbor::Map{{1, static_cast<int>(type)}}}};
    };
    const cbor::Value saved = cbor::Map{
        {12, device(2, EffectType::Distortion)}, {13, device(0, EffectType::Chorus)},
        {14, device(2, EffectType::Compressor)}, {15, device(4, EffectType::Flanger)}};
    auto scene = std::make_unique<model::Scene>();
    DecodeReport report;
    fromCbor(saved, *scene, report);
    REQUIRE(report.warnings.empty());
    CHECK(scene->rackFx[2].type == EffectType::Distortion);
    CHECK(scene->sendFxExtra[0].type == EffectType::Chorus);
    CHECK(scene->sendBFx[2].type == EffectType::Compressor);
    CHECK(scene->masterFxExtra[4].type == EffectType::Flanger);
    CHECK(cbor::encode(toCbor(*scene)) == cbor::encode(saved));
}

TEST_CASE("model codec: a PLUGIN FX slot's preset reference round-trips (PluginFx tag 5), left out when empty",
          "[services][codec][plugin]")
{
    auto p = model::newProject();
    auto& fx = p->scenes[2].sendFx;
    fx.type = model::EffectType::Plugin;
    fx.plugin.id = "org.example.verb";
    fx.plugin.state = "sha256:89ab";
    fx.plugin.preset = "file:/usr/share/verb/Hall.vstpreset#hall";
    CHECK(toCbor(fx).find(9)->find(5)->asText() == "file:/usr/share/verb/Hall.vstpreset#hall");
    DecodeReport report;
    const auto back = roundTrip(*p, report);
    CHECK(report.warnings.empty());
    CHECK(back->scenes[2].sendFx.plugin.preset == fx.plugin.preset);
    CHECK(*back == *p);
    fx.plugin.preset.clear(); // a user preset, INIT or none: not on disk
    REQUIRE(toCbor(fx).find(9) != nullptr);
    CHECK(toCbor(fx).find(9)->find(5) == nullptr);
    CHECK(toCbor(fx).find(9)->find(4) != nullptr);
}

TEST_CASE("model codec: a value equal to its own default is left out, not the type's default", "[services][codec]")
{
    model::MidiTrack m;
    CHECK(cbor::encode(toCbor(m)).size() == 1);
    m.cc1[0].cc = 0; // the default is CC 7: 0 must be written
    const auto v = toCbor(m);
    REQUIRE(v.find(9) != nullptr);
    CHECK(v.find(9)->find(0)->find(1)->asInt() == 0);
    DecodeReport report;
    model::MidiTrack back;
    fromCbor(v, back, report);
    CHECK(back == m);
}

TEST_CASE("model codec: fields of a newer build are kept and written back", "[services][codec]")
{
    auto v = toCbor(model::Track {});
    v.set(4, 90);                                       // volume
    v.set(200, cbor::Map {{1, "future"}, {2, 3.5}});    // an unknown member
    v.set(16, cbor::Map {{1, 1000}, {99, true}});       // playback with an unknown member
    DecodeReport report;
    model::Track t;
    fromCbor(v, t, report);
    CHECK(t.volume == 90);
    CHECK(t.playback.start == 1000);
    CHECK(report.unknownFields == 2);
    CHECK(t.unknown.fields.size() == 1);
    CHECK(t.playback.unknown.fields.size() == 1);
    CHECK(toCbor(t) == v); // written back as read
}

TEST_CASE("model codec: damaged values keep their defaults and are reported by path", "[services][codec]")
{
    cbor::Value scene(cbor::Map {});
    scene.set(1, 42);                                         // name: not text
    scene.set(4, cbor::Map {{2, cbor::Map {{4, "loud"}}},    // tracks[2].volume: not an integer
                            {99, cbor::Map {}}});             // track 99: no such track
    scene.set(5, cbor::Map {{0, cbor::Map {{2, cbor::Array {true, false}}}}}); // mutes: 2 of 16
    scene.set(2, 1LL << 40);                                  // colour: out of int range
    DecodeReport report;
    model::Scene s;
    fromCbor(scene, s, report, "scenes[3]");
    CHECK(s.name.empty());
    CHECK(s.tracks[2].volume == 100);
    CHECK(s.colour == -1);
    CHECK(s.patterns[0].trackMutes[0]);
    REQUIRE(report.warnings.size() == 5);
    CHECK(report.warnings[0] == "scenes[3].name: not text");
    bool sawVolume = false;
    for (const auto& w : report.warnings)
        sawVolume = sawVolume || w == "scenes[3].tracks[2].volume: not an integer";
    CHECK(sawVolume);
}

TEST_CASE("model codec: a PLUGIN track's BYPASS is written as plugin field 4 and read back; older files read OFF",
          "[services][codec][plugin]")
{
    model::Track t;
    t.type = model::TrackType::Plugin;
    t.plugin.id = "org.example.synth";
    t.plugin.bypass = true;
    const auto v = toCbor(t);
    const auto* plugin = v.find(26); // Track::plugin
    REQUIRE(plugin != nullptr);
    REQUIRE(plugin->find(4) != nullptr);
    CHECK(plugin->find(4)->asBool());
    DecodeReport report;
    model::Track back;
    fromCbor(v, back, report);
    CHECK(report.warnings.empty());
    CHECK(back.plugin.bypass);
    CHECK(back == t);

    t.plugin.bypass = false; // the default: left out, so a file of a build before BYPASS reads the same
    const auto off = toCbor(t);
    CHECK(off.find(26)->find(4) == nullptr);
    model::Track older;
    fromCbor(off, older, report);
    CHECK_FALSE(older.plugin.bypass);
}

TEST_CASE("model codec: a PLUGIN track's preset reference is plugin field 5; none is left out",
          "[services][codec][plugin]")
{
    model::Track t;
    t.type = model::TrackType::Plugin;
    t.plugin.id = "org.example.synth";
    t.plugin.state = "sha256:abc";
    t.plugin.preset = "plugin:pad";
    const auto v = toCbor(t);
    const auto* plugin = v.find(26); // Track::plugin
    REQUIRE(plugin != nullptr);
    REQUIRE(plugin->find(5) != nullptr);
    CHECK(plugin->find(5)->asText() == "plugin:pad");
    DecodeReport report;
    model::Track back;
    fromCbor(v, back, report);
    CHECK(report.warnings.empty());
    CHECK(back == t);
    t.plugin.preset.clear();
    CHECK(toCbor(t).find(26)->find(5) == nullptr); // a file of a build before presets reads the same
}


TEST_CASE("model codec: FX SHIFT settings are sparse and survive native project round trips", "[services][codec][fx-shift]")
{
    auto p = model::newProject();
    auto& slot = p->scenes[0].tracks[0].insertFx[0];
    slot.type = model::EffectType::ChannelEq;
    slot.params = {0.0, 0.5, 0.5, 0.5, 0.5, 0.5};
    DecodeReport report;
    auto old = roundTrip(*p, report);
    const auto& oldSlot = old->scenes[0].tracks[0].insertFx[0];
    CHECK_FALSE(oldSlot.shiftParams);
    CHECK(oldSlot.preset.origin == model::PresetOrigin::None);
    CHECK(*old == *p);

    slot.type = model::EffectType::ParametricEqFour;
    slot.shiftParams.emplace(); // an explicit all-zero page must not become the effect defaults
    model::EffectSettings savedChannelEq;
    savedChannelEq.type = model::EffectType::ChannelEq;
    savedChannelEq.shiftParams = std::array<double, base::kKnobs>{0.25, 0.50, 0.75, 0.60, 0, 0};
    savedChannelEq.preset = {"Stored EQ", model::PresetOrigin::User, "fx-v1;effect=channeleq;hicut=25", {}};
    slot.preset = {"Four bands", model::PresetOrigin::User, "fx-v1;effect=parameq", {}};
    slot.memory.push_back(savedChannelEq);
    auto saved = roundTrip(*p, report);
    CHECK(report.warnings.empty());
    CHECK(*saved == *p);
}


TEST_CASE("model codec: FX3 settings and locks and expanded bus types round trip", "[services][codec][fx3]")
{
    auto project = model::newProject();
    auto& scene = project->scenes[0];
    auto& controller = scene.tracks[1].insertFx[0];
    controller.type = model::EffectType::AnalogFilterControl;
    controller.params = {0.25, 0.75, 1.0};
    scene.tracks[1].lfo.destination = "fx1.p1";
    scene.tracks[0].insertFx[2].type = model::EffectType::TapeEcho;
    scene.tracks[0].insertFx[2].params[5] = 0.25;
    scene.patterns[0].setLock({0, 0, model::LockSlot::Fx3P6, 0.9, model::LockChange::Revert});
    scene.sendFx.type = model::EffectType::ChannelEq;
    scene.sendFx.shiftParams.emplace();
    scene.masterFx.type = model::EffectType::InsertDelay;
    DecodeReport report;
    auto restored = roundTrip(*project, report);
    CHECK(report.warnings.empty());
    CHECK(*restored == *project);
}

TEST_CASE("model codec: an LFO's second destination and signed depth round trip", "[services][codec][lfo2]")
{
    auto project = model::newProject();
    auto& lfo = project->scenes[0].tracks[0].lfo;
    lfo.destination = "playback.pitch";
    lfo.destination2 = "fx3.p1";
    lfo.depth2 = -64;
    DecodeReport report;
    auto restored = roundTrip(*project, report);
    CHECK(report.warnings.empty());
    CHECK(restored->scenes[0].tracks[0].lfo == lfo);
}

TEST_CASE("model codec: envelope routing and aftertouch settings round trip", "[services][codec][mod-routes]")
{
    auto project = model::newProject();
    auto& track = project->scenes[0].tracks[0];
    track.lfo.envelopeDestination = "fx3.p5";
    track.lfo.envelopeDepth = 38;
    track.lfo.envelopeDecay = 0;
    track.lfo.aftertouchDestination = "track.pan";
    track.lfo.aftertouchDepth = -33;
    project->scenes[0].tracks[1].midi.padAftertouchMode = 2;
    DecodeReport report;
    const auto restored = roundTrip(*project, report);
    CHECK(report.warnings.empty());
    CHECK(*restored == *project);
}

TEST_CASE("model codec: a TIME STRETCH GRAIN track, its knobs and their locks round trip", "[services][codec][grain]")
{
    auto project = model::newProject();
    auto& playback = project->scenes[2].tracks[5].playback;
    playback.stretch = model::StretchMode::Grain;
    playback.grain = {17, -40, 127, 3, 99, 64};
    auto& pattern = project->scenes[2].patterns[1];
    pattern.setLock({4, 5, model::LockSlot::GrainSize, 90, model::LockChange::Hold});      // slot 63
    pattern.setLock({6, 5, model::LockSlot::GrainSpread, 12, model::LockChange::Revert});  // slot 66
    DecodeReport report;
    const auto restored = roundTrip(*project, report);
    CHECK(report.warnings.empty());
    CHECK(restored->scenes[2].tracks[5].playback.stretch == model::StretchMode::Grain);
    CHECK(restored->scenes[2].tracks[5].playback.grain == playback.grain);
    REQUIRE(restored->scenes[2].patterns[1].lock(4, 5, model::LockSlot::GrainSize) != nullptr);
    CHECK(restored->scenes[2].patterns[1].lock(4, 5, model::LockSlot::GrainSize)->value == 90);
    REQUIRE(restored->scenes[2].patterns[1].lock(6, 5, model::LockSlot::GrainSpread) != nullptr);
    CHECK(*restored == *project);
    // A project without the field (written before GRAIN) reads the knobs' defaults.
    CHECK(model::newProject()->scenes[0].tracks[0].playback.grain
          == std::array<int, model::kGrainKnobs> {0, 32, 40, 80, 0, 0});
}

TEST_CASE("model codec: TWO BAND and TIME STRETCH step locks round trip", "[services][codec][stretch]")
{
    auto project = model::newProject();
    project->scenes[2].tracks[5].playback.stretch = model::StretchMode::TwoBand;
    project->scenes[2].patterns[1].setLock({4, 5, model::LockSlot::Stretch, 5, model::LockChange::Hold});
    DecodeReport report;
    const auto restored = roundTrip(*project, report);
    CHECK(report.warnings.empty());
    CHECK(*restored == *project);
}

TEST_CASE("model codec: a TIME STRETCH WAVE track, its knobs and their locks round trip", "[services][codec][wave]")
{
    auto project = model::newProject();
    auto& playback = project->scenes[1].tracks[9].playback;
    playback.stretch = model::StretchMode::Wave;
    playback.wave = {64, -12, 3, 0, 90, 40};
    auto& pattern = project->scenes[1].patterns[2];
    pattern.setLock({1, 9, model::LockSlot::WavePosition, 120, model::LockChange::Hold});
    pattern.setLock({5, 9, model::LockSlot::WaveTone, 30, model::LockChange::Revert});
    DecodeReport report;
    const auto restored = roundTrip(*project, report);
    CHECK(report.warnings.empty());
    CHECK(restored->scenes[1].tracks[9].playback.stretch == model::StretchMode::Wave);
    CHECK(restored->scenes[1].tracks[9].playback.wave == playback.wave);
    REQUIRE(restored->scenes[1].patterns[2].lock(1, 9, model::LockSlot::WavePosition) != nullptr);
    CHECK(restored->scenes[1].patterns[2].lock(1, 9, model::LockSlot::WavePosition)->value == 120);
    REQUIRE(restored->scenes[1].patterns[2].lock(5, 9, model::LockSlot::WaveTone) != nullptr);
    CHECK(*restored == *project);
    // A project without the field (written before WAVE) reads the knobs' defaults.
    CHECK(model::newProject()->scenes[0].tracks[0].playback.wave
          == std::array<int, model::kWaveKnobs> {0, 0, 0, 127, 0, 127});
}

TEST_CASE("model codec: MIDI FX slots and per-pattern MIDI FX OFF round trip; empty ones are left out",
          "[services][codec][midi-fx]")
{
    auto p = model::newProject();
    const auto newSize = cbor::encode(toCbor(*p)).size();
    auto& slot = p->scenes[2].tracks[5].midiFx[1];
    slot.type = 5;
    slot.values = {4, 0, 3, 120, 1, 0, 0, 0, 0, 0, 0, 0};
    slot.bypass = true;
    p->scenes[2].tracks[5].midiFx[2].type = 8;
    p->scenes[2].tracks[5].midiFx[2].values[0] = -24;
    p->scenes[2].patterns[7].midiFxOff[5] = true;
    const auto bytes = cbor::encode(toCbor(*p));
    CHECK(bytes.size() > newSize);
    DecodeReport report;
    auto back = roundTrip(*p, report);
    CHECK(report.warnings.empty());
    CHECK(*back == *p);
    CHECK(back->scenes[2].tracks[5].midiFx[0] == model::MidiFxSlot {});
    CHECK(back->scenes[2].tracks[5].midiFx[1].bypass);
    CHECK(back->scenes[2].patterns[7].midiFxOff[5]);

    // Older files (no MIDI FX fields) read empty slots and no MIDI FX OFF.
    auto old = model::newProject();
    auto fromOld = roundTrip(*old, report);
    CHECK(fromOld->scenes[2].tracks[5].midiFx == std::array<model::MidiFxSlot, model::kMidiFxSlots> {});
    CHECK(cbor::encode(toCbor(*old)).size() == newSize);
}
