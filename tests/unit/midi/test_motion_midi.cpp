// MOTION RECORD's lanes on a MIDI track's rows (engine::mod::MotionPlayer::midiValue): sent with each trigger instead of
// the stored value, only while the row is ACTIVE; a row without a lane sends its own value. Between triggers a moving
// lane is sent when it changes (MidiStage::laneOut: at most once per 1/8 step and per 6 ms), never over the note's step
// lock, never for a row that is not ACTIVE, and a project without such lanes sends nothing more.
#include "MidiRig.h"

#include "engine/mod/MotionPlayer.h"
#include "model/Enums.h"
#include "model/Scene.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <memory>

namespace
{
struct SetDeleter
{
    void operator() (const engine::mod::MotionSet* s) const noexcept { engine::mod::destroyMotion(s); }
};

model::MotionLane flat(const char* key, double value)
{
    model::MotionLane l;
    l.param = key;
    l.pattern = 0;
    l.points = {{0.0, value, {}}};
    return l;
}

model::MotionLane ramp(const char* key, double from, double to, double steps)
{
    model::MotionLane l;
    l.param = key;
    l.pattern = 0;
    l.points = {{0.0, from, {}}, {steps, to, {}}};
    return l;
}

std::vector<int> ccValues(const miditest::Rig& r, int cc, std::vector<std::int64_t>* frames = nullptr)
{
    std::vector<int> v;
    for (const auto& s : r.sent(0xB0))
        if (s.bytes[1] == cc)
        {
            v.push_back(s.bytes[2]);
            if (frames != nullptr)
                frames->push_back(s.frame);
        }
    return v;
}

constexpr int kBlocksPerStep = static_cast<int>(0.125 * base::kEngineRate / engine::kBlockFrames) + 1; // 120 BPM
} // namespace

TEST_CASE("a motion lane of a MIDI row plays with each trigger", "[motion][midi]")
{
    miditest::Rig r;
    engine::midi_rt::TxTrack tx;
    tx.ccActive[4] = true; // CC2 P1 (CC 71) and P2 (CC 72) ACTIVE
    tx.ccActive[5] = true;
    tx.ccValue[4] = 10;
    tx.ccValue[5] = 20;
    tx.pitchBendActive = true;
    r.setType(0, model::TrackType::Midi);
    r.midi().setTrack(0, 0, tx);

    model::Scene scene;
    scene.tracks[0].motion.push_back(flat("midi.cc2.p1", 90));
    scene.tracks[0].motion.push_back(flat("midi.pitchBend", 4096));
    std::unique_ptr<const engine::mod::MotionSet, SetDeleter> set {engine::mod::buildMotion(scene, 0)};
    REQUIRE(set != nullptr);
    r.e->motion().install(0, 0, set.get());
    r.play();
    r.blocks(2);
    r.clear();
    r.press(0);
    r.blocks(1);

    int cc71 = -1, cc72 = -1, bend = -1;
    for (const auto& s : r.sent(0xB0))
    {
        if (s.bytes[1] == 71)
            cc71 = s.bytes[2];
        if (s.bytes[1] == 72)
            cc72 = s.bytes[2];
    }
    for (const auto& s : r.sent(0xE0))
        bend = s.bytes[1] | s.bytes[2] << 7;
    CHECK(cc71 == 90);  // the lane, not the stored 10
    CHECK(cc72 == 20);  // no lane: its own value
    CHECK(bend == 8192 + 4096);
    r.e->motion().install(0, 0, nullptr);
}

TEST_CASE("a moving lane of a MIDI row is sent between triggers, a CC sweep over a held note", "[motion][midi]")
{
    miditest::Rig r;
    engine::midi_rt::TxTrack tx;
    tx.ccActive[4] = true; // CC2 P1 = CC 71
    r.setType(0, model::TrackType::Midi);
    r.midi().setTrack(0, 0, tx);
    model::Scene scene;
    scene.tracks[0].motion.push_back(ramp("midi.cc2.p1", 0, 127, 8)); // up over the first two beats, then held
    std::unique_ptr<const engine::mod::MotionSet, SetDeleter> set {engine::mod::buildMotion(scene, 0)};
    r.e->motion().install(0, 0, set.get());
    r.play();
    r.press(0); // one note, held: no other trigger
    r.blocks(10 * kBlocksPerStep);

    std::vector<std::int64_t> at;
    const auto v = ccValues(r, 71, &at);
    CHECK(r.sent(0x90).size() == 1);
    REQUIRE(v.size() >= 32);         // the sweep, not one value per trigger
    CHECK(v.size() <= 8 * 8 + 1);    // at most once per 1/8 step
    CHECK(v.back() == 127);
    const auto minGap = static_cast<std::int64_t>(base::kEngineRate * engine::midi_rt::MidiStage::kLiveCcIntervalS);
    for (std::size_t i = 1; i < v.size(); ++i)
    {
        CHECK(v[i] > v[i - 1]);          // only changes
        CHECK(at[i] - at[i - 1] >= minGap); // never faster than the MIDI mixer's live values
    }
    // Held at the top: nothing more while it stands.
    r.clear();
    r.blocks(2 * kBlocksPerStep);
    CHECK(ccValues(r, 71).empty());
    r.e->motion().install(0, 0, nullptr);
}

TEST_CASE("a MIDI row's lane leaves a step lock's note alone, an inactive row and lane-less tracks silent",
          "[motion][midi]")
{
    miditest::Rig r;
    engine::midi_rt::TxTrack tx;
    tx.ccActive[4] = true;  // CC2 P1 = CC 71: a lane, ACTIVE
    tx.ccActive[5] = false; // CC2 P2 = CC 72: a lane, not ACTIVE
    tx.ccActive[6] = true;  // CC2 P3 = CC 73: ACTIVE, no lane
    tx.ccValue[6] = 5;
    r.setType(0, model::TrackType::Midi);
    r.setType(1, model::TrackType::Midi);
    r.midi().setTrack(0, 0, tx);
    r.midi().setTrack(0, 1, tx);
    model::Scene scene;
    scene.tracks[0].motion.push_back(ramp("midi.cc2.p1", 0, 127, 16));
    scene.tracks[0].motion.push_back(ramp("midi.cc2.p2", 0, 127, 16));
    std::unique_ptr<const engine::mod::MotionSet, SetDeleter> set {engine::mod::buildMotion(scene, 0)};
    r.e->motion().install(0, 0, set.get());
    r.play();

    // A step lock of CC2 P1 on the note: sent at the trigger and held until the track's next note.
    std::array<float, 64> values {};
    values[static_cast<std::size_t>(model::LockSlot::Cc2P1)] = 33;
    engine::notes::LockSet locks;
    locks.mask = std::uint64_t {1} << static_cast<int>(model::LockSlot::Cc2P1);
    locks.values = values.data();
    engine::notes::NoteEvent n;
    n.track = 0;
    n.velocity = 100;
    n.source = engine::notes::NoteSource::Sequencer;
    n.locks = &locks;
    r.blocks(kBlocksPerStep); // the lane ran a step already
    r.clear();
    r.e->router().push(n);
    r.blocks(4 * kBlocksPerStep);
    const auto locked = ccValues(r, 71);
    REQUIRE(locked.size() == 1);
    CHECK(locked[0] == 33);
    r.clear();
    r.press(0); // the next note (no lock): the lane's value again, then the lane moves on
    r.blocks(2 * kBlocksPerStep);
    const auto after = ccValues(r, 71);
    REQUIRE(after.size() >= 2);
    CHECK(after[0] > 33);

    CHECK(ccValues(r, 72).empty()); // not ACTIVE: never sent
    CHECK(ccValues(r, 73).size() == 1); // no lane: its value with the trigger only

    // Track 2 has no lanes: its trigger's values and nothing more.
    r.clear();
    r.press(1);
    r.blocks(4 * kBlocksPerStep);
    int track2 = 0;
    for (const auto& s : r.sent(0xB0))
        track2 += (s.bytes[0] & 0x0F) == 1 ? 1 : 0;
    CHECK(track2 == 2); // CC 71 and CC 73 with the trigger, nothing after
    r.e->motion().install(0, 0, nullptr);
}
