#include "model/Generative.h"
#include "model/Project.h"
#include "model/StepCondition.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <set>
#include <string>
#include <utility>

using params::ParamId;
using params::ParamScope;

namespace
{
std::string text(params::ParamId id, double v)
{
    char buffer[64];
    params::spec(id).format(v, buffer, sizeof buffer);
    return buffer;
}

base::Scope trackScope(int s, int t) { return base::Scope::ofTrack(base::SceneIndex {s}, base::TrackIndex {t}); }
} // namespace

TEST_CASE("every parameter is found by its key, ids are indices", "[params]")
{
    std::set<std::string_view> keys;
    for (const auto& s : params::catalogue())
    {
        CHECK(params::find(s.key) == &s);
        CHECK(&params::spec(s.id) == &s);
        keys.insert(s.key);
    }
    CHECK(static_cast<int>(keys.size()) == params::kParamCount);
    CHECK(params::find("no.such") == nullptr);
    CHECK(params::find("") == nullptr);
    CHECK(params::find("track.volume")->id == ParamId::TrackVolume);
    CHECK(params::find("fx2.p6")->id == ParamId::Fx2P6);
    CHECK(params::find("midi.cc2.p1.cc")->id == ParamId::Cc2P1Number);
}

TEST_CASE("every lock slot has its parameter, the stock CCs theirs", "[params]")
{
    for (int i = 0; i < model::kLockSlotCount; ++i)
    {
        const auto slot = static_cast<model::LockSlot>(i);
        const auto* s = params::forLock(slot);
        REQUIRE(s != nullptr);
        CHECK(s->lockSlot == slot);
        CHECK(s->has(params::kLockable));
    }
    CHECK(params::forLock(model::LockSlot::Count_) == nullptr);
    CHECK(params::forLock(model::LockSlot::Slice)->id == ParamId::SliceNumber);
    CHECK(params::forLock(model::LockSlot::Velocity)->id == ParamId::EnvVelocity);
    CHECK(params::forMidiCc(7)->id == ParamId::TrackVolume);
    CHECK(params::forMidiCc(10)->id == ParamId::TrackPan);
    CHECK(params::forMidiCc(0) == nullptr);
    CHECK(params::forMidiCc(-1) == nullptr);
    CHECK(params::forMidiCc(128) == nullptr);
}

TEST_CASE("a step can lock its MIDI track's bank and program", "[params][midi]")
{
    int number = 113; // files store a slot as its number
    for (const auto& [slot, id] : {std::pair {model::LockSlot::MidiBankMsb, ParamId::MidiBankMsb},
                                   std::pair {model::LockSlot::MidiBankLsb, ParamId::MidiBankLsb},
                                   std::pair {model::LockSlot::MidiProgram, ParamId::MidiProgram}})
    {
        const auto* s = params::forLock(slot);
        REQUIRE(s != nullptr);
        INFO(s->key);
        CHECK(static_cast<int>(slot) == number++);
        CHECK(s->id == id);
        CHECK(s->has(params::kLockable));
        CHECK_FALSE(s->has(params::kLockOnly)); // the track has a value of its own
        CHECK(model::programSlot(slot));
        CHECK_FALSE(model::noteSlot(slot));
        CHECK(s->clamp(-1.0) == 0.0);
        CHECK(s->clamp(200.0) == 127.0);
    }
    CHECK_FALSE(model::programSlot(model::LockSlot::NoteLen8));
    CHECK_FALSE(model::programSlot(model::LockSlot::NoteDelay1));
}

TEST_CASE("a chord note's own velocity, length and start exist only as step locks, eight of each",
          "[params][chord-notes]")
{
    // Files store a slot as its number: these follow STRUM, and nothing before them moved.
    CHECK(static_cast<int>(model::LockSlot::Strum) == 96);
    CHECK(static_cast<int>(model::LockSlot::NoteVel1) == 97);
    CHECK(static_cast<int>(model::LockSlot::NoteLen1) == 105);
    CHECK(static_cast<int>(model::LockSlot::NoteDelay1) == 116);
    CHECK(model::kLockSlotCount == 124);
    CHECK_FALSE(model::ownNoteSlot(model::LockSlot::Strum));
    for (std::size_t i = 0; i < model::kNoteSlots.size(); ++i)
    {
        CHECK(static_cast<int>(model::kNoteVelSlots[i]) == 97 + static_cast<int>(i));
        CHECK(static_cast<int>(model::kNoteLenSlots[i]) == 105 + static_cast<int>(i));
        const auto* velocity = params::forLock(model::kNoteVelSlots[i]);
        const auto* length = params::forLock(model::kNoteLenSlots[i]);
        const auto* delay = params::forLock(model::kNoteDelaySlots[i]);
        CHECK(static_cast<int>(model::kNoteDelaySlots[i]) == 116 + static_cast<int>(i));
        REQUIRE(velocity != nullptr);
        REQUIRE(length != nullptr);
        REQUIRE(delay != nullptr);
        for (const auto* s : {velocity, length, delay})
        {
            INFO(s->key);
            CHECK(s->has(params::kLockOnly));
            CHECK_FALSE(s->has(params::kLfoTarget));
            CHECK(model::noteSlot(*s->lockSlot)); // note data: AUTOMATION and the freeze treat it as NOTE2–8
            CHECK(model::ownNoteSlot(*s->lockSlot));
        }
        // A share of the step's velocity keeps its fraction; a length goes up to LENGTH's.
        CHECK(velocity->clamp(1.0 / 3.0) == 1.0 / 3.0);
        CHECK(velocity->clamp(1.5) == 1.0);
        CHECK(length->clamp(0.0) == model::kShortestNote); // a tap, shorter than the knob's quarter step
        CHECK(length->clamp(100.0) == params::spec(ParamId::MidiLength).maxValue);
        CHECK(delay->clamp(1.0 / 120.0) == 1.0 / 120.0); // one tick of the roll
        CHECK(delay->clamp(-1.0) == 0.0);
        CHECK(delay->clamp(9.0) == 8.0); // the end of a 1/4 note step that SWING makes longer
    }
    CHECK(model::ownVelocity(120, 1.0f / 3.0f) == 40);
    CHECK(model::ownVelocity(127, 1.0f) == 127);
    CHECK(model::ownVelocity(3, 0.01f) == 1); // soft, never silent
    for (int step = 1; step <= 127; ++step) // every velocity up to the step's comes back from its share
        for (int v = 1; v <= step; ++v)
            if (model::ownVelocity(step, static_cast<float>(static_cast<double>(v) / step)) != v)
                FAIL("velocity " << v << " of " << step);
}

TEST_CASE("defaults are the model's defaults", "[params]")
{
    const model::Project project {};
    for (const auto& s : params::catalogue())
    {
        if (s.has(params::kLockOnly))
            continue;
        const auto scope = trackScope(0, 0);
        const auto v = params::get(project, s.id, scope);
        INFO(s.key);
        REQUIRE(v);
        CHECK(*v == Catch::Approx(s.defaultValue));
    }
}

TEST_CASE("get and set round-trip every bound parameter at its ends", "[params]")
{
    auto project = model::newProject();
    const auto fresh = model::newProject();
    for (const auto& s : params::catalogue())
    {
        if (s.has(params::kLockOnly))
            continue;
        INFO(s.key);
        const auto scope = trackScope(3, 11);
        for (const double v : {s.minValue, s.maxValue, s.fromNormalised(0.37)})
        {
            params::set(*project, s.id, scope, v);
            const auto back = params::get(*project, s.id, scope);
            REQUIRE(back);
            // Scene BPM 0…: 0 is "none"; envelope times go through 0–1.
            CHECK(*back == Catch::Approx(s.clamp(v)).margin(s.integral() ? 0.0 : 1e-6));
        }
        // Writing the value it holds changes nothing.
        CHECK_FALSE(params::set(*project, s.id, scope, *params::get(*project, s.id, scope)));
        // Other tracks and scenes keep theirs.
        if (s.scope == ParamScope::Track)
            CHECK(params::get(*project, s.id, trackScope(3, 10)) == params::get(*fresh, s.id, trackScope(3, 10)));
    }
}

TEST_CASE("set clamps, rounds, scales to the model's unit", "[params]")
{
    model::Track t;
    CHECK(params::set(t, ParamId::TrackVolume, 200));
    CHECK(t.volume == 127);
    CHECK(params::set(t, ParamId::TrackPan, -12.6));
    CHECK(t.pan == -13);
    CHECK(params::set(t, ParamId::PlaybackPitch, -1.5));
    CHECK(t.playback.pitchCents == -150);
    CHECK(params::set(t, ParamId::EnvHold, 64));
    CHECK(t.ampEnv.hold == Catch::Approx(0.5));
    CHECK(*params::get(t, ParamId::EnvHold) == 64);
    CHECK(params::set(t, ParamId::EnvAttack, 127));
    CHECK(t.ampEnv.attack == Catch::Approx(1.0));
    CHECK(params::set(t, ParamId::Fx2P3, 0.25));
    CHECK(t.insertFx[1].params[2] == Catch::Approx(0.25));
    CHECK(params::set(t, ParamId::MidiNote3, 7));
    CHECK(t.midi.notes[2] == 7);
    CHECK(params::set(t, ParamId::Cc1P5Number, 33));
    CHECK(t.midi.cc1[2].cc == 33);
    CHECK(params::set(t, ParamId::TrackType, 3));
    CHECK(t.type == model::TrackType::As1);
    CHECK(params::set(t, ParamId::PlaybackLoop, 1));
    CHECK(t.playback.loop);
    CHECK_FALSE(params::set(t, ParamId::PlaybackLoop, 0.9)); // already on
    // Frames are exact far beyond float precision.
    CHECK(params::set(t, ParamId::PlaybackLength, 1'234'567'891));
    CHECK(t.playback.length == 1'234'567'891);
    // NaN reads as the default.
    CHECK(params::set(t, ParamId::TrackVolume, std::nan("")));
    CHECK(t.volume == 100);
}

TEST_CASE("scopes: a parameter needs its own scope", "[params]")
{
    auto project = model::newProject();
    CHECK_FALSE(params::get(*project, ParamId::TrackVolume, base::Scope::project()));
    CHECK_FALSE(params::set(*project, ParamId::TrackVolume, base::Scope::ofScene(base::SceneIndex {2}), 3));
    CHECK_FALSE(params::get(*project, ParamId::SliceNumber, trackScope(0, 0)));
    CHECK_FALSE(params::get(model::Track {}, ParamId::SceneBpm));
    CHECK_FALSE(params::get(model::Scene {}, ParamId::TrackVolume));

    CHECK(params::set(*project, ParamId::ProjectTempo, trackScope(1, 1), 133.3));
    CHECK(project->settings.tempo == Catch::Approx(133.3));
    const auto scene2 = base::Scope::ofScene(base::SceneIndex {2});
    CHECK(params::set(*project, ParamId::SceneBpm, scene2, 90));
    CHECK(project->scenes[2].bpm == 90.0);
    CHECK_FALSE(project->scenes[1].bpm);
    CHECK(params::set(*project, ParamId::SceneBpm, scene2, 0)); // back to the project tempo
    CHECK_FALSE(project->scenes[2].bpm);
    CHECK(params::set(*project, ParamId::RoutingFxMode, scene2, 2));
    CHECK(project->scenes[2].routing.fxMode == model::FxMode::Master);
}

TEST_CASE("retrigger duration runs in musical order and keeps CC 56 compatible", "[params]")
{
    const auto& speed = params::spec(ParamId::SeqRetriggerSpeed);
    constexpr int ordered[] = {6, 7, 0, 1, 2, 3, 4, 8, 5, 9, 10, 11, 12};
    for (int i = 0; i < 13; ++i)
    {
        CHECK(speed.step(6, i, false) == ordered[i]);
        CHECK(speed.step(12, i - 12, true) == ordered[i]);
    }
    REQUIRE(speed.enumLabels.size() == 13);
    CHECK(speed.enumLabels[5] == "1/16"); // one step
    CHECK(speed.enumLabels[12] == "1/4"); // four
    for (int cc = 0; cc < 128; ++cc)
        CHECK(speed.fromMidi(cc) == std::round(cc / 127.0 * 5));
    for (int i = 0; i < 6; ++i)
        CHECK(speed.fromMidi(speed.toMidi(i)) == i);
    CHECK(speed.toMidi(6) == 0);
    CHECK(speed.toMidi(7) == 0);
    CHECK(speed.toMidi(8) == speed.toMidi(4));
    for (int slower = 9; slower <= 12; ++slower)
        CHECK(speed.toMidi(slower) == speed.toMidi(5));
}

TEST_CASE("encoder steps, MIDI and normalised positions", "[params]")
{
    const auto& volume = params::spec(ParamId::TrackVolume);
    CHECK(volume.step(100, 3, false) == 103);
    CHECK(volume.step(126, 5, false) == 127);
    const auto& pitch = params::spec(ParamId::PlaybackPitch);
    CHECK(pitch.step(0, -1, false) == -1);
    CHECK(pitch.step(0, 3, true) == Catch::Approx(0.3));

    for (int cc = 0; cc < 128; ++cc)
        CHECK(volume.fromMidi(cc) == cc);
    const auto& pan = params::spec(ParamId::TrackPan);
    CHECK(pan.fromMidi(0) == -64);
    CHECK(pan.fromMidi(64) == 0);
    CHECK(pan.fromMidi(127) == 64);
    for (int cc = 0; cc < 128; ++cc)
    {
        CHECK(pan.toMidi(pan.fromMidi(cc)) == cc);
        CHECK(volume.toMidi(volume.fromMidi(cc)) == cc);
    }
    const auto& loop = params::spec(ParamId::PlaybackLoop);
    CHECK(loop.fromMidi(63) == 0);
    CHECK(loop.fromMidi(64) == 1);
    CHECK(volume.normalised(127) == 1);
    CHECK(volume.fromNormalised(0.5) == 64);
}

TEST_CASE("values format as the screen shows them", "[params]")
{
    CHECK(text(ParamId::TrackVolume, 100) == "100");
    CHECK(text(ParamId::TrackPan, 12) == "+12");
    CHECK(text(ParamId::TrackPan, -12) == "-12");
    CHECK(text(ParamId::TrackPan, 0) == "0");
    CHECK(text(ParamId::PlaybackPitch, 1.5) == "+1.5 st");
    CHECK(text(ParamId::PlaybackStretch, 2) == "MASTER TEMPO");
    CHECK(text(ParamId::PlaybackLoop, 1) == "ON");
    CHECK(text(ParamId::EnvHold, 128) == "INF");
    CHECK(text(ParamId::EnvHold, 127) == "127");
    CHECK(text(ParamId::MidiNote, 60) == "C5");
    CHECK(text(ParamId::MidiNote, 61) == "C#5");
    CHECK(text(ParamId::MidiNote2, 0) == "OFF");
    CHECK(text(ParamId::MidiVelocity, 0) == "OFF");
    CHECK(text(ParamId::MidiLength, 0.25) == "0.25 STEP");
    CHECK(text(ParamId::ProjectSwing, 54) == "54%");
    CHECK(text(ParamId::ProjectTempo, 120) == "120.0");
    CHECK(text(ParamId::SceneBpm, 0) == "--");
    CHECK(text(ParamId::TrackChoke, 0) == "--");
    CHECK(text(ParamId::TrackOutput, 0) == "--");
    CHECK(text(ParamId::RoutingHeadphone, 0) == "MASTER");
    CHECK(text(ParamId::SeqRetriggerSpeed, 2) == "1/64");
    CHECK(text(ParamId::ScaleType, 21) == "MIYAKOBUSHI");
    CHECK(text(ParamId::Fx1P1, 0.5) == "0.500");
    // Cut to the buffer, the whole length returned.
    char small[4];
    CHECK(params::spec(ParamId::PlaybackStretch).format(2, small, sizeof small) == 12);
    CHECK(std::string(small) == "MAS");
}

TEST_CASE("labels and ranges are sane", "[params]")
{
    for (const auto& s : params::catalogue())
    {
        INFO(s.key);
        CHECK(s.shortLabel.size() <= 8);
        if (s.has(params::kLockOnly))
            CHECK_FALSE(s.bind.bound());
        // Every value of an enum formats to its label.
        if (s.type == params::ParamType::Enum)
            for (int i = 0; i < s.enumCount(); ++i)
            {
                char b[32];
                s.format(s.minValue + i, b, sizeof b);
                CHECK(std::string_view(b) == s.enumLabels[static_cast<std::size_t>(i)]);
            }
    }
}

TEST_CASE("TIME STRETCH GRAIN: the fourth mode, CC 14 unchanged, six lockable knobs", "[params][grain]")
{
    CHECK(text(ParamId::PlaybackStretch, 3) == "GRAIN");
    const auto& stretch = params::spec(ParamId::PlaybackStretch);
    CHECK(stretch.maxValue >= 3);
    // CC 14 keeps its three modes (OFF, RESAMPLE, MASTER TEMPO) over its whole range; GRAIN sends as MASTER TEMPO.
    CHECK(stretch.fromMidi(0) == 0);
    CHECK(stretch.fromMidi(32) == 1);
    CHECK(stretch.fromMidi(64) == 1);
    CHECK(stretch.fromMidi(127) == 2);
    CHECK(stretch.toMidi(1) == 64);
    CHECK(stretch.toMidi(2) == 127);
    CHECK(stretch.toMidi(3) == 127);

    const ParamId knobs[] = {ParamId::PlaybackGrainJitter, ParamId::PlaybackGrainSpeed,   ParamId::PlaybackGrainSize,
                             ParamId::PlaybackGrainDensity, ParamId::PlaybackGrainSpray, ParamId::PlaybackGrainSpread};
    model::Track t;
    for (int k = 0; k < model::kGrainKnobs; ++k)
    {
        const auto& s = params::spec(knobs[k]);
        INFO(s.key);
        CHECK(s.group == "GRAIN");
        CHECK(s.has(params::kLockable));
        CHECK(s.has(params::kLfoTarget));
        REQUIRE(s.lockSlot.has_value());
        CHECK(static_cast<int>(*s.lockSlot) == static_cast<int>(model::LockSlot::GrainJitter) + k);
        CHECK(s.defaultValue == t.playback.grain[static_cast<std::size_t>(k)]);
    }
    CHECK(params::set(t, ParamId::PlaybackGrainSpeed, -100));
    CHECK(t.playback.grain[1] == -64);
    CHECK(params::set(t, ParamId::PlaybackGrainDensity, 12.4));
    CHECK(t.playback.grain[3] == 12);
    CHECK(params::set(t, ParamId::PlaybackStretch, 3));
    CHECK(t.playback.stretch == model::StretchMode::Grain);
}

TEST_CASE("TIME STRETCH TWO BAND is the sixth mode and sends as MASTER TEMPO", "[params][stretch]")
{
    const auto& stretch = params::spec(ParamId::PlaybackStretch);
    CHECK(text(ParamId::PlaybackStretch, 5) == "TWO BAND");
    CHECK(stretch.maxValue == 5);
    CHECK(stretch.fromMidi(127) == 2);
    CHECK(stretch.toMidi(5) == 127);
    model::Track track;
    REQUIRE(params::set(track, ParamId::PlaybackStretch, 5));
    CHECK(track.playback.stretch == model::StretchMode::TwoBand);
}

TEST_CASE("TIME STRETCH WAVE: the fifth mode, CC 14 unchanged, five lockable knobs and FRAME SIZE", "[params][wave]")
{
    CHECK(text(ParamId::PlaybackStretch, 4) == "WAVE");
    const auto& stretch = params::spec(ParamId::PlaybackStretch);
    CHECK(stretch.maxValue >= 4);
    CHECK(stretch.fromMidi(127) == 2); // CC 14 still ends at MASTER TEMPO; WAVE sends as MASTER TEMPO
    CHECK(stretch.toMidi(4) == 127);

    const ParamId knobs[] = {ParamId::PlaybackWavePosition, ParamId::PlaybackWaveScan,   ParamId::PlaybackWaveFrameSize,
                             ParamId::PlaybackWaveMorph,    ParamId::PlaybackWaveDetune, ParamId::PlaybackWaveTone};
    model::Track t;
    CHECK(t.playback.stretch == model::StretchMode::Off); // never the default
    int slot = static_cast<int>(model::LockSlot::WavePosition);
    for (int k = 0; k < model::kWaveKnobs; ++k)
    {
        const auto& s = params::spec(knobs[k]);
        INFO(s.key);
        CHECK(s.group == "WAVE");
        CHECK(s.defaultValue == t.playback.wave[static_cast<std::size_t>(k)]);
        if (k == 2) // FRAME SIZE rebuilds the table: neither a lock nor a modulation target
        {
            CHECK_FALSE(s.has(params::kLockable));
            CHECK_FALSE(s.has(params::kLfoTarget));
            CHECK_FALSE(s.lockSlot.has_value());
            CHECK(s.enumCount() == 6);
            CHECK(text(knobs[k], 0) == "AUTO");
            CHECK(text(knobs[k], 5) == "4096");
            continue;
        }
        CHECK(s.has(params::kLockable));
        CHECK(s.has(params::kLfoTarget));
        REQUIRE(s.lockSlot.has_value());
        CHECK(static_cast<int>(*s.lockSlot) == slot++);
    }
    CHECK(slot == static_cast<int>(model::LockSlot::WaveTone) + 1);
    CHECK(params::set(t, ParamId::PlaybackWaveScan, -100));
    CHECK(t.playback.wave[1] == -64);
    CHECK(params::set(t, ParamId::PlaybackWaveFrameSize, 3));
    CHECK(t.playback.wave[2] == 3);
    CHECK(params::set(t, ParamId::PlaybackStretch, 4));
    CHECK(t.playback.stretch == model::StretchMode::Wave);
}

TEST_CASE("CONDITION labels select the corresponding pass of every cycle", "[params][condition]")
{
    using namespace model::condition;
    CHECK(text(ParamId::SeqCondition, kAlways) == "ALWAYS");
    CHECK(text(ParamId::SeqCondition, kFirst) == "1ST");
    CHECK(text(ParamId::SeqCondition, kExceptFirst) == "!1ST");
    int id = 3;
    for (int period = 2; period <= 8; ++period)
        for (int position = 1; position <= period; ++position, ++id)
        {
            CHECK(text(ParamId::SeqCondition, id) == std::to_string(position) + ":" + std::to_string(period));
            for (int pass = 0; pass < 2 * period; ++pass)
                CHECK(plays(id, pass) == (pass % period == position - 1));
        }
    CHECK(id == kLast + 1);
    CHECK(plays(id, 1));
}

TEST_CASE("CELL names every rhythm at its saved number", "[params][generative]")
{
    const auto labels = params::spec(ParamId::SeqGenCell).enumLabels;
    REQUIRE(labels.size() == static_cast<std::size_t>(model::kGenCells));
    CHECK(labels.front() == "EUCLID");
    CHECK(labels[static_cast<std::size_t>(model::kGenCellRandom)] == "RANDOM");
    for (int cell = 1; cell < model::kGenCells; ++cell)
    {
        const auto* rhythm = model::genRhythm(cell);
        CAPTURE(cell);
        CHECK(labels[static_cast<std::size_t>(cell)] == (rhythm ? rhythm->name : "RANDOM"));
    }
}
