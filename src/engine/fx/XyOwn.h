// XY FX's own effects (freesp16): the transition effects XY FX plays without an effect library processor.
//
//   NOISE SWEEP  white or pink noise through a resonant high- or band-pass: X = FREQ (100 Hz … 12 kHz), Y = LEVEL,
//                RESONANCE on a third knob. It sounds over a silent master too (a generator).
//   SYNTH SWEEP  a synthesizer played by the pad, as the KP3+'s synth programs: a saw, a square or a supersaw (seven
//                detuned saws spread across the stereo field) through a resonant low-pass. X = PITCH (A1 … A6, five
//                octaves, gliding 40 ms; STEP SEMITONE snaps it to the notes), Y = CUTOFF (from the fundamental to 48
//                times it: dark and round … bright), LEVEL on a third knob. A generator, as NOISE SWEEP.
//   Both generators (NOISE SWEEP, SYNTH SWEEP) sound in a little fixed room (a short reverb, ≈ 16 dB under them).
//   ECHO adds a half-beat stereo repeat of the generator alone, using the idle transition delay line.
//   BEAT REPEAT  (XyFx: the master's ring) repeats a slice from the nearest beat: X = DIVISION 1/4 … 1/64, Y = DECAY
//                (each repeat quieter).
//   GATE         a trance gate on the transport's grid: X = DIVISION 1/4 … 1/64, Y = DEPTH.
//   TAPE STOP    (XyFx: the ring) the master slows to a stop, as a turntable switched off: X = TIME 0.1 … 3 s,
//                Y = CURVE (linear … late and sudden).
//   ECHO OUT     the master goes into an echo for one echo's time, then only the echoes remain and fade:
//                X = TIME (1/8 … 1 beat), Y = FEEDBACK.
//   SPIRAL       an echo whose repeats run through a high-pass, each thinner than the one before, the feedback up to
//                just past 1 (held by a soft clip): X = TIME, Y = FEEDBACK, TONE (the high-pass) on a third knob.
//   PING-PONG    an echo bouncing left and right: X = TIME, Y = FEEDBACK, TONE (a low-pass in the loop) third.
//
// XyOwnFx runs NOISE SWEEP, SYNTH SWEEP, GATE, ECHO OUT, SPIRAL and PING-PONG; the knob values (0–1) come from XyFx (an
// axis on that knob, else its default). Real-time: prepare() allocates the echo buffers, nothing else does.
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace engine::fxbank
{
enum class XyOwn : std::uint8_t
{
    None,
    Looper,
    NoiseSweep,
    Synth,
    Repeat,
    Gate,
    TapeStop,
    EchoOut,
    Spiral,
    PingPong
};

// The steps the X knobs walk (note values in beats: 1 = a quarter note).
inline constexpr double kRepeatBeats[] = {1.0, 0.5, 0.25, 0.125, 0.0625};
inline constexpr std::string_view kRepeatLabels[] = {"1/4", "1/8", "1/16", "1/32", "1/64"};
inline constexpr double kEchoBeats[] = {0.125, 0.25, 0.5, 0.75, 1.0};
inline constexpr std::string_view kEchoLabels[] = {"1/8 BEAT", "1/4 BEAT", "1/2 BEAT", "3/4 BEAT", "1 BEAT"};
template <std::size_t N> constexpr int stepOf(float v) noexcept
{
    const int i = static_cast<int>(v * static_cast<float>(N));
    return i < 0 ? 0 : (i >= static_cast<int>(N) ? static_cast<int>(N) - 1 : i);
}
inline constexpr float kTapeMinSeconds = 0.1f, kTapeMaxSeconds = 3.0f;
float tapeStopSeconds(float v) noexcept; // TIME: 0.1 … 3 s exponentially
float noiseSweepHz(float v) noexcept;    // FREQ: 100 Hz … 12 kHz exponentially
float synthNote(float v) noexcept;       // PITCH: MIDI note 33 (A1) … 93 (A6), fractional
float synthHz(float note) noexcept;      // a (fractional) MIDI note's frequency, A4 = 440 Hz
// The next 64 frames of a saw at hz · ratio, -1 ... 1 with its jump smoothed (polyBLEP). phase: 0 ... 1, moved on; hz: the
// pitch at each frame, which goes one way through the block.
void sawBlock(double& phase, const float* hz, float ratio, double invRate, float* out) noexcept;

// The options (XyField::Option, which 0–2) and the knobs' captions and defaults of an own effect.
inline constexpr std::string_view kNoiseTypes[] = {"HPF", "BPF"};
inline constexpr std::string_view kNoiseColors[] = {"WHITE", "PINK"};
inline constexpr std::string_view kSynthWaves[] = {"SUPERSAW", "SAW", "SQUARE"};
inline constexpr std::string_view kSynthSteps[] = {"FREE", "SEMITONE"};
inline constexpr std::string_view kSweepEcho[] = {"OFF", "ON"};
inline constexpr int kSweepEchoOption = 2;
struct XyOwnOption
{
    std::string_view label;
    std::span<const std::string_view> values;
    int def = 0;
};
struct XyOwnSpec
{
    XyOwn kind;
    std::string_view name;
    std::array<std::string_view, 3> knobs;
    std::array<float, 3> defaults;
    std::array<XyOwnOption, 3> options {};
    int optionCount = 0;
};
inline constexpr XyOwnSpec kXyOwnSpecs[] = {
    {XyOwn::NoiseSweep, "NOISE SWEEP", {"FREQ", "LEVEL", "RESONANCE"}, {0.5f, 0.7f, 0.4f},
     {{{"TYPE", kNoiseTypes, 0}, {"COLOR", kNoiseColors, 0}, {"ECHO", kSweepEcho}}}, 3},
    {XyOwn::Synth, "SYNTH SWEEP", {"PITCH", "CUTOFF", "LEVEL"}, {0.4f, 0.6f, 0.7f},
     {{{"WAVE", kSynthWaves, 0}, {"STEP", kSynthSteps, 0}, {"ECHO", kSweepEcho}}}, 3},
    {XyOwn::Repeat, "BEAT REPEAT", {"DIVISION", "DECAY", ""}, {0.5f, 0.0f, 0.0f}},
    {XyOwn::Gate, "GATE", {"DIVISION", "DEPTH", ""}, {0.5f, 1.0f, 0.0f}},
    {XyOwn::TapeStop, "TAPE STOP", {"TIME", "CURVE", ""}, {0.5f, 0.3f, 0.0f}},
    {XyOwn::EchoOut, "ECHO OUT", {"TIME", "FEEDBACK", ""}, {0.5f, 0.6f, 0.0f}},
    {XyOwn::Spiral, "SPIRAL", {"TIME", "FEEDBACK", "TONE"}, {0.5f, 0.7f, 0.4f}},
    {XyOwn::PingPong, "PING-PONG", {"TIME", "FEEDBACK", "TONE"}, {0.5f, 0.5f, 0.7f}},
};
constexpr const XyOwnSpec* ownSpec(XyOwn kind) noexcept
{
    for (const auto& s : kXyOwnSpecs)
        if (s.kind == kind)
            return &s;
    return nullptr;
}

// What an own effect's block needs from XyFx.
struct XyOwnBlock
{
    float knob[3] {};
    int option[3] {};
    float releaseStep = 0.0f; // generator with ECHO: fade its input per frame, leaving the repeats audible
    double sampleRate = 48000.0; // lint-ok: overwritten by XyFx
    double bpm = 120.0;          // lint-ok: the stopped tempo
    bool playing = false;
    double ppqStart = 0.0, ppqEnd = 0.0;
};

// Shared by both channels of the generator sweeps.
struct XyFilterCoefficients
{
    float a1 = 0, a2 = 0, a3 = 0, k = 0;
};

class XyOwnFx
{
public:
    void prepare(double sampleRate);         // message thread: the echo buffers
    void start(XyOwn kind) noexcept;         // a new play: every state from silence
    void process(XyOwn kind, float* l, float* r, const XyOwnBlock& b) noexcept; // 64 frames in place: the wet signal

    bool echoRinging() const noexcept { return echoFrames_ > 0; }
    // Return the rest of a generator release to the outer fade when ECHO switches off.
    float takeGeneratorGain() noexcept { return std::exchange(generatorGain_, 1.0f); }

    // Inspection (tests).
    float synthHzNow() const noexcept { return synthHz_; }
    float gateGain() const noexcept { return gate_; }

private:
    struct Svf
    {
        float ic1 = 0, ic2 = 0;
    };
    float noise() noexcept; // white, −1 … 1
    float pink(int ch, float w) noexcept;
    void synthBlock(float* l, float* r, const XyOwnBlock& b) noexcept;
    // NOISE SWEEP's and SYNTH SWEEP's room: a block of the generated sound into l / r, plus a little reverb.
    void addWithRoom(float* l, float* r, const float* gl, const float* gr) noexcept;
    void generatorEcho(float* l, float* r, const float* gl, const float* gr, const XyOwnBlock& b) noexcept;
    void readDelay(float& left, float& right) const noexcept;
    void echoBlock(XyOwn kind, float* l, float* r, const XyOwnBlock& b) noexcept;

    double sampleRate_ = 48000.0; // lint-ok: until prepare
    std::uint32_t seed_ = 0x9E3779B9u;
    std::array<std::array<float, 7>, 2> pink_ {};
    Svf svf_[2] {};
    XyFilterCoefficients cutoff_ {};
    double gatePhase_ = 0.0;
    // SYNTH SWEEP: seven oscillators (one for SAW / SQUARE), the gliding pitch (0 = jump to the first).
    static constexpr int kVoices = 7;
    std::array<double, kVoices> phase_ {};
    float synthHz_ = 0.0f;
    float level_ = -1.0f; // previous block's generator gain, negative on first play
    std::array<float, kVoices> ratios_ {};
    float gate_ = 1.0f;
    // The room (Freeverb's structure, small and fixed): per channel four damped combs into two all-passes.
    struct Line
    {
        std::vector<float> buf; // rt-ok: sized in prepare()
        std::size_t pos = 0;
        float lp = 0.0f; // a comb's damping
    };
    std::array<std::array<Line, 4>, 2> combs_ {};
    std::array<std::array<Line, 2>, 2> allpasses_ {};
    // ECHO OUT / SPIRAL / PING-PONG and generator ECHO share a stereo line.
    std::size_t echoLength_ = 0, echoFrames_ = 0;
    bool echoPrimed_ = false;
    float generatorGain_ = 1.0f;
    std::vector<float> delayL_, delayR_; // rt-ok: sized in prepare()
    std::size_t write_ = 0;
    double lenNow_ = 0.0;
    float capture_ = 1.0f; // ECHO OUT's closing input window
    float feedback_ = 0.0f;
    float lastTone_ = -1.0f, pole_ = 0.0f;
    float gatePole_ = 0.0f;
    std::int64_t elapsed_ = 0;
    float hp_[2] {}, hpIn_[2] {}, lp_[2] {};
};
} // namespace engine::fxbank
