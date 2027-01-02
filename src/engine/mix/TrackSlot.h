// Step 9, the track render (plan §5.2, §7.3): for every track, source → FX1 → FX2 → strip, then the bus sums.
//
//   renderTrack(t)  SourceBank::render (sample voice, THRU input) into BlockBuffers::track[t]; a silent track whose
//                   inserts still ring (a delay tail) gets a cleared block and stays active (FxSlotBank tail claim);
//                   then Mixer::stripTrack (insert hooks, pan, mute, send tap, fader). Everything it writes belongs to
//                   track t (voice, envelope lane, insert slots, strip ramps, the track's mixer scratch).
//   process()       Mixer::beginTracks; the tracks of partition A here and of partition B on the fork-join helper
//                   (none = all here); then BlockBuffers::activeTracks from the per-track results and Mixer::endTracks
//                   (main / send bus in track order). The output does not depend on the partition or the threads.
//
// The helper can alternate busy tracks, use a fixed partition for parity checks, or use measured track costs.
// Fixed and Alternating keep the tracks that host a plug-in (hostedTracks) and the serial tracks (the analog filter's)
// on the audio thread.
//
// Adaptive (the helper real-time on its own core, below the audio thread) plans each block (planAdaptive):
//   units      the tracks that host a plug-in, joined into one unit per plug-in binary they share (an instrument, the
//              instruments still fading on the track, its insert plug-ins: library()). A unit renders on one thread in
//              one call, so a binary never runs on two threads at once (a send or master insert of the same binary
//              runs on the audio thread after the join).
//   homes      each unit's thread, chosen by its measured peak cost (with two units or more, every hosted track is
//              timed every block and the peak's half-life is about 4 s, so a plug-in that sleeps between notes keeps
//              its weight; with one unit, about a minute). Units stay on the audio thread unless moving them to the
//              helper shortens the block by kPluginMoveUs; a unit stays where it is unless another choice is
//              kPluginMoveUs better (chooseHomes). A unit with a serial track stays on the audio thread. With one unit
//              or none, one busy track is timed per block in turn, as before.
//   pool       every other busy track: both threads take them, heaviest first, as they come free (ForkJoin::share),
//              in pairs while the crossfader's high-passes run. The audio thread renders its own units and the idle
//              tracks first; the helper its units.
#pragma once

#include "base/Compiler.h"
#include "engine/BlockBuffers.h"
#include "engine/mix/Mixer.h"
#include "engine/notes/NoteEvent.h"

#include <array>
#include <cstdint>
#include <span>
#include <utility>

namespace engine::voice
{
struct LayerRead;
}
namespace engine::sources
{
class SourceBank;
}
namespace engine::fxbank
{
class FxSlotBank;
}
namespace engine::parallel
{
class ForkJoin;
}

namespace engine::mix
{
class TrackSlots
{
public:
    static constexpr std::uint32_t kAllTracks = (1u << base::kPlaybackTracks) - 1u;

    static constexpr std::uint32_t kDefaultHelperTracks = kAllTracks & ~((1u << (base::kPlaybackTracks / 2)) - 1u); // second half

    enum class HelperSplit
    {
        Fixed,
        Alternating,
        Adaptive,
    };

    // ---- set-up (message thread) ----
    void attach(sources::SourceBank* sources, fxbank::FxSlotBank* fx, Mixer* mixer) noexcept
    {
        sources_ = sources;
        fx_ = fx;
        mixer_ = mixer;
    }
    void setForkJoin(parallel::ForkJoin* fj) noexcept { forkJoin_ = fj; }
    void setHelperSplit(HelperSplit split) noexcept { split_ = split; }

    // Audio thread. Wake during block setup if the previous block had work for the helper, or if the notes queued for
    // this one will bring it some.
    void wakeHelper() noexcept;
    // Earlier, from the notes just queued to be routed, by the same estimate: the helper wakes while they are routed and
    // prepared, and stays up until process().
    void wakeForNotes(std::span<const notes::NoteEvent> pending) noexcept;
    void setSerialTracks(std::uint32_t mask) noexcept { serial_ = mask; }

    // ---- audio thread ----
    void setHelperTracks(std::uint32_t mask) noexcept { helper_ = mask & kAllTracks; }
    // Tracks that render this block even when their source is silent (a cleared block: the analog filter's return
    // of a track still sounds). Set before process(), every block.
    void setKeepAlive(std::uint32_t mask) noexcept { keepAlive_ = mask & kAllTracks; }
    // Track exchange (current scene): last block's activity of tracks a and b follows them.
    // The measured costs and the plug-in homes follow the tracks too.
    void exchangeTracks(int a, int b) noexcept;
    std::uint32_t helperTracks() const noexcept { return helper_; }
    // One block of step 9 (b.inputs: the post-limiter input channels; the hooks: FxSlotBank::fillHooks).
    // idle: the sources and FX racks have no work. Still run any live filter return or strip transition.
    void process(BlockBuffers& b, const Hooks& hooks, bool idle = false) noexcept;
    // One track (process() calls it; public for the benches).
    void renderTrack(int track, voice::LayerRead* layer = nullptr) noexcept;
    // false = every track goes through the crossfader on its own (the reference a test compares the pairs with).
    void setPairTracks(bool on) noexcept { pairTracks_ = on; }
    static std::uint32_t helperPart(std::uint32_t busy, std::uint32_t allowed) noexcept;

    // Adaptive split (public for the tests). When the helper starts on a plug-in unit, which the audio thread cannot
    // take back: its wake-up. Measured on an SP-16 (2026-12-15, 333,690 wakes in a dense pattern): bell to running
    // p50 14 / p99 30 / p99.9 49 / max 68 us, work published to the helper's claim p99.9 49 / max 74 us; so about one
    // wake in a thousand takes longer than counted. When it starts on shared tracks. A unit changes thread only for a
    // block this much shorter.
    static constexpr unsigned kHelperStartUs = 50, kHandoffUs = 15, kPluginMoveUs = 100;
    // What a note adds to its track in the block it starts in, and in the next, where the note it cut off still fades.
    // A track's running cost only knows the blocks before: without this the helper stayed asleep through the dearest
    // block of a pattern whose other blocks are cheap. Estimated from emulated blocks in which 16 tracks start (about
    // 7 and 4 to 5 us a track), not measured on an SP-16.
    static constexpr unsigned kNoteStartUs = 8, kNoteFadeUs = 4;
    struct UnitCost
    {
        unsigned us = 0;         // the sum of its tracks' peaks
        bool callerOnly = false; // it has a serial track
        bool onHelper = false;   // it rendered on the helper in the last block
    };
    struct Homes
    {
        std::uint32_t onHelper = 0; // bit u: units[u]
        unsigned spanUs = 0;        // the block's estimated length with these homes
    };
    // The plug-in units' threads, given the serial tracks' and the shared tracks' costs.
    static Homes chooseHomes(const UnitCost* units, int count, unsigned serialUs, unsigned poolUs) noexcept;
    // A plug-in host's held peak after a block that took ns.
    static std::uint32_t heldPeak(std::uint32_t peak, std::int64_t ns) noexcept;
    // The tracks in `tracks` into out, heaviest first by weight[track] (the lowest track on a tie); returns how many.
    static int heaviestFirst(std::uint32_t tracks, const unsigned* weight, std::uint8_t* out) noexcept;
    // For the tests: a hosted track's held peak (ns), and the hosted tracks whose unit was planned on the helper in
    // the last block.
    std::uint32_t peakNs(int track) const noexcept
    {
        return track >= 0 && track < kTracks ? track_[static_cast<std::size_t>(track)].peakNs : 0;
    }
    std::uint32_t helperHomes() const noexcept { return helperHome_; }
    // Will the queued notes take the last block's work to a fork? (wakeHelper(); public for the tests)
    bool startsNeedHelper() const noexcept;
    // The same, asked of the notes still to be routed. (wakeForNotes())
    bool notesNeedHelper(std::span<const notes::NoteEvent> pending) const noexcept;

private:
    static void job(void* self, std::uint32_t mask) noexcept;
    static void itemJob(void* self, std::uint32_t items) noexcept; // ForkJoin::share's bits: itemTrack_ positions
    void renderPaired(std::uint32_t mask) noexcept;
    bool renderSource(std::size_t track, voice::LayerRead* layer) noexcept;
    // A hosted instrument (or the tail of one), a PLUGIN track or a hosted insert: such a track renders on the audio
    // thread under Fixed and Alternating. Adaptive groups instances by binary below.
    std::uint32_t hostedTracks() const noexcept;
    // Hosted tracks with the plug-in binaries' keys (library()) into keys; returns how many (≤ kKeysPerTrack).
    // plugins: an identity of the track's own plug-in instances (instrument and inserts), to see one replaced.
    inline int pluginKeys(int track, bool& hosted, const void** keys, std::uintptr_t& plugins) noexcept;
    std::uint32_t busyTracks() const noexcept;
    struct Plan
    {
        std::uint32_t mine = 0, pinned = 0, shared = 0; // itemTrack_ positions
        bool fork = false;
    };
    Plan planAdaptive() noexcept;
    // Would notes starting on these tracks take the last block's work to a fork?
    bool worthFork(std::uint32_t starting) const noexcept;

    sources::SourceBank* sources_ = nullptr;
    fxbank::FxSlotBank* fx_ = nullptr;
    Mixer* mixer_ = nullptr;
    parallel::ForkJoin* forkJoin_ = nullptr;
    std::uint32_t helper_ = kDefaultHelperTracks;
    // The block being rendered (set by process(), read by renderTrack on both threads).
    BlockBuffers* b_ = nullptr;
    const Hooks* hooks_ = nullptr;
    // Padded per track so parallel ForkJoin renders on two cores never false-share active/cost writes.
    struct alignas(kCacheLine) TrackSlotState
    {
        bool active = false;
        unsigned costUs = 0;      // the track's render, 3:1 running average of its timed blocks (1 … 5000)
        std::uint32_t peakNs = 0; // a hosted track's: the largest recent block, decaying by 1/4096 a block
        std::uintptr_t plugins = 0; // the instances the peak was measured with (pluginKeys)
    };
    std::array<TrackSlotState, kTracks> track_ {};
    std::uint32_t keepAlive_ = 0, serial_ = 0, previousHelper_ = 0;
    // Adaptive: the tracks timed in this block, the hosted ones (their peaks), and the hosted tracks whose unit the
    // helper rendered (their home) in the last block.
    std::uint32_t measured_ = 0, hosted_ = 0, helperHome_ = 0;
    int nextMeasurement_ = 0;
    std::uint32_t started_ = 0; // Adaptive: the tracks that started a note in the last block
    std::uint32_t weighed_ = 0; // the tracks without a plug-in that rendered in it
    unsigned steadyUs_ = 0;     // and its estimated work without its notes' allowances
    std::array<std::uint8_t, kTracks> itemTrack_ {}; // ForkJoin::share's bit i is track itemTrack_[i]
    HelperSplit split_ = HelperSplit::Fixed;
    bool pairTracks_ = true;
};
} // namespace engine::mix
