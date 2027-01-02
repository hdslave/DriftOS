// The beats of a DECK track's song: how long one lasts and where a bar begins. The thread that listens to the song
// (services/decks/SongBeats) publishes it, more exact the more it has heard; the player and the screen read it.
#pragma once

#include <atomic>
#include <cmath>
#include <cstdint>

namespace dsp
{
struct BeatGrid
{
    static constexpr int kBar = 4; // beats
    double beat = 0;     // the song's frames; 0 = not known
    double downbeat = 0; // the frame of a bar's first beat, in the song's first bar
    bool known() const noexcept { return beat > 0; }
    double bpm(double sampleRate) const noexcept { return known() ? 60.0 * sampleRate / beat : 0.0; }
    // Beats since that downbeat (below 0 before it).
    double beatsAt(double frame) const noexcept { return (frame - downbeat) / beat; }
    double frameOf(double beats) const noexcept { return downbeat + beats * beat; }
    // A DJ can identify beat one while the analyser is still refining its estimate.
    // Choose the closest existing pulse and move the bar origin by whole beats only.
    BeatGrid anchored(std::int64_t frame) const noexcept
    {
        if (! known() || frame < 0)
            return *this;
        const auto steps = std::round(beatsAt(static_cast<double>(frame)));
        const auto first = frameOf(steps);
        return {beat, first - std::floor(first / (beat * kBar)) * (beat * kBar)};
    }
    friend bool operator== (const BeatGrid&, const BeatGrid&) = default;
};

// One writer, any readers, nobody waits.
class SongGrid
{
public:
    enum class Stage { Estimate, Final };
    void publish(const BeatGrid& g, Stage stage = Stage::Final) noexcept
    {
        const auto serial = serial_.load(std::memory_order_relaxed) & ~kEstimate;
        serial_.store(serial | kWriting, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        beat_.store(g.beat, std::memory_order_relaxed);
        downbeat_.store(g.downbeat, std::memory_order_relaxed);
        serial_.store((serial + 4) | (stage == Stage::Estimate ? kEstimate : 0u), std::memory_order_release);
    }
    // The latest one into `out` when it is another than the one `seen` stands for. False: nothing new, or it is being
    // written this moment (ask again later); `out` and `seen` stay.
    // A playing deck can hold its estimate. Leave newer estimates unread so a pause can take the latest one.
    bool read(BeatGrid& out, std::uint32_t& seen, bool finalOnly = false) const noexcept
    {
        const auto serial = serial_.load(std::memory_order_acquire);
        if (serial == seen || (serial & (finalOnly ? kWriting | kEstimate : kWriting)) != 0)
            return false;
        BeatGrid g;
        g.beat = beat_.load(std::memory_order_relaxed);
        g.downbeat = downbeat_.load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (serial_.load(std::memory_order_relaxed) != serial)
            return false;
        out = g;
        seen = serial;
        return true;
    }

private:
    // Count publications in the high 30 bits. A held deck can skip every partial result
    // with the same single load as an unchanged grid, even on a long background scan.
    static constexpr std::uint32_t kWriting = 1, kEstimate = 2;
    static_assert(std::atomic<double>::is_always_lock_free && std::atomic<std::uint32_t>::is_always_lock_free);
    std::atomic<std::uint32_t> serial_ {0};
    std::atomic<double> beat_ {0}, downbeat_ {0};
};
} // namespace dsp
