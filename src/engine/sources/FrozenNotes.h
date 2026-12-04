// Individual dry note recordings embedded in a frozen pattern WAV. The normal mix plays while it holds exactly the
// notes the live instrument would; the recordings take over while it does not: after a start, a locate or a pattern
// change (the loop holds notes of passes that never played), a live mute or choke, and after a soft STOP.
#pragma once

#include "dsp/SampleBuffer.h"
#include "engine/Block.h"
#include "engine/notes/NoteEvent.h"
#include "model/Track.h"

#include <array>
#include <span>

namespace engine::sources
{
class FrozenNotes
{
public:
    // Each playing block, before its events. `phase` is the block start in the phrase's frames: negative when the
    // phrase starts later in the block (a pattern switch), its first notes from frame −phase / rate.
    void begin(std::span<const model::FrozenHit> hits, std::span<const int> chokes, const dsp::SampleBuffer* buffer,
               int start, int length, double phase, double rate, bool seek, bool stepsMuted) noexcept;
    void event(const notes::NoteEvent& e) noexcept;
    void finish(float* l, float* r) noexcept;
    // A soft STOP or PAUSE: the live instrument gets an Off for every note and its tails ring; so do the recordings,
    // with the mix silent, until they end or the transport plays again. True if any rings (the mix stops at once).
    bool release() noexcept;
    // A hard STOP or a type change: recordings being heard fade out over the cut fade (true; the mix stops at once),
    // unheard ones are dropped.
    bool cutAll() noexcept;
    // A live pad or MIDI choke: every note fades out and the mix is stopped (SampleInstrument stops the print); the
    // notes after it, until the next phrase start, play from their recordings as the live instrument would play them.
    void choke(int frame) noexcept;
    bool ringing() const noexcept { return count_ > 0 && buffer_ != nullptr; }
    void reset() noexcept;

private:
    // A note's read head in its recording. While its gate is held past the recorded Off (a slower tempo), it loops
    // the stretch before that Off; the Off moves it to the release. Each jump crossfades from where it was reading.
    struct Voice
    {
        int start = 0, length = 0, pos = 0, release = 0, loop = 0;
        std::int32_t id = notes::kNoNote; // kNoNote: no Off will come (an ungated note, one rebuilt mid-pattern)
        bool held = false;
        bool foreign = false; // begun outside the playing mix (before a join, or cut there by a choke live lacks)
        int from = 0, fade = 0, fadeLength = 0; // the crossfade's earlier read position and its frames left
        int stop = -1;                          // frames left of a fade to silence (a cut), -1 = none
        int in = 0; // frames left of a fade-in: a monophonic note crossfades with the one it replaces
    };
    void advance(int frame) noexcept;
    void add(const model::FrozenHit& hit, int pos, std::int32_t id, bool fadeOthers) noexcept;
    void cut(Voice& v) noexcept;
    void releaseVoice(Voice& v) noexcept;
    bool silenceMix(bool cutVoices) noexcept;
    // From `frame` on the recordings play; the mix holds notes live lacks for `ghost` more of the phrase's frames.
    void diverge(int frame, double ghost) noexcept;
    const model::FrozenHit* match(double position) const noexcept;
    double position(int frame) const noexcept; // the phrase position of a block frame, −1 before the phrase starts
    static void jump(Voice& v, int to) noexcept;
    std::array<Voice, base::kStepsPerPattern> voices_{};
    int count_ = 0, cursor_ = 0, phrase_ = -1, length_ = 0;
    double phase_ = 0, rate_ = 1;
    double ghost_ = 0; // phrase frames, from this block's start, in which the mix still sounds notes live has not
    int blend_ = 0;    // frames left of the crossfade from the recordings back to the mix
    int longest_ = 0;  // the phrase's longest recording
    bool separate_ = false, released_ = false;
    const dsp::SampleBuffer* buffer_ = nullptr;
    std::span<const model::FrozenHit> hits_{};
    std::uint64_t replace_ = 0, expectedChokes_ = 0;
    StereoBlock audio_{};
};
} // namespace engine::sources
