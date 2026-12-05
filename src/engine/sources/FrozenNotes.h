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
// In a block with a pattern switch (same scene), the outgoing pattern's phrase: its frames before `until` still play
// its steps. `phase` is the block start in its frames. Borrowed for one block, like the hits.
struct OutgoingPhrase
{
    std::span<const model::FrozenHit> hits{};
    std::span<const int> chokes{};
    int length = 0;
    double phase = 0, rate = 0;
    int until = 0; // the switch frame; 0 = no outgoing phrase
};

class FrozenNotes
{
public:
    using Outgoing = OutgoingPhrase;
    // Each playing block, before its events. `phase` is the block start in the phrase's frames: negative when the
    // phrase starts later in the block (a pattern switch), its first notes from frame −phase / rate.
    void begin(std::span<const model::FrozenHit> hits, std::span<const int> chokes, const dsp::SampleBuffer* buffer,
               int start, int length, double phase, double rate, bool seek, bool stepsMuted,
               const Outgoing& outgoing = {}) noexcept;
    // True for a choke the recording holds (the print plays the instrument's own choke of its notes).
    bool event(const notes::NoteEvent& e) noexcept;
    void finish(float* l, float* r) noexcept;
    // A block in which finish() does not run (nothing to play): the crossfades and the mix's held notes still age.
    void idle() noexcept;
    // A soft STOP or PAUSE: the live instrument gets an Off for every note and its tails ring; so do the recordings,
    // with the mix silent, until they end or the transport plays again. True if any rings (the mix stops at once).
    bool release() noexcept;
    // A hard STOP or a type change: recordings being heard fade out over the cut fade (true; the mix stops at once),
    // unheard ones are dropped.
    bool cutAll() noexcept;
    // A live pad or MIDI choke: every note fades out and the mix is stopped (SampleInstrument stops the print); the
    // notes after it, until the next phrase start, play from their recordings as the live instrument would play them.
    void choke(int frame) noexcept;
    // Something left for finish() to play: sounding recordings, fade-outs, or this block's recordings in place of the
    // mix before a fadeOut() (a print stopped at once still must not be heard before it).
    bool ringing() const noexcept
    {
        return (count_ > 0 && buffer_ != nullptr) || tailLength_ > 0 ||
               (buffer_ == nullptr && cursor_ > 0 && (replace_ != 0 || blend_ > 0));
    }
    // Drops every recording: a new print, a scene's other sample. Fade-outs already rendered still play.
    void reset() noexcept;
    // The track was just frozen in its scene (SourceBank::freezeState): its live instrument was sounding what the new
    // print's mix holds, so the first begin() of that print, playing, rebuilds those notes. Any other new print (a
    // switch to its scene, a start, a locate) joins as the live instrument would, holding nothing of it. The first
    // begin() with a recording ends it, and reset() keeps it.
    void land(bool on) noexcept { landing_ = on; }
    bool landing() const noexcept { return landing_; }
    // The track stops playing this print at `frame` (a live pad one-shot of it, another sample for the track): the
    // recordings being heard fade out over the cut fade, rendered now while their buffer is still valid. True if
    // they were heard in place of the mix, which then held nothing to hear: the caller stops it at once.
    bool fadeOut(int frame) noexcept;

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
        int in = 0;    // frames left of a fade-in: a monophonic note crossfades with the one it replaces
        int next = -1; // a jump that waits for the crossfade in progress to end
    };
    void advance(int frame) noexcept;
    void endBlock() noexcept; // the per-block state finish() and idle() both end
    // Adds `frames` frames of every voice to out, from out[0]; a voice that ends is removed.
    void play(float* outL, float* outR, int frames) noexcept;
    Voice* add(const model::FrozenHit& hit, int pos, std::int32_t id, bool fadeOthers) noexcept;
    void cut(Voice& v) noexcept;
    void releaseVoice(Voice& v) noexcept;
    bool silenceMix(bool cutVoices) noexcept;
    // From `frame` on the recordings play; the mix holds notes live lacks for `ghost` more of the phrase's frames.
    void diverge(int frame, double ghost) noexcept;
    // The hit a step at this phrase position plays, within the frame rounding of capture and playback.
    static const model::FrozenHit* match(std::span<const model::FrozenHit> hits, int length, double rate,
                                         double position) noexcept;
    const model::FrozenHit* hitAt(int frame) const noexcept; // the hit a step at this block frame plays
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
    // A recorded choke's frame is rounded, the live one's is floored: either may fall a frame across the block edge.
    // nextChoke_: one rounds to the next block's frame 0 (a choke at this block's last frame matches it, skipFirst_
    // then clears it there). lateChoke_: one expected at the previous block's last frame did not come (the recordings
    // played that frame, as live still sounds its notes); a choke at frame 0 is that one, a frame late.
    bool nextChoke_ = false, skipFirst_ = false, lateChoke_ = false;
    Outgoing out_{};
    bool outMoved_ = false; // the switch moved the print: the outgoing pattern's notes are not in the new mix
    // The recording of the last note started (a copy: the hits are borrowed for one block). repeatsBefore_: the print
    // moved (a switch, a locate) and the track has played no step since, so a retrigger repeat is of a step before it
    // (live plays those until the track's next step): it sounds as that note, which the new mix does not hold.
    model::FrozenHit lastHit_{};
    bool repeatsBefore_ = false;
    bool landing_ = false;
    StereoBlock audio_{};
    // Fade-outs that run past the block they began in (fadeOut), from this block's frame 0.
    static constexpr int kTailFrames = model::kFrozenFadeFrames + 2 * kBlockFrames;
    std::array<float, kTailFrames> tailL_{}, tailR_{};
    int tailLength_ = 0;
};
} // namespace engine::sources
