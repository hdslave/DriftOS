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
// Tracks that host a plug-in (hostsPlugin) and the serial tracks (the analog filter's) stay on the audio thread.
#pragma once

#include "base/Compiler.h"
#include "engine/BlockBuffers.h"
#include "engine/mix/Mixer.h"

#include <array>
#include <cstdint>
#include <utility>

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
    static constexpr std::uint32_t kAllTracks = (1u << kTracks) - 1u;

    static constexpr std::uint32_t kDefaultHelperTracks = kAllTracks & ~((1u << (kTracks / 2)) - 1u); // 9–16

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

    // Audio thread. Wake during block setup if the previous block had work for the helper.
    void wakeHelper() noexcept;
    void setSerialTracks(std::uint32_t mask) noexcept { serial_ = mask; }

    // ---- audio thread ----
    void setHelperTracks(std::uint32_t mask) noexcept { helper_ = mask & kAllTracks; }
    // Tracks that render this block even when their source is silent (a cleared block: the analog filter's return
    // of a track still sounds). Set before process(), every block.
    void setKeepAlive(std::uint32_t mask) noexcept { keepAlive_ = mask & kAllTracks; }
    // Track exchange (current scene): last block's activity of tracks a and b follows them.
    void exchangeTracks(int a, int b) noexcept
    {
        if (a < 0 || a >= kTracks || b < 0 || b >= kTracks)
            return;
        std::swap(track_[static_cast<std::size_t>(a)].active, track_[static_cast<std::size_t>(b)].active);
    }
    std::uint32_t helperTracks() const noexcept { return helper_; }
    // One block of step 9 (b.inputs: the post-limiter input channels; the hooks: FxSlotBank::fillHooks).
    void process(BlockBuffers& b, const Hooks& hooks) noexcept;
    // One track (process() calls it; public for the benches).
    void renderTrack(int track) noexcept;
    // false = every track goes through the crossfader on its own (the reference a test compares the pairs with).
    void setPairTracks(bool on) noexcept { pairTracks_ = on; }
    static std::uint32_t helperPart(std::uint32_t busy, std::uint32_t allowed) noexcept;

private:
    static void job(void* self, std::uint32_t mask) noexcept;
    void renderPaired(std::uint32_t mask) noexcept;
    bool renderSource(std::size_t track) noexcept;
    // A hosted instrument (or the tail of one), a PLUGIN track or a hosted insert: such a track renders on the audio
    // thread in every partition, so a plug-in's process-wide state is never used from two cores at once.
    bool hostsPlugin(int track) noexcept;
    std::uint32_t hostedTracks() noexcept;
    std::uint32_t busyTracks() const noexcept;
    std::uint32_t chooseHelperTracks() noexcept;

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
        unsigned costUs = 0;
    };
    std::array<TrackSlotState, kTracks> track_ {};
    std::uint32_t keepAlive_ = 0, serial_ = 0, previousHelper_ = 0;
    int nextMeasurement_ = 0, measureTrack_ = -1;
    HelperSplit split_ = HelperSplit::Fixed;
    bool pairTracks_ = true;
};
} // namespace engine::mix
