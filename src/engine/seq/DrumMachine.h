// DRUM MACHINE: the kits of the GENERATE tracks that play all their drums on one plug-in or MIDI channel.
//
//   player     each such track has a sequencer of its own (Sequencer.h), whose tracks 0-7 are its drums (DrumKit.h). It
//              runs in step with the engine's: the same clock, pass, seed and pattern length, and the track's own
//              LENGTH, OFF SET, SWING, CONDITION, PROBABILITY, SHIFT, loop and RETRIGGER. So the drums groove, roll
//              and answer each other as eight GENERATE tracks do, note for note.
//   notes      every note of a drum goes out on the real track with that drum's MIDI note (NoteEvent::absoluteNote) and
//              its own velocity, under a note id of the engine's router, so mutes, MIDI FX and the sinks see ordinary
//              notes of the track.
//   steps      PLAY leaves the track's written notes out. GATE opens the written steps for every drum. ADD and MY PARTS
//              read each written note as a stroke of the drum it belongs to. The engine's sequencer plays those notes,
//              with their locks, and leaves out the ones their drums drop (MORPH, BREAK, a fill: resting()).
//   others     the kit hears the written steps of the scene's other tracks as an ordinary GENERATE track does, by role.
//              Other generated tracks play for themselves.
//   memory     a player takes about 190 KB, so one is made (message thread) when a track first needs it, and kept.
//   order      begin() and collect() before the engine's sequencer collects its block, send() after its rolls are
//              placed.
#pragma once

#include "engine/BlockBuffers.h"
#include "engine/BlockContext.h"
#include "engine/notes/NoteRouter.h"
#include "engine/seq/DrumKit.h"
#include "engine/seq/PatternData.h"
#include "engine/seq/PerfStage.h"
#include "engine/seq/Sequencer.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <span>

namespace engine::seq
{
// What a written step of a track plays: MIDI notes (-1 = none) at a velocity.
using StepKeys = std::array<int, base::kMidiNotesPerStep>;
struct StepNotes
{
    StepKeys keys{-1, -1, -1, -1, -1, -1, -1, -1};
    int velocity = 0;
    bool any() const noexcept
    {
        return std::ranges::any_of(keys, [](int k) { return k >= 0; });
    }
    bool operator==(const StepNotes&) const = default;
};
struct StepKeySource
{
    // `velocity`: the step's own.
    StepNotes (*notes)(const void* user, int scene, int track, const notes::LockSet*, int velocity) noexcept = nullptr;
    const void* user = nullptr;
    StepNotes operator()(int scene, int track, const notes::LockSet* locks, int velocity = 0) const noexcept
    {
        return notes != nullptr ? notes(user, scene, track, locks, velocity) : StepNotes{};
    }
};

// One track's player.
class DrumMachine
{
public:
    explicit DrumMachine(double sampleRate) noexcept { prepare(sampleRate); }
    DrumMachine(const DrumMachine&) = delete;
    DrumMachine& operator=(const DrumMachine&) = delete;

    void prepare(double sampleRate) noexcept;
    void perform(int key, int value) noexcept { seq_.perform(key, value); }
    void catchBar(const Sequencer& main) noexcept { seq_.catchBar(main); }
    void endGestures() noexcept { seq_.endGestures(); }
    const Sequencer& sequencer() const noexcept { return seq_; }

    using Kits = std::array<std::array<drums::Kit, kTracks>, kScenes>;
    void begin(const Sequencer& main, const PerfStage& rolls, const Kits& kits, const StepKeySource& keys, int track,
               const BlockBuffers::Timing& timing, bool join) noexcept;
    // The transport stood still for a whole block and nothing sounds: there is nothing to do until it plays again.
    bool asleep() const noexcept { return asleep_; }
    // This block's strokes, for send(). `scratch` is lent: a router nothing listens to, empty before and after. The
    // notes take their ids after those of `ids`.
    void collect(const BlockContext& ctx, const BlockBuffers::Timing& timing, notes::NoteRouter& scratch,
                 const notes::NoteRouter& ids) noexcept;
    // The ends of notes go out ahead of every new note of the block: a written one can strike the same key on the
    // frame.
    void sendEnds(int track, notes::NoteRouter& out) noexcept;
    bool send(int track, notes::NoteRouter& out) noexcept; // whether it had any
    // Notes of its own still sound or roll, so it has to go on although the track plays no kit any more.
    bool sounding() const noexcept
    {
        return seq_.pendingOffs() > 0 || numWaiting_ > 0 || rolls_.retrig.pendingMask() != 0;
    }

private:
    // The track's pattern as the player's tracks play it, and what it was made from.
    struct Source
    {
        int scene = -1, pattern = -1, track = -1;
        const PatternData* data = nullptr;
        std::uint32_t installedAt = 0;
        std::uint8_t mode = 0;
        std::array<std::uint8_t, kTracks> players{}; // the drum each other track plays with its written steps + 1
        drums::Kit kit{};
        StepNotes unlocked{}; // what a written step without locks plays
        bool operator==(const Source&) const = default;
    };
    struct Seen // while these stay the same, so does the source. `unlocked` can follow a live control
    {
        std::uint32_t installs = 0, generators = 0;
        drums::Kit kit{};
        bool operator==(const Seen&) const = default;
    };
    struct Slot
    {
        Source from{};
        Seen seen{};
        bool used = false; // this block
        PatternData pattern{};
    };
    void setVoices(const Sequencer& main, const drums::Kit& kit, int track, int scene) noexcept;
    void setPattern(const Sequencer& main, const drums::Kit& kit, const StepKeySource& keys, int track, int scene,
                    int index) noexcept;
    bool write(Slot& slot, const StepKeySource& keys) noexcept; // whether it changed anything
    void clearSlot(Slot& slot) noexcept;

    Sequencer seq_;
    PerfStage rolls_;
    // The pattern that plays, the one a switch leaves behind or whose steps the track follows, and the next of those.
    std::array<Slot, 3> slots_{}; // lint-ok: see above
    struct Voices                 // what the player's tracks were last set to
    {
        std::uint32_t generators = 0;
        bool set = false;
        drums::Kit kit{};
        GenSpec track{};
    };
    std::array<Voices, kScenes> voices_{};
    std::array<drums::Kit, 2> playing_{}; // this block's kit, before and after a switch
    std::array<notes::NoteEvent, notes::NoteRouter::kMaxEvents>
        waiting_{}; // for send(), and the Offs it had no room for
    std::size_t numWaiting_ = 0;
    bool asleep_ = false;
};

// The tracks' kits and players.
class DrumMachines
{
public:
    DrumMachines() noexcept = default;
    ~DrumMachines();
    DrumMachines(const DrumMachines&) = delete;
    DrumMachines& operator=(const DrumMachines&) = delete;

    // ---- message thread ----
    void prepare(double sampleRate) noexcept; // engine stopped
    void make(int track);                     // the track's player, before its first kit is sent. Allocates.
    void setStepKeys(StepKeySource keys) noexcept { keys_ = keys; }

    // ---- audio thread ----
    void setKit(int scene, int track, const drums::Kit& kit) noexcept
    {
        kits_[static_cast<std::size_t>(scene & (kScenes - 1))][static_cast<std::size_t>(track & (kTracks - 1))] = kit;
    }
    const drums::Kit& kit(int scene, int track) const noexcept
    {
        return kits_[static_cast<std::size_t>(scene & (kScenes - 1))][static_cast<std::size_t>(track & (kTracks - 1))];
    }
    // False = no track plays a kit, and the other three have nothing to do in this block.
    bool begin(const Sequencer& main, const PerfStage& rolls, const BlockBuffers::Timing& timing,
               bool playing) noexcept;
    void collect(const BlockContext& ctx, const BlockBuffers::Timing& timing, notes::NoteRouter& router) noexcept;
    void sendEnds(notes::NoteRouter& router) noexcept; // before the engine's own steps
    bool send(notes::NoteRouter& router) noexcept;     // after them. True = a kit sent notes
    // For a written step of the track: its notes whose drums drop it (NoteEvent::restNotes), kEveryNote = all.
    std::uint8_t resting(int scene, int track, GenClock clock, const notes::LockSet* locks) const noexcept;
    StepKeys keysOf(int scene, int track, const notes::LockSet* locks) const noexcept
    {
        return keys_(scene, track, locks).keys;
    }
    // CATCH BAR repeats a written step that played `keys`. A step that has other notes by now (another pattern, an
    // edit) gives the event the old ones in place of its locks. False = no room.
    bool keep(notes::NoteEvent& e, int scene, const std::array<std::int8_t, base::kMidiNotesPerStep>& keys) noexcept;
    void exchangeTracks(int scene, int a, int b, bool live) noexcept;
    // JAM's gestures (Sequencer::perform), for `main` and every kit that plays.
    void perform(Sequencer& main, int key, int value) noexcept;
    // Adds the kits' last bars to their tracks' (UiFeed::genPlayed, genRolls).
    void addTo(std::array<std::uint16_t, kTracks>& played, std::array<std::uint16_t, kTracks>& rolls) const noexcept;
    std::uint16_t players() const noexcept // the tracks that have one
    {
        unsigned tracks = 0;
        for (std::size_t t = 0; t < players_.size(); ++t)
            tracks |= players_[t].load(std::memory_order_acquire) != nullptr ? 1u << t : 0u;
        return static_cast<std::uint16_t>(tracks);
    }

private:
    std::array<std::atomic<DrumMachine*>, kTracks> players_{}; // owned
    std::unique_ptr<notes::NoteRouter> scratch_;               // made with the first player, and only used by one
    DrumMachine::Kits kits_{};
    StepKeySource keys_{};
    struct Notes // the locks keep() lends for the block
    {
        std::array<float, static_cast<std::size_t>(model::LockSlot::Note8) + 1> values{};
        notes::LockSet set{};
    };
    std::array<Notes, kTracks> kept_{};
    std::size_t numKept_ = 0;
    double sampleRate_ = base::kEngineRate;
    std::uint16_t playing_ = 0, running_ = 0; // running: playing, or its last notes still sound
};
} // namespace engine::seq
