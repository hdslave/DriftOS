// One playing read head over a SampleBuffer — the shared core of TrackVoice (main + release tails) and PreviewVoice
// (the playback loop). Internal to engine/voice.
//
// Positions are direction-normalised: d = position (forward) or −position (reverse), Q32.32, so the forward and the
// reverse region, loop and crossfade logic is one code path with a positive step:
//   forward  plays [start, end)          d from start,      stops at end;       loops [loopStart, end)
//   reverse  plays (start − 1, end − 1]  d from 1 − end,    stops at 1 − start; loops (loopStart − 1, end − 1]
// Each render splits the frames at the next boundary (crossfade zone, loop end, region end), so the kernels never
// branch per sample. The loop seam (PLY-011) is a linear crossfade over the last X source frames before the loop end
// (X = min(64, loop length / 2)) between the outgoing audio and its continuation one loop length earlier, which the
// jump then continues seamlessly; without X frames of audio before the loop start (forward) or after the region end
// (reverse) the outgoing end fades to silence instead.
//
// A head holds one SampleBuffer reference while active (retain at begin, release at end): a buffer swapped out of
// its slot stays alive until its tail has faded, whatever the slot's retire grace period at the device rate.
#pragma once

#include "base/SmallObject.h"
#include "dsp/SampleBuffer.h"
#include "engine/Block.h"
#include "engine/voice/InterpKernels.h"
#include "engine/voice/Interpolators.h"
#include "engine/voice/PlaybackParams.h"
#include "engine/voice/StockPlayback.h"

namespace engine::voice
{
using kernels::Fixed;
using SampleBuffer = dsp::SampleBuffer;

constexpr int kSeamFrames = 64; // PLY-011

struct HeadState
{
    // Keep the cursor, mode and stop checks together. Stock state follows the common fields.
    const SampleBuffer* buf = nullptr;
    int dir = 1;              // +1 forward, −1 reverse
    Fixed d = 0;              // direction-normalised position
    Fixed step = kernels::kOne; // |rate| > 0
    bool loop = false, xfadeSilent = false, mirroredLoop = false;
    bool padLastFrame = false;
    bool active = false;
    bool finished = false;    // a non-looping region reached its end
    bool stock = false;
    bool stockLoop = false;
    Fixed stopD = 0;          // non-looping end (exclusive)
    Fixed loopEndD = 0;       // looping: wrap boundary
    Fixed xfade = 0;          // seam crossfade length in source frames (Q32.32), 0 = hard loop
    // Voice-internal gain: while fadeLeft > 0, frame j of the next ones plays at (fadeLeft − 1 − j)·delta (a linear
    // fade that reaches exactly 0); `gain` is always the current gain (fadeLeft·delta while fading). While glideLeft
    // > 0 instead, it moves by delta a frame to glideTo.
    float gain = 1.0f, delta = 0.0f;
    int fadeLeft = 0, glideLeft = 0;
    InterpolatorKind interp = InterpolatorKind::Hermite4;

    Fixed startD = 0;         // start boundary in direction-normalised frames
    Fixed loopLen = 0;        // loop length (Q32.32)
    float glideTo = 1.0f;

    std::int64_t position() const noexcept { return kernels::indexOf(dir > 0 ? d : -d); }
    bool fading() const noexcept { return fadeLeft > 0; }
};

struct Head : HeadState
{
    StockPlayback stockState {}; // read only while `stock` is set, and written by whatever sets it

    // A note's start and its hand-off to a tail leave a plain head's unread stock state alone.
    void clear() noexcept
    {
        static constexpr HeadState kIdle {};
        base::copySmall<HeadState>(*this, kIdle);
    }
    void take(const Head& from) noexcept
    {
        base::copySmall<HeadState>(*this, from);
        if (from.stock)
            stockState = from.stockState;
    }
};

// The voices' one sample reader (every read of a playing sample's frames goes through here: the heads below, the
// GRAIN cloud): m ≤ 64 frames of `buf` from the signed position `pos` with the signed `step` into out[0] (out[1] too
// for a stereo buffer; a mono one writes out[0] only). Rate ±1 on a whole frame copies; else `interp`. The caller
// keeps the taps inside [−pad, frames + pad) (Sinc16 is checked).
void readFrames(const SampleBuffer* buf, Fixed pos, Fixed step, InterpolatorKind interp, float* const out[2],
                int m) noexcept;

// Starts `h` on `buf` (retained) at the beginning of `region` (clamped here) with |rate| `step`.
void beginHead(Head& h, const SampleBuffer* buf, const Region& region, Fixed step, InterpolatorKind interp,
               const StockPlayback* carried = nullptr, bool stockLoop = false) noexcept;
// Update a playing head’s region and direction without moving its source position.
void setHeadRegion(Head& h, const Region& region) noexcept;
// Ends `h` and drops its buffer reference.
void endHead(Head& h) noexcept;
// Starts (or shortens) a linear fade to zero over `frames` frames.
void fadeHead(Head& h, int frames) noexcept;
// Moves the gain of `h` to `gain` over the next 64 frames. A fading head goes on to zero.
void glideHead(Head& h, float gain) noexcept;

// Read a whole-frame stretch input span and advance only the lookahead cursor. Float spans point into the retained sample.
// Packed spans use the caller's two n-frame conversion buffers. Mono shares one span between both channels.
// On failure leave the cursor unchanged for normal block rendering.
bool readHeadSpan(const Head& h, Fixed& cursor, const float* out[2], int n, float* const converted[2]) noexcept;

// One immutable sample read shared by layered tracks within a single render job.
// Only full, contiguous reads qualify. The tone history, gain, envelopes and
// fades always belong to the individual voice. Never retain this across jobs.
struct LayerRead
{
    const SampleBuffer* buffer = nullptr;
    Fixed pos = 0, step = 0;
    bool stock = false;
    InterpolatorKind interp = InterpolatorKind::Hermite4;
    StereoBlock raw;
};

// The first part of a pitched int16 note, as its voice read it: raw samples, before gain, fades and envelope. A track
// that plays the same note again (the same sample, start, rate and interpolator) takes them from here, from whichever
// frame of the block it starts on, and so do the note it cuts off and a loop's first pass. Every output frame follows
// from its own position alone, so where the reads were split makes no difference to the samples.
// The owning voice invalidates it before dropping its reference to the sample.
struct ReplayWindow
{
    static constexpr int kFrames = 16384; // 128 KiB a track, allocated during prepare: 0.37 s of a note
    static constexpr int kUnrepeated = 8; // so many different notes in a row, and the next is kept only if it repeats
    const SampleBuffer* buffer = nullptr;
    Fixed start = 0, step = 0;
    Fixed at = 0;           // where the playing note reads next: always start + next · step
    int size = 0, next = 0; // the frames held, and the playing note's next one
    int unrepeated = 0;     // the notes since the last that played again (a melody that never does is not worth keeping)
    InterpolatorKind interp = InterpolatorKind::Hermite4;
    bool left = false; // the playing note is past the run, or off its grid: nothing more here until the next attack
    alignas(16) float data[2][kFrames];

    void invalidate() noexcept
    {
        buffer = nullptr;
        at = start = step = 0;
        size = next = unrepeated = 0;
        left = false;
    }
    bool holds(const Head& h) const noexcept
    {
        return buffer == h.buf && start == h.startD && step == h.step && interp == h.interp;
    }
    bool passed(const Head& h) const noexcept { return left && h.d != h.startD; }
    // Whether the playing note's next `count` frames are held and plain. What a run's note has to be to get into the
    // window (its sample, rate and reader) needs no second look.
    bool ready(const Head& h, int count) const noexcept
    {
        return h.d == at && holds(h) && next + count <= size && h.active && ! h.finished && ! h.stock &&
               h.dir == 1 && (h.loop ? h.loopEndD - h.xfade : h.stopD) - at > count * step;
    }
    // The run's own note from the top.
    void rewind() noexcept
    {
        at = start;
        next = unrepeated = 0;
        left = false;
    }
    // The next `count` frames of a ready() note.
    void take(Head& h, float* const out[2], int count) noexcept;
    // The playing note's next `count` frames, or false: read them and append() them.
    bool read(const Head& h, float* const out[2], int count = kBlockFrames) noexcept;
    void append(const float* const out[2], int count = kBlockFrames) noexcept;
    // Where `count` frames of the note that is fading out start, or −1. The playing note keeps its place.
    int find(const Head& h, int count) const noexcept;
};

// `count` frames of the playing head through the window, whatever it then holds of them. False leaves the head and the
// outputs untouched: the span needs renderHead (the note is past its run, or a boundary, a seam, another format,
// reverse, stock playback).
bool readReplayRange(Head& h, float* const out[2], int count, ReplayWindow& replay) noexcept;
// The same for the head that is fading out, only if the window holds the whole span: `out` then points at its frames,
// which stay there until the playing head next reads through the window.
bool findReplayRange(Head& h, const float* out[2], int count, const ReplayWindow& replay) noexcept;
// The frames themselves, for a caller that changes them.
bool copyReplayRange(Head& h, float* const out[2], int count, const ReplayWindow& replay) noexcept;

// Read a full stereo Hermite block, including a single fade to silence and wrap on a prepared int16 loop.
// False leaves the head and outputs untouched.
bool readHermiteBlock(Head& h, float* const out[2], kernels::HermiteCycle* cycle = nullptr,
                      ReplayWindow* replay = nullptr) noexcept;

// Renders n ≤ 64 frames of `h` (pre-gain) into out[0], out[1] (mono buffers are copied to out[1]); frames after the
// region end are zero. `scratch` (2 × 64 floats) holds the seam's second read. Does not apply the gain.
void renderHead(Head& h, float* const out[2], int n, float* const scratch[2],
                LayerRead* layer = nullptr) noexcept;

// Moves `h` n frames on without reading (the GRAIN note's play position: loop wrap, region end): the frames played
// before a non-looping region's end (n while it loops); `finished` as renderHead sets it.
int skipHead(Head& h, int n) noexcept;

// out[c][j] *= the fade's gain for the fading frames, zero after the fade; advances the fade (ending the head
// when it reaches zero) or the glide. Constant-gain heads are scaled by `gain` unless it is 1.
void applyGain(Head& h, float* const out[2], int n) noexcept;
// dst[c][j] += src[c][j] · (gain ramp), advancing the fade like applyGain.
void addWithGain(Head& h, float* const dst[2], const float* const src[2], int n) noexcept;
} // namespace engine::voice
