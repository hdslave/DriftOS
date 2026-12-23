// A PLUGIN track whose plug-in adds TRANSPOSE itself (InstrumentSource::takesTranspose, sp16plugins 4.10): the router
// leaves it out of the steps' keys, says so on every event (a recording keeps a live key as played), and a note held
// across FREEZE and UNFREEZE is not transposed twice.
#include "NoteRig.h"

#include <catch_amalgamated.hpp>

#include <vector>

using namespace notetest;

namespace
{
class Keys final : public engine::sources::InstrumentSource
{
public:
    explicit Keys(bool takes) : takes_(takes) // push() runs on the audio thread: no allocation
    {
        for (auto* v : {&started, &ended, &given})
            v->reserve(64);
    }
    void push(const NoteEvent& e) noexcept override
    {
        if (e.kind == NoteKind::On)
            started.push_back(e.semitones);
        else if (e.kind == NoteKind::Off)
            ended.push_back(e.semitones);
    }
    void allNotesOff(int) noexcept override {}
    bool render(const engine::BlockContext&, float*, float*) noexcept override { return false; }
    bool sounding() const noexcept override { return false; }
    bool takesTranspose() const noexcept override { return takes_; }
    void setTranspose(int semitones) noexcept override { given.push_back(semitones); }
    std::vector<int> started, ended, given;

private:
    bool takes_;
};

struct Hits final : LiveHitSink
{
    Hits() { heard.reserve(64); }
    void onLiveHit(const NoteEvent& e, bool) noexcept override { heard.push_back(e); }
    std::vector<NoteEvent> heard;
};
} // namespace

TEST_CASE("notes.transpose: a plug-in that adds it itself gets each step's key without it, any other one with it",
          "[notes][plugin][transpose]")
{
    constexpr int kOwn = 4, kPlain = 5;
    auto r = makeRig();
    Hits hits;
    r->router.setLiveHitSink(&hits);
    for (const int t : {kOwn, kPlain})
    {
        r->param(t, TrackField::Type, static_cast<float>(TrackType::Plugin));
        r->param(t, TrackField::Transpose, 5.0f);
    }
    r->router.setOwnTranspose(1u << kOwn);
    std::array<float, model::kLockSlotCount> values {};
    values[static_cast<std::size_t>(kLockSlotPitch)] = 7.0f;
    const LockSet pitch {std::uint64_t {1} << kLockSlotPitch, values.data()};
    for (const int t : {kOwn, kPlain})
    {
        auto on = Rig::event(t, NoteKind::On, 0, NoteSource::Sequencer);
        on.locks = &pitch;
        on.noteId = 70 + t;
        r->router.push(on);
        r->router.push(Rig::event(t, NoteKind::On, 1, NoteSource::Retrigger));
        r->router.pushLive(live(t, 100, 60, t)); // a pad: never transposed by the host
    }
    r->block();
    const auto ev = r->router.blockEvents();
    REQUIRE(ev.size() == 6);
    for (const auto& e : ev)
    {
        const bool own = e.track == kOwn, step = e.source != NoteSource::Pad;
        CAPTURE(static_cast<int>(e.track), step);
        const int written = e.source == NoteSource::Sequencer ? 7 : 0; // the step's PITCH lock stays in the key
        CHECK(e.semitones == written + (step && ! own ? 5 : 0));
        CHECK(e.transposed == (step && ! own ? 5 : 0));
        CHECK(e.ownTranspose == own);
    }
    REQUIRE(hits.heard.size() == 2);
    for (const auto& e : hits.heard)
        CHECK(e.ownTranspose == (e.track == kOwn));

    // An edit while the notes are held: each Off names the key its On had.
    r->param(kOwn, TrackField::Transpose, -3.0f);
    r->param(kPlain, TrackField::Transpose, -3.0f);
    for (const int t : {kOwn, kPlain})
    {
        auto off = Rig::event(t, NoteKind::Off, 0, NoteSource::Sequencer);
        off.noteId = 70 + t;
        r->router.push(off);
    }
    r->block();
    REQUIRE(r->router.blockEvents().size() == 2);
    for (const auto& e : r->router.blockEvents())
        CHECK(e.semitones == (e.track == kOwn ? 7 : 12));
    r->router.setLiveHitSink(nullptr);
}

TEST_CASE("notes.transpose: the bank names the PLUGIN tracks whose plug-in adds it, and tells only the current one",
          "[notes][plugin][transpose]")
{
    engine::sources::SourceBank bank;
    bank.prepare(48000.0, kBlockFrames);
    Keys own(true), next(true), plain(false);
    bank.setInstrument(2, &own, false);
    bank.setInstrument(6, &plain, false);
    CHECK(bank.ownTranspose() == 0); // SAMPLE tracks still
    bank.setType(2, TrackType::Plugin);
    bank.setType(6, TrackType::Plugin);
    bank.setType(7, TrackType::Plugin); // its plug-in is not there yet
    CHECK(bank.ownTranspose() == 1u << 2);
    bank.setTranspose(2, 5);
    bank.setTranspose(7, 5);
    CHECK(own.given == std::vector<int> {5});
    bank.setInstrument(2, &next, true); // a scene change: `own` fades out
    CHECK(bank.ownTranspose() == 1u << 2);
    bank.setTranspose(2, -3);
    CHECK(next.given == std::vector<int> {-3});
    CHECK(own.given == std::vector<int> {5});
    bank.exchangeTracks(2, 6);
    CHECK(bank.ownTranspose() == 1u << 6);
}

TEST_CASE("notes.transpose: UNFREEZE plays a held step on without a TRANSPOSE its plug-in adds itself",
          "[notes][plugin][transpose][pluginfreeze]")
{
    const bool takes = GENERATE(true, false);
    CAPTURE(takes);
    constexpr int kFrozen = 3;
    constexpr std::uint64_t kSynth = 1;
    auto r = makeRig();
    auto& bank = r->sources;
    Keys synth(takes);
    // Frozen, the track plays as a SAMPLE track: its steps get their TRANSPOSE from the router, and are kept.
    r->param(kFrozen, TrackField::Type, static_cast<float>(TrackType::Sample));
    r->param(kFrozen, TrackField::Transpose, 5.0f);
    bank.freezeState(0, kFrozen, true, false, kSynth);
    r->router.setOwnTranspose(bank.ownTranspose());
    auto on = Rig::event(kFrozen, NoteKind::On, 0, NoteSource::Sequencer);
    on.noteId = 77;
    on.semitones = 2;
    r->router.push(on);
    r->block();
    REQUIRE(bank.heldNotes(kFrozen) == 1);
    // UNFREEZE, in the engine's order.
    r->param(kFrozen, TrackField::Type, static_cast<float>(TrackType::Plugin));
    bank.freezeState(0, kFrozen, false, true, kSynth);
    bank.setInstrument(kFrozen, &synth, false);
    bank.chaseThaws(true);
    CHECK(synth.started == std::vector<int> {takes ? 2 : 7});
    auto off = Rig::event(kFrozen, NoteKind::Off, 0, NoteSource::Sequencer);
    off.noteId = 77;
    r->router.setOwnTranspose(bank.ownTranspose());
    r->router.push(off);
    r->block();
    CHECK(synth.ended == synth.started); // the trigger's Off ends the key that started
}
