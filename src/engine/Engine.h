// The engine (plan §5.1): every stage of the block in its fixed order, behind a period adapter.
//
//   process(io)       the device callback (audio thread): any period 1…kMaxPeriod frames, cut into 64-frame engine
//                     blocks. Inputs are one block late (a block reads the 64 input frames the device delivered before
//                     it: the latency the sampler compensates, SMP-027); outputs have no extra latency when the period is
//                     a multiple of 64, otherwise the remainder of a block waits for the next callback.
//   processBlock()    one engine block, steps 1–14 (one function per step in Engine.cpp):
//      1 drain        the bridge's messages and swaps (drainHook; engine/bridge wires it)
//      2 inputs       BlockBuffers::inputs ← the previous device block; SamplingStage::input (limiter, meters,
//                     the monitored input)
//      3 MIDI in      midi_rt::MidiStage::processIn (Appendix A.3: notes, CCs, scene select, Start / Stop / SPP,
//                     the clock follower's ticks)
//      4 sync         the transport's correction hook (MIDI clock follower / PRO DJ LINK beat grid), run by step 5
//      5 transport    TransportStage; ChainPlayer / Arranger; ScenePatternSwitcher (PATTERN QUANTIZE)
//      6 producers    Ribbon REPEAT quantising pad presses, live sampling boundaries, Sequencer, PerfStage
//                     (ratchets), Ribbon REPEAT hits, live pads →
//                     NoteRouter::process (choke, mute, scale, transpose → the sources)
//      7 modulation   LFO, MotionPlayer, Ribbon contributions, the FX step locks, ModMatrix::applyBlock
//      8 MIDI out     midi_rt::MidiStage::processOut (Appendix A.4: MIDI / AS-1 tracks, bank / program, clock out)
//      9 tracks       FxSlotBank::beginBlock + hooks; TrackSlots (source → FX1 → FX2 → strip), fork-join
//     10 send         Mixer::processSend
//     11 master       the input monitor, the metronome click (aux), Mixer::processMaster
//     12 outputs      OutputRouterStage::process (MAIN, OUT 3-4/5-6/7-8, PHONES / cue)
//     13 taps         OutputRouterStage::output (trim, mute-all), SamplingStage::capture (ring)
//     14 publish      events (EngineEvent queue), feeds (later)
//
// Threads: the constructor, prepare() and the stage set-up on the message thread before the audio starts; process()
// on the audio thread; the fork-join helper (optional) runs ForkJoin::workerLoop() on its own thread.
#pragma once

#include "base/CueSelection.h"
#include "base/rt/CaptureHub.h"
#include "base/rt/SeqLock.h"
#include "base/rt/SpscQueue.h"
#include "engine/BlockBuffers.h"
#include "engine/BlockContext.h"
#include "engine/EngineEvent.h"
#include "engine/Topology.h"
#include "engine/afs/AnalogFilterSlot.h"
#include "engine/fx/FxPlugin.h"
#include "engine/fx/FxSlotBank.h"
#include "engine/fx/XyFx.h"
#include "engine/midi_rt/MidiStage.h"
#include "engine/mix/MasterMeter.h"
#include "engine/mix/Mixer.h"
#include "engine/mix/OutputRouterStage.h"
#include "engine/mix/PeakCarry.h"
#include "engine/mix/PeakHold.h"
#include "engine/mix/SignalScope.h"
#include "engine/mix/TrackLive.h"
#include "engine/mix/TrackSlot.h"
#include "engine/mix/Xfader.h"
#include "engine/mod/LfoStage.h"
#include "engine/mod/ModMatrix.h"
#include "engine/mod/MotionPlayer.h"
#include "engine/mod/PressureFollow.h"
#include "engine/mod/Ribbon.h"
#include "engine/notes/NoteRouter.h"
#include "engine/notes/TouchArp.h"
#include "engine/notes/mfx/MidiFxStage.h"
#include "engine/parallel/ForkJoin.h"
#include "engine/scene/SceneImage.h"
#include "engine/seq/Arranger.h"
#include "engine/seq/ChainPlayer.h"
#include "engine/seq/DrumMachine.h"
#include "engine/seq/FollowPlayer.h"
#include "engine/seq/LiveQuant.h"
#include "engine/seq/PerfStage.h"
#include "engine/seq/ScenePatternSwitcher.h"
#include "engine/seq/Sequencer.h"
#include "engine/sources/SourceBank.h"
#include "engine/taps/SamplingStage.h"
#include "engine/transport/TransportStage.h"
#include "engine/voice/PreviewVoice.h"
#include "engine/voice/SlicePadLocks.h"
#include "engine/voice/stretch/StretcherBank.h"
#include "model/InputCodes.h"

#include <array>
#include <optional>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>

namespace engine
{
class TrackTap;

// One device callback's buffers: logical channels only (the app maps the device's physical channels).
//   in[c]   engine input channel c (model/InputCodes.h order), null = absent; numIn ≤ kMaxInputs
//   out[c]  logical output channel c = OutPort c / 2, side c % 2 (Topology.h order), then the direct outputs from
//           kDirectFirst; null = not present
struct AudioIO
{
    const float* const* in = nullptr;
    int numIn = 0;
    float* const* out = nullptr;
    int numOut = 0;
    int frames = 0;
    // The MIDI time anchor (plan §9.1): the callback's monotonic time (0 = none: synthetic time, offline renders and
    // tests) and the frames until the period's first output frame is heard (0 = unknown: two periods).
    std::int64_t timeNs = 0;
    int outputLatencyFrames = 0;
    bool filterTransportHealthy = true;
    bool discontinuity = false; // the device lost time before this period (an xrun): the time anchor re-anchors
};

// The engine's events to the message thread (lossless as long as the UI drains them; a full queue counts drops).
class EventQueue final : public EventSink
{
public:
    static constexpr std::size_t kCapacity = 1024;
    bool pushEvent(const EngineEvent& e) noexcept override
    {
        EngineEvent stamped = e;
        stamped.exchanges = exchanges_;
        if (queue_.push(stamped))
            return true;
        ++dropped_;
        return false;
    }
    bool pop(EngineEvent& e) noexcept { return queue_.pop(e); } // message thread
    std::uint64_t dropped() const noexcept { return dropped_; }
    // A track exchange was applied (Engine::exchangeTracks): later events are stamped with one more.
    void exchanged() noexcept { ++exchanges_; }

private:
    base::rt::SpscQueue<EngineEvent, kCapacity> queue_;
    std::uint64_t dropped_ = 0;
    std::uint32_t exchanges_ = 0;
};

struct EngineConfig
{
    double sampleRate = base::kEngineRate;
    AudioTopology topology {};
    // D7: AllTypes pre-allocates every FX type in every slot (tests, goldens, the desktop); OnDemand holds the live,
    // the fading and one prefetched instance per slot (the unit) — the bridge then makes the instances (collect()).
    ::fx::Instances fxInstances = ::fx::Instances::AllTypes;
    bool fxSleep = false;
    // The frames between two whole UI snapshots (UiFeed). 0 = every device period (tests, renders). The unit asks for a
    // few blocks (EngineHost): a screen frame lasts about eleven of its 1.45 ms periods, and collecting everything the
    // screens can show for each of them is work nobody sees. The feed's clock is stored in every period all the same.
    int feedFrames = 0;
};

// What the UI shows of the engine (meters, play positions, transport), published through a SeqLock (wait-free for the
// audio thread; the UI's load() retries over a concurrent store). Two parts: the clock, first, is stored once per device
// period; everything after it when EngineConfig::feedFrames have passed since the last whole snapshot, and at once when
// PLAY, STOP or a scene or pattern switch changes the clock's state. What the second part gathers (peaks, clips, hits)
// accumulates over the periods between, so nothing falls through. Peaks are the max |x| since the snapshot the UI took
// last (mix::PeakCarry, Engine::peaksTaken; tracks post-fader, the send return, the master after the limiter;
// mix::MeterBlock order), clip bit m = meter m reached 1.0 since the snapshot before.
struct UiFeed
{
    // ---- the clock: every period ----
    std::uint64_t blocks = 0;               // engine blocks since prepare
    double ppq = 0.0;                       // the transport's position (the render's)
    double heardPpq = 0.0;                  // the position being heard (ppq less the output latency): the playhead
    double patternStartPpq = 0.0;           // where the current pattern's pass started (its step 1)
    double phaseOriginPpq = 0.0;            // POLYMETER: where the current pattern's run began (own-grid tracks' phase)
    double runStartPpq = 0.0;               // where the current pattern's run began to play (a switch's boundary, a start)
    long long patternPass = 0;              // zero-based pass since the pattern began to play
    std::int64_t auditionFrame = -1;        // the frame the wave screens' audition plays, −1 none
    std::array<float, kTracks> position {}; // play position 0–1 of each track's sample voice, −1 idle
    std::uint32_t publishes = 0;            // the whole snapshot's number (a clock alone keeps it)
    float bpm = 0.0f;                       // the stored tempo
    bool playing = false;
    std::uint8_t scene = 0, pattern = 0;    // current scene / pattern (0-based)
    std::int8_t pendingScene = -1, pendingPattern = -1; // the switch the switcher has queued (−1 none)
    std::uint8_t patternStep = 0;           // the rendered step within the active pattern (0-based)
    // ---- the rest: a whole snapshot ----
    alignas(std::uintptr_t) float peak[mix::kMeters][2] {};
    // MIXER's peak readouts (freesp16, mix::PeakHold): the recent peak per meter, linear — held 2 s, then falling
    // 20 dB/s.
    float peakHold[mix::kMeters][2] {};
    std::uint32_t clip = 0;
    std::array<std::uint16_t, base::kTracks> genPlayed{}, genRolls{};
    bool genBarReady = false;
    int genPerformance = 0; // 1 queued, 2 fill playing, 3 caught
    std::uint32_t genPerformancesEnded = 0;   // goes up when STOP, a scene or a pattern ends JAM's gestures
    std::uint64_t genSeed = 0, genStarts = 0; // GENERATE's chaos: the session seed and the transport starts since prepare
    // The current pattern's notes being recorded from keys and pads still held (seq::Sequencer::heldNotes): track and
    // step 0-based, which key, how long so far in 1/16 steps. The roll grows them.
    struct HeldNote
    {
        std::uint8_t track = 0, step = 0;
        std::int8_t semitones = 0;
        bool pitched = false;
        bool ownTranspose = false; // the track's plug-in adds TRANSPOSE itself (EngineEvent::ownTranspose)
        float steps = 0.0f;
    };
    static constexpr int kMaxHeldNotes = 16;
    std::array<HeldNote, kMaxHeldNotes> heldNotes {};
    std::uint8_t numHeldNotes = 0;
    std::int16_t arrangerRow = -1;          // the arrangement row the song plays (−1 none, ARR-007; seq::RowState)
    std::uint8_t arrangerRemaining = 0;     // passes left in it, the current one included (0 = no song plays)
    std::uint8_t arrangerRepeats = 0;       // of its repeats
    bool chainActive = false;               // a pattern chain plays or waits to (seq::ChainPlayer::active)
    std::int8_t chainNext = -1;             // SHIFT + a pattern key: the pattern the chain plays next (−1 none)
    float afsOver = 0.0f;                   // the analog filter's OVER peak, held (OVER ≥ afs::kOverThreshold)
    std::int32_t afsLatency = 0;            // the loop's measured latency in frames (0 none, −1 failed)
    std::uint32_t afsPings = 0;             // measurements finished so far
    bool afsLoop = false;                   // the send and the return ports are there (else the filter passes through)
    fxbank::AnalogFilterControls afsFx {};  // controller insert values, including modulation
    bool afsLooping = false;                // ACTIVE and the loop in use
    fxbank::FxMeterFeed fx {};              // the metered FX slot's peaks and telemetry (the effect panel's visual)
    std::array<float, 2> xyPeak {};          // selected individual output, after device gain (as `peak`)
    std::array<float, 2> phonesPeak {};      // the headphones after HP CUE and their level (as `peak`)
    bool phones = false;                     // the device has them
    std::uint16_t xyOutputs = 1;            // available OutputAssign indices for the scene and device
    std::uint8_t xyOutput = 0;
    bool xyActive = false;
    std::uint32_t xyMarbleSteps = 0; // the last roll also publishes the resting position
    std::array<std::uint8_t, base::kTracks> captureModes {};
    float xyX = 0.5f, xyY = 0.5f;
    std::array<base::MidiActivity, kTracks> midiActivity {};
    // Each track's NoteRouter::hits (On / Half from every source, wrapping): PAD TRIG FLASH lights a pad when it moves.
    std::array<std::uint16_t, kTracks> trackHits {};
    midi_rt::ScalePadHits scalePads {};     // sequenced pitches visible on the current SCALE pads
    std::uint8_t syncSource = 0;            // midi_rt::SyncSource
    float syncBpm = 0.0f;                   // the followed tempo shown (0 = INTERNAL, or none yet)
    bool syncLost = false;                  // the followed source is lost now (the transport keeps its tempo)
    std::int32_t periodFrames = 0;          // the device's period (the audio input's latency estimate)
    std::int32_t leadFrames = 0;            // frames from render to heard (the output latency, without the analog
                                            // filter loop on MASTER; 0 = unknown)
    // XFADER (freesp16): the fader 0 = A … 1 = B, AUTO running and its progress 0–1, each track's crossfade gain.
    float xfadePos = 0.0f, xfadeProgress = 0.0f;
    bool xfadeAuto = false, xfadeEngaged = false;
    std::array<float, kTracks> xfadeGain {};
    // The selected track's FX inserts as heard (the knobs' live markers and the effect pictures; FxInsertLive).
    fxbank::FxInsertLive fxInserts {};
    // Every track's VOLUME, PAN, SEND and PITCH as heard (the docks' and the MIXER strips' live marks; TrackLive).
    mix::TrackLive trackLive {};
    std::array<int, 16> stripChord{};
    std::uint16_t stripLinkedChord = 0;
    std::optional<std::uint16_t> stripRootPads;
    std::array<std::uint8_t, base::kPads> stripPadKeys {}; // LINK PADS (stripRootPads set): the pads' notes
    params::display::TouchArpMarks stripMarks{};
    int stripTrack = -1, stripBank = -1;
    std::array<float, model::kRibbonItems> stripValues{};
    int stripNotes = 0, stripStep = -1, stripPosition = -1;
    bool stripArmed = false;
    bool stripTaken = false;
    std::uint16_t ownTranspose = 0;         // the PLUGIN tracks whose plug-in adds TRANSPOSE itself
    std::uint16_t ribbonTargets = 0;        // bit t = the strip's PITCH / USER act on track t (MOTION RECORD records it)
    std::uint8_t scratchStripLeds = 0;      // the audible SCRATCH touch or HOLD position, after ownership changes
    // The closed meter and unchanged waveform marks can remain in the previous snapshot.
    alignas(std::uintptr_t) mix::MasterMeterFeed meter {};
    // Keep these last so a period without changed marks can publish just the preceding fields.
    alignas(std::uintptr_t) std::array<voice::ResynthMarks, kTracks> resynth {};
};
static_assert(std::is_trivially_copyable_v<UiFeed>);

class Engine
{
public:
    static constexpr int kMaxPeriod = 4096;
    static constexpr int kInputs = model::input::kMaxInputs;
    static constexpr int kOutputs = kOutputChannels;
    // Set only while audio is stopped. The host owns the tap.
    void setTrackTap(TrackTap* tap) noexcept { trackTap_ = tap; }

    using DrainHook = void (*)(void* user, Engine&) noexcept;

    Engine();
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator= (const Engine&) = delete;

    // ---- message thread ----
    void prepare(const EngineConfig& config); // builds and prepares every stage (allocates)
    // Fresh offline engine only, driven exclusively by processInstrumentBlock(). No sample buffers or XY bus.
    void prepareInstrumentPrint();
    void setDrainHook(DrainHook hook, void* user) noexcept
    {
        drain_ = hook;
        drainUser_ = user;
    }
    void setForkJoin(parallel::ForkJoin* fj,
                     mix::TrackSlots::HelperSplit split = mix::TrackSlots::HelperSplit::Fixed) noexcept
    {
        slots_.setHelperSplit(split);
        slots_.setForkJoin(fj);
    }
    struct DspTiming
    {
        base::rt::TimingHistogram drain, tracks, send, master; // drain: step 1, the bridge's messages
        std::int64_t slowestDrainNs = -1;                      // the longest drain and its block (blocks() then)
        std::uint64_t slowestDrainAtBlock = 0;
    };
    void setDspTiming(bool on) noexcept { measureDsp_ = on; }
    const DspTiming& dspTiming() const noexcept { return dspTiming_; } // read after audio stops
    double sampleRate() const noexcept { return config_.sampleRate; }

    // ---- audio thread ----
    void process(const AudioIO& io) noexcept;
    void processBlock() noexcept; // one engine block (process() calls it; tests may drive it directly)
    // Dedicated offline engine only. Advance one block through the dry instrument tap, with no device,
    // samples, effects or UI feed. Use this for every block of the print, including settling and release.
    void processInstrumentBlock() noexcept;

    // ---- the stages (set-up and the bridge's typed setters run against these; tests inspect them) ----
    transport::TransportStage& transport() noexcept { return transport_; }
    seq::ScenePatternSwitcher& switcher() noexcept { return switcher_; }
    seq::ChainPlayer& chain() noexcept { return chain_; }
    seq::FollowPlayer& followPlayer() noexcept { return follow_; } // FOLLOW ACTIONS
    seq::Arranger& arranger() noexcept { return arranger_; }
    seq::Sequencer& sequencer() noexcept { return sequencer_; }
    seq::PerfStage& perf() noexcept { return perf_; }
    const seq::DrumMachines& drumMachines() const noexcept { return drums_; }
    seq::LiveQuant& liveQuant() noexcept { return liveQuant_; }
    notes::NoteRouter& router() noexcept { return router_; }
    sources::SourceBank& sources() noexcept { return sources_; }
    mod::ModMatrix& matrix() noexcept { return matrix_; }
    mod::LfoStage& lfos() noexcept { return lfos_; }
    mod::MotionPlayer& motion() noexcept { return motion_; }
    const notes::TouchArp& touchArp() const noexcept { return touchArp_; }
    mod::Ribbon& ribbon() noexcept { return ribbon_; }
    mod::PressureFollow& pressureFollow() noexcept { return pressure_; } // AT ATTACK / AT RELEASE
    const mod::PressureFollow& pressureFollow() const noexcept { return pressure_; }
    afs::AnalogFilterSlot& analogFilter() noexcept { return afs_; }
    fxbank::FxSlotBank& fx() noexcept { return fx_; }
    const fxbank::FxSlotBank& fx() const noexcept { return fx_; }
    fxbank::XyFx& xyFx() noexcept { return xyFx_; }
    mix::Xfader& xfader() noexcept { return xfader_; }
    mix::MasterMeter& masterMeter() noexcept { return masterMeter_; } // MASTER METER
    mix::SignalScope& signalScope() noexcept { return signalScope_; } // OSCILLOSCOPE
    voice::stretch::StretcherBank& stretchBank() noexcept { return stretch_; }
    mix::Mixer& mixer() noexcept { return mixer_; }
    mix::TrackSlots& tracks() noexcept { return slots_; }
    mix::OutputRouterStage& outputs() noexcept { return outputs_; }
    taps::SamplingStage& sampling() noexcept { return sampling_; }
    voice::PreviewVoice& preview() noexcept { return preview_; }
    // PREVIEW MONITOR (BROWSE / FILES SETTING): false = MASTER + HEADPHONES (into aux, after the master fader), true =
    // HEADPHONES only (BlockBuffers::phonesAux; as MASTER where the device has no headphone port). Audio thread
    // (ControlId::PreviewPhones), from the next block.
    void setPreviewPhonesOnly(bool on) noexcept { previewPhonesOnly_ = on; }
    bool previewPhonesOnly() const noexcept { return previewPhonesOnly_; }
    // METRONOME MONITOR (ControlId::MetronomeMonitor), from the next block. As Both where its choice would be silent:
    // Phones without a headphone port, Master in 8CH (no output plays the master).
    void setClickMonitor(mix::ClickMonitor m) noexcept { clickMonitor_ = m; }
    mix::ClickMonitor clickMonitor() const noexcept { return clickMonitor_; }
    // FIRST PRESS CUTS LOOPS (UTILITY › PLAYBACK › STOP BUTTON; ControlId::StopCutsLoops): true (the default) = a
    // Stop(1) that leaves the transport stopped (StopAction::Loops: the STOP key, a FOLLOW ACTION's STOP, the song's
    // end, an Ableton Link stop, MIDI CLOCK LOSS = STOP) fades the looping sample voices, and a LOOP AFTER REC take
    // restarts with the next PLAY; false = they loop on until the second STOP. A pause (MIDI Stop, Stop(0)), PLAY
    // during the count-in and a restart (a Stop(1) and a PLAY in one block, a MIDI Start while playing) leave them
    // playing. One-shots, release tails and FX tails go on either way until the second STOP (the hard stop). The PLAY
    // key's pause (Pause(1), StopAction::PauseLoops) fades the looping voices whatever this says, as the stock unit's
    // PLAY does: after CONTINUE they stay silent until a new hit.
    void setStopCutsLoops(bool on) noexcept { stopCutsLoops_ = on; }
    bool stopCutsLoops() const noexcept { return stopCutsLoops_; }
    // FIRST PRESS CUTS REPEAT (STOP BUTTON; ControlId::StopCutsRepeat): true (the default) = the first STOP (the same
    // Stop(1) as above) stops the touch strip's REPEAT as the second does (Ribbon::stopRepeats: until a new hit); the
    // notes it already started ring on until the second STOP. false = REPEAT goes on until the second STOP.
    void setStopCutsRepeat(bool on) noexcept { stopCutsRepeat_ = on; }
    bool stopCutsRepeat() const noexcept { return stopCutsRepeat_; }
    midi_rt::MidiStage& midi() noexcept { return midi_; }
    const midi_rt::MidiStage& midi() const noexcept { return midi_; }
    notes::mfx::MidiFxStage& midiFx() noexcept { return mfx_; } // MIDI FX (EngineMidiFx.cpp)
    const notes::mfx::MidiFxStage& midiFx() const noexcept { return mfx_; }
    EventQueue& events() noexcept { return events_; }
    const BlockBuffers& buffers() const noexcept { return *b_; }
    const BlockContext& context() const noexcept { return ctx_; }
    std::uint64_t blocks() const noexcept { return ctx_.blockIndex; }

    // ---- the scene mirror (audio thread; the bridge calls these) ----
    // Copies the image into the per-scene tables; the current scene's single-scene stages follow at once.
    void installScene(const scene::SceneImage& image) noexcept;
    void setMidiControls(int scene, int track, const scene::TrackImage& image) noexcept;
    void setInsertOrder(int scene, int track, const base::InsertOrder& order) noexcept;
    void setBusOrder(int scene, const base::SendOrder& send, const base::MasterOrder& master) noexcept;
    void setPluginKey(int scene, int track, std::uint64_t key) noexcept;
    // DRUM MACHINE: the drums of a GENERATE track and their notes. makeDrumMachine (message thread) comes first.
    void setDrumKit(int scene, int track, const seq::drums::Kit& kit) noexcept;
    void makeDrumMachine(int track) { drums_.make(track); }
    void performGenerators(int key, int value) noexcept; // JAM's gestures, on every track that generates
    void setAnalogFilter(int scene, const afs::AfsConfig& config) noexcept;
    // Applies scene `s`'s tables to the single-scene stages (sample, playback, envelope, FX, routing scene). The
    // engine calls it at a scene switch; installScene calls it for the current scene.
    void activateScene(int s, std::uint16_t heard = 0xFFFF) noexcept; // heard: the outgoing scene's audible tracks
    void selectFrozenRegions() noexcept; // active pattern regions for pads and subsequent channel locks
    void leaveStripBend(int t, sources::InstrumentSource* old) noexcept;
    void returnStripBend(int t, sources::InstrumentSource* next) noexcept;
    void landMutes(const seq::SwitchResult& r, int scene) noexcept; // the mute latch, at r.frame
    // One pattern's track mute (solo = false) or solo mask, as installScene sets it, without installing the scene again:
    // a mute or solo of MUTE / SOLO MEMORY's PATTERN layer leaves the playing FX locks and voices as they are. The
    // mixer hears an edit of the playing pattern at the next block start (ScenePatternSwitcher).
    void setPatternMask(int scene, int pattern, bool solo, std::uint16_t mask) noexcept;
    int currentScene() const noexcept { return b_->timing.scene; }
    int midiSceneAt(int frame) const noexcept
    {
        const auto& timing = b_->timing;
        return timing.sceneChanged && timing.boundary.has && frame < timing.boundary.frame ?
            switcher_.previous().scene : router_.scene();
    }
    // Live edits of the mirror (scene s, track t): applied to the stage when s is current.
    // setSample adopts one reference of `buffer` (the poster retained it) and releases the one it held (RT-safe: the
    // pool frees at refs 0, never the audio thread); the engine's destructor releases what is left.
    void setSample(int s, int t, const voice::SampleBuffer* buffer, bool keepVoice = false) noexcept;
    void setPlayback(int s, int t, const voice::PlaybackParams& p) noexcept;
    void setPlaybackField(int s, int t, voice::PlaybackField f, float value) noexcept;
    void setEnvelope(int s, int t, const mod::AmpEnvParams& p) noexcept;
    void setMode2000(bool on) noexcept;
    void setStockPlayback(bool on) noexcept;
    // The PLUGIN instrument of (scene s, track t) (null = none; owned by the bridge, which retires the one replaced).
    void setInstrument(int s, int t, sources::InstrumentSource* inst) noexcept;
    sources::InstrumentSource* instrument(int s, int t) const noexcept
    {
        return instruments_[static_cast<std::size_t>(s & (kScenes - 1))][static_cast<std::size_t>(t & (kTracks - 1))];
    }
    // The PLUGIN effect of (scene s, FX slot) (null = none; owned by the bridge, which retires the one replaced). The
    // current scene's runs in the FX bank (FxSlotBank::setPlugin: the one it replaces there lets go at once).
    void setFxPlugin(int s, int slot, fxbank::FxPlugin* node) noexcept;
    fxbank::FxPlugin* fxPlugin(int s, int slot) const noexcept;
    void clearFxPlugins() noexcept; // message thread, the engine stopped (the bridge's teardown): nothing is called
    // The slice table of (scene s, track t) (null = the default grid; owned by the bridge, which retires it).
    void setSliceMap(int s, int t, const voice::SliceMap* map) noexcept;
    // The TIME STRETCH WAVE table of (scene s, track t) (null = none: a WAVE note is silent; owned by the bridge, which
    // retires it). The current scene's voice plays it at once.
    void setWaveTable(int s, int t, const voice::wave::WaveTable* table) noexcept;
    const voice::wave::WaveTable* waveTable(int s, int t) const noexcept
    {
        return waveTables_[static_cast<std::size_t>(s & (kScenes - 1))][static_cast<std::size_t>(t & (kTracks - 1))];
    }
    // Tracks `a` and `b` of scene `s` exchange lanes (TRACK SETTING's swap; the bridge calls it just before it installs
    // the scene's new image, patterns and motion sets in the same block, bridge/TrackExchange.h): the samples, slice
    // maps and instruments the engine holds for the scene, and, when `s` is the current scene, everything that is
    // sounding or pending on the two lanes (exchangeStageTracks), so both tracks play on without a break.
    void exchangeTracks(int s, int a, int b) noexcept;
    const voice::SliceMap* sliceMap(int s, int t) const noexcept
    {
        return sliceMaps_[static_cast<std::size_t>(s & (kScenes - 1))][static_cast<std::size_t>(t & (kTracks - 1))];
    }
    const voice::PlaybackParams& playback(int s, int t) const noexcept { return playback_.at(s, t); }
    const mod::AmpEnvParams& envelope(int s, int t) const noexcept
    {
        return env_[static_cast<std::size_t>(s & (kScenes - 1))][static_cast<std::size_t>(t & (kTracks - 1))];
    }
    const voice::SampleBuffer* sample(int s, int t) const noexcept
    {
        return samples_[static_cast<std::size_t>(s & (kScenes - 1))][static_cast<std::size_t>(t & (kTracks - 1))];
    }
    const fxbank::FxSlotState& fxScene(int s) const noexcept { return fxScenes_[static_cast<std::size_t>(s & (kScenes - 1))]; }
    // FX edits of scene s: the scene's snapshot follows, the bank too when s is current (FX-004: FX are per scene).
    void setFxSettings(int s, int slot, const fxbank::FxSlotSettings& settings) noexcept;
    void setFxType(int s, int slot, int type) noexcept;
    void setFxBypass(int s, int slot, bool on) noexcept;
    void setFxKnob(int s, int slot, int type, int k, float v01) noexcept;
    void setFxOption(int s, int slot, int type, int which, int v) noexcept;
    // The effect's live option of the current scene only (a momentary control, e.g. KILL INPUT): the shell 0…7 state
    // reaches the active instance now; the scene's stored snapshot (fxScenes_) is not changed by it.
    void setFxOptionLive(int s, int slot, int type, int which, int v) noexcept;
    void setFxMode(int s, int mode) noexcept;
    // project.ribbon.pitchBottom / Top (cents): the ribbon takes both at once.
    void setRibbonPitch(bool top, int cents) noexcept
    {
        (top ? ribbonTop_ : ribbonBottom_) = cents;
        ribbon_.setPitchRange(ribbonBottom_, ribbonTop_);
    }

    // Plans installed with the chain / arrangement (bridge swaps; null = none).
    void setChainPlan(const seq::ChainPlan* p) noexcept { chainPlan_ = p; }
    void setArrangementPlan(const seq::ArrangementPlan* p) noexcept
    {
        arrangementPlan_ = p;
        arranger_.install(p);
    }

    // ---- live recording (audio thread) ----
    // Frames from the current block's start back to the frame that was being heard at monotonic time `timeNs` (0 =
    // now): the device clock's anchor (the MIDI stage's AudioClock) and its lead, the output latency. 0 without a
    // device clock (tests, offline renders); at most kMaxHeardLag back.
    static constexpr int kMaxHeardLag = 44100;
    int heardOffset(std::int64_t timeNs) const noexcept;

    // Session monitor selection, independent of project routing. The mixer takes one snapshot before fork/join.
    void setCueSelection(base::CueSelection cue) noexcept { cue_.store(cue, std::memory_order_relaxed); }
    base::CueSelection cueSelection() const noexcept { return cue_.load(std::memory_order_relaxed); }

    // ---- the UI feed (any thread) ----
    // Independent of display refresh; the board's CV writer samples the latest block.
    int analogFxHighpass() const noexcept { return analogFxHighpass_.load(std::memory_order_relaxed); }
    // Moves when an insert takes the high-pass DAC or lets go of it, so its writer can sleep in between. The panel's
    // knob moves it too (AnalogFilterCv).
    std::atomic<std::uint32_t>& analogFxTurns() noexcept { return analogFxTurns_; }
    UiFeed uiFeed() const noexcept { return feed_.load(); }
    void uiFeed(UiFeed& into) const noexcept { feed_.load(into); }
    // One field of the feed's clock, for a caller that needs nothing else of it.
    bool uiPlaying() const noexcept { return feed_.loadField<offsetof(UiFeed, playing), bool>(); }
    std::uint64_t uiBlocks() const noexcept { return feed_.loadField<offsetof(UiFeed, blocks), std::uint64_t>(); }
    // The UI shows this snapshot's peaks: the next ones hold what comes after it (GuiHost, once a UI frame).
    void peaksTaken(const UiFeed& f) noexcept { peaksTaken_.store(f.publishes, std::memory_order_relaxed); }

    // ---- the input tap (AUDIO INPUT BPM: domain/InputBpm; AUDIO IN sync: app/AudioBeatSync) ----
    // AUDIO IN SOURCE (an input code, model/InputCodes.h; UTILITY › SYNC, not the sampler's SOURCE; a mono code is
    // heard on both sides, code 3 means LINE IN; silence while its channels are missing), one engine block at a
    // time, written by the audio thread while anyone uses it (any thread; every acquire is released once).
    // kInputTapFrames long. inputTapOrigin(): the engine frame of tap frame 0 (tap frame f was processed in the
    // block that rendered frame f + origin), published before the head; it changes when the tap starts again.
    static constexpr int kInputTapFrames = 65536; // ≈ 1.5 s at 44.1 kHz
    void acquireInputTap() noexcept { inputTapUsers_.fetch_add(1, std::memory_order_relaxed); }
    void releaseInputTap() noexcept { inputTapUsers_.fetch_sub(1, std::memory_order_relaxed); }
    bool inputTapOn() const noexcept { return inputTapUsers_.load(std::memory_order_relaxed) > 0; }
    void setInputTapSource(int code) noexcept { inputTapSource_.store(code, std::memory_order_relaxed); }
    int inputTapSource() const noexcept { return inputTapSource_.load(std::memory_order_relaxed); }
    const base::capture::CaptureRing& inputTap() const noexcept { return *inputTap_; }
    std::int64_t inputTapOrigin() const noexcept { return inputTapOrigin_.load(std::memory_order_acquire); }

private:
    void prepareStages(const EngineConfig& config, bool dryPrint);
    // The stages' part of exchangeTracks (EngineExchange.cpp): what each stage keeps per track of scene `s` that the
    // scene image does not carry, and the live state of the current scene's lanes.
    void exchangeStageTracks(int s, int a, int b) noexcept;
    void accumulateFeed() noexcept; // end of every block
    void publishFeed() noexcept;    // end of every process(), but for a held one
    bool collectClock() noexcept;   // the feed's first part; true: PLAY, STOP or a switch changed its state
    static constexpr int kFeedHoldStarts = 8; // tracks starting a note in one block: hold its feed for one block
    bool feedHeld_ = false;                   // the last process() left its feed to this one (never two in a row)
    base::rt::SeqLock<UiFeed> feed_ {};
    UiFeed feedAcc_ {};
    mix::PeakHold peakHold_ {};
    mix::PeakCarry<mix::kMeters> peakCarry_ {};
    mix::PeakCarry<5> otherCarry_ {}; // the XY output, the headphones, the metered FX slot's IN, OUT and telemetry
    static_assert(std::atomic<base::CueSelection>::is_always_lock_free);
    std::atomic<base::CueSelection> cue_ {};
    std::atomic<std::uint32_t> peaksTaken_ {0};
    int carriedXy_ = 0, carriedSlot_ = -1; // what otherCarry_ holds peaks of
    bool peaksSettled_ = true; // all accumulated, carried and held mixer peaks are zero
    int feedFrames_ = 0; // frames accumulated into feedAcc_ since the last whole snapshot
    bool sourcesIdle_ = false;   // no track source ran in the last block (stepTracks)
    bool positionsIdle_ = false; // and the feed's play positions say so
    std::unique_ptr<base::capture::CaptureRing> inputTap_;
    std::atomic<int> inputTapUsers_ {0};
    std::atomic<int> inputTapSource_ {0}; // LINE IN
    std::atomic<std::int64_t> inputTapOrigin_ {0};
    std::array<float, kBlockFrames> silence_ {};
    void stepDrain() noexcept;
    void stepEvents() noexcept; // steps 2–8, shared with dry instrument prints
    void stepInputs() noexcept;
    void stepMidiIn() noexcept;
    void stepTransport() noexcept;
    // The looping sample voices and a LOOP AFTER REC take fade (block start, before this block's notes are routed):
    // the first STOP with FIRST PRESS CUTS LOOPS, and the PLAY key's pause.
    void fadeLoops(bool paused = false) noexcept;
    std::uint16_t stepProducers() noexcept;
    void stepMidiFxBegin() noexcept; // 6, before the producers: the MIDI FX stage's block, its SHIFT and divert
    void stepMidiFx() noexcept;      // 6, after the router: the routed notes through the chains
    // transpose: how much of the key is TRANSPOSE that the plug-in adds itself.
    void midiFxPluginOut(const notes::mfx::Ev&, int transpose) noexcept;
    int midiFxPluginTranspose(int track) const noexcept;
    void midiFxEndDue(int track, int frame) noexcept; // −1 = every track
    void midiFxEndPluginNotes(int track, int frame, bool heldOnly = false) noexcept; // −1 = every track
    void midiFxForgetChord(int track) noexcept;
    void stepModulation() noexcept;
    void stepStripBends() noexcept; // the strip's PITCH as Bend events on the PLUGIN target tracks
    void stepTracks() noexcept;
    void stepSend() noexcept;
    void stepMaster() noexcept;
    void stepOutputs() noexcept;
    void stepTaps() noexcept;
    mix::SignalScope::Stereo meterSignal(mix::MeterSource source) noexcept; // a signal METER picks, at step 13
    void nextBlock() noexcept; // the counters of ctx_
    ::fx::ProcessContext fxContext() const noexcept;

    EngineConfig config_ {};
    TrackTap* trackTap_ = nullptr;
    // The unit's LINE IN as the device delivered it (one block late, like every engine input), kept before the
    // input stage can swap in its limited copy: the network tap's dry INPUT L / R. Null = absent.
    std::array<const float*, 2> dryLineIn_ {}; // L, R (TrackTap::InputSources)
    StereoBlock preFilterMaster_ {};
    bool capturedPreFilter_ = false;
    std::array<StereoBlock, 2> meterMuted_ {}; // network master after and before the filter during a mute-all fade
    DrainHook drain_ = nullptr;
    void* drainUser_ = nullptr;

    // Stages (declaration order = construction order; the router and the sinks before their users).
    transport::TransportStage transport_;
    seq::ScenePatternSwitcher switcher_;
    seq::ChainPlayer chain_;
    seq::Arranger arranger_;
    seq::FollowPlayer follow_; // FOLLOW ACTIONS (step 5, before the chain)
    seq::Sequencer sequencer_;
    seq::PerfStage perf_;
    seq::DrumMachines drums_;
    seq::LiveQuant liveQuant_;
    sources::SourceBank sources_;
    bool stockPlayback_ = false;
    void refreshSoundModeOutput() noexcept;
    mix::Mixer mixer_;
    notes::NoteRouter router_;
    mod::ModMatrix matrix_;
    mod::LfoStage lfos_;
    mod::TrackModSink modSink_;
    mod::MotionPlayer motion_;
    mod::Ribbon ribbon_;
    notes::TouchArp touchArp_;
    notes::mfx::Ev touchPlugin_{};
    void beginTouchArp() noexcept;
    void renderTouchArp() noexcept;
    mod::PressureFollow pressure_;
    fxbank::FxSlotBank fx_;
    fxbank::XyFx xyFx_; // XY FX (freesp16)
    mix::Xfader xfader_; // XFADER (freesp16)
    mix::MasterMeter masterMeter_; // MASTER METER: taps in steps 11 and 13 while its page is open
    mix::SignalScope signalScope_; // OSCILLOSCOPE: the same signals, two at a time, while its page is open
    mix::Hooks hooks_ {};
    afs::AnalogFilterSlot afs_;
    std::atomic<int> analogFxHighpass_ {-1};
    std::atomic<std::uint32_t> analogFxTurns_ {0};
    std::array<afs::AfsConfig, kScenes> afsScenes_ {};
    std::uint8_t directPresent_ = 0;
    bool filterTransportHealthy_ = true;
    double syncLead_ = 0.0; // frames: the master's delay after the render the MIDI out leads by (nextSyncLead)
    double nextSyncLead(int frames) const noexcept;
    bool afsOnMain12_ = false; // this block: the analog filter's MASTER point is OUT 1-2 (8CH, step 12), not step 11
    bool filterSendPort_ = false; // this period's device has the FilterSend output
    mix::TrackSlots slots_;
    DspTiming dspTiming_;
    bool measureDsp_ = false;
    mix::OutputRouterStage outputs_;
    taps::SamplingStage sampling_;
    voice::PreviewVoice preview_; // the BROWSE preview (LIB-011), added into aux before the click
    bool previewPhonesOnly_ = false;
    mix::ClickMonitor clickMonitor_ = mix::ClickMonitor::Both;
    bool stopCutsLoops_ = true, stopCutsRepeat_ = true;
    EventQueue events_;
    midi_rt::MidiStage midi_;
    // MIDI FX (EngineMidiFx.cpp): the stage, and for PLUGIN tracks the chain's notes the engine ends itself (their Off
    // at `at`; held: INT64_MAX until the chain's Off) and the sequencer notes whose own Off the chain replaces.
    notes::mfx::MidiFxStage mfx_;
    struct MidiFxPluginNote
    {
        std::int64_t at = 0;
        std::uint32_t id = 0;
        std::int8_t semitones = 0;
        std::uint8_t track = 0;
        notes::NoteSource source = notes::NoteSource::Pad;
    };
    static constexpr int kMidiFxPluginNotes = 256;
    std::array<MidiFxPluginNote, kMidiFxPluginNotes> mfxNotes_ {};
    int mfxNumNotes_ = 0;
    std::array<std::int32_t, kMidiFxPluginNotes> mfxSwallow_ {};
    int mfxNumSwallow_ = 0;
    // Extra plug-in pitches and external auditions keep their input IDs until the trigger releases.
    struct MidiFxChordNote
    {
        std::int32_t owner = 0;
        std::uint32_t id = 0;
        std::uint8_t track = 0;
    };
    static constexpr int kMidiFxChordNotes = 64;
    std::array<MidiFxChordNote, kMidiFxChordNotes> mfxChord_ {}; // oldest first
    int mfxNumChord_ = 0;
    std::uint16_t mfxChained_ = 0; // the PLUGIN tracks whose notes their chain played in the last block
    int fxReleaseAt_ = -1; // a pattern switch's frame: the FX LATCH locks end there (stepTransport → stepModulation)
    std::int64_t framesOut_ = 0; // engine frames handed to the device (the MIDI anchor's frame)
    const seq::ChainPlan* chainPlan_ = nullptr;
    const seq::ArrangementPlan* arrangementPlan_ = nullptr;

    // The per-scene tables of the single-scene stages (the rest keep their own per-scene tables).
    voice::PlaybackParamBlock playback_;
    std::array<std::array<mod::AmpEnvParams, kTracks>, kScenes> env_ {};
    std::array<std::array<std::uint64_t, kTracks>, kScenes> pluginKeys_ {}; // TrackImage::pluginKey
    std::array<std::array<const voice::SampleBuffer*, kTracks>, kScenes> samples_ {};
    std::array<std::array<const voice::SliceMap*, kTracks>, kScenes> sliceMaps_ {};
    std::array<std::array<const voice::wave::WaveTable*, kTracks>, kScenes> waveTables_ {};
    std::array<std::array<sources::InstrumentSource*, kTracks>, kScenes> instruments_ {};
    std::array<std::array<fxbank::FxPlugin*, fxbank::kFxSlots>, kScenes> fxPlugins_{};
    voice::SlicePadLocks slicePads_;
    voice::stretch::StretcherBank stretch_;
    std::unique_ptr<std::array<fxbank::FxSlotState, kScenes>> fxScenesStore_;
    std::array<fxbank::FxSlotState, kScenes>& fxScenes_;
    std::uint16_t installedScenes_ = 0;
    std::uint16_t appliedFrozen_ = 0;
    int ribbonBottom_ = -200, ribbonTop_ = 200; // model::RibbonSettings defaults
    // The strip's PITCH on PLUGIN tracks (stepStripBends): the lane's instrument, the last bend in semitones sent
    // to it, and the lanes under strip-bend control (a zero counts: the finger is down at no bend). The instrument
    // is remembered so a new one (a scene switch, a replaced plug-in) is bent even at an unchanged value.
    std::array<sources::InstrumentSource*, kTracks> pluginBendInst_ {};
    std::array<float, kTracks> pluginBend_ {};
    std::uint16_t pluginBendMask_ = 0;
    // Instruments a scene switch left behind still bent (another scene's plug-ins keep their state while they wait):
    // each is bent back to 0 when its scene comes back. Compared by address only, and pushed to only once it is
    // current again; a retired instance's address reused by a new one costs a harmless zero bend.
    std::array<sources::InstrumentSource*, kTracks * kScenes> pluginBentLeft_ {};
    int pluginBentLeftNext_ = 0;

    std::unique_ptr<BlockBuffers> b_;
    BlockContext ctx_ {};

    // The period adapter: the device input of the block being collected and of the previous block (read by the
    // next engine block), and the output of the last block not yet handed to the device.
    using Block = std::array<float, kBlockFrames>;
    std::unique_ptr<std::array<Block, kInputs>> inCollect_, inReady_;
    std::array<bool, kInputs> inPresentCollect_ {}, inPresentReady_ {};
    int inFill_ = 0;
    std::unique_ptr<std::array<Block, kOutputs>> outBlock_;
    std::array<bool, kOutputs> outValid_ {};
    std::array<float*, kOutputs> directOut_ {}; // the device buffers stepTaps writes (process() only; else null)
    int outPos_ = kBlockFrames; // frames of outBlock_ already handed out (kBlockFrames = none left)
};
} // namespace engine
