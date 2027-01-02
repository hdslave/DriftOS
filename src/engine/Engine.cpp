#include <bit>
#include "engine/Engine.h"
#include "engine/taps/TrackTap.h"

#include "base/Compiler.h"
#include "base/os/Time.h"
#include "base/os/WaitWord.h"
#include "base/simd/Stream.h"

#include "dsp/BlockOps.h"
#include "dsp/SampleBuffer.h"
#include "fx/FxMode.h"

#include "engine/seq/FxLocks.h"
#include "fx/EffectRegistry.h"
#include "model/MuteLayers.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstring>
#include <span>
#include <utility>

namespace engine
{
Engine::Engine() // rt-ok: message thread (the engine's buffers are allocated once, here)
    : fxScenesStore_(std::make_unique<std::array<fxbank::FxSlotState, kScenes>>()), // rt-ok: constructor
      fxScenes_(*fxScenesStore_)
{
    b_ = std::make_unique<BlockBuffers>();                    // rt-ok: constructor
    inputTap_ = std::make_unique<base::capture::CaptureRing>(); // rt-ok: constructor
    inputTap_->allocate(kInputTapFrames);                       // rt-ok: constructor (no memory: no tap, never a reading)
    inCollect_ = std::make_unique<std::array<Block, kInputs>>(); // rt-ok: constructor
    inReady_ = std::make_unique<std::array<Block, kInputs>>();   // rt-ok: constructor
    outBlock_ = std::make_unique<std::array<Block, kOutputs>>(); // rt-ok: constructor
    midi_.attach(this);
}

Engine::~Engine()
{
    for (auto& sc : samples_)
        for (auto*& b : sc)
        {
            if (b != nullptr)
                dsp::release(b);
            b = nullptr;
        }
}

void Engine::prepare(const EngineConfig& config)
{
    prepareStages(config, false);
}

void Engine::prepareInstrumentPrint()
{
    EngineConfig config;
    config.fxInstances = ::fx::Instances::OnDemand;
    prepareStages(config, true);
}

void Engine::prepareStages(const EngineConfig& config, bool dryPrint) // rt-ok: message thread (allocates)
{
    config_ = config;
    const double fs = config.sampleRate > 0.0 ? config.sampleRate : base::kEngineRate;
    config_.sampleRate = fs;
    transport_.prepare(fs);
    preview_.prepare(fs);
    switcher_.reset();
    sequencer_.prepare(fs);
    perf_.prepare(fs);
    perf_.setSequencer(&sequencer_);
    drums_.prepare(fs);
    sequencer_.setDrumMachines(&drums_);
    drums_.setStepKeys({[](const void* user, int scene, int track, const notes::LockSet* locks, int velocity) noexcept
                        {
                            const auto& e = *static_cast<const Engine*>(user);
                            notes::NoteEvent step;
                            step.track = static_cast<std::uint8_t>(track);
                            step.velocity = static_cast<std::uint8_t>(velocity);
                            step.source = notes::NoteSource::Sequencer;
                            step.locks = locks;
                            const auto play = e.midi_.stepPlay(step, scene, e.router_.settings(scene, track).type);
                            return seq::StepNotes{play.keys, play.velocity};
                        },
                        this});
    sources_.prepare(fs, kBlockFrames);
    sources_.setContext(&ctx_);
    sources_.setTrackFeed(&b_->trackFeed);
    sources_.setPluginPlay(&midi_); // what a PLUGIN track's trigger plays: NOTE … NOTE8, as the MIDI stage holds them
    // Even the NONE backend prepares the independent TWO BAND lanes. A print has no samples to stretch.
    if (! dryPrint)
    {
        stretch_.prepare(fs, kBlockFrames);
        for (int t = 0; t < kTracks; ++t)
            sources_.sample(t).voice().attachStretch(&stretch_, t);
    }
    // MeterFeed consumes peaks and clips. The master loudness meter runs separately.
    mixer_.prepare(fs, kBlockFrames, mix::MeterDetail::Peaks);
    peakHold_.setSampleRate(fs); // MIXER's peak readouts: the 2 s hold and the 20 dB/s fall
    peakCarry_.setSampleRate(fs); // the bars: no peak between two UI frames is lost
    otherCarry_.setSampleRate(fs);
    peaksSettled_ = true;
    positionsIdle_ = sourcesIdle_ = false;
    std::memset(feedAcc_.peak, 0, sizeof(feedAcc_.peak));
    std::memset(feedAcc_.peakHold, 0, sizeof(feedAcc_.peakHold));
    feedFrames_ = 0;
    mixer_.setTrimInMaster(false); // the output stage trims every logical output (MIX-023)
    router_.attach(&sources_, &mixer_);
    router_.setAttacks(&midi_, config.sampleRate);
    router_.prepare();
    router_.setSlicePads(&slicePads_);
    // Recording (PAD-005, SEQ-013): live hits reach the sequencer's recorder; its RecordedHit / ErasedStep events go
    // out through the engine's event queue (domain::Recorder writes them into the pattern).
    router_.setLiveHitSink(&sequencer_);
    sequencer_.setEventSink(&events_);
    matrix_.prepare();
    lfos_.prepare(fs);
    sequencer_.setStepLfos(&lfos_);
    modSink_.attach(&sources_, &mixer_);
    touchArp_ = {};
    touchPlugin_ = {};
    ribbon_.prepare(fs);
    liveQuant_.prepare();
    pluginBendInst_.fill(nullptr); // no lane bent yet
    pluginBend_.fill(0.0f);
    pluginBendMask_ = 0;
    pluginBentLeft_.fill(nullptr);
    pluginBentLeftNext_ = 0;
    pressure_.prepare(fs);
    fx_.build(::fx::EffectRegistry::builtin(), {}, config.fxInstances);
    fx_.setSleepWhenSilent(config.fxSleep);
    fx_.setTrackFeed(&b_->trackFeed);
    fx_.prepare(fs, kBlockFrames);
    if (! dryPrint) // XY FX runs downstream of the dry tap
    {
        xyFx_.build(::fx::EffectRegistry::builtin());
        xyFx_.prepare(fs, kBlockFrames);
        xyFx_.setContext(&fx_.context());
        xyFx_.setBlock(&ctx_); // LOOPER: the transport's grid
    }
    xfader_.prepare(fs);   // XFADER (freesp16)
    slots_.attach(&sources_, &fx_, &mixer_);
    outputs_.prepare(fs);
    outputs_.setTopology(config.topology);
    directPresent_ = config.topology.direct;
    afs_.prepare(fs);
    masterMeter_.prepare(fs); // rt-ok: message thread (allocates its histograms once)
    signalScope_.prepare();
    afs_.setInvertReturn(config.topology.invertAnalogReturn);
    afs_.setLoopLatencyFrames(config.topology.analogLoopLatencyFrames, config.topology.analogLoop);
    sampling_.prepare(fs);
    midi_.prepare(fs);
    framesOut_ = 0;
    ctx_ = {};
    ctx_.sampleRate = fs;
    inFill_ = 0;
    inPresentCollect_.fill(false);
    inPresentReady_.fill(false);
    outValid_.fill(false);
    directOut_.fill(nullptr);
    outPos_ = kBlockFrames;
}

// ---- the scene mirror ----

void Engine::setMidiControls(int s, int t, const scene::TrackImage& tr) noexcept
{
    using F = notes::TrackField;
    router_.setTrackParam(s, t, F::MidiScaleType, tr.midiScaleType);
    router_.setTrackParam(s, t, F::MidiScaleRoot, tr.midiScaleRoot);
    router_.setTrackParam(s, t, F::MidiScaleArea, tr.midiScaleArea);
    router_.setTrackParam(s, t, F::MidiScaleDegreeOffset, tr.midiScaleDegreeOffset);
    router_.setTrackParam(s, t, F::MidiNote1, tr.midiNote);
    for (int pad = 0; pad < base::kPads; ++pad)
        router_.setDrumNote(s, t, pad, tr.drumNotes[static_cast<std::size_t>(pad)]);
    sequencer_.setGateSteps(s, t, tr.gateSteps);
    midi_.setTrack(s, t, tr.midi);
}

void Engine::setInsertOrder(int s, int t, const base::InsertOrder& order) noexcept
{
    auto& stored = fxScenes_[static_cast<std::size_t>(s)].insertOrder[static_cast<std::size_t>(t)];
    stored = base::validInsertOrder(order);
    if (s == currentScene())
        fx_.setInsertOrder(t, stored);
}

void Engine::setBusOrder(int s, const base::SendOrder& send, const base::MasterOrder& master) noexcept
{
    auto& stored = fxScenes_[static_cast<std::size_t>(s)];
    stored.sendOrder = send;
    stored.masterOrder = master;
    if (s == currentScene())
        fx_.setBusOrder(send, master);
}

void Engine::setPluginKey(int s, int t, std::uint64_t key) noexcept
{
    pluginKeys_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)] = key;
    if (s == currentScene())
        sources_.freezeState(s, t, playback_.at(s, t).printed, sources_.type(t) == notes::TrackType::Plugin, key);
}

void Engine::setDrumKit(int s, int t, const seq::drums::Kit& kit) noexcept
{
    drums_.setKit(s, t, kit);
    auto spec = sequencer_.generative(s, t);
    spec.drums = kit.on;
    sequencer_.setGenerative(s, t, spec);
}

void Engine::performGenerators(int key, int value) noexcept
{
    drums_.perform(sequencer_, key, value);
}

void Engine::setAnalogFilter(int s, const afs::AfsConfig& config) noexcept
{
    afsScenes_[static_cast<std::size_t>(s)] = config;
    if (s == currentScene())
        afs_.setConfig(config);
}

void Engine::installScene(const scene::SceneImage& im) noexcept
{
    const int s = im.scene & (kScenes - 1);
    const base::Scope sceneScope = base::Scope::ofScene(base::SceneIndex {s});
    sequencer_.setStockMidiGateTiming(s, im.stockMidiGateTiming);
    for (int t = 0; t < kTracks; ++t)
    {
        const auto& tr = im.tracks[static_cast<std::size_t>(t)];
        using F = notes::TrackField;
        router_.setTrackParam(s, t, F::Type, static_cast<float>(tr.type));
        router_.setTrackParam(s, t, F::TriggerMode, static_cast<float>(tr.triggerMode));
        router_.setTrackParam(s, t, F::ChokeGroup, tr.chokeGroup);
        router_.setTrackParam(s, t, F::Input, tr.input);
        router_.setTrackParam(s, t, F::SynthInput, tr.synthInput);
        router_.setTrackParam(s, t, F::ScaleType, tr.scaleType);
        router_.setTrackParam(s, t, F::KeyShift, tr.keyShift);
        router_.setTrackParam(s, t, F::ScaleArea, tr.scaleArea);
        setMidiControls(s, t, tr);
        router_.setTrackParam(s, t, F::Transpose, tr.transpose);
        mixer_.setStrip(s, t, tr.strip, 0);
        lfos_.setParams(s, t, tr.lfo);
        lfos_.setRoutes(s, t, tr.routes);
        perf_.setRetrig(s, t, tr.retrig.count, tr.retrig.speedIndex);
        sequencer_.setTrackOffset(s, t, tr.offset48);
        sequencer_.setTrackCondition(s, t, tr.condition);
        sequencer_.setTrackProbability(s, t, tr.probability);
        sequencer_.setGenerative(s, t, tr.generative);
        drums_.setKit(s, t, tr.drumKit);
        const base::Scope ts = base::Scope::ofTrack(base::SceneIndex {s}, base::TrackIndex {t});
        outputs_.set(mix::RoutingParam::OutAssign, ts, tr.outAssign);
        outputs_.set(mix::RoutingParam::DirectAssign, ts, tr.directOut);
        outputs_.set(mix::RoutingParam::ThruBypass, ts, tr.thruBypass ? 1.0f : 0.0f);
        playback_.at(s, t) = tr.playback;
        mfx_.setTrack(s, t, tr.midiFx);
        env_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)] = tr.env;
        pluginKeys_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)] = tr.pluginKey;
    }
    for (int p = 0; p < seq::kPatterns; ++p)
    {
        switcher_.setPatternLength(s, p, im.patternLength[static_cast<std::size_t>(p)]);
        switcher_.setPatternMuteSolo(s, p, im.patternMute[static_cast<std::size_t>(p)],
                                     im.patternSolo[static_cast<std::size_t>(p)]);
        xfader_.setGroups(s, p, im.patternXfadeB[static_cast<std::size_t>(p)]);
        sequencer_.setMidiFxOff(s, p, im.patternMidiFxOff[static_cast<std::size_t>(p)]);
    }
    switcher_.setSceneBpm(s, im.bpm);
    mixer_.setSceneMasterVolume(s, im.masterVolume);
    follow_.setSceneRule(s, im.follow);
    outputs_.set(mix::RoutingParam::AssignMode, sceneScope, static_cast<float>(im.assignMode));
    outputs_.set(mix::RoutingParam::HeadphoneCue, sceneScope, im.headphoneCue);
    afsScenes_[static_cast<std::size_t>(s)] = im.afs;
    fxScenes_[static_cast<std::size_t>(s)] = im.fx;
    fxScenes_[static_cast<std::size_t>(s)].scene = static_cast<std::uint8_t>(s);
    installedScenes_ = static_cast<std::uint16_t>(installedScenes_ | 1u << s);
    if (s == currentScene())
        activateScene(s);
}

void Engine::setPatternMask(int scene, int pattern, bool solo, std::uint16_t mask) noexcept
{
    const int s = scene & (kScenes - 1), p = pattern & (seq::kPatterns - 1);
    switcher_.setPatternMuteSolo(s, p, solo ? switcher_.patternMute(s, p) : mask, solo ? mask : switcher_.patternSolo(s, p));
}

void Engine::activateScene(int s, std::uint16_t heard) noexcept
{
    s &= kScenes - 1;
    for (int t = 0; t < kTracks; ++t)
    {
        auto& src = sources_.sample(t);
        src.setSample(samples_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)]);
        src.setPlayback(playback_.at(s, t));
        sources_.envelopes().setParams(t, env_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)],
                                       ctx_.bpm > 0.0 ? ctx_.bpm : transport_.bpm());
    }
    for (int t = 0; t < kTracks; ++t)
    {
        const voice::SliceMap* m = sliceMaps_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)];
        sources_.sample(t).setSliceMap(m);
        slicePads_.setMap(t, m);
        sources_.sample(t).voice().setWaveTable(waveTables_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)]);
    }
    // The outgoing scene's instruments fade (InstrumentSource.h), those of its muted tracks unheard.
    for (int t = 0; t < kTracks; ++t)
    {
        auto* next = instruments_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)];
        auto* old = sources_.instrument(t);
        if (old != nullptr && old != next)
        {
            midi_.leaveInstrument(t, *old); // a keyboard's sustain pedal is lifted on the one being left
            leaveStripBend(t, old);
        }
        sources_.setInstrument(t, next, true, (heard >> t & 1u) != 0);
        if (next != nullptr && next != old)
            returnStripBend(t, next);
    }
    for (int sl = 0; sl < fxbank::kFxSlots; ++sl) // PLUGIN slots: this scene's hosted effects (the others let go)
        fx_.setPlugin(sl, fxPlugins_[static_cast<std::size_t>(s)][static_cast<std::size_t>(sl)]);
    if (((installedScenes_ >> s) & 1u) != 0)
    {
        fx_.applyScene(fxScenes_[static_cast<std::size_t>(s)]);
        afs_.setConfig(afsScenes_[static_cast<std::size_t>(s)]); // AFS-007: the analog filter's routing per scene
    }
    outputs_.setScene(s);
    router_.setScene(s); // the new scene's track types, triggers, scales (and the MIDI stage's per-scene values)
    for (int t = 0; t < kTracks; ++t)
        sources_.freezeState(s, t, playback_.at(s, t).printed, sources_.type(t) == notes::TrackType::Plugin,
                             pluginKeys_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)]);
    selectFrozenRegions();
}

void Engine::selectFrozenRegions() noexcept
{
    const auto& timing = b_->timing;
    const auto* pattern = sequencer_.installed(timing.scene, timing.pattern);
    const std::uint16_t frozen = pattern ? pattern->frozenTracks : 0;
    const auto changed = static_cast<std::uint16_t>(appliedFrozen_ | frozen);
    appliedFrozen_ = frozen;
    if (! changed)
        return;
    for (int t = 0; t < kTracks; ++t)
    {
        if (! (changed & (1u << t)))
            continue;
        auto playback = playback_.at(timing.scene, t);
        if (frozen & (1u << t))
        {
            const auto region = pattern->prints[t];
            playback.region.start = region.start;
            playback.region.length = region.length;
            playback.bypass = region.length <= 0;
        }
        sources_.sample(t).setPlayback(playback);
    }
}

void Engine::setSample(int s, int t, const voice::SampleBuffer* buffer, bool keepVoice) noexcept
{
    s &= kScenes - 1;
    t &= kTracks - 1;
    auto& slot = samples_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)];
    const voice::SampleBuffer* old = slot;
    slot = buffer;
    if (s == currentScene())
    {
        sources_.sample(t).setSample(buffer, keepVoice && buffer != nullptr && sampling_.liveLooping(s, t));
        if (old != buffer && buffer && transport_.playing())
            sequencer_.sampleArrived(s, t);
    }
    if (old != nullptr)
        dsp::release(old);
}

namespace
{
// One block of a channel, silence without a source: each connected device channel needs all 64 frames every block.
// The ARMv7 runtime's general copy and fill take longer.
inline void moveBlock(float* dst, const float* src) noexcept
{
    static_assert(kBlockFrames % 8 == 0);
    if (src != nullptr)
        for (int i = 0; i < kBlockFrames; i += 8)
            base::simd::storeNext(dst, base::simd::loadNext(src));
    else
        for (int i = 0; i < kBlockFrames; i += 8)
            base::simd::storeNext(dst, base::simd::F32x8::splat(0.0f));
}

bool validFxSlot(int slot) noexcept { return slot >= 0 && slot < fxbank::kFxSlots; }
} // namespace

void Engine::setFxSettings(int s, int slot, const fxbank::FxSlotSettings& next) noexcept
{
    if (! validFxSlot(slot) || s < 0 || s >= kScenes)
        return;
    auto& old = fxScenes_[static_cast<std::size_t>(s)].slot[static_cast<std::size_t>(slot)];
    const bool changedType = old.type != next.type;
    if (changedType)
        setFxType(s, slot, next.type);
    if (old.bypass != next.bypass)
        setFxBypass(s, slot, next.bypass != 0);
    if (next.type < 0)
        return;
    // Use the existing live parameter path. In particular setKnob keeps a
    // currently latched/locked value audible while changing its stored value.
    // Unchanged knobs/options must not restart ramps or disturb a RING tail.
    for (int i = 0; i < fxbank::kSlotOptions; ++i)
        if (((next.optionMask >> i) & 1u) != 0 &&
            (changedType || ((old.optionMask >> i) & 1u) == 0 || old.options[i] != next.options[i]))
            setFxOption(s, slot, next.type, i, next.options[i]);
    const auto* shell = fx_.slot(slot).shell(next.type);
    const int count = shell ? std::max(base::kEffectPage, shell->paramCount()) : base::kEffectPage;
    for (int k = 0; k < count; ++k)
        if (changedType || old.params[k] != next.params[k])
            setFxKnob(s, slot, next.type, k, next.params[k]);
    old.optionMask = next.optionMask;
}

void Engine::setFxType(int s, int slot, int type) noexcept
{
    if (! validFxSlot(slot))
        return;
    s &= kScenes - 1;
    auto& st = fxScenes_[static_cast<std::size_t>(s)].slot[static_cast<std::size_t>(slot)];
    if (st.type != type)
    {
        st.type = static_cast<std::int8_t>(type < 0 ? -1 : type);
        st.optionMask = 0; // the old type's options do not apply to the new one
        for (auto& v : st.params)
            v = 0.0f;
        if (const auto* shell = fx_.slot(slot).shell(type))
            for (int k = 0; k < std::max(base::kEffectPage, shell->paramCount()); ++k)
                st.params[k] = fx_.stored(slot, type, k); // the bank's stored values of that type (FX-006)
    }
    if (s == currentScene())
        fx_.setType(slot, type);
}

void Engine::setFxBypass(int s, int slot, bool on) noexcept
{
    if (! validFxSlot(slot))
        return;
    s &= kScenes - 1;
    fxScenes_[static_cast<std::size_t>(s)].slot[static_cast<std::size_t>(slot)].bypass = on ? 1 : 0;
    if (s == currentScene())
        fx_.setBypass(slot, on);
}

void Engine::setFxKnob(int s, int slot, int type, int k, float v01) noexcept
{
    if (! validFxSlot(slot) || k < 0 || k >= base::kEffectKnobs)
        return;
    s &= kScenes - 1;
    auto& st = fxScenes_[static_cast<std::size_t>(s)].slot[static_cast<std::size_t>(slot)];
    if (st.type == type)
        st.params[k] = v01 < 0.0f ? 0.0f : (v01 > 1.0f ? 1.0f : v01);
    if (s == currentScene())
        fx_.setKnob(slot, type, k, v01);
}

void Engine::setFxOption(int s, int slot, int type, int which, int v) noexcept
{
    if (! validFxSlot(slot) || which < 0 || which >= fxbank::kSlotOptions)
        return;
    s &= kScenes - 1;
    auto& st = fxScenes_[static_cast<std::size_t>(s)].slot[static_cast<std::size_t>(slot)];
    if (st.type == type)
    {
        st.options[which] = static_cast<std::int16_t>(v);
        st.optionMask = static_cast<std::uint8_t>(st.optionMask | 1u << which);
    }
    if (s == currentScene())
        fx_.setOption(slot, type, which, v);
}

void Engine::setFxOptionLive(int s, int slot, int type, int which, int v) noexcept
{
    if (! validFxSlot(slot) || type < 0 || which < 0 || which >= fxbank::kSlotOptions)
        return;
    s &= kScenes - 1;
    if (s != currentScene())
        return;
    fx_.setOption(slot, type, which, v);
}

void Engine::setFxMode(int s, int mode) noexcept
{
    s &= kScenes - 1;
    fxScenes_[static_cast<std::size_t>(s)].fxMode = static_cast<std::uint8_t>(mode);
    if (s == currentScene())
        fx_.setFxMode(::fx::fxModeFromValue(mode));
}

void Engine::setInstrument(int s, int t, sources::InstrumentSource* inst) noexcept
{
    s &= kScenes - 1;
    t &= kTracks - 1;
    auto& slot = instruments_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)];
    sources::InstrumentSource* old = slot;
    slot = inst;
    if (s == currentScene())
        sources_.setInstrument(t, inst, false); // the old one is being retired: no fade
    if (old != nullptr && old != inst)
        sources_.forget(old);
}

void Engine::setFxPlugin(int s, int slot, fxbank::FxPlugin* node) noexcept
{
    if (! validFxSlot(slot))
        return;
    s &= kScenes - 1;
    fxPlugins_[static_cast<std::size_t>(s)][static_cast<std::size_t>(slot)] = node;
    if (s == currentScene())
        fx_.setPlugin(slot, node);
}

fxbank::FxPlugin* Engine::fxPlugin(int s, int slot) const noexcept
{
    return validFxSlot(slot) ? fxPlugins_[static_cast<std::size_t>(s & (kScenes - 1))][static_cast<std::size_t>(slot)]
                             : nullptr;
}

void Engine::clearFxPlugins() noexcept
{
    for (auto& scene : fxPlugins_)
        scene.fill(nullptr);
    fx_.clearPlugins();
}

void Engine::setSliceMap(int s, int t, const voice::SliceMap* map) noexcept
{
    s &= kScenes - 1;
    t &= kTracks - 1;
    sliceMaps_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)] = map;
    if (s == currentScene())
    {
        sources_.sample(t).setSliceMap(map, true);
        slicePads_.setMap(t, map);
    }
}

void Engine::setWaveTable(int s, int t, const voice::wave::WaveTable* table) noexcept
{
    s &= kScenes - 1;
    t &= kTracks - 1;
    waveTables_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)] = table;
    if (s == currentScene())
        sources_.sample(t).voice().setWaveTable(table);
}

void Engine::exchangeTracks(int s, int a, int b) noexcept
{
    s &= kScenes - 1;
    a &= kTracks - 1;
    b &= kTracks - 1;
    if (a == b)
        return;
    events_.exchanged(); // what the stages push from here on names the tracks as they are after it
    const auto sc = static_cast<std::size_t>(s);
    const auto ia = static_cast<std::size_t>(a), ib = static_cast<std::size_t>(b);
    // Pointers with their references: exchanged as they are (no retain / release, nothing retired). The image
    // installed next carries the rest of the scene's per-track tables (playback, envelope, strips, routing, FX).
    std::swap(samples_[sc][ia], samples_[sc][ib]);
    std::swap(sliceMaps_[sc][ia], sliceMaps_[sc][ib]);
    std::swap(waveTables_[sc][ia], waveTables_[sc][ib]); // the current scene's voices take theirs along
    std::swap(instruments_[sc][ia], instruments_[sc][ib]);
    for (int u = 0; u < fxbank::kInsertUnits; ++u) // the PLUGIN inserts' hosted effects
        std::swap(fxPlugins_[sc][static_cast<std::size_t>(fxbank::insertSlot(a, u))],
                  fxPlugins_[sc][static_cast<std::size_t>(fxbank::insertSlot(b, u))]);
    exchangeStageTracks(s, a, b);
}

void Engine::setPlayback(int s, int t, const voice::PlaybackParams& p) noexcept
{
    playback_.at(s, t) = p;
    if ((s & (kScenes - 1)) == currentScene())
        sources_.sample(t).setPlayback(p);
}

void Engine::setPlaybackField(int s, int t, voice::PlaybackField f, float value) noexcept
{
    auto p = playback_.at(s, t);
    voice::setField(p, f, value);
    setPlayback(s, t, p);
}

void Engine::setEnvelope(int s, int t, const mod::AmpEnvParams& p) noexcept
{
    s &= kScenes - 1;
    t &= kTracks - 1;
    env_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)] = p;
    if (s == currentScene())
        sources_.envelopes().setParams(t, p, ctx_.bpm > 0.0 ? ctx_.bpm : transport_.bpm());
}

void Engine::setMode2000(bool on) noexcept
{
    sources_.setMode2000(on);
    refreshSoundModeOutput();
}

void Engine::setStockPlayback(bool on) noexcept
{
    stockPlayback_ = on;
    sources_.setStockPlayback(on);
    refreshSoundModeOutput();
}

void Engine::refreshSoundModeOutput() noexcept
{
    const bool stock = stockPlayback_ && ! std::as_const(sources_).envelopes().mode2000();
    outputs_.setStockPlayback(stock);
    mixer_.setStockPlayback(stock);
}

int Engine::heardOffset(std::int64_t timeNs) const noexcept
{
    const auto& clock = midi_.clock();
    const auto& a = clock.anchor();
    if (clock.synthetic() || ! a.valid || a.nsPerFrame <= 0.0)
        return 0;
    const double blockStart = static_cast<double>(ctx_.blockIndex) * kBlockFrames;
    const double produced = timeNs > 0 ? clock.frameOf(timeNs) : blockStart; // the frame being rendered then
    const double heard = produced - static_cast<double>(a.leadNs) / a.nsPerFrame;
    return static_cast<int>(std::lround(std::clamp(heard - blockStart, -static_cast<double>(kMaxHeardLag), 0.0)));
}

// ---- the period adapter ----

// The master's delay after the render: the analog filter's loop while ACTIVE on MASTER (step 11; not OUT 1-2 in 8CH,
// where MAIN does not pass the loop), its lag configured or measured (AnalogFilterSlot::masterLatencyFrames). The
// MIDI out and the followed clock lead by it, so they stay with what is heard. It moves by 1% of the period per period
// while playing (a clock tick's interval changes by < 1%), at once while stopped.
double Engine::nextSyncLead(int frames) const noexcept
{
    const double target = afsOnMain12_ ? 0.0 : static_cast<double>(afs_.masterLatencyFrames());
    if (! transport_.playing() || frames <= 0)
        return target;
    const double step = 0.01 * static_cast<double>(frames);
    return syncLead_ + std::clamp(target - syncLead_, -step, step);
}

void Engine::process(const AudioIO& io) noexcept
{
    syncLead_ = nextSyncLead(io.frames);
    midi_.beginPeriod(framesOut_, io.timeNs, io.frames, io.outputLatencyFrames, syncLead_, io.discontinuity);
    framesOut_ += io.frames > 0 ? io.frames : 0;
    const int numIn = std::min(io.numIn, kInputs);
    const int numOut = std::min(io.numOut, kOutputs);
    std::uint8_t direct = 0;
    for (int c = 0; io.out != nullptr && c < kDirectChannels && kDirectFirst + c < numOut; ++c)
        if (io.out[kDirectFirst + c] != nullptr)
            direct = static_cast<std::uint8_t>(direct | (1u << c));
    if (direct != directPresent_)
    {
        directPresent_ = direct;
        auto topology = config_.topology;
        topology.direct = direct;
        outputs_.setTopology(topology);
    }
    constexpr int fsPort = 2 * static_cast<int>(OutPort::FilterSend);
    filterTransportHealthy_ = io.filterTransportHealthy;
    filterSendPort_ =
        io.out != nullptr && numOut > fsPort + 1 && io.out[fsPort] != nullptr && io.out[fsPort + 1] != nullptr;
    constexpr double kNsPerFrame = 1e9 / base::kEngineRate;
    int done = 0;
    while (done < io.frames)
    {
        // A whole block that starts on both block boundaries (the unit's 64-frame periods always do) is written by
        // stepTaps straight into the device's buffers, with no copy through outBlock_. n and the frames are the same.
        bool directCopy = false;
        if (outPos_ == kBlockFrames)
        {
            directCopy = inFill_ == 0 && io.frames - done >= kBlockFrames && io.out != nullptr;
            if (directCopy)
                for (int c = 0; c < numOut; ++c)
                    directOut_[static_cast<std::size_t>(c)] = io.out[c] != nullptr ? io.out[c] + done : nullptr;
            ctx_.timeNs = io.timeNs != 0 ? io.timeNs + static_cast<std::int64_t>(done * kNsPerFrame) : 0;
            processBlock();
            directOut_.fill(nullptr);
            outPos_ = 0;
        }
        const int n = std::min(io.frames - done, std::min(kBlockFrames - outPos_, kBlockFrames - inFill_));
        // Outputs: the frames of the current engine block not handed out yet.
        for (int c = 0; c < numOut && ! directCopy; ++c)
        {
            float* dst = io.out[c];
            if (dst == nullptr)
                continue;
            if (outValid_[static_cast<std::size_t>(c)])
                std::memcpy(dst + done, (*outBlock_)[static_cast<std::size_t>(c)].data() + outPos_,
                            sizeof(float) * static_cast<std::size_t>(n));
            else
                std::memset(dst + done, 0, sizeof(float) * static_cast<std::size_t>(n));
        }
        // Inputs: collected for the next engine block (one block late).
        for (int c = 0; c < kInputs; ++c)
        {
            const float* src = c < numIn && io.in != nullptr ? io.in[c] : nullptr;
            auto& blk = (*inCollect_)[static_cast<std::size_t>(c)];
            if (src != nullptr)
            {
                if (n == kBlockFrames) // inFill_ is 0
                    moveBlock(blk.data(), src + done);
                else
                {
                    // A channel first seen mid-block still has old samples in its missing prefix.
                    if (inFill_ != 0 && ! inPresentCollect_[static_cast<std::size_t>(c)])
                        std::fill_n(blk.data(), inFill_, 0.0f);
                    std::memcpy(blk.data() + inFill_, src + done, sizeof(float) * static_cast<std::size_t>(n));
                }
                inPresentCollect_[static_cast<std::size_t>(c)] = true;
            }
            else if (inPresentCollect_[static_cast<std::size_t>(c)])
                std::memset(blk.data() + inFill_, 0, sizeof(float) * static_cast<std::size_t>(n)); // vanished mid-block
        }
        inFill_ += n;
        outPos_ += n;
        done += n;
        if (inFill_ == kBlockFrames)
        {
            std::swap(inCollect_, inReady_);
            inPresentReady_ = inPresentCollect_;
            inPresentCollect_.fill(false);
            inFill_ = 0;
        }
    }
    // The block in which most of the rack starts a note is the dearest of its pattern. The next one publishes for both.
    feedHeld_ = ! feedHeld_ && io.frames <= kBlockFrames && std::popcount(router_.duckMask()) >= kFeedHoldStarts;
    if (! feedHeld_)
        publishFeed();
}

void Engine::accumulateFeed() noexcept
{
    const auto& m = mixer_.meters();
    if (! mixer_.silentMeters())
    {
        peaksSettled_ = false;
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
        // Two stereo meters at a time. Keep the first operand on ties and unordered comparisons as std::max does.
        using base::simd::F32x4;
        static_assert(mix::kMeters % 2 == 0 && sizeof(F32x4) == 2 * sizeof(m.peak[0]));
        static_assert(sizeof(feedAcc_.peak) == sizeof(m.peak));
        const auto src = std::as_bytes(std::span {m.peak});
        const auto dst = std::as_writable_bytes(std::span {feedAcc_.peak});
        const bool fresh = feedFrames_ == 0;
        for (std::size_t offset = 0; offset < src.size(); offset += sizeof(F32x4))
        {
            // prepare() and each whole snapshot leave the accumulator at zero.
            F32x4 a = F32x4::zero(), b;
            if (! fresh)
                std::memcpy(&a, dst.data() + offset, sizeof a);
            std::memcpy(&b, src.data() + offset, sizeof b);
            const auto peak = select(greaterThan(b, a), b, a);
            std::memcpy(dst.data() + offset, &peak, sizeof peak);
        }
#else
        for (int k = 0; k < mix::kMeters; ++k)
            for (int c = 0; c < 2; ++c)
                feedAcc_.peak[k][c] = std::max(feedAcc_.peak[k][c], m.peak[k][c]);
#endif
    }
    feedAcc_.clip |= m.clip;
    constexpr auto phones = 2 * static_cast<std::size_t>(OutPort::Phones);
    feedAcc_.phones = outputs_.hasPhones();
    if (feedAcc_.phones && b_->port[phones] != nullptr) // null = silent
    {
        const auto p = mix::kernels::meter(b_->port[phones], b_->port[phones + 1], kBlockFrames, false);
        feedAcc_.phonesPeak[0] = std::max(feedAcc_.phonesPeak[0], p.peakL);
        feedAcc_.phonesPeak[1] = std::max(feedAcc_.phonesPeak[1], p.peakR);
    }
    const int xy = xyFx_.output();
    if (feedAcc_.xyOutput != xy)
        feedAcc_.xyPeak = {};
    feedAcc_.xyOutput = static_cast<std::uint8_t>(xy);
    if (xy > 0 && xyFx_.routedOutput() == xy)
    {
        const auto assign = mix::outAssignFromIndex(xy);
        const bool mono = assign.mono >= 0;
        const int first = mono ? assign.mono : 2 * assign.pair;
        for (int c = 0; c < (mono ? 1 : 2); ++c)
        {
            const float* p = b_->port[static_cast<std::size_t>(first + c)];
            if (p != nullptr)
                feedAcc_.xyPeak[c] = std::max(feedAcc_.xyPeak[c], dsp::peakAbs(p, kBlockFrames));
        }
    }
    feedFrames_ += kBlockFrames;
}

namespace
{
// Keep the source and destination as separate pointers. When inlined on ARMv7 the
// compiler recomputes the offset between the two Engine members on every atomic store.
APP_NOINLINE void storeUiFeed(base::rt::SeqLock<UiFeed>& feed, const UiFeed& value, bool marksChanged,
                              bool meterChanged) noexcept
{
    if (marksChanged)
        feed.store(value);
    else if (meterChanged)
        feed.storePrefix<offsetof(UiFeed, resynth)>(value);
    else
        feed.storePrefix<offsetof(UiFeed, meter)>(value);
}
APP_NOINLINE void storeUiClock(base::rt::SeqLock<UiFeed>& feed, const UiFeed& value) noexcept
{
    feed.storePrefix<offsetof(UiFeed, peak)>(value);
}
} // namespace

bool Engine::collectClock() noexcept
{
    auto& f = feedAcc_;
    if (! sourcesIdle_ || ! positionsIdle_)
    {
        for (int t = 0; t < kTracks; ++t)
            f.position[static_cast<std::size_t>(t)] = std::as_const(sources_).sample(t).playPosition();
        positionsIdle_ = sourcesIdle_;
    }
    f.blocks = ctx_.blockIndex;
    f.auditionFrame = preview_.auditionFrame();
    f.ppq = transport_.ppq();
    f.patternStartPpq = b_->timing.patternStartPpq;
    f.phaseOriginPpq = sequencer_.phaseOrigin();
    f.patternPass = sequencer_.patternPass();
    f.runStartPpq = sequencer_.runStart();
    f.bpm = static_cast<float>(transport_.bpm());
    f.patternStep = f.ppq > 0.0 ? static_cast<std::uint8_t>(switcher_.stepAt(f.ppq)) : 0;
    const bool playing = transport_.playing();
    f.heardPpq = f.ppq;
    if (playing)
    {
        // The playhead is what is heard: the render's position less the output latency (the MIDI clock's lead).
        const auto& a = midi_.clock().anchor();
        const double lead = midi_.clock().synthetic() || a.nsPerFrame <= 0.0
                                ? 0.0
                                : static_cast<double>(a.leadNs) / a.nsPerFrame;
        const double ppf = transport_.bpm() / (60.0 * config_.sampleRate);
        f.heardPpq = std::max(0.0, f.ppq - lead * ppf);
    }
    const auto scene = b_->timing.scene;
    const auto pattern = b_->timing.pattern;
    const auto& queued = switcher_.state();
    const bool changed = playing != f.playing || scene != f.scene || pattern != f.pattern ||
                         queued.pendingScene != f.pendingScene || queued.pendingPattern != f.pendingPattern;
    f.playing = playing;
    f.scene = scene;
    f.pattern = pattern;
    f.pendingScene = queued.pendingScene;
    f.pendingPattern = queued.pendingPattern;
    return changed;
}

void Engine::publishFeed() noexcept
{
    if (! collectClock() && feedFrames_ < config_.feedFrames)
    {
        storeUiClock(feed_, feedAcc_);
        return;
    }
    bool marksChanged = false;
    for (int t = 0; t < kTracks; ++t)
    {
        const auto& v = std::as_const(sources_).sample(t).voice();
        auto& marks = feedAcc_.resynth[static_cast<std::size_t>(t)];
        if ((v.playMode() == voice::StretchMode::Grain || v.playMode() == voice::StretchMode::Wave) && v.mainActive())
        {
            v.resynth().marks(marks, v.sample() != nullptr ? v.sample()->frames : 0);
            marksChanged = true;
        }
        else if (marks.head >= 0.0f || marks.count != 0)
        {
            marks = {};
            marksChanged = true; // publish the final clear before omitting the unchanged marks
        }
    }
    feedAcc_.genSeed = sequencer_.chanceSeed();
    feedAcc_.genPerformance = sequencer_.performanceStatus();
    feedAcc_.genPerformancesEnded = sequencer_.performancesEnded();
    const auto* bar = sequencer_.lastGenBar();
    feedAcc_.genBarReady = bar != nullptr;
    if (bar)
    {
        feedAcc_.genPlayed = bar->played;
        feedAcc_.genRolls = bar->rolls;
        drums_.addTo(feedAcc_.genPlayed, feedAcc_.genRolls);
    }
    feedAcc_.genStarts = sequencer_.chanceStarts();
    // The roll has no growing notes outside record. Avoid clearing the temporary array on every snapshot.
    feedAcc_.numHeldNotes = 0;
    if (sequencer_.armed())
    {
        std::array<seq::HeldNote, UiFeed::kMaxHeldNotes> held;
        const int numHeld = sequencer_.heldNotes(feedAcc_.scene, feedAcc_.pattern, held);
        for (std::size_t i = 0; i < static_cast<std::size_t>(numHeld); ++i)
            feedAcc_.heldNotes[i] = {held[i].track, held[i].step, held[i].semitones, held[i].pitched,
                                     held[i].ownTranspose,
                                     static_cast<float>(std::max(0.0, feedAcc_.heardPpq - held[i].onPpq) /
                                                        seq::Sequencer::kStepPpq)};
        feedAcc_.numHeldNotes = static_cast<std::uint8_t>(numHeld);
    }
    feedAcc_.xfadePos = xfader_.position();
    feedAcc_.xfadeAuto = xfader_.autoRunning();
    feedAcc_.xfadeEngaged = xfader_.engaged();
    feedAcc_.xfadeProgress = xfader_.autoProgress();
    for (int t = 0; t < kTracks; ++t)
        feedAcc_.xfadeGain[static_cast<std::size_t>(t)] = xfader_.gain(t);
    feedAcc_.ownTranspose = router_.ownTranspose();
    feedAcc_.ribbonTargets = ribbon_.targetTracks();
    feedAcc_.stripArmed = touchArp_.enabled();
    feedAcc_.stripTaken = xfader_.stripEnabled() || xyFx_.stripEnabled();
    feedAcc_.stripNotes = touchArp_.size();
    feedAcc_.stripChord = touchArp_.chord();
    feedAcc_.stripLinkedChord = touchArp_.linkedChord();
    if (touchArp_.padScale())
    {
        feedAcc_.stripRootPads = touchArp_.rootPads();
        for (int pad = 0; pad < base::kPads; ++pad)
            feedAcc_.stripPadKeys[static_cast<std::size_t>(pad)] = static_cast<std::uint8_t>(touchArp_.padKey(pad));
    }
    else
        feedAcc_.stripRootPads.reset();
    feedAcc_.stripStep = touchArp_.playhead();
    feedAcc_.stripTrack = touchArp_.track();
    feedAcc_.stripBank = ribbon_.userBank();
    feedAcc_.stripMarks = feedAcc_.stripStep < 0 ? params::display::TouchArpMarks{} : touchArp_.marks();
    feedAcc_.stripPosition = ribbon_.effectivePosition();
    for (int i = 0; i < model::kRibbonItems; ++i)
        feedAcc_.stripValues[static_cast<std::size_t>(i)] = ribbon_.mapped(i);
    feedAcc_.scratchStripLeds =
        ribbon_.scratchActive() && ! xfader_.stripEnabled() && ! xyFx_.stripEnabled() ? ribbon_.ledMask() : 0;
    const auto row = arranger_.playing();
    feedAcc_.arrangerRow = row.row;
    feedAcc_.arrangerRemaining = row.remaining;
    feedAcc_.arrangerRepeats = row.repeats;
    feedAcc_.chainActive = chain_.active();
    feedAcc_.chainNext = static_cast<std::int8_t>(chain_.next());
    feedAcc_.afsOver = afs_.overLevel();
    feedAcc_.afsLatency = afs_.measuredLatency();
    feedAcc_.afsPings = afs_.pingCount();
    feedAcc_.afsLoop = afs_.loopAvailable();
    feedAcc_.afsLooping = afs_.looping();
    feedAcc_.xyOutputs = outputs_.xyOutputs(outputs_.router().pendingMode());
    feedAcc_.xyActive = xyFx_.routedOutput() == xyFx_.output() && (xyFx_.engaged() || xyFx_.rolling());
    feedAcc_.xyMarbleSteps = xyFx_.marbleSteps();
    feedAcc_.xyX = xyFx_.x();
    feedAcc_.xyY = xyFx_.y();
    fx_.publish(feedAcc_.fx);
    auto& meter = feedAcc_.meter;
    const auto point = ! afs_.active()                       ? mix::MeterFilterPoint::Off
                       : afs_.route() != afs::Route::Master ? mix::MeterFilterPoint::Track
                       : afsOnMain12_                       ? mix::MeterFilterPoint::Out12
                                                            : mix::MeterFilterPoint::Master;
    const auto track = static_cast<std::int8_t>(afs_.track());
    const bool meterChanged = masterMeter_.updateFeed(meter) || meter.filterPoint != point || meter.filterTrack != track;
    meter.filterPoint = point;
    meter.filterTrack = track;
    fx_.publishInserts(router_.padState().selected, feedAcc_.fxInserts);
    mix::publishTrackLive(mixer_, sources_, feedAcc_.trackLive, mixer_.takeLevelChanges());
    feedAcc_.midiActivity = midi_.out().activity();
    feedAcc_.scalePads = midi_.scalePadHits();
    for (int t = 0; t < kTracks; ++t)
        feedAcc_.trackHits[static_cast<std::size_t>(t)] = router_.hits(t);
    feedAcc_.syncSource = static_cast<std::uint8_t>(midi_.syncSource());
    feedAcc_.syncBpm = midi_.syncTempo();
    feedAcc_.syncLost = midi_.syncLost();
    feedAcc_.periodFrames = midi_.clock().periodFrames();
    {
        const auto& a = midi_.clock().anchor();
        const double lead = midi_.clock().synthetic() || a.nsPerFrame <= 0.0
                                ? 0.0
                                : static_cast<double>(a.leadNs) / a.nsPerFrame - midi_.syncLead();
        feedAcc_.leadFrames = static_cast<std::int32_t>(std::lround(lead)); // the device's: AudioBeatSync adds the loop's
    }
    if (! peaksSettled_)
        peakHold_.period(feedAcc_.peak, feedFrames_);
    const bool taken = peaksTaken_.load(std::memory_order_relaxed) == feedAcc_.publishes;
    peakCarry_.period(feedAcc_.peak, taken, feedFrames_, peaksSettled_);
    if (carriedXy_ != feedAcc_.xyOutput || carriedSlot_ != feedAcc_.fx.meteredSlot) // another signal
        otherCarry_.clear();
    carriedXy_ = feedAcc_.xyOutput;
    carriedSlot_ = feedAcc_.fx.meteredSlot;
    auto& fx = feedAcc_.fx;
    float other[5][2] {{feedAcc_.xyPeak[0], feedAcc_.xyPeak[1]}, {feedAcc_.phonesPeak[0], feedAcc_.phonesPeak[1]},
                       {fx.inPeak[0], fx.inPeak[1]}, {fx.outPeak[0], fx.outPeak[1]}, {fx.telemetry[0], 0.0f}};
    otherCarry_.period(other, taken, feedFrames_);
    for (std::size_t c = 0; c < 2; ++c)
    {
        feedAcc_.xyPeak[c] = other[0][c];
        feedAcc_.phonesPeak[c] = other[1][c];
        fx.inPeak[c] = other[2][c];
        fx.outPeak[c] = other[3][c];
    }
    fx.telemetry[0] = other[4][0];
    ++feedAcc_.publishes;
    feedFrames_ = 0;
    if (! peaksSettled_)
        for (int k = 0; k < mix::kMeters; ++k)
            for (int c = 0; c < 2; ++c)
                feedAcc_.peakHold[k][c] = peakHold_.value(k, c);
    storeUiFeed(feed_, feedAcc_, marksChanged, meterChanged);
    feedAcc_.clip = 0;
    feedAcc_.xyPeak = {};
    feedAcc_.phonesPeak = {};
    if (! peaksSettled_)
    {
        // Carry and hold can outlast the last sounding block. Publish their final clear first.
        if (mixer_.silentMeters())
        {
            constexpr float zeros[mix::kMeters][2] {};
            peaksSettled_ = std::memcmp(feedAcc_.peakHold, zeros, sizeof zeros) == 0 &&
                            std::memcmp(feedAcc_.peak, zeros, sizeof zeros) == 0;
        }
        std::memset(feedAcc_.peak, 0, sizeof(feedAcc_.peak));
    }
}

// ---- one engine block ----

void Engine::processBlock() noexcept
{
    if (measureDsp_)
    {
        const auto drainStart = base::os::monotonicNs();
        stepDrain();                               // 1
        const auto drainNs = base::os::monotonicNs() - drainStart;
        dspTiming_.drain.add(drainNs);
        if (drainNs > dspTiming_.slowestDrainNs) // the run's longest drain, and its block
        {
            dspTiming_.slowestDrainNs = drainNs;
            dspTiming_.slowestDrainAtBlock = ctx_.blockIndex;
        }
    }
    else
        stepDrain();                               // 1
    stepEvents();
    if (measureDsp_)
    {
        const auto tracks = base::os::monotonicNs();
        stepTracks();
        const auto send = base::os::monotonicNs();
        stepSend();
        const auto master = base::os::monotonicNs();
        stepMaster();
        const auto end = base::os::monotonicNs();
        dspTiming_.tracks.add(send - tracks);
        dspTiming_.send.add(master - send);
        dspTiming_.master.add(end - master);
    }
    else
    {
        stepTracks();                              // 9
        stepSend();                                // 10
        stepMaster();                              // 11
    }
    stepOutputs();                                 // 12
    stepTaps();                                    // 13 (14: the events are pushed by the stages as they happen)
    accumulateFeed();
    nextBlock();
}

void Engine::processInstrumentBlock() noexcept
{
    midi_.beginPeriod(framesOut_, 0, kBlockFrames, 0);
    framesOut_ += kBlockFrames;
    stepDrain();
    stepEvents();
    // The tap is in the instrument itself. Drain every source's queued events, including peers
    // that can choke the instrument, and stop before the channel strips and output buses.
    for (int t = 0; t < kTracks; ++t)
    {
        auto& block = b_->track[static_cast<std::size_t>(t)];
        sources_.render(t, b_->inputs.data(), static_cast<int>(b_->inputs.size()), block.l, block.r);
    }
    nextBlock();
}

void Engine::nextBlock() noexcept
{
    ++ctx_.blockIndex;
    // It runs with the transport, and on from there when that stops: a synced DECK that plays over a STOP keeps its beat.
    ctx_.beats = ctx_.ppqEnd != ctx_.ppqStart ? ctx_.ppqEnd
                                              : ctx_.beats + ctx_.bpm * kBlockFrames / (60.0 * ctx_.sampleRate);
}

void Engine::stepEvents() noexcept
{
    stepInputs();                                  // 2
    stepMidiIn();                                  // 3
    stepTransport();                               // 4–5 (the sync correction runs inside the transport's advance)
    const auto sampleScaleHits = stepProducers();  // 6
    stepModulation();                              // 7
    midi_.processOut(ctx_, sampleScaleHits);       // 8
    sources_.setStepsMuted(mixer_.stepsMutedMask());
    sources_.finishHandovers();                    // (UNFREEZE at a top: before the tracks render on their threads)
}

void Engine::stepDrain() noexcept
{
    if (drain_ != nullptr)
        drain_(drainUser_, *this);
}

void Engine::stepInputs() noexcept
{
    auto& b = *b_;
    for (int c = 0; c < kInputs; ++c)
        b.inputs[static_cast<std::size_t>(c)] =
            inPresentReady_[static_cast<std::size_t>(c)] ? (*inReady_)[static_cast<std::size_t>(c)].data() : nullptr;
    // Before SamplingStage::input: its limiter replaces a shaped channel's pointer with a processed copy.
    dryLineIn_ = {b.inputs[model::input::kInLineL], b.inputs[model::input::kInLineR]};
    sampling_.input(b);
    if (inputTapUsers_.load(std::memory_order_relaxed) > 0) // AUDIO INPUT BPM, AUDIO IN sync
    {
        const auto origin = static_cast<std::int64_t>(ctx_.blockIndex) * kBlockFrames - inputTap_->head();
        if (origin != inputTapOrigin_.load(std::memory_order_relaxed))
            inputTapOrigin_.store(origin, std::memory_order_release); // before the write publishes the head
        auto c = model::input::decode(inputTapSource_.load(std::memory_order_relaxed));
        if (c.special) // L+R summed / RESAMPLE: not a tap source
            c = model::input::decode(model::input::kCodeLine);
        const float* l = b.inputs[static_cast<std::size_t>(c.left)];
        const float* r = b.inputs[static_cast<std::size_t>(c.right)];
        if (l != nullptr && r != nullptr)
            inputTap_->write(l, r, kBlockFrames);
        else
            inputTap_->write(silence_.data(), nullptr, kBlockFrames);
    }
}

void Engine::stepMidiIn() noexcept { midi_.processIn(ctx_); }

void Engine::fadeSamples(StopSamples mode, bool paused) noexcept
{
    for (int t = 0; t < kTracks; ++t)
        if (sources_.sample(t).stopPlayback(mode == StopSamples::Loops))
            router_.trackSilent(t); // a TOGGLE pad whose loop was cut starts it again on its next hit
    sampling_.stopLivePlayback(paused);
}

void Engine::stepTransport() noexcept
{
    auto& b = *b_;
    ctx_.sampleRate = config_.sampleRate;
    ctx_.frames = kBlockFrames;
    // PAD STARTS SEQ (SEQ-047): the hit the sequencer took on step 1 while stopped starts the transport, as PLAY would
    // (not while a MIDI clock's START owns it: the bridge's drain refuses PLAY then too).
    if (sequencer_.takeStartRequest() && ! midi_.clockStarts() && ! transport_.playing())
        transport_.command(TransportCmd {TransportCmd::Play, 0.0});
    // The sequencer owns the sampler clock. A synced PLAY can join its bar.
    ctx_.internalDeckClock = midi_.syncSource() == midi_rt::SyncSource::Internal && ! transport_.preCount();
    ctx_.deckStartBars = deckStartBars_.load(std::memory_order_relaxed);
    transport_.process(ctx_, b);
    ctx_.releaseInstrumentsThisBlock = false;
    if (ctx_.stoppedThisBlock || ctx_.hardStopThisBlock)
        router_.cancelAttacks();
    if (ctx_.hardStopThisBlock)
    {
        // Fade the voices already sounding and cancel deferred starts before routing this block's notes.
        for (int t = 0; t < kTracks; ++t)
        {
            sources_.sample(t).stopPlayback(false);
            router_.trackSilent(t);
        }
        sampling_.stopLivePlayback(); // a LOOP AFTER REC take plays again from the next PLAY's boundary
        ribbon_.stopRepeats();
        sources_.transportStopped(true);
        preview_.stop();
        fx_.silenceAndClear();
        // GATE PLAY's release leaves a held XY effect on; one let go and still ringing out over RELEASE, or a knob's
        // moment, is cut with the rest.
        if (! transport_.transport().cueStopThisBlock() || ! xyFx_.held())
            xyFx_.stop();
    }
    else if (! ctx_.playing && ! midi_.startPending() &&
             transport_.transport().stopAction() == transport::StopAction::Loops)
    {
        // The first STOP, before this block's notes are routed. A restart leaves loops and REPEAT going: a Stop(1)
        // and a PLAY in one drain, or a MIDI Start while playing (following a clock, it waits stopped for a tick).
        ctx_.releaseInstrumentsThisBlock = true;
        if (stopSamples_ != StopSamples::PlayOn)
            fadeSamples(stopSamples_);
        if (stopSamples_ == StopSamples::All)
            preview_.stop();
        if (stopCutsRepeat_) // FIRST PRESS CUTS REPEAT: the strip's REPEAT stops until a new hit
            ribbon_.stopRepeats();
        sources_.transportStopped(false);
    }
    else if (! ctx_.playing && ! midi_.startPending() &&
             transport_.transport().stopAction() == transport::StopAction::PauseLoops)
        fadeSamples(StopSamples::Loops, true); // the PLAY key's pause fades loops while the transport position is held
    if (follow_.process(ctx_, b.timing, switcher_, chain_, arranger_.engaged(), sequencer_)) // FOLLOW ACTIONS: STOP
        transport_.command(TransportCmd {TransportCmd::Stop, 1.0});
    chain_.setSuspended(arranger_.suspendsChain());
    chain_.process(ctx_, b.timing, switcher_, chainPlan_);
    arranger_.process(ctx_, b.timing, switcher_, transport_, arrangementPlan_);
    const double tempoBefore = transport_.bpm();
    const std::uint16_t heard = mixer_.audibleMask(); // the switch brings the new scene's mutes
    const auto r = switcher_.process(ctx_, b.timing, transport_, mixer_, events_);
    arranger_.afterSwitch(ctx_, b.timing, transport_, tempoBefore);
    // A take of bars that starts at this switch, or at the queued one, lasts them at the tempo set there (SCENE BPM, an
    // arrangement row's: the transport runs at it from the next block start; ctx_ keeps this block's).
    b.timing.boundary.barBpm = b.timing.boundary.has ? transport_.transport().barBpm() : 0.0;
    const auto queuedBpm = static_cast<double>(switcher_.queuedSceneBpm());
    b.timing.nextSwitchBarBpm = queuedBpm > 0.0 ? transport_.transport().barBpmAt(queuedBpm) : 0.0;
    if (r.sceneChanged)
    {
        activateScene(b.timing.scene, heard);
        if (r.frame > 0)
            for (int t = 0; t < kTracks; ++t)
                sources_.thru(t).scheduleInput(r.frame);
    }
    else if (r.switched)
        selectFrozenRegions();
    // A STOP (or PAUSE) fades a frozen track's print out: the release tails its notes would ring with are not in it.
    if ((ctx_.stoppedThisBlock || ctx_.hardStopThisBlock) && appliedFrozen_)
        for (unsigned lanes = appliedFrozen_; lanes; lanes &= lanes - 1)
            sources_.sample(__builtin_ctz(lanes)).stop();
    // LATCH locks end when the transport starts or stops and when another pattern or scene plays (lock end modes). At a
    // switch the old pattern's steps before its frame are routed after this (stepProducers): the mixer and the FX
    // locks (stepModulation) end their latches at the switch frame, after those steps, also in the block a start
    // (CONTINUE) plays the old pattern's last steps in. Those steps' ratchet repeats after it do not latch the mixer
    // again (the FX locks ignore repeats).
    const bool otherPattern = r.switched && (r.sceneChanged || switcher_.previous().pattern != switcher_.state().pattern);
    if (ctx_.startedThisBlock || ctx_.stoppedThisBlock)
    {
        mixer_.releaseHolds(0);
        fx_.releaseLatches();
    }
    if (otherPattern)
    {
        mixer_.releaseHoldsAt(r.frame);
        fxReleaseAt_ = r.frame;
        perf_.retrig.endLatchesAt(r.frame, std::uint64_t {1} << mix::kLockVolume | std::uint64_t {1} << mix::kLockPan |
                                               std::uint64_t {1} << mix::kLockSend | std::uint64_t {1} << mix::kLockMute);
    }
    if (r.latched) // mute latch: the mutes of the scene that plays from r.frame (the model follows the event)
        landMutes(r, b.timing.scene);
}

// The latched tracks change by the message thread's rule (model/MuteLayers.h), on the engine's own two layers: SCENE
// memory changes the tracks' own mutes (an unmute also clears the track's pattern mutes in the scene), PATTERN memory
// the playing pattern's (an unmute of a track held by its own mute moves that mute to the scene's other patterns).
void Engine::landMutes(const seq::SwitchResult& r, int s) noexcept
{
    model::mutes::Layers was;
    for (int t = 0; t < kTracks; ++t)
        if (mixer_.strip(s, t).mute)
            was.scene = static_cast<std::uint16_t>(was.scene | 1u << t);
    for (int q = 0; q < seq::kPatterns; ++q)
        was.patterns[static_cast<std::size_t>(q)] = switcher_.patternMute(s, q);
    const int cur = switcher_.state().pattern;
    const auto memory = r.latchToPattern ? model::mutes::Memory::Pattern : model::mutes::Memory::Scene;
    const auto now = model::mutes::change(was, memory, cur, r.latchedMute, r.latchedUnmute);
    for (int q = 0; q < seq::kPatterns; ++q)
        if (const auto m = now.patterns[static_cast<std::size_t>(q)]; m != was.patterns[static_cast<std::size_t>(q)])
            switcher_.setPatternMuteSolo(s, q, m, switcher_.patternSolo(s, q));
    for (int t = 0; t < kTracks; ++t)
    {
        auto p = mixer_.strip(s, t);
        if (const bool mute = (now.scene >> t & 1u) != 0; p.mute != mute)
        {
            p.mute = mute;
            mixer_.setStrip(s, t, p, r.frame);
        }
    }
    if (const auto m = now.patterns[static_cast<std::size_t>(cur)]; m != was.patterns[static_cast<std::size_t>(cur)])
        mixer_.setPatternMuteSolo(m, switcher_.patternSolo(s, cur), r.frame); // the switcher's copy follows next block
}

std::uint16_t Engine::stepProducers() noexcept
{
    auto& b = *b_;
    const auto& tm = b.timing;
    const auto& pads = router_.padState();
    ribbon_.setSelectedTrack(pads.selected);
    if (ribbon_.mode() == mod::RibbonMode::Repeat)
        ribbon_.setGatedTracks(router_.gatedTracks());
    ribbon_.setGrid(tm.patternStartPpq, switcher_.currentLength() * 0.25, tm.boundary.has, tm.boundary.ppq, tm.preCount);
    liveQuant_.setGrid(tm.patternStartPpq, switcher_.currentLength() * 0.25, tm.boundary.has, tm.boundary.ppq, tm.preCount);
    ribbon_.quantizePadHits(ctx_, router_); // REPEAT engaged: a pad press plays on the grid (before any stage sees it)
    // The fade can finish before routing commits the pending mode later in this block.
    afsOnMain12_ = outputs_.router().modeForBlock() == mix::AssignMode::EightChannel;
    // Bar-synced recordings compensate the delay of the bus they actually capture. The stock tap in 8CH takes
    // OUT 1-2 through its analog loop and bypasses MASTER FX.
    const bool stockOut12 = afsOnMain12_ && stockPlayback_ && ! std::as_const(sources_).envelopes().mode2000();
    const int masterDelay = stockOut12 ? 0 : fx_.masterLatency();
    const int filterDelay = ! afsOnMain12_ || stockOut12 ? afs_.masterLatencyFrames() : 0;
    sampling_.setResampleLatency(masterDelay + filterDelay);
    sampling_.updateTrackLatency([this](int t) { return fx_.insertLatency(t) + afs_.trackLatencyFrames(t); });
    liveQuant_.takePresses(ctx_, router_);  // LIVE QNT: the remaining live pad presses wait for their grid line
    sampling_.schedule(ctx_, b.timing, switcher_, &router_, &sequencer_);
    if (ctx_.playing)
        for (unsigned lanes = appliedFrozen_; lanes; lanes &= lanes - 1)
        {
            const int t = __builtin_ctz(lanes);
            if (std::as_const(sources_).sample(t).needsPrintStretch(ctx_.bpm))
                sequencer_.sampleArrived(tm.scene, t);
        }
    if (ctx_.playing)
        for (int t = 0; t < kTracks; ++t)
            if (std::as_const(sources_).sample(t).carrying())
                sources_.sample(t).chaseCarryTempo(ctx_.bpm); // UNFREEZE's print up to the top, as a frozen track's
    stepMidiFxBegin();
    sources_.chaseThaws(ctx_.playing); // after the MIDI FX routing: a thawed track's chain plays its notes
    sources_.endOwnNotes(); // after the chase: a note it starts may end in this block
    const bool kits = drums_.begin(sequencer_, perf_, b.timing, ctx_.playing); // DRUM MACHINE
    if (kits)
    {
        drums_.collect(ctx_, b.timing, router_);
        drums_.sendEnds(router_);
    }
    sequencer_.collect(ctx_, b.timing, router_);
    slots_.wakeForNotes(router_.pendingEvents()); // the helper wakes while they are routed and prepared
    const auto top = sequencer_.top();
    sources_.handOver(top.frame, top.ppq, top.wrap, top.midPass, ctx_); // UNFREEZE: from the print to the plug-in
    for (const auto& print : sequencer_.printStarts())
        if (sources_.type(print.track) == notes::TrackType::Sample)
            sources_.sample(print.track)
                .startPrint(print.start, print.length, print.offset, print.frame, mixer_.stepsMuted(print.track),
                            print.tempo, ctx_.bpm, print.wrap);
    liveQuant_.collect(ctx_, router_); // LIVE QNT: before PerfStage reads the presses (a choke group's RETRIG cut)
    perf_.process(ctx_, b.timing, router_);
    if (kits && drums_.send(router_)) // after the rolls, as each kit places its own
        slots_.wakeForNotes(router_.pendingEvents());
    ribbon_.collect(ctx_, router_, router_.pendingEvents());
    const int scaleTrack = pads.selected;
    const bool scalePads =
        pads.mode == notes::PadMode::Scale && sources_.type(scaleTrack) == notes::TrackType::Sample;
    if (scalePads)
        sources_.beginScalePadHits(scaleTrack, router_.settings(tm.scene, scaleTrack).padSemitones);
    beginTouchArp();
    // TRANSPOSE: a plug-in that adds it itself is told the playing scene's value, any other gets transposed keys.
    const std::uint16_t ownTranspose = sources_.ownTranspose();
    for (unsigned m = ownTranspose; m != 0; m &= m - 1)
        sources_.setTranspose(std::countr_zero(m),
                              router_.settings(router_.scene(), std::countr_zero(m)).transpose);
    router_.setOwnTranspose(ownTranspose);
    router_.process(touchArp_.enabled() ? &touchArp_ : nullptr, ctx_.bpm);
    mixer_.flushRelease(); // a switch's LATCH release, when no lock application came after its frame
    ribbon_.observe(router_.blockEvents(), pads);
    ribbon_.advanceUser();
    stepMidiFx();
    perf_.afterRouter(router_);
    return scalePads ? sources_.endScalePadHits(scaleTrack) : std::uint16_t {0};
}

// The strip's PITCH on PLUGIN tracks: the matrix's playback.pitch offset bends sample voices only, so each PLUGIN
// target track's instrument gets a Bend event in semitones instead, on the fixed ±2 range — BIPOLAR: −2 at the
// bottom, 0 in the middle, +2 at the top; UP: 0 at the bottom, +2 at the top — whatever PITCH RANGE the samples use
// (a MIDI-dialect plug-in bends within its own range, as with MIDI pitch bend in). Sent on change only; a lane
// leaving the bend (released, another mode, no longer a target) is bent back to 0, still on its own instrument when
// its type changed meanwhile; a lane with a new instrument (a scene switch, a replaced plug-in) is bent again even
// at an unchanged value. Straight to the instrument, past the router: the source is inert.
void Engine::stepStripBends() noexcept
{
    const int p = ribbon_.mode() == mod::Ribbon::Mode::Pitch ? ribbon_.effectivePosition() : -1;
    const std::uint16_t targets = p >= 0 ? ribbon_.targetTracks() : 0;
    if (targets == 0 && pluginBendMask_ == 0)
        return; // no new bends and no previous targets to release
    const float semis = p >= 0 ? model::ribbon::pitchCents(p, -200, 200, ribbon_.pitchMode()) / 100.0f : 0.0f;
    std::uint16_t want = 0;
    for (int t = 0; t < kTracks; ++t)
    {
        auto* inst = (targets & (1u << t)) != 0 && sources_.type(t) == notes::TrackType::Plugin
                         ? sources_.instrument(t)
                         : nullptr;
        if (inst == nullptr)
            continue;
        want = static_cast<std::uint16_t>(want | (1u << t));
        if (inst != pluginBendInst_[static_cast<std::size_t>(t)])
            pluginBendMask_ = static_cast<std::uint16_t>(pluginBendMask_ & ~(1u << t)); // bend the new one
    }
    for (auto left = static_cast<unsigned>(pluginBendMask_ & ~want); left != 0; left &= left - 1)
    {
        const int t = std::countr_zero(left);
        pluginBendMask_ = static_cast<std::uint16_t>(pluginBendMask_ & ~(1u << t));
        pluginBendInst_[static_cast<std::size_t>(t)] = nullptr;
        if (pluginBend_[static_cast<std::size_t>(t)] == 0.0f)
            continue; // already straight
        pluginBend_[static_cast<std::size_t>(t)] = 0.0f;
        if (auto* inst = sources_.instrument(t); inst != nullptr)
        {
            notes::NoteEvent bend {};
            bend.kind = notes::NoteKind::Bend;
            bend.track = static_cast<std::uint8_t>(t);
            inst->push(bend);
        }
    }
    for (auto mask = static_cast<unsigned>(want); mask != 0; mask &= mask - 1)
    {
        const int t = std::countr_zero(mask);
        const auto bit = static_cast<std::uint16_t>(1u << t);
        if ((pluginBendMask_ & bit) != 0 && pluginBend_[static_cast<std::size_t>(t)] == semis)
            continue; // unchanged
        auto* inst = sources_.instrument(t); // non-null: want() checked it is there
        pluginBendInst_[static_cast<std::size_t>(t)] = inst;
        pluginBend_[static_cast<std::size_t>(t)] = semis;
        pluginBendMask_ = static_cast<std::uint16_t>(pluginBendMask_ | bit);
        notes::NoteEvent bend {};
        bend.kind = notes::NoteKind::Bend;
        bend.track = static_cast<std::uint8_t>(t);
        bend.value = semis;
        inst->push(bend);
    }
}

// A scene switch while the strip bends a PLUGIN lane: the outgoing instrument keeps its bend (it fades as it was,
// and pitch bend is channel state it holds while its scene waits), so it is remembered here and bent back to 0 when
// its scene returns (stepStripBends bends it again at once if the strip still holds that lane).
void Engine::leaveStripBend(int t, sources::InstrumentSource* old) noexcept
{
    const auto i = static_cast<std::size_t>(t);
    if (old != pluginBendInst_[i] || pluginBend_[i] == 0.0f || (pluginBendMask_ & (1u << t)) == 0)
        return;
    for (auto* left : pluginBentLeft_)
        if (left == old)
            return;
    for (auto& left : pluginBentLeft_) // a free entry, else the oldest is overwritten (a stale address at worst)
        if (left == nullptr)
        {
            left = old;
            return;
        }
    pluginBentLeft_[static_cast<std::size_t>(pluginBentLeftNext_)] = old;
    pluginBentLeftNext_ = (pluginBentLeftNext_ + 1) % static_cast<int>(pluginBentLeft_.size());
}

void Engine::returnStripBend(int t, sources::InstrumentSource* next) noexcept
{
    for (auto& left : pluginBentLeft_)
        if (left == next)
        {
            left = nullptr;
            notes::NoteEvent bend {};
            bend.kind = notes::NoteKind::Bend;
            bend.track = static_cast<std::uint8_t>(t);
            next->push(bend);
            return;
        }
}

void Engine::stepModulation() noexcept
{
    auto& b = *b_;
    pressure_.process(router_.padPressure()); // AT ATTACK / AT RELEASE (identity by default)
    lfos_.process(ctx_, b.timing.scene, router_.blockEvents(), matrix_, &sources_, pressure_.dest());
    motion_.process(ctx_, b.timing, matrix_);
    // The router has collected this block's hits. Insert temporary values ahead of same-frame notes.
    for (auto mask = sequencer_.clipUpdates() | lfos_.pluginMask() | motion_.pluginMask(); mask; mask &= mask - 1)
    {
        const int t = std::countr_zero(mask);
        auto clips = sequencer_.clips(t);
        clips.offsets = lfos_.pluginOffsets(t);
        clips.motion = motion_.pluginLanes(t);
        if (auto* inst = sources_.instrument(t))
            inst->syncClips(clips, -1);
        for (int unit = 0; unit < base::kInsertsPerTrack; ++unit)
            if (auto* fx = fx_.plugin(fxbank::insertSlot(t, unit)))
                fx->syncClips(clips, unit);
    }
    ribbon_.publish(matrix_);
    stepStripBends();
    auto aftertouchTracks = lfos_.aftertouchMappings(b.timing.scene);
    for (unsigned tracks = aftertouchTracks; tracks != 0; tracks &= tracks - 1)
    {
        const int t = std::countr_zero(tracks);
        if (sources_.type(t) != notes::TrackType::Sample)
            aftertouchTracks = static_cast<std::uint16_t>(aftertouchTracks & ~(1u << t));
    }
    ribbon_.publishPadMappings(matrix_, pressure_.held(), aftertouchTracks, pressure_.mappingTimes());
    seq::applyFxLocks(router_, fx_, fxReleaseAt_);
    fxReleaseAt_ = -1;
    matrix_.applyBlock(fx_, modSink_);
}

::fx::ProcessContext Engine::fxContext() const noexcept
{
    ::fx::ProcessContext pc {};
    pc.sampleRate = config_.sampleRate;
    pc.bpm = ctx_.bpm;
    pc.transportRunning = ctx_.playing;
    pc.ppqStart = ctx_.ppqStart; // a hosted effect's CLAP transport
    // The Ducker feed (FX-1240…1242): the router's rule — unmuted On / Half hits only, the later one in frame order.
    pc.triggerMask = router_.duckMask();
    pc.triggerOffset.fill(-1);
    for (std::uint32_t m = pc.triggerMask; m != 0; m &= m - 1)
    {
        const int t = __builtin_ctz(m);
        pc.triggerOffset[static_cast<std::size_t>(t)] = static_cast<std::int16_t>(router_.duckFrame(t));
    }
    std::uint16_t midi = 0;
    for (int t = 0; t < kTracks; ++t)
        if (sources_.type(t) == notes::TrackType::Midi)
            midi = static_cast<std::uint16_t>(midi | 1u << t);
    pc.midiTrackMask = midi;
    return pc;
}

void Engine::stepTracks() noexcept
{
    auto& b = *b_;
    b.auxActive = false; // the aux writers of this block (preview, metronome) start from nothing
    b.phonesAuxActive = b.masterAuxActive = false;
    b.trackFeed.beginBlock(); // before any plug-in asks for a track
    fx_.beginBlock(fxContext(), ctx_.startedThisBlock);
    // Time stretch (step 8a): a queued backend swap, the governor (FX load + last block's MASTER TEMPO voices), the
    // tempo pair of every voice, and the priming budget handed out in track order before the parallel render.
    const int activeInserts = fx_.fillHooks(hooks_);
    // Overlap the wake with track setup, after draining edits and scheduling events.
    slots_.wakeHelper();
    stretch_.beginBlock(voice::stretch::governorInput(fx_, activeInserts));
    const int scene = router_.scene();
    for (const auto& fade : sequencer_.zeroLockFades())
        if (fade.scene == scene && sources_.type(fade.track) == notes::TrackType::Sample &&
            ! mixer_.stepsMuted(fade.track))
            sources_.sample(fade.track).fadeBeforeZeroLock(fade.frame, fade.locks);
    const bool scratchMode = ribbon_.scratchActive() && ! xfader_.stripEnabled() && ! xyFx_.stripEnabled();
    const std::uint16_t scratchTargets = scratchMode ? ribbon_.scratchTargets() : 0;
    const float scratchPos = scratchTargets != 0 ? ribbon_.scratchPos01() : 0.0f;
    const bool scratchContact = ribbon_.scratchContact();
    const bool scratchHold = ribbon_.scratchHold();
    const bool scratchDirect = ribbon_.scratchDirect();
    // Tempo and prime grants are consumed by rendering. Refresh both before the first block that can use them.
    const bool idle = scratchTargets == 0 && sources_.renderIdle();
    sourcesIdle_ = idle;
    for (int t = 0; ! idle && t < kTracks; ++t)
    {
        auto& src = sources_.sample(t);
        const auto& playback = playback_.at(scene, t);
        // SCRATCH leaves a frozen track's print, which follows the transport, as it leaves the PLUGIN track it stands
        // for.
        const bool scratch = (scratchTargets & (1u << t)) != 0 && ! playback.printed;
        if (scratch || src.voice().scratchEngaged())
            src.voice().setScratch(scratch, scratchPos, scratchContact, scratchHold, scratchDirect);
        const float sourceBpm = src.playbackTempo(playback.sourceBpm > 0.0f ? playback.sourceBpm
                                                                         : stretch_.sampleTempo(scene, t));
        // Estimate from the track's loop, which excludes the edit margins of a live take.
        std::int64_t loopFrames = 0;
        if (sourceBpm <= 0.0f && playback.region.loop)
            if (const auto* sample = src.voice().sample())
            {
                const auto& region = playback.region;
                loopFrames = model::playback::loopPeriod({region.start, region.loopStart, region.length}, sample->frames);
            }
        src.voice().setTempo(ctx_.bpm, sourceBpm, loopFrames);
        const bool starting = src.hasPendingStarts() || src.voice().mayNeedPrime();
        src.voice().grantPrimes(starting ? stretch_.grantPrimes(src.masterTempoStarts()) : 0);
    }
    // Tracks on a direct output leave the main bus (faded) for it (step 12).
    mixer_.setMainExcluded(outputs_.directTracks());
    // The analog filter (step 9 to 13): its ports this block, its track point around that track's inserts.
    using model::input::kInReturnL, model::input::kInReturnR;
    const auto control = fx_.analogFilterControls();
    if (control.highpass != feedAcc_.afsFx.highpass)
    {
        analogFxHighpass_.store(control.highpass, std::memory_order_relaxed);
        if ((control.highpass < 0) != (feedAcc_.afsFx.highpass < 0))
        {
            analogFxTurns_.fetch_add(1, std::memory_order_release);
            base::os::wakeOne(analogFxTurns_);
        }
    }
    feedAcc_.afsFx = control;
    const bool hasController = control.highpass >= 0;
    afs_.setFxControls(hasController ? control.drive : -1, hasController ? static_cast<int>(control.active) : -1);
    afs_.beginBlock(filterSendPort_, b.inputs[kInReturnL], b.inputs[kInReturnR], filterTransportHealthy_);
    slots_.setSerialTracks(afs_.wrapHooks(hooks_, mixer_));
    {
        const int ps = b.timing.scene, pp = b.timing.pattern;
        xfader_.beginBlock(ps, pp, ctx_, static_cast<double>(switcher_.patternLength(ps, pp)) * seq::kQuartersPerStep);
        hooks_.xfader = &xfader_;
    }
    xyFx_.routeOutput(outputs_.xyOutputs(outputs_.router().mode()), xfader_.groupB());
    const bool master = xyFx_.routedOutput() == 0 && xyFx_.routedTracks() != 0;
    hooks_.xyFx = master ? &xyFx_ : nullptr;
    mixer_.setXyTracks(master && xyFx_.routedTracks() > 0 ? static_cast<std::uint16_t>(xyFx_.routedTracks()) : 0);
    slots_.setKeepAlive(afs_.keepAliveMask());
    b.cueCapture = outputs_.hasPhones() ? outputs_.headphones().beginCue(cueSelection()) : 0;
    slots_.process(b, hooks_, idle && activeInserts == 0);
}

void Engine::stepSend() noexcept { mixer_.processSend(*b_, hooks_); }

void Engine::stepMaster() noexcept
{
    auto& b = *b_;
    outputs_.monitor(b, mixer_);
    // PREVIEW MONITOR = HEADPHONES: the headphones' own bus; with no headphone port (the desktop), MAIN as MASTER.
    if (preview_.active() && previewPhonesOnly_ && outputs_.hasPhones())
    {
        b.phonesAux.clear();
        preview_.render(b.phonesAux.l, b.phonesAux.r);
        b.phonesAuxActive = true;
    }
    else if (preview_.active()) // the preview clears aux: before the click, which adds to it
    {
        if (! b.auxActive)
            b.aux.clear();
        preview_.render(b.aux.l, b.aux.r);
        b.auxActive = true;
    }
    const bool clickHeard = clickMonitor_ == mix::ClickMonitor::Phones
                                ? outputs_.hasPhones()
                                : outputs_.router().mode() == mix::AssignMode::MasterPlus6;
    transport_.renderClick(ctx_, b, clickHeard ? clickMonitor_ : mix::ClickMonitor::Both);
    mixer_.processMaster(b, hooks_);
    masterMeter_.tap(mix::MeterTap::PreFilter, b.master.l, b.master.r, kBlockFrames);
    // MASTER → ANALOG FILTER → MAIN OUT (OVER watches the master with ACTIVE off). In 8CH OUT 1-2 is not the master:
    // the point is OUT 1-2 itself, in step 12 (the filter is wired to those jacks; stock 1.60 filters them in 8CH).
    // Keep one copy for the network tap and any open meter that reads before the in-place analog insert.
    capturedPreFilter_ = ! afsOnMain12_ && trackTap_ && trackTap_->wantsPreFilter();
    if (! afsOnMain12_)
    {
        if (capturedPreFilter_ || signalScope_.reads(mix::MeterSource::DriftNetPre) ||
            (masterMeter_.active() && masterMeter_.source() == mix::MeterSource::DriftNetPre))
            preFilterMaster_ = b.master;
        afs_.processMaster(b, mixer_.masterOutputPeaks());
    }
    masterMeter_.tap(mix::MeterTap::PostFilter, b.master.l, b.master.r, kBlockFrames);
}

void Engine::stepOutputs() noexcept
{
    const int xy = xyFx_.routedOutput();
    const int tracks = xyFx_.routedTracks();
    outputs_.process(*b_, mixer_, tracks != 0 ? &xyFx_ : nullptr, xy,
                     tracks > 0 ? static_cast<std::uint16_t>(tracks) : 0, afsOnMain12_ ? afs_.masterInsert() : nullptr);
    if (tracks == 0 || xy < 0 || (xy > 0 && (outputs_.xyOutputs(outputs_.router().mode()) & (1u << xy)) == 0))
        xyFx_.skipOutputBlock();
}

mix::SignalScope::Stereo Engine::meterSignal(mix::MeterSource source) noexcept
{
    const auto& b = *b_;
    switch (source)
    {
    case mix::MeterSource::MainOut: // as the device gets it
        return {b.port[0], b.port[1]};
    case mix::MeterSource::DriftNetPost:
    case mix::MeterSource::DriftNetPre:
    {
        // In 8CH the filter sits on OUT 1-2, so both are the same mix.
        const bool pre = source == mix::MeterSource::DriftNetPre;
        const auto& master = pre && ! afsOnMain12_ ? preFilterMaster_ : b.master;
        bool silent = false;
        const float* gain = outputs_.router().muteAllGains(silent);
        if (silent)
            return {};
        if (gain == nullptr)
            return {master.l, master.r};
        auto& muted = meterMuted_[pre ? 1 : 0];
        for (int i = 0; i < kBlockFrames; ++i)
        {
            muted.l[i] = master.l[i] * gain[i];
            muted.r[i] = master.r[i] * gain[i];
        }
        return {muted.l, muted.r};
    }
    case mix::MeterSource::ExtIn: return {dryLineIn_[0], dryLineIn_[1]};
    default: break;
    }
    // A track; one that did not play this block still holds an older one.
    const int t = static_cast<int>(source) - static_cast<int>(mix::MeterSource::Track1);
    if ((mixer_.stripOutputMask() >> t & 1u) == 0)
        return {};
    const auto& track = b.track[static_cast<std::size_t>(t)];
    return {track.l, track.r};
}

void Engine::stepTaps() noexcept
{
    auto& b = *b_;
    outputs_.output(b);
    if (masterMeter_.active())
    {
        const auto s = meterSignal(masterMeter_.source());
        masterMeter_.output(s.l, s.r, kBlockFrames, transport_.playing());
    }
    if (signalScope_.active())
        signalScope_.process(meterSignal(signalScope_.first()), signalScope_.paired()
                                                                    ? meterSignal(signalScope_.second())
                                                                    : mix::SignalScope::Stereo {});
    if (trackTap_ != nullptr)
    {
        bool silent = false;
        const float* gain = outputs_.router().muteAllGains(silent);
        const auto& master = capturedPreFilter_ ? preFilterMaster_ : b.master;
        const auto& wet = mixer_.sendReturn();
        const TrackTap::BusSources buses = silent ? TrackTap::BusSources{} : TrackTap::BusSources{
            master.l, master.r, mixer_.sendReturnActive() ? wet.l : nullptr, mixer_.sendReturnActive() ? wet.r : nullptr,
            outputs_.phonesTap(0), outputs_.phonesTap(1)};
        // INPUT L / R: dry and never muted (an input, not an output). Read in stepInputs, one engine block late.
        static_assert(std::tuple_size_v<decltype(dryLineIn_)> == TrackTap::kInputChannels);
        trackTap_->capture(b.track, silent ? 0 : mixer_.stripOutputMask(), gain, buses, dryLineIn_);
    }
    afs_.routeOutputs(b);
    afs_.endBlock();
    for (int c = 0; c < kOutputs; ++c)
    {
        const float* p = b.port[static_cast<std::size_t>(c)];
        outValid_[static_cast<std::size_t>(c)] = p != nullptr;
        float* direct = directOut_[static_cast<std::size_t>(c)];
        if (direct != nullptr)
            moveBlock(direct, p);
        else if (p != nullptr)
            moveBlock((*outBlock_)[static_cast<std::size_t>(c)].data(), p);
    }
    sampling_.capture(ctx_, b, outputs_.resampleTap(0), outputs_.resampleTap(1), transport_.startFrame(),
                      mixer_.stripOutputMask());
}
} // namespace engine
