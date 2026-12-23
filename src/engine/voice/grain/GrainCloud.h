// TIME STRETCH GRAIN: a track's sample played as a cloud of short windowed grains instead of start to end (ported
// from tristantinus's SP-16 APP, its own code), on this engine's sample reader: every grain reads the sample through
// voice::readFrames, the track voice's own reader and interpolation (whole frames at the sample's rate are copied).
//
// Sound model:
//   * up to kGrains grains per note, window 4a(1 − a) (a = 0 … 1 over the grain);
//   * the cloud starts at the region's start; SPEED moves it (32 = real time, 0 = frozen, negative = backwards),
//     wrapping inside the region; every grain reads from the cloud's position ± SPRAY (random, up to 3 s);
//   * REVERSE plays the region as if it was reversed in the sample: the cloud starts at the region's end, SPEED moves
//     it the other way and every grain reads backwards. Turned while a note sounds, the cloud and its grains go back
//     from where they are (a grain with no room for that in the region first plays to its end);
//   * SIZE = grain length 10 ms … 1 s (x²); DENSITY = overlap 2^(10.4 (d − 0.5)): ~0.03 … 1 (at 64) … ~37. Past
//     kGrains grains of overlap the grains stay 1/kGrains of a grain apart with ±35 % random spacing (no pumping);
//   * JITTER = random spacing between grains (up to ±90 %); every grain also starts 0 … 64 frames late at random
//     (pitched clouds get no tone at the block rate);
//   * SPREAD = random pitch (up to ±1 octave, x²) and pan per grain; the note's rate (PITCH and its modulation) sets
//     each grain's speed when it starts;
//   * level: coherent clouds 1 / overlap^0.75, scattered ones 0.82 / overlap^0.25, blended by SPRAY, SPREAD's detune
//     and SPEED's drift from the grains' own speed over one grain interval; ramped (no zipper on DENSITY / SIZE moves);
//   * a non-looping note fades out over the last 256 output frames before its play position reaches the region's
//     edge (TrackVoice moves that position as the other modes do: LOOP, REVERSE, the region's end).
//
// Knob values (whole numbers, catalogue units): JITTER 0 … 127, SPEED −64 … 63, SIZE, DENSITY, SPRAY, SPREAD 0 … 127.
// Real-time: render() allocates nothing and takes no lock; the state is fixed-size.
#pragma once

#include "engine/voice/VoiceHead.h"

#include <array>
#include <cstdint>

namespace engine::voice::grain
{
enum Knob : int { Jitter, Speed, Size, Density, Spray, Spread };
constexpr int kKnobs = kGrainKnobs;
constexpr int kGrains = 8;          // grains per note (the cost cap)
constexpr int kChunk = 64;          // output frames per read of one grain
constexpr float kStartJitter = 64.0f; // random start delay per grain, frames
constexpr float kEndFade = 256.0f;  // the fade before a non-looping note's edge, output frames
constexpr float kSatSpacing = 0.35f; // spacing jitter once every grain is in use

constexpr int knobMin(int k) noexcept { return k == Speed ? -64 : 0; }
constexpr int knobMax(int k) noexcept { return k == Speed ? 63 : 127; }
constexpr int clampKnob(int k, int v) noexcept { return v < knobMin(k) ? knobMin(k) : (v > knobMax(k) ? knobMax(k) : v); }
inline constexpr std::array<int, kKnobs> kDefault {0, 32, 40, 80, 0, 0}; // model::Playback::grain's defaults

using Knobs = std::array<int, kKnobs>;

class GrainCloud
{
public:
    struct Block
    {
        const SampleBuffer* buf = nullptr;
        std::int64_t start = 0, end = 0;   // the note's region [start, end) in frames
        float ratio = 1.0f;                // the note's rate: source frames per output frame
        float sampleRate = 44100.0f;       // the engine rate (SIZE and SPRAY are times)
        InterpolatorKind interp = InterpolatorKind::Hermite4;
        bool loop = false;                 // the note never stops at the region's edge
        bool reverse = false;              // REVERSE: from the region's end to its start
        double edge0 = 0.0, edge1 = 0.0;   // not looping: source frames left to the edge before / after this block
    };

    // A new note: no grain, the cloud at the region's start (REVERSE: end) on the first render. `seed` varies the
    // random stream.
    void reset(std::uint32_t seed) noexcept;
    // n ≤ 64 frames of the cloud into out[0], out[1] (overwritten; zeros when nothing sounds). g0 / g1: the cloud's
    // level at the first frame and after the last (a ramp for the caller to multiply in). False = silent block.
    bool render(const Knobs& knobs, const Block& b, float* const out[2], int n, float& g0, float& g1) noexcept;

    // ---- the waveform's marks (any thread that owns the voice's state; the engine copies them into its UI feed) ----
    double head() const noexcept { return headPos_; } // the cloud's position, frames
    // The live grains' source positions (frames) and their window (0 … 1) into pos / alpha; returns the count.
    int grains(float* pos, float* alpha, int max) const noexcept;

private:
    struct Grain
    {
        kernels::Fixed pos = 0;            // source position (Q32.32)
        kernels::Fixed step = kernels::kOne; // source frames per output frame, negative = backwards
        int age = 0, len = 0;              // output frames played / in all
        float inv = 0.0f;                  // 1 / unrounded length: window 4a(1 − a), a = age · inv
        float gl = 1.0f, gr = 1.0f;        // pan gains
        int delay = 0;                     // frames into the current block before it starts
        bool on = false;
    };

    float random() noexcept; // −1 … 1
    void spawn(Grain& g, const Knobs& k, const Block& b, double head, double length, int delay) noexcept;
    void turn(const Block& b, double length) noexcept;

    bool playing_ = false, reverse_ = false;
    std::uint32_t rng_ = 0x9e3779b9u;
    double scanOff_ = 0.0, headPos_ = 0.0; // scanOff_: frames travelled from the region's start (REVERSE: end)
    float countdown_ = 0.0f, norm_ = 1.0f, jit_ = 0.0f, satSpacing_ = 0.0f;
    float edgeFade_ = 1.0f; // the fade before a non-looping note's edge, where the last block left it
    int key_ = 0; // the SIZE / DENSITY the derived values below were made for (0 = none)
    float grainLen_ = 0.0f, interval_ = 0.0f, normCoherent_ = 1.0f, normScattered_ = 1.0f;
    std::array<Grain, kGrains> g_ {};
};
} // namespace engine::voice::grain
