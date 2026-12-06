// TIME STRETCH WAVE: a track's sample region played as a wavetable (ported from tristantinus's SP-16 APP, its own
// code). The region START … LENGTH is cut into N equal frames; each frame is one cycle of an oscillator that plays at
// the note's pitch. The table is built off the audio thread (build(): allocates, reads the sample through
// voice::readFrames, the voices' own reader); WaveOsc renders it on the audio thread.
//
// Sound model:
//   * frames: FRAME SIZE AUTO / 256 / 512 / 1024 / 2048 / 4096 source frames. AUTO = the whole region when it is at
//     most 4096 frames (a single-cycle file), else 2048. N = region / frame size (a region shorter than one frame =
//     one frame of the region's length), at most kMaxFrames, picked evenly across the region when there are more;
//   * stereo is summed to mono, (L + R) / 2; the DC of every frame is removed (an oscillator carries no offset);
//   * anti-aliasing: per frame kLevels octave levels made by FFT (level j holds harmonics 1 … 512 >> j in a table of
//     max(4096 >> j, 256) samples, ≥ 8 samples per cycle of its top harmonic), read with 4-point Hermite
//     interpolation; the level is picked per block so the top harmonic stays at or below half the engine rate, and a
//     level change crossfades the two levels over one block. About 37 KB per frame (4.7 MB at 128 frames);
//   * pitch: PITCH 0 = a 256-frame cycle at its natural pitch (the sample's rate / 256 Hz) for every frame size, so
//     FRAME SIZE never transposes; PITCH, the step's and the pad's pitch and the pitch modulation add (the note's
//     rate, as TIME STRETCH OFF);
//   * knobs (PLAYBACK's SHIFT layer): POSITION 0 … 127 = first … last frame (between neighbours as MORPH says); SCAN
//     −64 … 63 = auto-scan speed (0 off, ±1 one sweep in about 33 s … ±64 about 3.8 sweeps a second, negative =
//     backwards; it wraps round, the last frame morphing into the first); FRAME SIZE (above; rebuilds the table, so
//     it is neither a step lock nor a modulation target); MORPH 0 … 127 (0 = the nearest frame, 127 = a full
//     crossfade between neighbours); DETUNE 0 … 127 (0 = one oscillator; above, two at ±0 … ±25 cents (x²), spread
//     left and right); TONE 0 … 127 (127 = open; lower = a 12 dB/oct low-pass from about 20 kHz down to 20 Hz);
//   * LOOP, REVERSE, the step's START / LENGTH locks and slices do not apply (the table is the track's region); the
//     note sounds until the AMP envelope or a stop ends it.
#pragma once

#include "base/IntMath.h"
#include "base/NearMath.h"
#include "engine/voice/VoiceHead.h"

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace engine::voice::wave
{
enum Knob : int { Position, Scan, FrameSize, Morph, Detune, Tone };
constexpr int kKnobs = kWaveKnobs;
constexpr int knobMin(int k) noexcept { return k == Scan ? -64 : 0; }
constexpr int knobMax(int k) noexcept { return k == Scan ? 63 : (k == FrameSize ? 5 : 127); }
constexpr int clampKnob(int k, int v) noexcept { return v < knobMin(k) ? knobMin(k) : (v > knobMax(k) ? knobMax(k) : v); }
constexpr bool modulatable(int k) noexcept { return k != FrameSize; }
inline constexpr std::array<int, kKnobs> kDefault {0, 0, 0, 127, 0, 127}; // model::Playback::wave's defaults
using Knobs = std::array<int, kKnobs>;

// The frame length in source frames for FRAME SIZE `size` and a region of `length` frames.
constexpr std::int64_t frameLength(int size, std::int64_t length) noexcept
{
    constexpr std::int64_t kSingleCycle = 4096, kAuto = 2048, kSmallest = 128;
    if (size <= 0)
        return length <= kSingleCycle ? length : kAuto;
    const std::int64_t f = kSmallest << (size > 5 ? 5 : size);
    return f < length ? f : length;
}

constexpr int kLevels = 10;         // octave levels per frame
constexpr int kOver = 8;            // table samples per cycle of a level's top harmonic
constexpr int kTopHarmonic = 512;   // level 0's harmonics 1 … this
constexpr int kMinLevelSize = 256;  // the smallest level table
constexpr int kMaxFrames = 128;
constexpr int kLevel0 = kTopHarmonic * kOver; // level 0's table size
constexpr double kRefCycle = 256.0; // PITCH 0 = the sample's rate / 256 Hz
constexpr int levelSize(int j) noexcept { return (kLevel0 >> j) > kMinLevelSize ? (kLevel0 >> j) : kMinLevelSize; }
constexpr int levelHarmonics(int j) noexcept { return kTopHarmonic >> j; }
// Each level: one guard sample before the cycle and three after (the Hermite read never wraps).
constexpr int kGuardsBefore = 1, kGuards = 4;
constexpr int levelOffset(int j) noexcept
{
    int o = kGuardsBefore;
    for (int i = 0; i < j; ++i)
        o += levelSize(i) + kGuards;
    return o;
}
constexpr int kStride = levelOffset(kLevels) - kGuardsBefore; // floats per frame

struct WaveTable
{
    // What it was built from (the app compares these before a rebuild; the voice never reads the sample).
    std::uint64_t contentId = 0;
    std::int64_t sourceFrames = 0, start = 0, length = 0, frameLength = 0;
    std::int64_t available = 0; // whole frames in the region (≥ frames: frames are picked evenly when more)
    int sizeKnob = 0, frames = 0;
    std::vector<float> data;    // frames × kStride

    const float* level(int f, int j) const noexcept
    {
        return data.data() + static_cast<std::size_t>(f) * kStride + levelOffset(j);
    }
    // The source frame where table frame f starts (the waveform's marks).
    std::int64_t frameStart(int f) const noexcept
    {
        return frames > 0 ? start + base::scaledIndex(available, f, frames) * frameLength : start;
    }
    std::size_t bytes() const noexcept { return data.size() * sizeof(float); }
};

// A shared reference to a table (the engine install's object: tables are shared between the scenes and tracks that
// play the same region; the last reference frees it, never on the audio thread).
struct WaveTableRef
{
    std::shared_ptr<const WaveTable> table;
};

// Builds the table of buf's region [start, start + length) for FRAME SIZE `size` (never on the audio thread: it
// allocates and runs FFTs). Null when there is nothing to build (no buffer, fewer than 2 frames).
std::unique_ptr<WaveTable> build(const SampleBuffer* buf, std::int64_t start, std::int64_t length, int size);

// The oscillator's sample loops. Each has a scalar reference (`scalar::`) and a base::simd version (`vector::`: NEON
// on the unit, where the compiler keeps float loops scalar on its own), equal bit for bit
// (tests/unit/engine/test_wave_voice.cpp). WaveOsc::render calls the vector ones.
//
//   tap      one oscillator over one frame pair, n ≤ 64 frames from phase `ph` (step `inc` per frame, the table index
//            = phase >> sh): out[i] += w · lerp(A, B, blend) with 4-point Hermite reads of the level tables a and b
//            (each with its guard samples); w and blend move by dw and dBlend a frame. a == b, or a blend held at 0,
//            reads a alone
//   spread   two oscillators to left and right: outL = nearGain · A + farGain · B,
//            outR = farGain · A + nearGain · B
namespace wavek
{
#define APP_WAVEK_DECLARE                                                                                             \
    void tap(const float* a, const float* b, int sh, std::uint32_t ph, std::uint32_t inc, float blend, float dBlend, \
             float w, float dw, float* out, int n) noexcept;                                                         \
    void spread(const float* oscA, const float* oscB, float nearGain, float farGain, float* outL, float* outR,      \
                int n) noexcept;
namespace scalar
{
APP_WAVEK_DECLARE
} // namespace scalar
namespace vector
{
APP_WAVEK_DECLARE
} // namespace vector
#undef APP_WAVEK_DECLARE
} // namespace wavek

// The oscillator of one note (audio thread: noexcept, no allocation, plain values; libm only per block).
class WaveOsc
{
public:
    void reset() noexcept;
    // n ≤ 64 frames into outL / outR (overwritten). cps = the note's cycles of a 256-frame cycle per output frame,
    // knobs = the note's effective knob values, rate = the engine rate.
    void render(const WaveTable& t, const Knobs& knobs, float cps, float rate, float* outL, float* outR,
                int n) noexcept;
    // The position after the last block: frames (fractional, 0 … N − 1; −1 = none rendered yet).
    float position() const noexcept { return pos_; }

private:
    std::uint32_t ph_[2] {};
    float scanOff_ = 0.0f, pos_ = -1.0f;
    float lp_[2][2] {};
    int toneKey_ = -1, level_ = -1;
    float cut_ = 1.0f;
    base::Memo<int, float> scanSweeps_, detuneRatio_; // SCAN's sweep rate and DETUNE's ratio for the knob's value
};
} // namespace engine::voice::wave
