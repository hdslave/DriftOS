// MOTION RECORD's lanes on a MIDI track's rows (engine::mod::MotionPlayer::midiValue): sent with each trigger instead of
// the stored value, only while the row is ACTIVE; a row without a lane sends its own value.
#include "MidiRig.h"

#include "engine/mod/MotionPlayer.h"
#include "model/Scene.h"

#include <catch_amalgamated.hpp>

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
