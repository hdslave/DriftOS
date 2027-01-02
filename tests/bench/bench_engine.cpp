// Engine block benches (plan §7.3: audio ≤ 60 % of a period on core 1, fork-join overhead < 30 µs per block;
// v1's "empty engine (16 silent tracks) ≤ 15 k cycles per block", a voice ≤ 6 k). Budgets in A9 cycles per 64-frame
// block; the unit measures them (HIL), host / qemu runs rank and guard regressions only.
//
//   deck_block*                a DECK track's song: at its own speed (a straight copy), with TEMPO, from 48 kHz, and at
//                              the dearest speed (192 kHz, +50 %)
//   engine_split_input         a split block with a returning line input channel
//   engine_empty               16 silent tracks, every FX slot Off, transport stopped
//   engine_stopped_project     16 loaded samples, played, stopped and rung out: what a waiting unit runs
//   plugin_scale_roll          16 held plug-in SCALE pads at 1/64 and 300 BPM through the touch strip and router
//   sample_retrigger_tail      one stereo track over a retrigger, its release tail and steady playback
//   sampling_input_meter      stereo line input metering before the capture ring is allocated
//   live_retro_capture         live sampling ring write, preview and quantized RETRO capture at a fractional tempo
//   live_target_bar_capture    forward live sampling with a numbered REC START and a fixed REC LENGTH
//   live_layered_capture       all 16 tracks taking the same live input on the beat
//   engine_16_voices           16 sample tracks looping a 1 s stereo sample (RESAMPLE, pitch +3 st), transport running
//   engine_16_voices_cue       all 16 dry taps with stereo line input in PHONES
//   engine_16_voices_cue_switch  the same voices while changing the cue input every block
//   engine_16_voices_feed      all 16 tracks copied for plug-ins that listen to them (this − engine_16_voices)
//   engine_16_voices_2000      the same in 2000 MODE (project.mode2000): every voice reads by linear interpolation
//   engine_16_voices_*_mixed*  16 independent sources at different pitches (SP16 OFF or Drift / 2000 RESAMPLE)
//   engine_16_voices_drift_pitch*  16 independent pitched stereo samples with stretch OFF
//   *_forkjoin / *_adaptive    the same Drift playback cases with alternating or adaptive track dispatch
//   engine_16_pattern_int16    what a project does: 16 tracks holding a 16-bit sample (the read converts a window to
//                              float first), a pattern playing each track's own rhythm at its own pitch, −8 … +7 st
//   engine_16_starts_*         the dearest block of a pattern, timed alone: all 16 tracks start a note over the last one
//                              (_new_pitch: every step locks its own pitch, so no note repeats the one before it)
//   sequencer_direction        independent track directions on fast straight and triplet grids
//   sequencer_sparse           eight bars on the main grid with a few triggers per track
//   sequencer_stock_midi_gates eight bars of swung MIDI triggers with stock note-off timing
//   sequencer_zero_locks       sparse pattern with AMP ENVELOPE velocity zero on triggered steps
//   sequencer_polymeter        eight bars with short independent loops, mixed rates, swing, and step probability
//   sequencer_generate         16 RANDOM HALF tracks with clocked modulation on the fast grids
//   sequencer_generate_main    16 RANDOM HALF tracks on the shared grid
//   sequencer_generate_euclid  16 EUCLID HALF tracks on the shared grid
//   sequencer_generate_groove  16 Zularic GHOST tracks, GROOVE and FUNKY ROLL on the two fastest grids
//   sequencer_generate_kit     two sets of kit roles with ACTIVITY, GROOVE and FUNKY ROLL on the shared grid
//   sequencer_drum_machine     eight kit voices beside eight silent tracks, as sequencer_drum_machine_* play them:
//   sequencer_drum_machine_one   one DRUM MACHINE track, _stopped with the transport still, _all on all 16 tracks
//   sequencer_generate_peers   linked RANDOM HALF parts predicting their neighbours for FUNKY ROLL
//   sequencer_shift_one        EUCLID with MIDI FX SHIFT on one track
//   sequencer_shift_all        EUCLID with MIDI FX SHIFT on every track
//   sequencer_conditions       the same grids with different pass conditions on all tracks
//   sequencer_frozen_passes    conditions counting the original one-bar passes after FREEZE TO PATTERN
//   sequencer_printed_generator  eight tracks with printed notes alongside eight live generators
//   engine_mod_envelopes       16 retriggering attack, hold and decay envelopes routed to cutoff
//   sequencer_live_quant_midi  LIVE QNT with a full keyboard block and no pads
//   sequencer_live_quant_full  a quantized pad tap with just one slot left in the router
//   sequencer_gate_offs        one block of MIDI gate releases with no transposed plug-in notes held
//   midi_sample_gate_full     gated sample keys arriving with every held MIDI slot occupied
//   midi_plugin_key_off       release the oldest of 64 overlapping strikes of one plug-in key
//   sequencer_gate_retime      256 held plug-in notes while the tempo moves in every block
//   sequencer_gate_restart     first playing block after a full STOP with 192 releases still pending
//   engine_16_scratch          16 playing stereo samples scrubbed bidirectionally by the touch strip
//   engine_hard_stop_16        hard stop on 16 ringing sample tracks and a preview, with new pad hits in the same block
//   engine_16_voices_post_send those voices feeding a post-fader send and a serial master return
//   engine_16_voices_forkjoin  the same with the dsp helper rendering tracks 9–16 (the parallel gain, or the overhead)
//   engine_16_master_tempo     16 MASTER TEMPO voices (the stretcher's worst case; the governor holds new notes)
//   engine_dry_print           one dry Freeze block with a silent instrument, isolating the engine from plug-in DSP
//   engine_16_frozen           16 frozen PLUGIN tracks at their print's tempo, all 16 steps on: each plays its print,
//                              one loop, while its steps keep the print's gate open
//   engine_16_two_band         the same 16 tracks using TWO BAND
//   engine_16_retrigger_*      repeated bass pad launches, one callback per timing sample
//   engine_16_packed_*         16-bit stereo loops at double tempo, one callback per timing sample
//   engine_16_chord_*          sustained chord from 120 to 96 BPM, one callback per timing sample
//   engine_16_grain            16 TIME STRETCH GRAIN voices at the default knobs (a voice = (this − empty) / 16)
//   engine_16_grain_dense      the same with every grain busy: SIZE and DENSITY at 127, SPREAD 127 (no grain reads
//                              at the sample's own rate, so none takes the copy path), SPRAY 64
//   engine_16_wave             16 TIME STRETCH WAVE voices at the default knobs, one shared table (a voice = (this −
//                              empty) / 16)
//   engine_16_wave_busy        the same at WAVE's dearest: DETUNE 127 (two oscillators), MORPH 127 between two frames,
//                              SCAN 40 (the position moving), TONE 64 (the low-pass running)
//   bridge_drain_512           512 parameter messages through the bridge in one block (a burst, e.g. a scene load)
//   mixer_strip_edits          one fader edit per track while the pan and send are modulated
//   mixer_partial_ramps        the second block of a 100-frame fader ramp on all 16 tracks
//   engine_afs_master_loop     engine_empty with the analog filter ACTIVE on MASTER through the loop (FILTER SEND
//                              and the return present, DRIVE up): the slot's copies, drive and OVER meter (+3 k)
//   engine_master_meter        engine_empty with MASTER METER measuring (its page open): the three taps' ballistics,
//                              MAIN OUT's K-weighting, 4× true peak, correlation and the 100 ms loudness steps
//   master_meter_block         the meter alone over one block of a stereo signal (budget estimated, not yet measured
//                              on a unit)
//   master_meter_mono          identical audio in separate left and right buffers
//   master_meter_silence       the same after digital silence has settled
//   master_meter_image         the same signal with STEREO IMAGE, including point delivery (estimated budget)
//   scope_capture_block        two stereo inputs folded to mono and delivered as one scope chunk
//   engine_mute_latch          the transport running, every track armed each block, a latch at every pass end
//   engine_xyfx_reverb         engine_empty with XY FX played (REVERB): one Master-slot effect + the crossfade
//   engine_xyfx_filter*        FILTER held and swept, with left and right input and the wet limiter
//   engine_xyfx_marble         XY FX FILTER, continuous two-axis throw on HOLD
//   engine_xyfx_gravity        the same throw with a sustained ballistic bounce
//   engine_xyfx_zero*          ZERO without HOLD, then each generator with and without half-beat ECHO
//   engine_xyfx_looper         engine_empty with XY FX's LOOPER played (interpolated read, the wrap crossfade)
//   engine_16_voices_xfader    engine_16_voices with XFADER in the middle and both groups' HP on (a biquad and a
//                              gain ramp per track)
//   aftertouch_follow_16       the aftertouch's time stages with AT ATTACK and AT RELEASE set, 16 tracks pressing
//                              and lifting, all 8 AT MAPPINGS places in use with their own RELEASE: the follower and
//                              the places' weights (the stages the engine runs once per block before the LFOs)
#include "bench/harness/Bench.h"

#include "dsp/SampleBuffer.h"
#include "dsp/SongWindow.h"
#include "engine/Engine.h"
#include "engine/sources/DeckSource.h"
#include "engine/taps/TrackTap.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/scene/SceneImage.h"
#include "engine/mix/TrackSlot.h"
#include "engine/seq/DrumMachine.h"
#include "engine/seq/PatternData.h"
#include "engine/seq/PerfStage.h"
#include "engine/seq/Retrigger.h"
#include "engine/voice/wave/WaveTable.h"
#include "engine/mix/MasterMeter.h"
#include "engine/mix/Ramps.h"
#include "engine/mix/StripKernels.h"
#include "engine/mod/ModMatrix.h"
#include "engine/mod/LfoStage.h"
#include "engine/mod/PressureFollow.h"
#include "engine/mod/Ribbon.h"
#include "engine/sources/SourceBank.h"
#include "fx/EffectRegistryOrder.h"
#include "model/Pattern.h"
#include "model/Project.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <optional>
#include <thread>
#include <vector>

using engine::Engine;
using params::ParamId;

// A dense synthetic burst across all stock rates, including the 2/3-step interval.
namespace
{
void retriggerRates(bench::State& state, double swing)
{
    struct Sink
    {
        bool push(const engine::notes::NoteEvent& e) noexcept
        {
            bench::doNotOptimize(e.frame);
            return true;
        }
        std::int32_t newNoteId() noexcept { return 1; }
        void scheduleOff(int, std::int32_t, std::int64_t, bool) noexcept {}
    } sink;
    auto scheduler = std::make_unique<engine::seq::RetriggerScheduler>();
    state.run([&] {
        for (int t = 0; t < base::kTracks; ++t)
        {
            const auto index = static_cast<std::uint8_t>(t % engine::seq::kRetrigSpeeds);
            const engine::notes::NoteEvent step {.track = static_cast<std::uint8_t>(t), .velocity = 100,
                                                  .kind = engine::notes::NoteKind::On};
            scheduler->onStep(step, {16, index}, 32.0, 0, swing);
        }
        bench::doNotOptimize(scheduler->emitBlock(sink));
        scheduler->endBlock();
    });
}

} // namespace

BENCH(stock_retrigger_rates, 30000) { retriggerRates(state, 0.0); }
BENCH(swung_retrigger_rates, 30000) { retriggerRates(state, 0.75); }

BENCH(stock_sample_onsets, 120000)
{
    constexpr auto frames = engine::kBlockFrames;
    auto sources = std::make_unique<engine::sources::SourceBank>();
    sources->prepare(base::kEngineRate, frames);
    auto* sample = dsp::allocateSampleBuffer(frames, 1, base::kEngineRate);
    std::fill_n(dsp::writableChannel(sample, 0), frames, 0.5f);
    engine::mod::AmpEnvParams env;
    env.stockTiming = true;
    for (int t = 0; t < base::kTracks; ++t)
    {
        sources->sample(t).setSample(sample);
        sources->envelopes().setParams(t, env, 120.0);
    }
    std::array<float, frames> l{}, r{};
    {
        base::rt::ScopedRealtimeThread rt;
        state.run(
            [&]
            {
                for (int t = 0; t < base::kTracks; ++t)
                {
                    sources->sample(t).push({.track = static_cast<std::uint8_t>(t), .velocity = 127, .frame = 32});
                    sources->sample(t).render(l.data(), r.data());
                    sources->sample(t).render(l.data(), r.data());
                    sources->sample(t).render(l.data(), r.data());
                }
                bench::doNotOptimize(l.data());
            });
    }
    sources.reset();
    dsp::freeSampleBuffer(sample);
}

namespace
{
struct ProbeInstrument final : engine::sources::InstrumentSource
{
    void push(const engine::notes::NoteEvent& e) noexcept override { last = e.kind; }
    void allNotesOff(int) noexcept override {}
    bool render(const engine::BlockContext&, float*, float*) noexcept override { return false; }
    bool sounding() const noexcept override { return false; }
    engine::notes::NoteKind last = engine::notes::NoteKind::Off;
};
} // namespace

BENCH(plugin_half_trigger, 6000)
{
    ProbeInstrument instrument;
    auto sources = std::make_unique<engine::sources::SourceBank>();
    sources->prepare(44100.0, engine::kBlockFrames);
    sources->setType(0, engine::notes::TrackType::Plugin);
    sources->setInstrument(0, &instrument, false);
    engine::notes::NoteEvent on {.velocity = 100, .kind = engine::notes::NoteKind::Half, .noteId = 1};
    auto off = on;
    off.kind = engine::notes::NoteKind::Off;
    base::rt::ScopedRealtimeThread rt;
    state.run([&] {
        sources->push(on);
        bench::doNotOptimize(instrument.last);
        sources->push(off);
        bench::doNotOptimize(instrument.last);
    });
}

namespace
{
constexpr int N = engine::kBlockFrames;

enum class Conditions { Off, Pattern, Frozen };
enum class Groove { Off, Ghost, Kit, Peers };

void sequencerBench(bench::State& state, bool polymeter, bool zeroLocks = false, int genCell = -1,
                    Conditions conditions = Conditions::Off, int shiftedTracks = 0, bool stepLfo = false,
                    bool stockMidiGates = false, Groove groove = Groove::Off, bool directions = false)
{
    const bool generate = genCell >= 0;
    model::Pattern pattern;
    pattern.length = base::kStepsPerPattern;
    for (int t = 0; t < base::kTracks; ++t)
    {
        if (generate && conditions == Conditions::Frozen && t % 2 == 0)
        {
            pattern.printedGenerator[t] = pattern.midiFxOff[t] = true;
            for (int s = 0; s < pattern.length; s += 2)
                pattern.cells[t][s].trig = model::Trig::Full;
        }
        else if (polymeter)
        {
            if (directions)
                pattern.loops.direction[t] = static_cast<model::TrackDirection>(1 + t % 3);
            pattern.loops.length[t] = generate ? 0 : static_cast<std::uint8_t>(5 + t % 8);
            pattern.loops.rate[t] = t % 2 == 0 ? model::TrackRate::ThirtySecond : model::TrackRate::SixteenthTriplet;
            for (int s = 0; s < pattern.loops.length[t]; ++s)
                pattern.cells[t][s].trig = model::Trig::Full;
            pattern.setLock({1, static_cast<std::uint8_t>(t), model::LockSlot::Probability, 37.0});
            if (conditions == Conditions::Frozen)
                pattern.loops.conditionLength[t] = base::kStepsPerBar;
            if (conditions != Conditions::Off)
                for (int s = 0; s < pattern.loops.length[t]; ++s)
                    pattern.setLock({static_cast<std::uint8_t>(s), static_cast<std::uint8_t>(t),
                                     model::LockSlot::Condition, 3.0 + t});
        }
        else if (! generate)
        {
            for (int s = t % 4; s < pattern.length; s += base::kStepsPerBar)
            {
                pattern.cells[t][s].trig = model::Trig::Full;
                if (zeroLocks)
                    pattern.setLock({static_cast<std::uint8_t>(s), static_cast<std::uint8_t>(t), model::LockSlot::Velocity, 0.0});
            }
        }
    }
    const auto* data = engine::seq::buildPattern(pattern);
    auto sequencer = std::make_unique<engine::seq::Sequencer>();
    auto router = std::make_unique<engine::notes::NoteRouter>();
    sequencer->prepare(base::kEngineRate);
    sequencer->install(0, 0, data);
    sequencer->setSwing(75);
    std::unique_ptr<engine::mod::LfoStage> lfos;
    engine::mod::ModMatrix matrix;
    if (stepLfo)
    {
        lfos = std::make_unique<engine::mod::LfoStage>();
        lfos->prepare(base::kEngineRate);
        engine::mod::LfoParams p;
        p.destination = ParamId::SeqProbability;
        p.destination2 = ParamId::TrackMute;
        p.depth2 = 63;
        p.sync = true;
        for (int t = 0; t < base::kTracks; ++t)
        {
            p.phase = static_cast<std::uint8_t>(t * 8);
            lfos->setParams(0, t, p);
        }
        sequencer->setStepLfos(lfos.get());
    }
    if (generate)
    {
        engine::seq::GenSpec g;
        g.enabled = true;
        g.cell = static_cast<std::uint8_t>(genCell);
        g.part = static_cast<std::uint8_t>(model::GenPart::Half);
        g.hits = 32;
        g.length = 0; // follow the full eight-bar pattern
        g.rate = 0;
        g.woggle = 80;
        if (groove == Groove::Peers)
        {
            g.roll = 85;
            g.kitCell = true; // keep RANDOM HALF when assigning the role
        }
        else if (groove != Groove::Off)
        {
            g.groove = true;
            g.roll = 85;
            g.woggle = 100;
            g.part = static_cast<std::uint8_t>(model::GenPart::Ghost);
        }
        for (int t = 0; t < base::kTracks; ++t)
        {
            g.seed = static_cast<std::uint8_t>(t + 1);
            if (groove == Groove::Kit || groove == Groove::Peers)
            {
                using namespace model::kit;
                g.role = static_cast<Role>(Kick + t % (Count - Kick));
            }
            if (groove == Groove::Kit)
            {
                g.part = 0;
                g.activity = 76;
            }
            sequencer->setGenerative(0, t, g);
        }
    }
    for (int t = 0; t < shiftedTracks; ++t)
        sequencer->setEarlyShift(t, -0.5);
    router->prepare();
    if (stockMidiGates)
    {
        sequencer->setStockMidiGateTiming(0, true);
        for (int t = 0; t < base::kTracks; ++t)
        {
            router->setTrackParam(0, t, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Midi));
            sequencer->setGateSteps(0, t, 2.0f);
        }
    }
    engine::BlockContext ctx {};
    ctx.playing = ctx.startedThisBlock = true;
    ctx.bpm = 160.0;
    ctx.frames = N;
    engine::BlockBuffers::Timing timing {};
    constexpr double pass = base::kStepsPerPattern * model::musictime::kQuartersPerStep;
    const double blockPpq = ctx.bpm * N / (60.0 * base::kEngineRate);
    double nextPpq = 0.0;
    state.run([&] {
        ctx.ppqStart = nextPpq;
        ctx.ppqEnd = ++ctx.blockIndex * blockPpq;
        if (ctx.ppqStart >= timing.patternStartPpq + pass)
            timing.patternStartPpq += pass;
        sequencer->collect(ctx, timing, *router);
        router->process();
        bench::doNotOptimize(router->blockEvents().size());
        if (lfos)
            lfos->process(ctx, 0, router->blockEvents(), matrix);
        bench::doNotOptimize(sequencer->zeroLockFades().size());
        nextPpq = ctx.ppqEnd;
        ctx.startedThisBlock = false;
    });
    engine::seq::destroyPattern(data);
}

// GENERATE's kit on eight tracks (kits = 0), or on `kits` tracks with DRUM MACHINE. Everything Engine runs for it.
void drumMachineBench(bench::State& state, int kits, bool playing = true)
{
    using namespace engine::seq;
    model::Pattern pattern;
    pattern.length = base::kStepsPerPattern;
    const auto* data = buildPattern(pattern);
    auto sequencer = std::make_unique<Sequencer>();
    auto router = std::make_unique<engine::notes::NoteRouter>();
    auto rolls = std::make_unique<PerfStage>();
    auto machines = std::make_unique<DrumMachines>();
    sequencer->prepare(base::kEngineRate);
    router->prepare();
    rolls->prepare(base::kEngineRate);
    rolls->setSequencer(sequencer.get());
    machines->prepare(base::kEngineRate);
    machines->setStepKeys({[](const void*, int, int, const engine::notes::LockSet*, int velocity) noexcept
                           { return StepNotes{{60, -1, -1, -1, -1, -1, -1, -1}, velocity}; },
                           nullptr});
    sequencer->setDrumMachines(machines.get());
    sequencer->install(0, 0, data);
    model::GenerativeSettings groove;
    groove.enabled = groove.groove = true;
    groove.feel = 60;
    groove.roll = 50;
    groove.style = 1;
    auto spec = specFrom(groove);
    const drums::Kit kit{true, 0, {36, 38, 39, 42, 46, 70, 63, 45}};
    for (int t = 0; t < (kits > 0 ? kits : drums::kDrums); ++t)
    {
        spec.drums = kits > 0;
        if (kits > 0)
        {
            machines->make(t);
            machines->setKit(0, t, kit);
        }
        sequencer->setGenerative(0, t, kits > 0 ? spec : drums::voiceOf(spec, kit, t));
    }
    engine::BlockContext ctx{};
    ctx.playing = ctx.startedThisBlock = playing;
    ctx.bpm = 160.0;
    ctx.frames = N;
    engine::BlockBuffers::Timing timing{};
    constexpr double pass = base::kStepsPerPattern * model::musictime::kQuartersPerStep;
    const double blockPpq = ctx.bpm * N / (60.0 * base::kEngineRate);
    state.run(
        [&]
        {
            if (playing)
            {
                ctx.ppqStart = ctx.ppqEnd;
                ctx.ppqEnd = ++ctx.blockIndex * blockPpq;
                if (ctx.ppqStart >= timing.patternStartPpq + pass)
                    timing.patternStartPpq += pass;
            }
            const bool runs = machines->begin(*sequencer, *rolls, timing, ctx.playing);
            if (runs)
            {
                machines->collect(ctx, timing, *router);
                machines->sendEnds(*router);
            }
            sequencer->collect(ctx, timing, *router);
            rolls->process(ctx, timing, *router);
            if (runs)
                machines->send(*router);
            router->process();
            bench::doNotOptimize(router->blockEvents().size());
            rolls->afterRouter(*router);
            ctx.startedThisBlock = false;
        });
    destroyPattern(data);
}

// An entire row in one block. Isolate the decision cost from event routing and audio rendering.
void stepDecisionBench(bench::State& state, bool enabled)
{
    auto stage = std::make_unique<engine::mod::LfoStage>();
    stage->prepare(base::kEngineRate);
    engine::mod::ModMatrix matrix;
    engine::mod::LfoParams p;
    p.sync = true;
    p.destination = enabled ? ParamId::SeqProbability : ParamId::TrackVolume;
    p.destination2 = enabled ? ParamId::TrackMute : ParamId::TrackPan;
    p.depth2 = 32;
    for (int t = 0; t < base::kTracks; ++t)
    {
        p.phase = static_cast<std::uint8_t>(t * 8);
        stage->setParams(0, t, p);
    }
    engine::BlockContext ctx {};
    ctx.startedThisBlock = ctx.playing = true;
    stage->process(ctx, 0, {}, matrix);
    state.run([&] {
        int total = 0;
        for (int t = 0; t < base::kTracks; ++t)
            total += stage->stepChance(0, t, 50, 0.24, 0.25, 2.0 / base::kEngineRate, false);
        bench::doNotOptimize(total);
    });
}

struct Io
{
    std::vector<float> inL = std::vector<float>(N), inR = std::vector<float>(N);
    std::vector<std::vector<float>> bufs = std::vector<std::vector<float>>(Engine::kOutputs, std::vector<float>(N));
    std::array<float*, Engine::kOutputs> out {};
    std::array<const float*, 2> in {};
    engine::AudioIO io {};
    Io()
    {
        for (int c = 0; c < Engine::kOutputs; ++c)
            out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
        in = {inL.data(), inR.data()};
        io.in = in.data();
        io.numIn = 2;
        io.out = out.data();
        io.numOut = Engine::kOutputs;
        io.frames = N;
    }
};

base::Scope trackScope(int t) { return base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {t}); }

dsp::SampleBuffer* stereoSine(float radiansPerFrame = 0.031f)
{
    auto* b = dsp::allocateSampleBuffer(44100, 2, 44100.0);
    for (int c = 0; c < 2; ++c)
    {
        float* x = dsp::writableChannel(b, c);
        for (int i = 0; i < 44100; ++i)
            x[i] = 0.3f * std::sin(radiansPerFrame * static_cast<float>(i) + static_cast<float>(c));
    }
    return b;
}

// The same second of sound held as 16-bit integers, as most projects' samples are.
dsp::SampleBuffer* stereoSine16()
{
    auto* b = dsp::allocateSampleBuffer(44100, 2, 44100.0, dsp::SampleFormat::Int16);
    for (int c = 0; c < 2; ++c)
    {
        std::int16_t* x = dsp::writableInt16(b, c);
        for (int i = 0; i < 44100; ++i)
            x[i] = static_cast<std::int16_t>(
                std::lround(9830.0f * std::sin(0.031f * static_cast<float>(i) + static_cast<float>(c))));
    }
    return b;
}

void postPads(engine::bridge::EngineBridge& b)
{
    for (int t = 0; t < base::kTracks; ++t)
    {
        engine::notes::LiveNote n;
        n.pad = static_cast<std::int8_t>(t);
        n.track = static_cast<std::uint8_t>(t);
        n.velocity = 100;
        b.postNote(n);
    }
}

// 16 looping voices, started from the pads, the transport running.
void voices(Engine& e, engine::bridge::EngineBridge& b, const dsp::SampleBuffer* buf, int stretch, Io& io,
            float pitch = 3.0f, float tempo = 100.0f, float sampleBpm = 120.0f)
{
    for (int t = 0; t < base::kTracks; ++t)
    {
        b.installSample(0, t, buf, false, sampleBpm);
        b.setParam(ParamId::PlaybackLoop, trackScope(t), 1.0f);
        b.setParam(ParamId::PlaybackPitch, trackScope(t), pitch);
        b.setParam(ParamId::PlaybackStretch, trackScope(t), static_cast<float>(stretch));
    }
    b.setParam(ParamId::ProjectTempo, base::Scope::project(), tempo);
    b.transport(engine::TransportCmd::Play);
    e.process(io.io);
    postPads(b);
    for (int i = 0; i < 64; ++i) // every voice started (the priming budget is 2 per block)
        e.process(io.io);
}
} // namespace

namespace
{
// The whole song is in the window: a run renders one block of it, back at the start each time it nears the end.
void deckBlocks(bench::State& state, double rate, double tempo, bool sequence = false)
{
    constexpr int kBits = 18; // lint-ok: ring size
    constexpr std::int64_t kFrames = (std::int64_t {1} << kBits) * 3 / 4;
    const auto window = std::make_shared<dsp::SongWindow>(kBits);
    auto* deck = new engine::sources::DeckSource(window, kFrames, rate);
    std::int64_t frame = 0;
    std::uint32_t serial = 0;
    if (window->asked(frame, serial))
        window->restart(frame, serial);
    std::vector<std::int16_t> piece(2 * 4096);
    for (std::size_t i = 0; i < piece.size(); ++i)
        piece[i] = static_cast<std::int16_t>((i * 7919) % 20000);
    for (std::int64_t at = 0; at < kFrames; at += 4096)
        window->append(piece.data(), 4096);
    window->finish();
    deck->setTempo(tempo);
    deck->setPlaying(true);
    engine::StereoBlock block;
    const engine::BlockContext ctx;
    const auto last = kFrames - 2048;
    std::array<float, model::kLockSlotCount> values {};
    engine::notes::LockSet locks;
    locks.set(static_cast<int>(model::LockSlot::MidiNote));
    values[static_cast<int>(model::LockSlot::MidiNote)] = model::kFirstDeckCue;
    locks.values = values.data();
    engine::notes::NoteEvent hit;
    hit.source = engine::notes::NoteSource::Sequencer;
    hit.velocity = 100;
    hit.frame = engine::kBlockFrames / 2;
    hit.locks = &locks;
    deck->setHotCue(0, 4096);
    state.run([&] {
        if (sequence)
            deck->push(hit);
        if (deck->state().position > last)
            deck->seek(0);
        deck->render(ctx, block.l, block.r);
        bench::doNotOptimize(block.l[3]);
    });
    deck->release();
}
} // namespace

BENCH(deck_block, 3000) { deckBlocks(state, 44100, 0); }
BENCH(deck_block_hot_cue, 12000) { deckBlocks(state, 44100, 0, true); }
BENCH(deck_block_tempo, 12000) { deckBlocks(state, 44100, 4); }
BENCH(deck_block_48k, 12000) { deckBlocks(state, 48000, 0); }
BENCH(deck_block_dearest, 30000) { deckBlocks(state, 192000, 50); }

// A loaded EXTERNAL MIDI track, after switching a full chain of delays off while they still have input.
BENCH(engine_midi_audio_off, 15000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    using engine::notes::TrackField;
    e->router().setTrackParam(0, 0, TrackField::Type, static_cast<float>(model::TrackType::As1));
    e->router().setTrackParam(0, 0, TrackField::SynthInput, model::input::kSynthInputStereo);
    const int delay = ::fx::typeIndexOf(e->fx().types(::fx::SlotKind::Insert), "delay");
    for (int u = 0; u < engine::fxbank::kInsertUnits; ++u)
        e->setFxType(0, engine::fxbank::insertSlot(0, u), delay);
    Io io;
    io.inL[0] = 0.5f;
    for (int i = 0; i < 8; ++i)
        e->process(io.io);
    e->router().setTrackParam(0, 0, TrackField::SynthInput, model::input::kSynthInputOff);
    state.run([&] {
        e->process(io.io);
        bench::doNotOptimize(io.bufs[0][3]);
    });
}

BENCH(engine_empty, 15000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    Io io;
    state.run([&] {
        e->process(io.io);
        bench::doNotOptimize(io.bufs[0][3]);
    });
}

// One engine block split across two callbacks, with LINE IN L joining halfway through.
BENCH(engine_split_input, 30000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    Io io;
    io.io.frames = N / 2;
    state.run([&] {
        io.in[0] = nullptr;
        e->process(io.io);
        io.in[0] = io.inL.data();
        e->process(io.io);
        bench::doNotOptimize(io.bufs[0][3]);
    });
}

// What the unit runs most of the time: 16 samples loaded, played and stopped, everything rung out. The screens' data
// goes out every fourth block, as EngineHost asks on the unit.
BENCH(engine_stopped_project, 30000)
{
    auto e = std::make_unique<Engine>();
    engine::EngineConfig config;
    config.fxSleep = true;
    config.feedFrames = 4 * engine::kBlockFrames;
    const std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> sample(stereoSine16());
    e->prepare(config);
    Io io;
    {
        engine::bridge::EngineBridge b(*e);
        voices(*e, b, sample.get(), 1, io);
        b.transport(engine::TransportCmd::Stop);
        e->process(io.io);
        b.transport(engine::TransportCmd::Stop); // the second one ends the looping voices
        for (int i = 0; i < 4000; ++i)
            e->process(io.io);
        state.run([&] {
            e->process(io.io);
            bench::doNotOptimize(io.bufs[0][3]);
        });
    }
    e.reset();
}

// Alternate scene levels every block so the scene switch always retargets the master gain ramp.
BENCH(engine_scene_master_level, 40000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    e->mixer().setSceneMasterVolume(0, 100);
    e->mixer().setSceneMasterVolume(1, 80);
    e->mixer().setMasterVolumePerScene(true);
    Io io;
    int scene = 1;
    state.run([&] {
        e->switcher().request(scene, 0);
        e->process(io.io);
        scene ^= 1;
        bench::doNotOptimize(io.bufs[0][3]);
    });
}

BENCH(sampling_input_meter, 1500)
{
    base::capture::CaptureHub hub;
    engine::taps::SamplingStage stage;
    stage.prepare(base::kEngineRate);
    stage.install(&hub);
    auto buffers = std::make_unique<engine::BlockBuffers>();
    engine::BlockContext ctx;
    std::array<float, engine::kBlockFrames> line {};
    line.fill(0.25f);
    buffers->inputs[model::input::kInLineL] = line.data();
    buffers->inputs[model::input::kInLineR] = line.data();

    base::rt::ScopedRealtimeThread rt;
    state.run([&] {
        stage.input(*buffers);
        stage.capture(ctx, *buffers, nullptr, nullptr, 0);
        bench::doNotOptimize(hub.status.peakL.load(std::memory_order_relaxed));
    });
}

template <int Tracks = 1>
static void liveCapture(bench::State& state, bool retro)
{
    base::capture::CaptureHub hub;
    if (! hub.ring.allocate(static_cast<std::int64_t>(base::kEngineRate)))
        return;
    engine::taps::SamplingStage stage;
    stage.prepare(base::kEngineRate);
    stage.install(&hub);
    stage.setSource(engine::taps::kSourceResample);
    stage.setLiveMode(true);
    stage.setLiveRetro(retro);
    if (! retro && Tracks == 1)
        stage.setLiveStart(static_cast<int>(base::capture::LiveStart::Bar1) + 4); // BAR 5
    stage.setLiveLength(2);
    for (int t = 0; t < Tracks; ++t)
        stage.setLiveInput(t, engine::taps::kSourceResample);
    engine::seq::ScenePatternSwitcher sw;
    sw.setUnit(engine::seq::SwitchUnit::Beat);
    const int patternSteps = retro ? base::kStepsPerBar : base::kStepsPerPattern;
    const double pass = patternSteps * engine::seq::kQuartersPerStep;
    sw.setPatternLength(0, 0, patternSteps);
    auto b = std::make_unique<engine::BlockBuffers>();
    engine::BlockContext ctx;
    ctx.playing = true;
    ctx.bpm = 93.3;
    const double step = ctx.bpm * engine::kBlockFrames / (60.0 * base::kEngineRate);
    std::array<float, engine::kBlockFrames> tap {};
    base::rt::ScopedRealtimeThread rt;
    state.run([&] {
        for (int t = 0; t < Tracks; ++t)
        {
            const auto& lane = stage.lane(t);
            if (Tracks == 1 ? lane.state() != base::capture::LiveState::Armed : ! lane.inFlight())
                stage.liveArm(0, t, 0, false);
        }
        ctx.ppqStart = ctx.ppqEnd;
        ctx.ppqEnd += step;
        if (ctx.ppqStart >= b->timing.patternStartPpq + pass)
            b->timing.patternStartPpq += pass;
        stage.schedule(ctx, b->timing, sw, nullptr);
        stage.capture(ctx, *b, tap.data(), tap.data(), 0);
        bench::doNotOptimize(hub.ring.head());
    });
}

BENCH(live_retro_capture, 2500)
{
    liveCapture(state, true);
}

BENCH(live_target_bar_capture, 2500)
{
    liveCapture(state, false);
}

BENCH(live_layered_capture, 10000)
{
    liveCapture<base::kTracks>(state, false);
}

BENCH(sequencer_sparse, 12000)
{
    sequencerBench(state, false);
}

BENCH(sequencer_stock_midi_gates, 16000)
{
    sequencerBench(state, false, false, -1, Conditions::Off, 0, false, true);
}

BENCH(sequencer_zero_locks, 12000)
{
    sequencerBench(state, false, true);
}

BENCH(sequencer_polymeter, 18000)
{
    sequencerBench(state, true);
}

BENCH(sequencer_direction, 18000)
{
    sequencerBench(state, true, false, -1, Conditions::Off, 0, false, false, Groove::Off, true);
}

BENCH(sequencer_generate, 18000)
{
    sequencerBench(state, true, false, model::kGenCellRandom);
}

BENCH(sequencer_generate_main, 18000)
{
    sequencerBench(state, false, false, model::kGenCellRandom);
}

BENCH(sequencer_generate_euclid, 18000)
{
    sequencerBench(state, false, false, model::kGenCellEuclid);
}

BENCH(sequencer_generate_groove, 18000)
{
    sequencerBench(state, true, false, 1, Conditions::Off, 0, false, false, Groove::Ghost);
}

BENCH(sequencer_generate_kit, 18000)
{
    sequencerBench(state, false, false, model::kGenCellEuclid, Conditions::Off, 0, false, false, Groove::Kit);
}

BENCH(sequencer_drum_machine, 18000)
{
    drumMachineBench(state, 0);
}

BENCH(sequencer_drum_machine_one, 18000)
{
    drumMachineBench(state, 1);
}

BENCH(sequencer_drum_machine_stopped, 6000)
{
    drumMachineBench(state, 1, false);
}

BENCH(sequencer_drum_machine_all, 180000)
{
    drumMachineBench(state, base::kTracks);
}

BENCH(sequencer_generate_peers, 18000)
{
    sequencerBench(state, false, false, model::kGenCellRandom, Conditions::Off, 0, false, false, Groove::Peers);
}

BENCH(sequencer_shift_one, 18000)
{
    sequencerBench(state, false, false, model::kGenCellEuclid, Conditions::Off, 1);
}

BENCH(sequencer_shift_all, 18000)
{
    sequencerBench(state, false, false, model::kGenCellEuclid, Conditions::Off, base::kTracks);
}

BENCH(sequencer_conditions, 18000)
{
    sequencerBench(state, true, false, -1, Conditions::Pattern);
}

BENCH(sequencer_frozen_passes, 18000)
{
    sequencerBench(state, true, false, -1, Conditions::Frozen);
}

BENCH(sequencer_printed_generator, 18000)
{
    sequencerBench(state, false, false, model::kGenCellEuclid, Conditions::Frozen);
}

BENCH(sequencer_step_lfo, 12000)
{
    sequencerBench(state, true, false, -1, Conditions::Off, 0, true);
}

BENCH(step_lfo_idle, 2500)
{
    stepDecisionBench(state, false);
}

BENCH(step_lfo_active, 10000)
{
    stepDecisionBench(state, true);
}

BENCH(engine_mod_envelopes, 18000)
{
    auto stage = std::make_unique<engine::mod::LfoStage>();
    stage->prepare(base::kEngineRate);
    engine::mod::ModMatrix matrix;
    engine::mod::LfoParams p;
    p.envelopeDestination = ParamId::Fx1P1;
    p.envelopeDepth = 31;
    p.envelopeAttack = 1;
    p.envelopeHold = 1;
    std::array<engine::notes::NoteEvent, base::kTracks> hits {};
    for (int t = 0; t < base::kTracks; ++t)
    {
        stage->setParams(0, t, p);
        hits[t].track = static_cast<std::uint8_t>(t);
    }
    engine::BlockContext context {};
    context.bpm = 120.0;
    state.run([&] {
        const bool trigger = (context.blockIndex++ % 32) == 0;
        stage->process(context, 0, {hits.data(), trigger ? hits.size() : 0}, matrix);
        bench::doNotOptimize(matrix.value(0, ParamId::Fx1P1).offset01);
    });
}

BENCH(sequencer_live_quant_midi, 2500)
{
    using namespace engine::notes;
    auto router = std::make_unique<NoteRouter>();
    router->prepare();
    engine::seq::LiveQuant quant;
    quant.set(true, 3);
    engine::BlockContext ctx {};
    ctx.playing = true;
    ctx.ppqStart = 0.1;
    ctx.ppqEnd = 0.103;
    NoteEvent key;
    key.source = NoteSource::Midi;
    key.velocity = 100;
    for (int i = 0; i < NoteRouter::kMaxLiveEvents; ++i)
    {
        key.key = static_cast<std::uint8_t>(36 + i);
        router->push(key);
    }
    state.run([&] {
        bench::clobberMemory();
        quant.takePresses(ctx, *router);
        bench::doNotOptimize(router->pending());
    });
}

// Defer a short tap, then leave one router slot at its line. Time the handoff when only the attack fits.
BENCH(sequencer_live_quant_full, 10000)
{
    auto router = std::make_unique<engine::notes::NoteRouter>();
    router->prepare();
    engine::seq::LiveQuant quant;
    quant.set(true, 3);
    engine::BlockContext ctx {};
    ctx.playing = true;
    ctx.frames = N;
    ctx.ppqStart = 0.1;
    ctx.ppqEnd = 0.103;
    auto line = ctx;
    line.ppqStart = 0.249;
    line.ppqEnd = 0.252;
    engine::notes::NoteEvent other;
    other.kind = engine::notes::NoteKind::Off;
    other.source = engine::notes::NoteSource::Sequencer;
    other.track = 1;
    state.runAfter(
        [&] {
            router->process();
            quant.collect(ctx, *router); // clear any release deferred by the preceding iteration
            router->process();
            engine::notes::LiveNote pad;
            pad.pad = 0;
            pad.velocity = 100;
            router->pushLive(pad);
            pad.velocity = 0;
            router->pushLive(pad);
            quant.takePresses(ctx, *router);
            quant.collect(ctx, *router);
            for (int i = 1; i < engine::notes::NoteRouter::kMaxEvents; ++i)
            {
                other.noteId = router->newNoteId();
                router->push(other);
            }
        },
        [&] {
            quant.collect(line, *router);
            bench::doNotOptimize(quant.waiting());
        });
}

BENCH(sequencer_gate_offs, 10000)
{
    auto router = std::make_unique<engine::notes::NoteRouter>();
    router->prepare();
    engine::notes::NoteEvent step;
    step.source = engine::notes::NoteSource::Sequencer;
    step.kind = engine::notes::NoteKind::Off;
    for (int t = 0; t < base::kTracks; ++t)
        router->setTrackParam(0, t, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Midi));
    state.run([&] {
        for (int t = 0; t < base::kTracks; ++t)
        {
            step.track = static_cast<std::uint8_t>(t);
            step.noteId = router->newNoteId();
            router->push(step);
        }
        router->process();
        bench::doNotOptimize(router->blockEvents().size());
    });
}

BENCH(midi_sample_gate_full, 10000)
{
    using namespace engine::notes;
    auto router = std::make_unique<NoteRouter>();
    router->prepare();
    router->setTrackParam(0, 0, TrackField::TriggerMode, static_cast<float>(model::TriggerMode::Gate));
    for (int key = 0; key < NoteRouter::kMaxHeldMidi; ++key)
    {
        if (key == NoteRouter::kMaxLiveEvents)
            router->process();
        router->pushMidi(1, 0, static_cast<std::uint8_t>(key), 1, 0, 100, 0);
    }
    state.runAfter([&] { router->process(); }, [&] {
        for (int i = 0; i < base::kTracks; ++i)
            bench::doNotOptimize(router->pushMidi(0, i, static_cast<std::uint8_t>(48 + i), 0, 0, 100, i));
    });
}

BENCH(midi_plugin_key_off, 10000)
{
    using namespace engine::notes;
    auto router = std::make_unique<NoteRouter>();
    router->prepare();
    router->setTrackParam(0, 0, TrackField::Type, static_cast<float>(model::TrackType::Plugin));
    for (int i = 0; i < NoteRouter::kMaxHeldMidi - 1; ++i)
    {
        if (i == NoteRouter::kMaxLiveEvents)
            router->process();
        router->pushMidi(0, 0, 60, 0, 0, 100, 0);
    }
    state.runAfter([&] {
        router->process();
        router->pushMidi(0, 0, 60, 0, 0, 100, 0);
    }, [&] {
        router->midiOff(0, 60, 0, 0);
        bench::doNotOptimize(router->pending());
    });
}

BENCH(sequencer_gate_retime, 60000)
{
    model::Pattern pattern;
    pattern.length = base::kStepsPerPattern;
    for (int t = 0; t < base::kTracks; ++t)
        for (int s = 0; s < pattern.length; s += 4)
            pattern.cells[t][s].trig = model::Trig::Full;
    const auto* data = engine::seq::buildPattern(pattern);
    auto sequencer = std::make_unique<engine::seq::Sequencer>();
    auto router = std::make_unique<engine::notes::NoteRouter>();
    sequencer->prepare(base::kEngineRate);
    sequencer->install(0, 0, data);
    router->prepare();
    for (int t = 0; t < base::kTracks; ++t)
    {
        router->setTrackParam(0, t, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Plugin));
        sequencer->setGateSteps(0, t, 64.0f); // 16 notes held on each track
    }
    engine::BlockContext ctx {};
    ctx.playing = ctx.startedThisBlock = true;
    ctx.frames = N;
    engine::BlockBuffers::Timing timing {};
    constexpr double pass = base::kStepsPerPattern * model::musictime::kQuartersPerStep;
    double nextPpq = 0.0;
    const auto block = [&] {
        ctx.bpm = (++ctx.blockIndex & 1) != 0 ? 160.0 : 160.1; // as a followed clock steers it
        ctx.ppqStart = nextPpq;
        ctx.ppqEnd = nextPpq += ctx.bpm * N / (60.0 * base::kEngineRate);
        if (ctx.ppqStart >= timing.patternStartPpq + pass)
            timing.patternStartPpq += pass;
        sequencer->collect(ctx, timing, *router);
        router->process();
        ctx.startedThisBlock = false;
    };
    while (nextPpq < 20.0) // every track holds its 16 notes
        block();
    state.run([&] {
        block();
        bench::doNotOptimize(router->blockEvents().size());
    });
    engine::seq::destroyPattern(data);
}

BENCH(sequencer_gate_restart, 60000)
{
    auto seq = std::make_unique<engine::seq::Sequencer>();
    auto router = std::make_unique<engine::notes::NoteRouter>();
    router->prepare();
    engine::BlockBuffers::Timing timing {};
    engine::BlockContext play {};
    play.frames = N;
    play.bpm = 120.0;
    play.ppqEnd = play.bpm * N / (60.0 * base::kEngineRate);
    play.startedThisBlock = play.playing = true;
    state.runAfter(
        [&] {
            router->process();
            seq->prepare(base::kEngineRate);
            constexpr auto end = static_cast<std::int64_t>(base::kEngineRate);
            for (int i = 0; i < engine::seq::Sequencer::kMaxPendingOffs; ++i)
                seq->scheduleOff(i % base::kTracks, router->newNoteId(), end, *router);
            seq->collect({}, timing, *router); // STOP can release 64 of the 256 notes
            router->process();
        },
        [&] {
            seq->collect(play, timing, *router);
            bench::doNotOptimize(router->pending());
        });
}

BENCH(engine_lfo_sparse_routes, 12000)
{
    auto stage = std::make_unique<engine::mod::LfoStage>();
    stage->prepare(base::kEngineRate);
    engine::mod::ModMatrix matrix;
    engine::mod::LfoParams p;
    p.destination = params::ParamId::TrackPan;
    stage->setParams(0, 0, p);
    engine::BlockContext context {};
    context.bpm = 120.0;
    stage->process(context, 0, {}, matrix);
    state.run([&] {
        stage->process(context, 0, {}, matrix);
        bench::doNotOptimize(stage->amount(0));
    });
}

BENCH(note_touch_audition, 18000)
{
    using namespace engine::notes;
    auto router = std::make_unique<NoteRouter>();
    router->prepare();
    router->setTrackParam(0, 0, TrackField::Type, static_cast<float>(TrackType::Plugin));
    const LiveNote on {.velocity = 100, .key = 64, .port = LiveNote::kAuditionPort, .auditionScene = 0};
    auto off = on;
    off.velocity = 0;
    base::rt::ScopedRealtimeThread rt;
    state.run([&] {
        router->pushLive(on);
        router->pushLive(off);
        router->process();
        bench::doNotOptimize(router->blockEvents().size());
    });
}

BENCH(plugin_scale_roll, 18000)
{
    using namespace engine::notes;
    auto router = std::make_unique<NoteRouter>();
    router->prepare();
    router->setTrackParam(0, 0, TrackField::Type, static_cast<float>(TrackType::Plugin));
    router->setPadMode(PadMode::Scale);
    engine::mod::Ribbon ribbon;
    ribbon.prepare(base::kEngineRate);
    ribbon.setMode(engine::mod::RibbonMode::Repeat);
    ribbon.setRepeatZones(engine::mod::Ribbon::RepeatZones::Eight);
    ribbon.onStrip(model::ribbon::kPositions - 1, true);
    for (int pad = 0; pad < base::kPads; ++pad)
        router->pushLive(LiveNote {.pad = static_cast<std::int8_t>(pad), .velocity = 100});
    engine::BlockContext ctx;
    ctx.playing = true;
    ctx.bpm = 300.0;
    const double span = ctx.bpm * ctx.frames / (60.0 * ctx.sampleRate);
    base::rt::ScopedRealtimeThread rt;
    state.run([&] {
        ctx.ppqStart = ctx.ppqEnd;
        ctx.ppqEnd += span;
        ribbon.quantizePadHits(ctx, *router);
        ribbon.collect(ctx, *router, router->pendingEvents());
        router->process();
        ribbon.observe(router->blockEvents(), router->padState());
        bench::doNotOptimize(router->hits(0));
    });
}

BENCH(engine_midi_scale_lamps, 18000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    e->router().setTrackParam(0, 0, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Midi));
    e->router().setPadMode(engine::notes::PadMode::Scale);
    e->midi().setUnitOutPorts(0);
    engine::midi_rt::TxTrack chord;
    chord.notes = {60, 4, 7, 11};
    e->midi().setTrack(0, 0, chord);
    engine::notes::NoteEvent step;
    step.velocity = 100;
    step.source = engine::notes::NoteSource::Sequencer;
    Io io;
    state.run([&] {
        e->router().push(step);
        e->process(io.io);
        bench::doNotOptimize(e->midi().scalePadHits().blocks[0]);
    });
}

BENCH(engine_sample_scale_lamps, 24000)
{
    const std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> sample(stereoSine());
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    dsp::retain(sample.get()); // the engine owns the slot reference
    e->setSample(0, 0, sample.get());
    e->router().setPadMode(engine::notes::PadMode::Scale);
    engine::notes::NoteEvent step;
    step.velocity = 100;
    step.semitones = 4;
    step.source = engine::notes::NoteSource::Sequencer;
    Io io;
    state.run([&] {
        e->router().push(step);
        e->process(io.io);
        bench::doNotOptimize(e->midi().scalePadHits().blocks[4]);
    });
}

// Four blocks at the per-voice budget. A late retrigger leaves three frames of
// the 2 ms tail here, two blocks with the remaining fade and one without a tail.
BENCH(sample_retrigger_tail, 24000)
{
    const std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> sample(stereoSine16());
    auto sources = std::make_unique<engine::sources::SourceBank>();
    sources->prepare(base::kEngineRate, N);
    auto& track = sources->sample(0);
    track.setSample(sample.get());
    std::array<float, N> l {}, r {};
    base::rt::ScopedRealtimeThread rt;
    track.push({.velocity = 127});
    track.render(l.data(), r.data());
    state.run([&] {
        track.push({.velocity = 127, .frame = N - 3});
        for (int block = 0; block < 4; ++block)
        {
            track.render(l.data(), r.data());
            bench::doNotOptimize(l[0] + r[N - 1]);
        }
    });
}

BENCH(engine_16_voices, 111000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    auto* buf = stereoSine();
    Io io;
    {
        engine::bridge::EngineBridge b(*e);
        voices(*e, b, buf, 1, io);
        state.run([&] {
            e->process(io.io);
            bench::doNotOptimize(io.bufs[0][3]);
        });
    }
    e.reset();
    dsp::freeSampleBuffer(buf);
}

// All voices retrigger on every block. Include the onset and envelope work in 2000 mode.
static void sampleRegionRetriggers(bench::State& state, bool modulate)
{
    const std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> sample(stereoSine());
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    Io io;
    engine::bridge::EngineBridge b(*e);
    b.setParam(ParamId::ProjectMode2000, base::Scope::project(), 1.0f);
    engine::mod::LfoParams lfo;
    lfo.shape = model::LfoShape::Square;
    lfo.destination = modulate ? ParamId::PlaybackStart : engine::mod::kNoDest;
    lfo.depth = 21;
    lfo.destination2 = modulate ? ParamId::PlaybackLength : engine::mod::kNoDest;
    lfo.depth2 = -16;
    for (int t = 0; t < base::kTracks; ++t)
    {
        b.installSample(0, t, sample.get());
        e->lfos().setParams(0, t, lfo);
    }
    e->process(io.io);
    state.run([&] {
        postPads(b);
        e->process(io.io);
        bench::doNotOptimize(io.bufs[0][3]);
    });
}

BENCH(engine_16_sample_region_reference, 220000) { sampleRegionRetriggers(state, false); }
BENCH(engine_16_sample_region_lfo, 220000) { sampleRegionRetriggers(state, true); }

// 2000 MODE: engine_16_voices with every pitched voice reading by linear interpolation instead of Hermite.
// The budget is engine_16_voices', until the unit measures this one.
BENCH(engine_16_voices_2000, 111000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    auto* buf = stereoSine();
    Io io;
    {
        engine::bridge::EngineBridge b(*e);
        b.setParam(ParamId::ProjectMode2000, base::Scope::project(), 1.0f); // before the notes start
        voices(*e, b, buf, 1, io);
        state.run([&] {
            e->process(io.io);
            bench::doNotOptimize(io.bufs[0][3]);
        });
    }
    e.reset();
    dsp::freeSampleBuffer(buf);
}

// All sixteen dry taps and IN 1-2. Use the same workload and budget as engine_16_voices.
static void benchCue(bench::State& state, bool switchInput)
{
    const std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> sample(stereoSine());
    auto e = std::make_unique<Engine>();
    engine::EngineConfig config;
    config.topology.outputs |= engine::bit(engine::OutPort::Phones);
    e->prepare(config);
    engine::bridge::EngineBridge bridge(*e);
    Io io;
    std::fill(io.inL.begin(), io.inL.end(), 0.125f);
    std::fill(io.inR.begin(), io.inR.end(), -0.0625f);
    e->setCueSelection({0xffff, base::CueInput::Stereo});
    voices(*e, bridge, sample.get(), 1, io);
    constexpr base::CueInput inputs[] = {base::CueInput::In1, base::CueInput::In2, base::CueInput::Stereo};
    std::size_t next = 0;
    state.run([&] {
        if (switchInput)
        {
            e->setCueSelection({0xffff, inputs[next]});
            next = (next + 1) % std::size(inputs);
        }
        e->process(io.io);
        bench::doNotOptimize(io.bufs[2 * static_cast<int>(engine::OutPort::Phones)][3]);
    });
}

BENCH(engine_16_voices_cue, 111000) { benchCue(state, false); }
BENCH(engine_16_voices_cue_switch, 111000) { benchCue(state, true); }

// The budget is engine_16_voices', until the unit measures this one.
BENCH(engine_16_voices_feed, 111000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    auto* buf = stereoSine();
    Io io;
    {
        engine::bridge::EngineBridge b(*e);
        voices(*e, b, buf, 1, io);
        // Asked for here, as a plug-in on every track would: the engine's own buffers, which it shows read-only.
        auto& feed = const_cast<base::TrackFeed&>(e->buffers().trackFeed);
        state.run([&] {
            for (int t = 0; t < base::kTracks; ++t)
                feed.want(t);
            e->process(io.io);
            bench::doNotOptimize(feed);
            bench::doNotOptimize(io.bufs[0][3]);
        });
    }
    e.reset();
    dsp::freeSampleBuffer(buf);
}

BENCH(engine_16_voices_stock, 350000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    auto* buf = stereoSine();
    Io io;
    {
        engine::bridge::EngineBridge b(*e);
        b.setParam(ParamId::ProjectStockPlayback, base::Scope::project(), 1.0f);
        voices(*e, b, buf, 0, io, -9.0f);
        state.run([&] {
            e->process(io.io);
            bench::doNotOptimize(io.bufs[0][3]);
        });
    }
    e.reset();
    dsp::freeSampleBuffer(buf);
}

// Separate samples and rates exercise every reader even when the voices start together.
// Use the same 16-voice budgets as the layered cases above.
enum class PlaybackMode { Drift, DriftPitch, Stock, Mpc };

using HelperSplit = engine::mix::TrackSlots::HelperSplit;

// Start and join the device helper outside the timed section. An empty split keeps the one-thread reference.
class PlaybackHelper
{
public:
    PlaybackHelper(Engine& engine, std::optional<HelperSplit> split) : engine_(engine)
    {
        if (split)
        {
            worker_ = std::thread([this] { fork_.workerLoop(); });
            while (! fork_.hasWorker())
                std::this_thread::yield();
            engine_.setForkJoin(&fork_, *split);
        }
    }

    ~PlaybackHelper()
    {
        if (worker_.joinable())
        {
            engine_.setForkJoin(nullptr);
            fork_.stop();
            worker_.join();
        }
    }

private:
    Engine& engine_;
    engine::parallel::ForkJoin fork_;
    std::thread worker_;
};

static void mixedVoices(bench::State& state, PlaybackMode mode, bool packed,
                        std::optional<HelperSplit> split = std::nullopt)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    std::array<dsp::SampleBuffer*, base::kTracks> samples {};
    Io io;
    {
        PlaybackHelper helper(*e, split);
        engine::bridge::EngineBridge b(*e);
        const bool stock = mode == PlaybackMode::Stock;
        if (stock || mode == PlaybackMode::Mpc)
            b.setParam(stock ? ParamId::ProjectStockPlayback : ParamId::ProjectMode2000, base::Scope::project(), 1.0f);
        for (int t = 0; t < base::kTracks; ++t)
        {
            const auto index = static_cast<std::size_t>(t);
            const float offset = static_cast<float>(t);
            samples[index] = packed ? stereoSine16() : stereoSine(0.031f + offset * 0.0054f);
            b.installSample(0, t, samples[index], false, 96.0f + offset * 4.0f);
            b.setParam(ParamId::PlaybackLoop, trackScope(t), 1.0f);
            b.setParam(ParamId::PlaybackPitch, trackScope(t), -13.7f + offset * 0.82f);
            const bool off = stock || mode == PlaybackMode::DriftPitch;
            b.setParam(ParamId::PlaybackStretch, trackScope(t), off ? 0.0f : 1.0f);
        }
        b.setParam(ParamId::ProjectTempo, base::Scope::project(), 100.0f);
        b.transport(engine::TransportCmd::Play);
        e->process(io.io);
        postPads(b);
        for (int i = 0; i < 64; ++i)
            e->process(io.io);
        state.run([&] {
            e->process(io.io);
            bench::doNotOptimize(io.bufs[0][3]);
        });
    }
    e.reset();
    for (auto* sample : samples)
        dsp::freeSampleBuffer(sample);
}

BENCH(engine_16_voices_drift_mixed, 111000)
{
    mixedVoices(state, PlaybackMode::Drift, false);
}

BENCH(engine_16_voices_drift_mixed_int16, 111000)
{
    mixedVoices(state, PlaybackMode::Drift, true);
}

BENCH(engine_16_voices_drift_mixed_forkjoin, 111000)
{
    mixedVoices(state, PlaybackMode::Drift, false, HelperSplit::Alternating);
}

BENCH(engine_16_voices_drift_mixed_adaptive, 111000)
{
    mixedVoices(state, PlaybackMode::Drift, false, HelperSplit::Adaptive);
}

BENCH(engine_16_voices_drift_mixed_int16_forkjoin, 111000)
{
    mixedVoices(state, PlaybackMode::Drift, true, HelperSplit::Alternating);
}

BENCH(engine_16_voices_drift_mixed_int16_adaptive, 111000)
{
    mixedVoices(state, PlaybackMode::Drift, true, HelperSplit::Adaptive);
}

// OFF uses the pitch knob directly. Measure the same source set on one thread and with the device helper.
BENCH(engine_16_voices_drift_pitch_int16, 111000)
{
    mixedVoices(state, PlaybackMode::DriftPitch, true);
}

BENCH(engine_16_voices_drift_pitch_forkjoin, 111000)
{
    mixedVoices(state, PlaybackMode::DriftPitch, true, HelperSplit::Alternating);
}

BENCH(engine_16_voices_drift_pitch_adaptive, 111000)
{
    mixedVoices(state, PlaybackMode::DriftPitch, true, HelperSplit::Adaptive);
}

BENCH(engine_16_voices_2000_mixed, 111000)
{
    mixedVoices(state, PlaybackMode::Mpc, false);
}

BENCH(engine_16_voices_2000_mixed_int16, 111000)
{
    mixedVoices(state, PlaybackMode::Mpc, true);
}

BENCH(engine_16_voices_stock_mixed_int16, 350000)
{
    mixedVoices(state, PlaybackMode::Stock, true);
}

BENCH(engine_16_voices_stock_master_tempo, 350000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    auto* buf = stereoSine();
    Io io;
    {
        engine::bridge::EngineBridge b(*e);
        b.setParam(ParamId::ProjectStockPlayback, base::Scope::project(), 1.0f);
        voices(*e, b, buf, 2, io, -5.0f);
        state.run([&] {
            e->process(io.io);
            bench::doNotOptimize(io.bufs[0][3]);
        });
    }
    e.reset();
    dsp::freeSampleBuffer(buf);
}

static void networkTapBench(bench::State& state, bool buses)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    auto* buf = stereoSine();
    engine::TrackTap tap;
    tap.setPeriod(base::kBlockFrames);
    tap.activate(buses);
    tap.setPreFilter(buses);
    e->setTrackTap(&tap);
    Io io;
    {
        engine::bridge::EngineBridge b(*e);
        voices(*e, b, buf, 1, io);
        state.run([&] {
            e->process(io.io);
            bench::doNotOptimize(tap.consume([](const auto& block) {
                bench::doNotOptimize(block.samples);
            }));
        });
    }
    e.reset();
    dsp::freeSampleBuffer(buf);
}

BENCH(engine_16_voices_tap, 123000)
{
    networkTapBench(state, false);
}

// Keep the same callback budget when the worker requests all three stereo
// buses. PRE DSI also exercises the optional master snapshot.
BENCH(engine_16_voices_tap_buses, 123000)
{
    networkTapBench(state, true);
}

// A pattern playing 16 tracks of 16-bit samples: the sequencer's steps, the notes they start and the pitched reads
// out of integer samples. The budget is engine_16_voices', until the unit measures this one.
static void patternVoices(bench::State& state, std::optional<HelperSplit> split = std::nullopt)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    auto* buf = stereoSine16();
    Io io;
    {
        PlaybackHelper helper(*e, split);
        engine::bridge::EngineBridge b(*e);
        model::Pattern p;
        p.length = base::kStepsPerPattern;
        for (int t = 0; t < base::kTracks; ++t)
        {
            b.installSample(0, t, buf);
            b.setParam(ParamId::PlaybackPitch, trackScope(t), static_cast<float>(t - 8));
            for (int step = 0; step < p.length; ++step)
                if (step % base::kStepsPerBar == 0 || (step + t) % (2 + t % 3) == 0) // the downbeat, then every 2nd, 3rd or 4th step
                    p.cells[static_cast<std::size_t>(t)][static_cast<std::size_t>(step)].trig = model::Trig::Full;
        }
        b.installRaw(engine::bridge::InstallKind::Pattern, 0, 0, engine::seq::buildPattern(p),
                     &engine::seq::destroyPattern);
        b.setParam(ParamId::ProjectTempo, base::Scope::project(), 120.0f);
        b.transport(engine::TransportCmd::Play);
        // Start measuring just inside bar 5, after its downbeat has started all tracks.
        constexpr int kBar5Frames = static_cast<int>(base::kEngineRate * 8.0); // four bars at 120 BPM
        const int warmupBlocks = kBar5Frames / engine::kBlockFrames + 2;
        for (int i = 0; i < warmupBlocks; ++i)
            e->process(io.io);
        state.run([&] {
            e->process(io.io);
            bench::doNotOptimize(io.bufs[0][3]);
        });
    }
    e.reset();
    dsp::freeSampleBuffer(buf);
}

BENCH(engine_16_pattern_int16, 111000)
{
    patternVoices(state);
}

BENCH(engine_16_pattern_int16_forkjoin, 111000)
{
    patternVoices(state, HelperSplit::Alternating);
}

BENCH(engine_16_pattern_int16_adaptive, 111000)
{
    patternVoices(state, HelperSplit::Adaptive);
}

// The block of each beat, in which every track starts a note over its last one's tail. The medians of the pattern rows
// above hardly see such a block; the unit has to finish it in the same time. Always with the helper, as on the unit.
static void startingVoices(bench::State& state, PlaybackMode mode, bool newPitch)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    auto* buf = stereoSine16();
    Io io;
    {
        PlaybackHelper helper(*e, HelperSplit::Adaptive);
        engine::bridge::EngineBridge b(*e);
        if (mode == PlaybackMode::Stock || mode == PlaybackMode::Mpc)
            b.setParam(mode == PlaybackMode::Stock ? ParamId::ProjectStockPlayback : ParamId::ProjectMode2000,
                       base::Scope::project(), 1.0f);
        constexpr int kStepsPerBeat = 4;
        model::Pattern p;
        p.length = base::kStepsPerPattern;
        for (int t = 0; t < base::kTracks; ++t)
        {
            b.installSample(0, t, buf);
            b.setParam(ParamId::PlaybackPitch, trackScope(t), static_cast<float>(t - 8));
            for (int step = 0; step < p.length; step += kStepsPerBeat)
            {
                p.cells[static_cast<std::size_t>(t)][static_cast<std::size_t>(step)].trig = model::Trig::Full;
                if (newPitch)
                    p.setLock({static_cast<std::uint8_t>(step), static_cast<std::uint8_t>(t), model::LockSlot::Pitch,
                               static_cast<double>((5 * step + 3 * t) % 17 - 8)});
            }
        }
        b.installRaw(engine::bridge::InstallKind::Pattern, 0, 0, engine::seq::buildPattern(p),
                     &engine::seq::destroyPattern);
        b.setParam(ParamId::ProjectTempo, base::Scope::project(), 120.0f);
        b.transport(engine::TransportCmd::Play);
        constexpr long long kBeatFrames = static_cast<long long>(base::kEngineRate) / 2; // at 120 BPM
        long long block = 0, beat = 4; // the first bar warms up
        state.runAfter(
            [&] {
                for (; block < beat * kBeatFrames / engine::kBlockFrames; ++block)
                    e->process(io.io);
            },
            [&] {
                e->process(io.io);
                bench::doNotOptimize(io.bufs[0][3]);
                ++block;
                ++beat;
            });
    }
    e.reset();
    dsp::freeSampleBuffer(buf);
}

BENCH(engine_16_starts_drift, 111000)
{
    startingVoices(state, PlaybackMode::Drift, false);
}

BENCH(engine_16_starts_drift_new_pitch, 111000)
{
    startingVoices(state, PlaybackMode::Drift, true);
}

BENCH(engine_16_starts_2000, 111000)
{
    startingVoices(state, PlaybackMode::Mpc, false);
}

BENCH(engine_16_starts_2000_new_pitch, 111000)
{
    startingVoices(state, PlaybackMode::Mpc, true);
}

BENCH(engine_16_starts_stock, 350000)
{
    startingVoices(state, PlaybackMode::Stock, false);
}

BENCH(engine_16_starts_stock_new_pitch, 350000)
{
    startingVoices(state, PlaybackMode::Stock, true);
}

BENCH(engine_16_scratch, 175000)
{
    const std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> sample(stereoSine());
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    engine::bridge::EngineBridge bridge(*e);
    Io io;
    voices(*e, bridge, sample.get(), 0, io);
    e->ribbon().setMode(engine::mod::RibbonMode::Scratch);
    e->ribbon().setApplyTo(engine::mod::RibbonApplyTo::AllTracks);
    int phase = 0;
    state.run([&] {
        phase = (phase + 1) & 63;
        e->ribbon().onStrip(phase < 32 ? phase * 4 : (63 - phase) * 4, true);
        e->process(io.io);
        bench::doNotOptimize(io.bufs[0][3]);
    });
}

BENCH(engine_hard_stop_16, 200000)
{
    const std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> sample(stereoSine());
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig{});
    for (int t = 0; t < base::kTracks; ++t)
    {
        dsp::retain(sample.get()); // the engine owns each slot reference
        e->setSample(0, t, sample.get());
    }
    Io io;
    base::rt::ScopedRealtimeThread rt;
    state.run(
        [&]
        {
            e->preview().install(sample.get());
            e->transport().command({engine::TransportCmd::HardStop, 0.0});
            for (int t = 0; t < base::kTracks; ++t)
                e->router().push({.track = static_cast<std::uint8_t>(t), .velocity = 100});
            e->process(io.io);
            bench::doNotOptimize(io.bufs[0][3]);
        });
}

static void benchPostSend(bench::State& state, bool switchRoute)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    auto* buf = stereoSine();
    Io io;
    {
        using namespace engine::fxbank;
        engine::bridge::EngineBridge b(*e);
        e->setFxType(0, kSendSlot, ::fx::typeIndexOf(e->fx().types(::fx::SlotKind::Send), "compressor"));
        e->setFxType(0, kMasterSlot, ::fx::typeIndexOf(e->fx().types(::fx::SlotKind::Master), "compressor"));
        b.setParam(ParamId::ProjectSendIntoMaster, base::Scope::project(), 1.0f);
        for (int t = 0; t < base::kTracks; ++t)
        {
            b.setParam(ParamId::SendAmount, trackScope(t), 100.0f);
            b.setParam(ParamId::SendPostFader, trackScope(t), 1.0f);
            b.setParam(ParamId::TrackVolume, trackScope(t), 42.0f);
        }
        voices(*e, b, buf, 1, io);
        bool serial = true;
        state.run([&] {
            if (switchRoute)
            {
                serial = ! serial;
                e->mixer().setGlobal(engine::mix::GlobalParam::SendIntoMaster, serial ? 1.0f : 0.0f);
            }
            e->process(io.io);
            bench::doNotOptimize(io.bufs[0][3]);
        });
    }
    e.reset();
    dsp::freeSampleBuffer(buf);
}

BENCH(engine_16_voices_post_send, 145000) { benchPostSend(state, false); }

// Same workload and budget with the return moving continuously around a live master processor.
BENCH(engine_return_routing_fade, 145000) { benchPostSend(state, true); }

// XFADER (freesp16): engine_16_voices with the crossfader in the middle (every track's gain ramps) and HP A / HP B on.
BENCH(engine_16_voices_xfader, 131000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    using F = engine::mix::XfField;
    e->xfader().onField(F::Pos, 0.5f);
    e->xfader().onField(F::HpA, 40.0f);
    e->xfader().onField(F::HpB, 60.0f);
    auto* buf = stereoSine();
    Io io;
    {
        engine::bridge::EngineBridge b(*e);
        voices(*e, b, buf, 1, io);
        state.run([&] {
            e->process(io.io);
            bench::doNotOptimize(io.bufs[0][3]);
        });
    }
    e.reset();
    dsp::freeSampleBuffer(buf);
}

BENCH(engine_16_voices_usb_direct, 111000)
{
    auto renderEngine = std::make_unique<Engine>();
    renderEngine->prepare(engine::EngineConfig{});
    auto* sample = stereoSine();
    Io io;
    {
        engine::bridge::EngineBridge bridge(*renderEngine);
        for (int t = 0; t < base::kTracks; ++t)
            bridge.setParam(ParamId::TrackDirectOut, trackScope(t), static_cast<float>(1 + t % 4));
        voices(*renderEngine, bridge, sample, 1, io);
        state.run(
            [&]
            {
                renderEngine->process(io.io);
                bench::doNotOptimize(io.bufs[engine::kDirectFirst][3]);
            });
    }
    renderEngine.reset();
    dsp::freeSampleBuffer(sample);
}

// Assign a heavy instrument, a serial plug-in group and a smaller insert group under measured load.
BENCH(engine_plugin_homes, 3000)
{
    using Slots = engine::mix::TrackSlots;
    Slots::UnitCost units[] {{920}, {310, true}, {200}};
    state.run([&] {
        bench::doNotOptimize(units);
        const auto homes = Slots::chooseHomes(units, 3, 0, 0);
        bench::doNotOptimize(homes);
    });
}

BENCH(engine_16_voices_forkjoin, 111000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    engine::parallel::ForkJoin fj;
    std::thread helper([&] { fj.workerLoop(); });
    e->setForkJoin(&fj);
    auto* buf = stereoSine();
    Io io;
    {
        engine::bridge::EngineBridge b(*e);
        voices(*e, b, buf, 1, io);
        state.run([&] {
            e->process(io.io);
            bench::doNotOptimize(io.bufs[0][3]);
        });
        std::printf("BENCH engine_16_voices_forkjoin: forks=%llu sleeps=%llu\n",
                    static_cast<unsigned long long>(fj.forks()), static_cast<unsigned long long>(fj.sleeps()));
    }
    e->setForkJoin(nullptr);
    fj.stop();
    helper.join();
    e.reset();
    dsp::freeSampleBuffer(buf);
}

namespace
{
enum class StretchLoad { Sine, Retrigger, Chord, Packed, ManualTempo };

dsp::SampleBuffer* sustainedChord()
{
    // A one-second loop with whole cycles, so the seam needs no attack.
    auto* b = dsp::allocateSampleBuffer(44100, 2, 44100.0);
    for (int c = 0; c < 2; ++c)
    {
        float* x = dsp::writableChannel(b, c);
        for (int i = 0; i < 44100; ++i)
        {
            const float t = 6.283185307f * static_cast<float>(i) / 44100.0f;
            x[i] = 0.1f * (std::sin(110 * t) + std::sin(139 * t + static_cast<float>(c)) + std::sin(165 * t));
        }
    }
    return b;
}

void stretchVoices(bench::State& state, int mode, StretchLoad load = StretchLoad::Sine)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    const bool retrigger = load == StretchLoad::Retrigger;
    const bool packed = load == StretchLoad::Packed;
    dsp::SampleBuffer* buf;
    if (packed)
        buf = stereoSine16();
    else if (load == StretchLoad::Chord)
        buf = sustainedChord();
    else
        buf = stereoSine(retrigger ? 0.00784f : 0.031f);
    Io io;
    {
        engine::bridge::EngineBridge b(*e);
        if (load == StretchLoad::ManualTempo)
            for (int t = 0; t < base::kTracks; ++t)
                b.setParam(ParamId::PlaybackSourceBpm, trackScope(t), 120.0f);
        if (packed)
            voices(*e, b, buf, mode, io, 0.0f, 240.0f);
        else if (load == StretchLoad::Chord)
            voices(*e, b, buf, mode, io, 0.0f, 96.0f);
        else
            voices(*e, b, buf, mode, io);
        if (load != StretchLoad::Sine && load != StretchLoad::ManualTempo)
            state.disableBatching();
        unsigned block = 0;
        state.run([&] {
            if (retrigger && block++ % 32 == 0)
                postPads(b);
            e->process(io.io);
            bench::doNotOptimize(io.bufs[0][3]);
        });
    }
    e.reset();
    dsp::freeSampleBuffer(buf);
}
} // namespace

BENCH(engine_16_master_tempo, 400000) { stretchVoices(state, 2); }
BENCH(engine_16_master_tempo_source_bpm, 400000) { stretchVoices(state, 2, StretchLoad::ManualTempo); }
BENCH(engine_16_two_band, 400000) { stretchVoices(state, 5); }
BENCH(engine_16_retrigger_master_tempo, 400000) { stretchVoices(state, 2, StretchLoad::Retrigger); }
BENCH(engine_16_retrigger_two_band, 400000) { stretchVoices(state, 5, StretchLoad::Retrigger); }
BENCH(engine_16_packed_master_tempo, 400000) { stretchVoices(state, 2, StretchLoad::Packed); }
BENCH(engine_16_packed_two_band, 400000) { stretchVoices(state, 5, StretchLoad::Packed); }
BENCH(engine_16_chord_master_tempo, 400000) { stretchVoices(state, 2, StretchLoad::Chord); }
BENCH(engine_16_chord_two_band, 400000) { stretchVoices(state, 5, StretchLoad::Chord); }

BENCH(engine_16_resample_estimated_loop, 400000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    auto* buf = stereoSine();
    Io io;
    {
        engine::bridge::EngineBridge b(*e);
        for (int t = 0; t < base::kTracks; ++t)
            b.setParam(ParamId::PlaybackLoopStart, trackScope(t), 10000.0f);
        voices(*e, b, buf, 1, io, 0.0f, 120.0f, 0.0f);
        state.run([&] {
            e->process(io.io);
            bench::doNotOptimize(io.bufs[0][3]);
        });
    }
    e.reset();
    dsp::freeSampleBuffer(buf);
}

// The same at time ratio 1, pitch 0 (project tempo = sample tempo): WSOLA skips its search.
BENCH(engine_16_master_tempo_unity, 400000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    auto* buf = stereoSine();
    Io io;
    {
        engine::bridge::EngineBridge b(*e);
        voices(*e, b, buf, 2, io, 0.0f, 120.0f);
        state.run([&] {
            e->process(io.io);
            bench::doNotOptimize(io.bufs[0][3]);
        });
    }
    e.reset();
    dsp::freeSampleBuffer(buf);
}

BENCH(engine_dry_print, 27000) // empty engine + sparse sequencer
{
    ProbeInstrument instrument;
    auto project = model::newProject();
    auto& scene = project->scenes[0];
    scene.tracks[0].type = model::TrackType::Plugin;
    scene.patterns[0].length = 16;
    for (int step = 0; step < 16; step += 4)
        scene.patterns[0].cells[0][static_cast<std::size_t>(step)].trig = model::Trig::Full;
    auto e = std::make_unique<Engine>();
    e->prepareInstrumentPrint();
    engine::bridge::EngineBridge bridge(*e);
    using engine::bridge::InstallKind;
    bridge.install(InstallKind::Scene, 0, 0, engine::scene::buildSceneImage(*project, 0, e->fx(), 0));
    bridge.installRaw(InstallKind::Pattern, 0, 0, engine::seq::buildPattern(scene.patterns[0]), &engine::seq::destroyPattern);
    bridge.installRaw(InstallKind::Instrument, 0, 0, &instrument, [](const void*) noexcept {});
    e->processInstrumentBlock();
    bridge.transport(engine::TransportCmd::Play);
    state.run([&] {
        e->processInstrumentBlock();
        bench::doNotOptimize(instrument.last);
    });
}

BENCH(engine_16_frozen, 130000)
{
    // A pass of 16 steps at 120 BPM (2 s), as a freeze writes the track's WAV.
    constexpr int kPass = 88200, kSteps = 16;
    auto* buf = dsp::allocateSampleBuffer(kPass, 2, base::kEngineRate);
    for (int c = 0; c < 2; ++c)
    {
        float* x = dsp::writableChannel(buf, c);
        for (int i = 0; i < kPass; ++i)
            x[i] = 0.3f * std::sin(0.031f * static_cast<float>(i) + static_cast<float>(c));
    }
    auto project = model::newProject();
    auto& scene = project->scenes[0];
    scene.patterns[0].length = kSteps;
    model::FrozenLoop loop;
    loop.start[0] = 0;
    loop.length[0] = kPass;
    loop.tempo = 120.0;
    loop.phrases.push_back({"", 0, kPass});
    engine::seq::PrintRegions prints {};
    for (int t = 0; t < base::kTracks; ++t)
    {
        auto& track = scene.tracks[static_cast<std::size_t>(t)];
        track.type = model::TrackType::Plugin;
        track.plugin.id = "bench.instrument";
        track.plugin.frozen = loop;
        for (int i = 0; i < kSteps; ++i)
            scene.patterns[0].cells[static_cast<std::size_t>(t)][static_cast<std::size_t>(i)].trig = model::Trig::Full;
        prints[static_cast<std::size_t>(t)] = {0, kPass, 120.0f};
    }
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    Io io;
    {
        engine::bridge::EngineBridge b(*e);
        using engine::bridge::InstallKind;
        b.setParam(ParamId::ProjectTempo, base::Scope::project(), 120.0f);
        b.install(InstallKind::Scene, 0, 0, engine::scene::buildSceneImage(*project, 0, e->fx(), 0));
        b.installRaw(InstallKind::Pattern, 0, 0, engine::seq::buildPattern(scene.patterns[0], base::kStepsPerPattern, 0xFFFF, prints),
                     &engine::seq::destroyPattern);
        for (int t = 0; t < base::kTracks; ++t)
            b.installSample(0, t, buf);
        e->process(io.io);
        b.transport(engine::TransportCmd::Play);
        for (int i = 0; i < 1500; ++i) // past the first pass: the loop's own downbeat
            e->process(io.io);
        state.run([&] {
            e->process(io.io);
            bench::doNotOptimize(io.bufs[0][3]);
        });
    }
    e.reset();
    dsp::freeSampleBuffer(buf);
}

namespace
{
// TIME STRETCH GRAIN: the cloud renders up to 8 grains per voice through the voice's own reader.
void grainVoices(bench::State& state, bool dense)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    auto* buf = stereoSine();
    Io io;
    {
        engine::bridge::EngineBridge b(*e);
        if (dense)
            for (int t = 0; t < base::kTracks; ++t)
            {
                b.setParam(ParamId::PlaybackGrainSize, trackScope(t), 127.0f);
                b.setParam(ParamId::PlaybackGrainDensity, trackScope(t), 127.0f);
                b.setParam(ParamId::PlaybackGrainSpread, trackScope(t), 127.0f);
                b.setParam(ParamId::PlaybackGrainSpray, trackScope(t), 64.0f);
            }
        voices(*e, b, buf, 3, io);
        for (int i = 0; i < 400; ++i) // past the first grains' start: the cloud at its steady overlap
            e->process(io.io);
        state.run([&] {
            e->process(io.io);
            bench::doNotOptimize(io.bufs[0][3]);
        });
    }
    e.reset();
    dsp::freeSampleBuffer(buf);
}
} // namespace

BENCH(engine_16_grain, 400000)
{
    grainVoices(state, false);
}

BENCH(engine_16_grain_dense, 600000)
{
    grainVoices(state, true);
}

namespace
{
// TIME STRETCH WAVE: each voice renders one oscillator (two with DETUNE) from a table built here, off the clock.
void waveVoices(bench::State& state, bool busy)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    auto* buf = stereoSine();
    std::shared_ptr<const engine::voice::wave::WaveTable> table =
        engine::voice::wave::build(buf, 0, buf->frames, 0); // AUTO: 21 frames of 2048
    Io io;
    {
        engine::bridge::EngineBridge b(*e);
        for (int t = 0; t < base::kTracks; ++t)
        {
            b.install(engine::bridge::InstallKind::WaveTable, 0, t,
                      std::make_unique<engine::voice::wave::WaveTableRef>(engine::voice::wave::WaveTableRef {table}));
            if (busy)
            {
                b.setParam(ParamId::PlaybackWavePosition, trackScope(t), 30.0f);
                b.setParam(ParamId::PlaybackWaveScan, trackScope(t), 40.0f);
                b.setParam(ParamId::PlaybackWaveMorph, trackScope(t), 127.0f);
                b.setParam(ParamId::PlaybackWaveDetune, trackScope(t), 127.0f);
                b.setParam(ParamId::PlaybackWaveTone, trackScope(t), 64.0f);
            }
        }
        voices(*e, b, buf, 4, io);
        float peak = 0.0f;
        for (int i = 0; i < 100; ++i)
        {
            e->process(io.io);
            for (const float v : io.bufs[0])
                peak = std::max(peak, std::fabs(v));
        }
        int playing = 0; // the voices really play a table (a WAVE note without one is silent and cheap)
        for (int t = 0; t < base::kTracks; ++t)
            playing += e->waveTable(0, t) == table.get() ? 1 : 0;
        std::printf("BENCH %s: tables=%d main_peak=%.3f\n", busy ? "engine_16_wave_busy" : "engine_16_wave", playing,
                    static_cast<double>(peak));
        state.run([&] {
            e->process(io.io);
            bench::doNotOptimize(io.bufs[0][3]);
        });
    }
    e.reset();
    table.reset();
    dsp::freeSampleBuffer(buf);
}
} // namespace

BENCH(engine_16_wave, 400000)
{
    waveVoices(state, false);
}

BENCH(engine_16_wave_busy, 600000)
{
    waveVoices(state, true);
}

// Settled pre- and post-fader sends with the engine's peak-only meters.
BENCH(mixer_unity_sends, 50000)
{
    constexpr int count = base::kTracks;
    auto mixer = std::make_unique<engine::mix::Mixer>();
    auto buffers = std::make_unique<engine::BlockBuffers>();
    for (int t = 0; t < count; ++t)
    {
        engine::mix::StripParams strip;
        strip.send = static_cast<std::uint8_t>(80 + t);
        strip.sendPostFader = (t & 1) != 0;
        mixer->setStrip(0, t, strip, 0);
        auto& input = buffers->track[static_cast<std::size_t>(t)];
        for (int i = 0; i < base::kBlockFrames; ++i)
        {
            input.l[i] = static_cast<float>(i + t) * 0.001f;
            input.r[i] = -input.l[i];
        }
    }
    buffers->activeTracks = (1u << count) - 1u;
    mixer->prepare(base::kEngineRate, base::kBlockFrames, engine::mix::MeterDetail::Peaks);
    const engine::mix::Hooks hooks {};
    state.run([&] {
        mixer->processTracks(*buffers, hooks);
        bench::doNotOptimize(buffers->sendBus.l[3]);
        bench::doNotOptimize(mixer->meters().peak[0][1]);
    });
}

BENCH(mixer_strip_edits, 15000)
{
    using engine::mix::Mixer;
    auto mixer = std::make_unique<Mixer>();
    mixer->prepare(base::kEngineRate, N);
    for (int t = 0; t < base::kTracks; ++t)
    {
        mixer->setModulation(t, Mixer::StripMod::Pan, 12.0f, true, -8.0f);
        mixer->setModulation(t, Mixer::StripMod::Send, 3.0f);
    }
    int v = 0;
    state.run([&] {
        v = (v + 1) & 127;
        for (int t = 0; t < base::kTracks; ++t)
        {
            auto p = mixer->strip(0, t);
            p.volume = static_cast<std::uint8_t>((v + t) & 127);
            mixer->setStrip(0, t, p, 0);
        }
        bench::doNotOptimize(mixer->audibleMask());
    });
}

BENCH(mixer_partial_ramps, 15000)
{
    namespace k = engine::mix::kernels;
    k::Ramp4 r {};
    r.cur[k::PanL] = r.target[k::PanL] = 1.0f;
    r.cur[k::PanR] = r.target[k::PanR] = 1.0f;
    r.cur[k::Fader] = 1.0f;
    r.step[k::Fader] = -engine::mix::GainRamp::kInv;
    r.end[k::Fader] = engine::mix::GainRamp::kLength - N;
    for (int i = 0; i < N; ++i)
        r.cur[k::Fader] += r.step[k::Fader];
    alignas(16) float gains[k::kLanes * N], acc[k::kLanes];
    state.run([&] {
        for (int t = 0; t < base::kTracks; ++t)
        {
            k::rampFill(r, gains, acc, N);
            bench::doNotOptimize(gains);
            bench::doNotOptimize(acc);
        }
    });
}

BENCH(bridge_drain_512, 60000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    engine::bridge::EngineBridge b(*e);
    Io io;
    int v = 0;
    state.run([&] {
        for (int i = 0; i < engine::bridge::EngineBridge::kMaxPerBlock; ++i)
            b.setParam(ParamId::TrackVolume, trackScope(i & (base::kTracks - 1)), static_cast<float>((v + i) & 127));
        ++v;
        e->process(io.io);
        bench::doNotOptimize(io.bufs[0][3]);
    });
}

BENCH(engine_afs_master_loop, 18000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    e->analogFilter().setConfig({.active = true, .track = -1});
    e->analogFilter().setDrive(600);
    Io io;
    std::vector<float> ret(N, 0.1f);
    std::array<const float*, 4> in {io.inL.data(), io.inR.data(), ret.data(), ret.data()};
    io.io.in = in.data();
    io.io.numIn = 4;
    for (int i = 0; i < 8; ++i) // past the switch's dip and the send's fade-in
        e->process(io.io);
    state.run([&] {
        e->process(io.io);
        bench::doNotOptimize(io.bufs[0][3]);
    });
}

BENCH(engine_master_meter, 40000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    e->masterMeter().setField(engine::mix::MasterMeterField::Active, 1.0f);
    Io io;
    state.run([&] {
        e->process(io.io);
        bench::doNotOptimize(io.bufs[0][3]);
    });
}

namespace
{
void meterBlock(bench::State& state, bool silent, bool image, bool mono = false)
{
    engine::mix::MasterMeter m;
    m.prepare(base::kEngineRate);
    m.setField(engine::mix::MasterMeterField::Active, 1.0f);
    m.setField(engine::mix::MasterMeterField::Image, image ? 1.0f : 0.0f);
    std::array<float, engine::kBlockFrames> l {}, r {};
    for (int i = 0; ! silent && i < engine::kBlockFrames; ++i)
    {
        l[static_cast<std::size_t>(i)] = 0.5f * std::sin(0.07f * static_cast<float>(i));
        r[static_cast<std::size_t>(i)] = 0.4f * std::sin(0.11f * static_cast<float>(i));
    }
    if (mono)
        r = l;
    state.run([&] {
        m.tap(engine::mix::MeterTap::PreFilter, l.data(), r.data(), engine::kBlockFrames);
        m.tap(engine::mix::MeterTap::PostFilter, l.data(), r.data(), engine::kBlockFrames);
        m.output(l.data(), r.data(), engine::kBlockFrames, true);
        if (image)
            for (engine::mix::StereoImage::Point p; m.image().points().pop(p);)
                bench::doNotOptimize(p.l);
        bench::clobberMemory();
    });
}
} // namespace

BENCH(master_meter_block, 25000) { meterBlock(state, false, false); }
BENCH(master_meter_mono, 25000) { meterBlock(state, false, false, true); }
BENCH(master_meter_silence, 25000) { meterBlock(state, true, false); }
BENCH(master_meter_image, 50000) { meterBlock(state, false, true); }

// Budget for the capture alone. The UI runs the trace and phase analysis on its own thread.
BENCH(scope_capture_block, 2500)
{
    auto scope = std::make_unique<engine::mix::SignalScope>();
    scope->prepare();
    scope->setField(engine::mix::ScopeField::Active, 1.0f);
    scope->setField(engine::mix::ScopeField::Second, static_cast<float>(engine::mix::MeterSource::ExtIn));
    std::array<float, engine::mix::ScopeChunk::kFrames> left, right;
    left.fill(0.25f);
    right.fill(0.125f);
    engine::mix::ScopeChunk chunk;
    state.run([&] {
        scope->process({left.data(), right.data()}, {right.data(), left.data()});
        if (scope->chunks().pop(chunk))
            bench::doNotOptimize(chunk.a.front());
    });
}

BENCH(engine_afs_crossfade, 23000)
{
    engine::EngineConfig config;
    config.topology.analogLoopLatencyFrames = 804;
    auto e = std::make_unique<Engine>();
    e->prepare(config);
    e->analogFilter().setDrive(600);
    Io io;
    const std::vector<float> ret(N, 0.1f);
    const std::array<const float*, 4> in {io.inL.data(), io.inR.data(), ret.data(), ret.data()};
    io.io.in = in.data();
    io.io.numIn = 4;
    int block = 0;
    bool active = false;
    state.run([&] {
        if (block++ % 32 == 0)
        {
            active = ! active;
            e->analogFilter().setConfig({.active = active, .track = -1});
        }
        e->process(io.io);
        bench::doNotOptimize(io.bufs[0][3]);
    });
}

// Six NRPN assignments on every track at one step, sent to DIN and USB.
BENCH(midi_controller_burst, 250000)
{
    using namespace engine::midi_rt;
    constexpr std::array<OutScheduler::Controller, 4> nrpn {{{99, 8}, {98, 6}, {6, 64}, {38, 2}}};
    auto hub = std::make_unique<MidiHub>();
    hub->setOutputMask(3);
    OutScheduler scheduler;
    scheduler.attach(hub.get());
    state.run([&] {
        scheduler.beginBlock(0);
        for (int ch = 0; ch < base::kTracks; ++ch)
            for (int port = 0; port < 2; ++port)
                for (int controller = 0; controller < base::kKnobs; ++controller)
                    scheduler.controllerGroup(port, ch, nrpn, 0);
        scheduler.endBlock();
        MidiOutEvent event;
        for (int port = 0; port < 2; ++port)
            while (hub->popOut(port, event))
                bench::doNotOptimize(event.bytes);
    });
}

// A same-scene pattern switch recalls 16 AS-1 patches over DIN and USB (112 channel messages per port).
BENCH(midi_pattern_program_recall, 150000)
{
    using namespace engine::midi_rt;
    std::array<engine::seq::PatternData, 2> patterns;
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    e->midi().hub().setOutputMask(3);
    e->midi().setUnitOutPorts(3);
    e->midi().setProgramPerPattern(true);
    for (int track = 0; track < base::kTracks; ++track)
    {
        e->router().setTrackParam(0, track, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::As1));
        patterns[0].midiPrograms[static_cast<std::size_t>(track)].program = 1;
        patterns[1].midiPrograms[static_cast<std::size_t>(track)].program = 2;
    }
    for (int pattern = 0; pattern < 2; ++pattern)
        e->sequencer().install(0, pattern, &patterns[static_cast<std::size_t>(pattern)]);
    Io io;
    int pattern = 1;
    state.run([&] {
        e->switcher().request(0, pattern);
        e->process(io.io);
        pattern ^= 1;
        MidiOutEvent event;
        for (int port = 0; port < 2; ++port)
            while (e->midi().hub().popOut(port, event))
                bench::doNotOptimize(event.bytes);
    });
}

// Mute latch (freesp16): the transport running on a 4-step pattern (a pass every 690 blocks), every track re-armed
// each block (mute / unmute in turn); the latch lands on the 16 mixer strips at each pass end. Over engine_empty: the
// running transport and the arm checks.
BENCH(engine_mute_latch, 16500)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    engine::bridge::EngineBridge b(*e);
    e->switcher().setPatternLength(0, 0, 4);
    b.transport(engine::TransportCmd::Play);
    Io io;
    e->process(io.io);
    std::uint16_t mute = 0xaaaau;
    state.run([&] {
        constexpr std::uint16_t all = 0xffffu;
        const auto unmute = static_cast<std::uint16_t>(mute ^ all);
        e->switcher().setMuteArm(all, mute, unmute);
        mute = unmute;
        e->process(io.io);
        engine::EngineEvent ev;
        while (e->events().pop(ev))
            bench::doNotOptimize(ev.value);
        bench::doNotOptimize(io.bufs[0][3]);
    });
}

// XY FX (freesp16): engine_empty with XY FX played (REVERB, a finger on the pad): one Master-slot reverb and the
// crossfade on the master bus (idle it is two peak scans, inside engine_empty).
BENCH(engine_xyfx_reverb, 37000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    using F = engine::fxbank::XyField;
    e->xyFx().onField(F::Effect, static_cast<float>(engine::fxbank::xyIndexOf("REVERB")));
    e->xyFx().onField(F::Touch, 1.0f);
    e->xyFx().onField(F::X, 0.7f);
    Io io;
    for (int i = 0; i < 8; ++i) // engaged and faded in
        e->process(io.io);
    state.run([&] {
        e->process(io.io);
        bench::doNotOptimize(io.bufs[0][3]);
    });
}

static void marbleThrow(bench::State& state, base::xy::Gravity gravity, int effect = 0, bool echo = false)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    using F = engine::fxbank::XyField;
    auto& xy = e->xyFx();
    xy.onField(F::Effect, static_cast<float>(effect));
    if (echo)
        xy.onField(F::Option, 1, effect * engine::fxbank::XyFx::kOptions + engine::fxbank::kSweepEchoOption);
    xy.onField(F::Marble, 1);
    xy.onField(F::Gravity, static_cast<float>(gravity));
    if (gravity != base::xy::Gravity::Zero)
        xy.onField(F::Hold, 1);
    xy.onField(F::Touch, 1);
    Io io;
    for (int i = 0; i < 8; ++i)
        e->process(io.io);
    xy.onField(F::Touch, 0);
    xy.onField(F::Throw, 2.7f);
    xy.onField(F::Throw, -1.8f, 1);
    if (effect != 0)
        for (int i = 0; i < 400; ++i) // time both generators after the delay line has wrapped
            e->process(io.io);
    state.run([&] {
        e->process(io.io);
        bench::doNotOptimize(io.bufs[0][3]);
    });
}

BENCH(engine_xyfx_marble, 25000) { marbleThrow(state, base::xy::Gravity::Off); }
BENCH(engine_xyfx_gravity, 25000) { marbleThrow(state, base::xy::Gravity::On); }
BENCH(engine_xyfx_zero, 25000) { marbleThrow(state, base::xy::Gravity::Zero); }
BENCH(engine_xyfx_zero_noise, 37000)
{
    marbleThrow(state, base::xy::Gravity::Zero, engine::fxbank::xyIndexOf("NOISE SWEEP"));
}
BENCH(engine_xyfx_zero_noise_echo, 37000)
{
    marbleThrow(state, base::xy::Gravity::Zero, engine::fxbank::xyIndexOf("NOISE SWEEP"), true);
}
BENCH(engine_xyfx_zero_synth, 50000)
{
    marbleThrow(state, base::xy::Gravity::Zero, engine::fxbank::xyIndexOf("SYNTH SWEEP"));
}
BENCH(engine_xyfx_zero_synth_echo, 50000)
{
    marbleThrow(state, base::xy::Gravity::Zero, engine::fxbank::xyIndexOf("SYNTH SWEEP"), true);
}

static void xyFilter(bench::State& state, bool sweep, bool steep)
{
    using F = engine::fxbank::XyField;
    engine::fxbank::XyFx xy;
    xy.build(fx::EffectRegistry::builtin());
    xy.prepare(base::kEngineRate, engine::kBlockFrames);
    fx::ProcessContext ctx {};
    ctx.sampleRate = base::kEngineRate;
    ctx.bpm = 120.0;
    xy.setContext(&ctx);
    xy.onField(F::Option, steep ? 1.0f : 0.0f, 1);
    xy.onField(F::Touch, 1);
    xy.onField(F::X, 0.566f);
    xy.onField(F::Y, 0.8f);
    std::array<float, engine::kBlockFrames> tone {};
    for (int i = 0; i < engine::kBlockFrames; ++i)
        tone[i] = 0.7f * std::sin(6.2831853f * static_cast<float>(i) / engine::kBlockFrames);
    int b = 0;
    state.run([&] {
        auto l = tone, r = tone;
        if (sweep)
        {
            const float t = static_cast<float>(std::abs(b - 64)) / 64.0f;
            xy.onField(F::X, 0.1f + 0.85f * t);
            xy.onField(F::Y, 1.0f - t);
            b = (b + 1) % 128;
        }
        xy.process(l.data(), r.data());
        bench::doNotOptimize(l[0]);
        bench::doNotOptimize(r[0]);
    });
}

BENCH(engine_xyfx_filter_hold, 19500) { xyFilter(state, false, false); }
BENCH(engine_xyfx_filter_sweep, 19500) { xyFilter(state, true, false); }
BENCH(engine_xyfx_filter_sweep24, 19500) { xyFilter(state, true, true); }

BENCH(engine_xyfx_limiter, 19500)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    auto& xy = e->xyFx();
    using F = engine::fxbank::XyField;
    fx::ProcessContext context {};
    context.sampleRate = 48000.0;
    context.bpm = 120.0;
    xy.setContext(&context);
    xy.onField(F::Touch, 1.0f);
    xy.onField(F::X, 1.0f);
    xy.onField(F::Y, 0.0f);
    float l[engine::kBlockFrames], r[engine::kBlockFrames];
    state.run([&] {
        std::fill_n(l, engine::kBlockFrames, 2.0f);
        std::fill_n(r, engine::kBlockFrames, 0.5f);
        xy.process(l, r);
        bench::doNotOptimize(l[0]);
    });
}

// The same effect through a routed output: includes the jack's level tap.
BENCH(engine_xyfx_reverb_individual_out, 42000)
{
    auto e = std::make_unique<Engine>();
    engine::EngineConfig config;
    config.topology.outputs |= engine::bit(engine::OutPort::Out34);
    e->prepare(config);
    using F = engine::fxbank::XyField;
    e->xyFx().onField(F::Output, 2.0f);
    e->xyFx().onField(F::Effect, static_cast<float>(engine::fxbank::xyIndexOf("REVERB")));
    Io io;
    e->process(io.io); // select OUT 3-4 before starting the gesture
    e->xyFx().onField(F::Touch, 1.0f);
    for (int i = 0; i < 8; ++i)
        e->process(io.io);
    state.run([&] {
        e->process(io.io);
        bench::doNotOptimize(io.bufs[2][3]);
    });
}

// XY FX's LOOPER (freesp16): engine_empty with the LOOPER played at 0.5× (the slowest read: interpolated, the wrap
// crossfade every quarter beat): the ring write and the loop read on the master bus.
BENCH(engine_xyfx_looper, 19500)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    using F = engine::fxbank::XyField;
    e->xyFx().onField(F::Effect, static_cast<float>(engine::fxbank::xyIndexOf("LOOPER")));
    e->xyFx().onField(F::X, 0.2f);
    e->xyFx().onField(F::Y, 0.8f);
    e->xyFx().onField(F::Touch, 1.0f);
    Io io;
    for (int i = 0; i < 8; ++i)
        e->process(io.io);
    state.run([&] {
        e->process(io.io);
        bench::doNotOptimize(io.bufs[0][3]);
    });
}

BENCH(aftertouch_follow_16, 6000)
{
    engine::mod::PressureFollow follow;
    follow.setAttackMs(20.0f);
    follow.setReleaseMs(200.0f);
    for (int i = 0; i < model::kRibbonItems; ++i)
        follow.setPlaceReleaseMs(i, i % 2 == 0 ? -1.0f : 50.0f * static_cast<float>(i));
    engine::mod::Ribbon ribbon;
    ribbon.prepare(base::kEngineRate);
    const std::array<ParamId, model::kRibbonItems> targets {ParamId::TrackPan,      ParamId::TrackVolume,
                                                            ParamId::PlaybackStart, ParamId::PlaybackLength,
                                                            ParamId::PlaybackPitch, ParamId::SendAmount,
                                                            ParamId::EnvAttack,     ParamId::EnvRelease};
    for (int i = 0; i < model::kRibbonItems; ++i)
        ribbon.setItem(model::kAftertouchMappings, i, {targets[static_cast<std::size_t>(i)], 0.0f, 1.0f});
    auto matrix = std::make_unique<engine::mod::ModMatrix>();
    matrix->prepare();
    std::array<std::uint8_t, base::kTracks> pressure {};
    int block = 0;
    state.run([&] {
        // Every track presses for 48 blocks and lifts for 16, offset per track, the pressure moving while held.
        for (int t = 0; t < base::kTracks; ++t)
        {
            const int phase = (block + 4 * t) & 63;
            pressure[static_cast<std::size_t>(t)] = phase < 48 ? static_cast<std::uint8_t>(40 + phase) : 0;
        }
        ++block;
        follow.process(pressure);
        ribbon.publishPadMappings(*matrix, follow.held(), 0xFFFF, follow.mappingTimes());
        bench::doNotOptimize(follow.dest()[5]);
    });
}

BENCH(engine_plugin_midi_chord, 35000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    e->router().setTrackParam(0, 0, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Plugin));
    Io io;
    state.run([&] {
        const double start = static_cast<double>(e->blocks() * N);
        for (std::uint8_t key = 60; key < 68; ++key)
        {
            engine::midi_rt::MidiInEvent msg;
            msg.size = 3;
            msg.bytes = {0x90, key, 100};
            e->midi().injectAt(msg, start);
            msg.bytes[0] = 0x80;
            e->midi().injectAt(msg, start + N / 2);
        }
        e->process(io.io);
        bench::doNotOptimize(e->router().blockEvents().size());
    });
}

BENCH(afs_transport_fade, 6000)
{
    engine::afs::ExternalLoop loop;
    loop.prepare();
    std::array<float, engine::kBlockFrames> l{}, r{}, ret{};
    unsigned block = 0;
    state.run(
        [&]
        {
            l.fill(0.125f);
            r.fill(0.25f);
            loop.setReturn(ret.data(), ret.data());
            loop.transportHealth((++block % 20) >= 2, 0);
            loop.process(l.data(), r.data());
            bench::doNotOptimize(l);
        });
}

// One shared XY path with the playing pattern's B tracks and the other strips left dry.
BENCH(engine_xyfx_16_voices_group, 145000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    auto* buf = stereoSine();
    Io io;
    {
        engine::bridge::EngineBridge bridge(*e);
        voices(*e, bridge, buf, 1, io);
        using F = engine::fxbank::XyField;
        e->xyFx().onField(F::Effect, static_cast<float>(engine::fxbank::xyIndexOf("PING-PONG")));
        e->xyFx().onField(F::Tracks, base::xy::kGroupB);
        e->xyFx().onField(F::Touch, 1.0f);
        state.run([&] {
            e->process(io.io);
            bench::doNotOptimize(io.bufs[0][3]);
        });
    }
    e.reset();
    dsp::freeSampleBuffer(buf);
}
