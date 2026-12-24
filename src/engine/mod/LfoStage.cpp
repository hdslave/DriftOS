#include "engine/mod/LfoStage.h"

#include "engine/ExchangeBits.h"
#include "engine/mix/Mixer.h"
#include "engine/sources/SourceBank.h"
#include "model/EnvTime.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <type_traits>
#include <utility>

namespace engine::mod
{
namespace
{
using params::ParamId;

float clampF(float v, float lo, float hi) noexcept { return ! (v >= lo) ? lo : (v > hi ? hi : v); }
std::uint8_t knobByte(int v) noexcept { return static_cast<std::uint8_t>(v < 0 ? 0 : (v > 127 ? 127 : v)); } // lint-ok: knob 0–127
std::int8_t signedDepth(int v) noexcept { return static_cast<std::int8_t>(std::clamp(v, -64, 63)); } // lint-ok: signed depth
float depthAmount(std::int8_t v) noexcept
{
    return static_cast<float>(v) * (v < 0 ? 1.0f / 64.0f : 1.0f / 63.0f); // lint-ok: signed depth scaling
}

void publishRoute(ModMatrix& matrix, int track, ModSource source, ParamId dest, ParamId& previous, float amount) noexcept
{
    if (previous < kNoDest && previous != dest)
        matrix.clear(track, previous, source);
    previous = dest < kNoDest && matrix.set(track, dest, source, ModKind::Offset, amount) ? dest : kNoDest;
}

constexpr int kLockSlots[3] = {static_cast<int>(model::LockSlot::LfoSpeed), static_cast<int>(model::LockSlot::LfoDepth),
                               static_cast<int>(model::LockSlot::LfoPhase)};

bool hasStepRoute(const LfoParams& p) noexcept
{
    return params::isStepLfoTarget(p.destination) || (params::isStepLfoTarget(p.destination2) && p.depth2 != 0);
}

bool padTrigger(const notes::NoteEvent& e) noexcept
{
    return e.kind == notes::NoteKind::On &&
           (e.source == notes::NoteSource::Pad || e.source == notes::NoteSource::Midi || e.source == notes::NoteSource::Repeat);
}
bool stepTrigger(const notes::NoteEvent& e) noexcept
{
    return (e.kind == notes::NoteKind::On || e.kind == notes::NoteKind::Half) &&
           (e.source == notes::NoteSource::Sequencer || e.source == notes::NoteSource::Retrigger);
}
} // namespace

LfoParams LfoParams::fromModel(const model::Lfo& l, params::ParamId dest, params::ParamId dest2,
                              params::ParamId envelope, params::ParamId aftertouch) noexcept
{
    LfoParams p;
    p.speed = model::lfo::clampSpeed(static_cast<float>(l.speed));
    p.depth = knobByte(l.depth);
    p.phase = knobByte(l.phaseOffset);
    p.randomStart = knobByte(l.randomSeedCount);
    p.shape = static_cast<int>(l.shape) < kLfoShapes ? l.shape : LfoShape::Sine;
    p.mode = l.triggerMode;
    p.triggerOn = l.triggerOn;
    p.sync = l.sync;
    p.bypass = l.bypass;
    p.destination = dest;
    p.destination2 = dest2;
    p.depth2 = signedDepth(l.depth2);
    p.envelopeDestination = envelope;
    p.envelopeDepth = signedDepth(l.envelopeDepth);
    p.envelopeAttack = knobByte(l.envelopeAttack);
    p.envelopeHold = knobByte(l.envelopeHold);
    p.envelopeDecay = knobByte(l.envelopeDecay);
    p.aftertouchDestination = aftertouch;
    p.aftertouchDepth = signedDepth(l.aftertouchDepth);
    p.useAftertouchMappings = l.useAftertouchMappings;
    if (l.mutedRoutes & 1)
        p.destination = kNoDest;
    if (l.mutedRoutes & 2)
        p.destination2 = kNoDest;
    if (l.mutedRoutes & 4)
        p.envelopeDestination = kNoDest;
    if (l.mutedRoutes & 8)
        p.aftertouchDestination = kNoDest;
    p.via = static_cast<float>(std::clamp(l.via, 0, 100)) * 0.01f;
    p.via2 = static_cast<float>(std::clamp(l.via2, 0, 100)) * 0.01f;
    return p;
}

void LfoStage::prepare(double sampleRate) noexcept
{
    secondsPerFrame_ = 1.0 / (sampleRate > 0 ? sampleRate : base::kEngineRate);
    if (identicalUnrouted_)
        std::fill(lfo_.begin() + 1, lfo_.end(), lfo_[0]);
    for (auto& l : lfo_)
        l.prepare(sampleRate);
    locks_ = {};
    velocity_ = {};
    pluginMask_ = 0;
    amount_ = {};
    speedSet_.fill(-1.0f);
    applied_.fill(kNoDest); // the engine prepares the matrix (all slots cleared) together with the stage
    applied2_.fill(kNoDest);
    appliedEnvelope_.fill(kNoDest);
    appliedAftertouch_.fill(kNoDest);
    envelope_.fill({});
    const double blockSeconds = static_cast<double>(kBlockFrames) / (sampleRate > 0 ? sampleRate : base::kEngineRate);
    for (std::size_t i = 1; i < decayFactor_.size(); ++i)
    {
        // Logarithmic decay from 10 ms to 10 s, measured to −60 dB. Compute once, before audio starts.
        const double seconds = model::ampenv::decaySeconds(static_cast<int>(i));
        durationBlocks_[i] = std::max(1, static_cast<int>(std::lround(seconds / blockSeconds)));
        attackStep_[i] = 1.0f / static_cast<float>(durationBlocks_[i]);
        decayFactor_[i] = static_cast<float>(std::pow(0.001, blockSeconds / seconds)); // rt-ok: prepare only
    }
    dirty_ = 0xFFFF;
    routed_ = 0;
    identicalUnrouted_ = false;
}

void LfoStage::setParams(int scene, int track, const LfoParams& p) noexcept
{
    const int sc = scene & (kScenes - 1), t = track & (kTracks - 1);
    auto& cur = params_[static_cast<std::size_t>(sc)][static_cast<std::size_t>(t)];
    if (cur == p)
        return;
    cur = p;
    auto& mask = aftertouchMappings_[static_cast<std::size_t>(sc)];
    const auto bit = 1u << t;
    mask = static_cast<std::uint16_t>(p.useAftertouchMappings ? mask | bit : mask & ~bit);
    if (sc == scene_)
        dirty_ = static_cast<std::uint16_t>(dirty_ | (1u << t));
}

void LfoStage::setRoutes(int scene, int track, const base::RouteBank& bank) noexcept
{
    const int sc = scene & (kScenes - 1);
    auto& current = banks_[static_cast<unsigned>(sc)][ti(track)];
    if ((! bank.count && ! current.count) || current == bank)
        return;
    current = bank;
    if (sc == scene_)
        dirty_ = static_cast<std::uint16_t>(dirty_ | (1u << ti(track)));
}

void LfoStage::setSyncTable(model::lfo::SyncTable t) noexcept
{
    if (t != table_)
    {
        table_ = t;
        dirty_ = 0xFFFF;
    }
}

void LfoStage::configureWave(Lfo& l, float& last, const Locks& lk, const LfoParams& p) const noexcept
{
    const float speed = (lk.mask & 1u) != 0 ? lk.value[0] : p.speed;
    const float depth = (lk.mask & 2u) != 0 ? lk.value[1] : static_cast<float>(p.depth);
    const float phase = (lk.mask & 4u) != 0 ? lk.value[2] : static_cast<float>(p.phase);
    l.setShape(p.shape);
    if (p.sync)
        l.setSyncQuarters(model::lfo::syncQuarters(speed, table_));
    else
    {
        l.setSyncQuarters(0.0);
        if (last != speed) // the law on a change only (never per block)
        {
            l.setSpeedHz(model::lfo::speedHz(speed));
            last = speed;
        }
    }
    l.setDepth(model::lfo::depth01(depth));
    l.setPhaseOffset(model::lfo::phase01(phase));
    l.setSeed(model::lfo::seedOf(p.randomStart));
    l.setOneShot(p.mode == model::LfoTriggerMode::OneShot);
}

bool LfoStage::movesSteps(int scene, int track) const noexcept
{
    const auto& p = params(scene, track);
    return ! p.bypass && hasStepRoute(p);
}

int LfoStage::stepChance(int scene, int track, int chance, double blockPpq, double gridPpq,
                         double ppqPerFrame, bool start) const noexcept
{
    if (! movesSteps(scene, track))
        return chance;
    const auto& p = params(scene, track);

    const auto evaluate = [&](const Lfo& wave) {
        const auto depth = [&](ParamId id) {
            return (p.destination == id ? wave.depth() : 0.0f) +
                   (p.destination2 == id ? depthAmount(p.depth2) : 0.0f);
        };
        const float mute = std::clamp(depth(ParamId::TrackMute), -1.0f, 1.0f);
        const float prob = depth(ParamId::SeqProbability);
        if (mute == 0 && prob == 0)
            return chance;
        const double dt = wave.synced() || ppqPerFrame <= 0.0 ? 0.0 :
                          (gridPpq - blockPpq) * secondsPerFrame_ / ppqPerFrame;
        const float value = wave.gridValue(blockPpq, gridPpq, dt, start);
        // Small depths catch the peak. Negative depth reverses polarity. Zero crossings stay open.
        if ((mute > 0 && value > 1.0f - mute) || (mute < 0 && -value > 1.0f + mute))
            return 0;
        if (prob == 0)
            return chance;
        constexpr float full = 100.0f; // percent
        const float effective = static_cast<float>(chance) + full * value * prob;
        return static_cast<int>(std::clamp(effective, 0.0f, full) + 0.5f);
    };

    // The sequencer runs before process(). Only pending changes need a private oscillator.
    const auto i = ti(track);
    if (scene == scene_ && (dirty_ & (1u << i)) == 0 && (! start || locks_[i].mask == 0))
        return evaluate(lfo(track));
    auto wave = lfo(track);
    float last = speedSet_[i];
    configureWave(wave, last, start || scene != scene_ ? Locks {} : locks_[i], p);
    return evaluate(wave);
}

void LfoStage::configure(int track, const LfoParams& p) noexcept
{
    auto& l = lfo_[ti(track)];
    configureWave(l, speedSet_[ti(track)], locks_[ti(track)], p);
    const bool primary = p.destination < kNoDest && ! params::isStepLfoTarget(p.destination) && l.depth() > 0.0f;
    const bool second = p.destination2 < kNoDest && ! params::isStepLfoTarget(p.destination2) && p.depth2 != 0;
    const bool routed = banks_[static_cast<unsigned>(scene_)][ti(track)].count || (! p.bypass && (primary || second)) ||
                        (p.envelopeDestination < kNoDest && p.envelopeDepth != 0) ||
                        (p.aftertouchDestination < kNoDest && p.aftertouchDepth != 0);
    const auto bit = static_cast<std::uint16_t>(1u << track);
    routed_ = static_cast<std::uint16_t>(routed ? routed_ | bit : routed_ & ~bit);
}

// SEQ-021: the step's LFO locks apply from its trigger; the others revert unless their last lock held.
void LfoStage::applyLocks(int track, const notes::LockSet* locks) noexcept
{
    auto& lk = locks_[ti(track)];
    std::uint8_t mask = 0, hold = 0;
    for (int k = 0; k < 3; ++k)
    {
        float v = 0.0f;
        const auto bit = static_cast<std::uint8_t>(1u << k);
        if (locks != nullptr && locks->get(kLockSlots[k], v))
        {
            mask = static_cast<std::uint8_t>(mask | bit);
            lk.value[k] = k == 0 ? model::lfo::clampSpeed(v) : clampF(v, 0.0f, model::lfo::kKnobMax);
            if (locks->change != nullptr && locks->change[kLockSlots[k]] != 0) // 1 Hold, 2 Glide (held)
                hold = static_cast<std::uint8_t>(hold | bit);
        }
        else if ((lk.hold & bit) != 0)
        {
            mask = static_cast<std::uint8_t>(mask | bit); // held from an earlier step
            hold = static_cast<std::uint8_t>(hold | bit);
        }
    }
    if (mask != lk.mask || mask != 0)
        dirty_ = static_cast<std::uint16_t>(dirty_ | (1u << (track & (kTracks - 1))));
    lk.mask = mask;
    lk.hold = hold;
}

void LfoStage::process(const BlockContext& ctx, int scene, std::span<const notes::NoteEvent> events,
                       ModMatrix& matrix, sources::SourceBank* sources, std::span<const std::uint8_t> pressure) noexcept
{
    std::array<float, kTracks> p01 {};
    for (std::size_t t = 0; t < kTracks && t < pressure.size(); ++t)
        p01[t] = model::lfo::depth01(static_cast<float>(pressure[t]));
    process(ctx, scene, events, matrix, sources, std::span<const float>(p01));
}

void LfoStage::process(const BlockContext& ctx, int scene, std::span<const notes::NoteEvent> events,
                       ModMatrix& matrix, sources::SourceBank* sources, std::span<const float> pressure) noexcept
{
    scene &= kScenes - 1;
    // Unused tracks normally run identical free oscillators. Still advance every phase,
    // smoother and random state, so assigning a destination takes effect at the same sample.
    const bool shared = identicalUnrouted_ && scene == scene_ && ! ctx.startedThisBlock;
    if (shared && dirty_ == 0 && events.empty())
    {
        lfo_[0].advanceBlock(ctx.bpm, ctx.ppqStart, ctx.playing);
        return;
    }
    const bool newScene = scene != scene_;
    if (newScene)
    {
        scene_ = scene;
        dirty_ = 0xFFFF; // the scene's own LFO settings; the phases keep running
        envelope_.fill({});
        velocity_.fill(0);
    }
    const auto& sp = params_[static_cast<std::size_t>(scene)];
    const bool start = ctx.startedThisBlock;
    // Drop old step locks before accepting this block's locks. Otherwise a stale mute can
    // suppress the very step that would have released it, even on a fresh PLAY.
    if (start || newScene)
        for (std::size_t i = 0; i < locks_.size(); ++i)
            if (locks_[i].mask != 0 && hasStepRoute(sp[i]))
            {
                locks_[i] = {};
                dirty_ = static_cast<std::uint16_t>(dirty_ | (1u << i));
            }

    // Triggers in frame order: locks of sequencer steps (repeats and Offs re-apply nothing), restarts (LFO-007).
    std::uint16_t restart = 0;
    std::array<std::uint8_t, kTracks> frame {};
    for (const auto& e : events)
    {
        if (e.track >= kTracks)
            continue;
        const auto t = static_cast<std::size_t>(e.track);
        if (e.source == notes::NoteSource::Sequencer &&
            (e.kind == notes::NoteKind::On || e.kind == notes::NoteKind::Half || e.kind == notes::NoteKind::LockOnly))
            applyLocks(e.track, e.locks);
        const auto& p = sp[t];
        if ((e.kind == notes::NoteKind::On || e.kind == notes::NoteKind::Half) && e.velocity)
            velocity_[t] = static_cast<float>(e.velocity) / 127.0f;
        if (e.kind == notes::NoteKind::On || e.kind == notes::NoteKind::Half)
            envelope_[t] = {p.envelopeAttack == 0 ? 1.0f : 0.0f, attackStep_[p.envelopeAttack],
                            durationBlocks_[p.envelopeAttack], durationBlocks_[p.envelopeHold]};
        else if (e.kind == notes::NoteKind::Choke || e.kind == notes::NoteKind::AllOff)
            envelope_[t] = {};
        if (p.mode == model::LfoTriggerMode::Free)
            continue;
        const bool pad = p.triggerOn != model::LfoTriggerOn::Step && padTrigger(e);
        const bool step = p.triggerOn != model::LfoTriggerOn::Pad && stepTrigger(e);
        if (pad || step)
        {
            restart = static_cast<std::uint16_t>(restart | (1u << e.track));
            frame[t] = e.frame; // the block's last restart wins
        }
    }
    if (shared && dirty_ == 0 && restart == 0)
    {
        // The events neither restarted nor locked an oscillator, so all sixteen still move alike. Without a
        // route no envelope is read either.
        lfo_[0].advanceBlock(ctx.bpm, ctx.ppqStart, ctx.playing);
        envelope_.fill({});
        return;
    }
    if (identicalUnrouted_) // give each track the shared pre-block history before any independent change
        std::fill(lfo_.begin() + 1, lfo_.end(), lfo_[0]);

    const double ppqPerFrame = (restart != 0 || start) && ctx.frames > 0 ? (ctx.ppqEnd - ctx.ppqStart) / ctx.frames : 0.0;
    // MIDI Start and count-in can end between frames. The first grid decision and subsequent
    // blocks must use the same unrounded origin. Some synthetic clocks supply just the block.
    const double edge = start && ctx.startPpq > ctx.ppqStart - ppqPerFrame && ctx.startPpq < ctx.ppqEnd ?
                        ctx.startPpq : ctx.ppqStart;
    for (int t = 0; t < kTracks; ++t)
    {
        const auto i = static_cast<std::size_t>(t);
        auto& l = lfo_[i];
        const LfoParams& p = sp[i];
        const auto bit = 1u << t;
        const bool reconfigured = (dirty_ & bit) != 0;
        if (reconfigured)
        {
            configure(t, p);
            matrix.clear(t, ModSource::Matrix);
            pluginMask_ &= ~bit;
            offsets_[i].count = 0;
        }
        if (start) // every mode restarts with the transport (FREE "runs from transport start"; renders repeat)
            l.restartAt(hasStepRoute(p) ? edge : ctx.ppqStart);
        if (((restart >> t) & 1u) != 0)
        {
            if (l.synced())
                l.restartAt(ctx.ppqStart + ppqPerFrame * frame[i]);
            else
                l.restart(); // keep free-rate pad and retrigger restarts at block resolution
        }
        const float v = l.advanceBlock(ctx.bpm, ctx.ppqStart, ctx.playing);

        // Unrouted oscillators still advance. A reconfigured track also clears any previous routes.
        if (! reconfigured && (routed_ & bit) == 0)
        {
            envelope_[i] = {};
            continue;
        }

        const auto& bank = banks_[static_cast<unsigned>(scene)][i];
        const float at = i < pressure.size() ? clampF(pressure[i], 0.0f, 1.0f) : 0.0f;
        const auto via = [at](float weight) noexcept { return 1.0f - weight * (1.0f - at); };
        const float primary = v * l.depth() * via(p.via);
        const bool active = ! p.bypass && p.destination < kNoDest && ! params::isStepLfoTarget(p.destination) &&
                            l.depth() > 0.0f; // LFO-009
        const params::ParamId dest = active ? p.destination : kNoDest;
        if (applied_[i] < kNoDest && applied_[i] != dest)
            matrix.clear(t, applied_[i], ModSource::Lfo);
        applied_[i] = kNoDest;
        amount_[i] = 0.0f;
        if (active && matrix.set(t, dest, ModSource::Lfo, ModKind::Offset, primary)) // FX-084: lfoOut · depth
        {
            applied_[i] = dest;
            amount_[i] = primary;
        }
        const auto dest2 = p.bypass || p.depth2 == 0 || params::isStepLfoTarget(p.destination2)
                               ? kNoDest : p.destination2;
        publishRoute(matrix, t, ModSource::LfoSecond, dest2, applied2_[i], v * depthAmount(p.depth2) * via(p.via2));

        auto& shape = envelope_[i];
        const auto envDest = p.envelopeDepth == 0 ? kNoDest : p.envelopeDestination;
        float env = 0.0f;
        if (envDest < kNoDest || bank.envelope)
        {
            if (p.envelopeDecay > 0)
            {
                // Capture attack and hold on a hit. Zero for both preserves the original decay-only route.
                env = shape.level;
                if (shape.attackLeft > 0)
                    shape.level = --shape.attackLeft == 0 ? 1.0f : shape.level + shape.rise;
                else if (shape.holdLeft > 0)
                    --shape.holdLeft;
                else
                    shape.level = env > 0.0001f ? env * decayFactor_[p.envelopeDecay] : 0.0f;
            }
            else
            {
                shape = {};
                if (sources != nullptr)
                    env = clampF(sources->envelopes().currentGain(t), 0.0f, 1.0f);
            }
        }
        else
            shape = {};
        publishRoute(matrix, t, ModSource::Envelope, env > 0.0f ? envDest : kNoDest,
                     appliedEnvelope_[i], env * depthAmount(p.envelopeDepth));

        // Accumulate the four sources once per destination. The held clip, if any, supplies its base.
        if (bank.count)
        {
            auto& out = offsets_[i];
            out.count = 0;
            for (unsigned n = 0; n < bank.count; ++n)
            {
                const auto& entry = bank.entries[n];
                const auto& depth = entry.depth;
                const float delta = at * depth[0] + (p.bypass ? 0.0f : v * depth[1] * via(entry.via)) +
                                    env * depth[2] + velocity_[i] * depth[3];
                if (entry.target.plugin)
                    out.items[out.count++] = {entry.target, delta};
                else
                    matrix.set(t, static_cast<ParamId>(entry.target.id), ModSource::Matrix, ModKind::Offset, delta);
            }
            if (out.count)
                pluginMask_ |= bit;
        }
        const auto atDest = ! (at > 0.0f) || p.aftertouchDepth == 0 ? kNoDest : p.aftertouchDestination;
        publishRoute(matrix, t, ModSource::Aftertouch, atDest, appliedAftertouch_[i],
                     at * depthAmount(p.aftertouchDepth));
    }
    // Only a change or a restart can make previously identical states diverge. Comparing
    // object representations also distinguishes signed zeros. Different padding only rejects a match.
    if (dirty_ != 0 || restart != 0 || start)
    {
        static_assert(std::is_trivially_copyable_v<Lfo>);
        identicalUnrouted_ = routed_ == 0 &&
            std::memcmp(lfo_.data(), lfo_.data() + 1, (kTracks - 1) * sizeof(Lfo)) == 0;
    }
    dirty_ = 0;
}

// ---- TrackModSink ----

bool TrackModSink::modulate(int track, params::ParamId dest, const ModValue& v) noexcept { return apply(track, dest, &v); }

void TrackModSink::release(int track, params::ParamId dest) noexcept { apply(track, dest, nullptr); }

static_assert(static_cast<int>(ParamId::PlaybackGrainSpread) - static_cast<int>(ParamId::PlaybackGrainJitter) ==
                  voice::kGrainKnobs - 1,
              "the GRAIN knobs' ParamIds are consecutive, knob order");
static_assert(static_cast<int>(ParamId::PlaybackWaveTone) - static_cast<int>(ParamId::PlaybackWavePosition) ==
                  voice::kWaveKnobs - 1,
              "the WAVE knobs' ParamIds are consecutive, knob order");

bool TrackModSink::apply(int track, params::ParamId dest, const ModValue* v) noexcept
{
    if (sources_ == nullptr || track < 0 || track >= kTracks)
        return false;
    switch (dest)
    {
        case ParamId::PlaybackStart:
        case ParamId::PlaybackLength:
            sources_->sample(track).setRegionModulation(dest == ParamId::PlaybackStart, v != nullptr ? *v : ModValue {});
            return true;
        case ParamId::PlaybackPitch:
            sources_->sample(track).voice().setPitchModulation(v != nullptr ? *v : ModValue {});
            return true;
        case ParamId::PlaybackGrainJitter:
        case ParamId::PlaybackGrainSpeed:
        case ParamId::PlaybackGrainSize:
        case ParamId::PlaybackGrainDensity:
        case ParamId::PlaybackGrainSpray:
        case ParamId::PlaybackGrainSpread:
            sources_->sample(track).voice().setGrainModulation(
                static_cast<int>(dest) - static_cast<int>(ParamId::PlaybackGrainJitter), v != nullptr ? *v : ModValue {});
            return true;
        case ParamId::PlaybackWavePosition: // FRAME SIZE is no target (it rebuilds the table)
        case ParamId::PlaybackWaveScan:
        case ParamId::PlaybackWaveMorph:
        case ParamId::PlaybackWaveDetune:
        case ParamId::PlaybackWaveTone:
            sources_->sample(track).voice().setWaveModulation(
                static_cast<int>(dest) - static_cast<int>(ParamId::PlaybackWavePosition), v != nullptr ? *v : ModValue {});
            return true;
        case ParamId::EnvVelocity: sources_->envelopes().setModulation(track, AmpEnvField::Velocity, v); return true;
        case ParamId::EnvAttack: sources_->envelopes().setModulation(track, AmpEnvField::Attack, v); return true;
        case ParamId::EnvHold: sources_->envelopes().setModulation(track, AmpEnvField::Hold, v); return true;
        case ParamId::EnvDecay: sources_->envelopes().setModulation(track, AmpEnvField::Decay, v); return true;
        case ParamId::EnvSustain: sources_->envelopes().setModulation(track, AmpEnvField::Sustain, v); return true;
        case ParamId::EnvRelease: sources_->envelopes().setModulation(track, AmpEnvField::Release, v); return true;
        default: break;
    }
    if (mixer_ == nullptr)
        return false;
    mix::Mixer::StripMod which {};
    float lo = 0.0f, range = 127.0f;
    switch (dest)
    {
        case ParamId::TrackVolume: which = mix::Mixer::StripMod::Volume; break;
        case ParamId::TrackPan:
            which = mix::Mixer::StripMod::Pan;
            lo = -64.0f;
            range = 128.0f;
            break;
        case ParamId::SendAmount: which = mix::Mixer::StripMod::Send; break;
        default: return false;
    }
    // The mixer applies (override or its stored-or-locked value) + offset, clamped to the range: an override is
    // absolute, never relative to the stored value (a USER item on a locked step lands on its value).
    const float offset = v != nullptr ? v->offset01 * range : 0.0f;
    const bool overridden = v != nullptr && v->hasOverride;
    mixer_->setModulation(track, which, offset, overridden, overridden ? v->override01 * range + lo : 0.0f,
                          overridden ? v->overrideWeight : 1.0f);
    return true;
}
void LfoStage::exchangeTracks(int scene, int a, int b, bool live) noexcept
{
    const auto i = ti(a), j = ti(b);
    if (i == j)
        return;
    auto& p = params_[static_cast<std::size_t>(scene & (kScenes - 1))];
    auto& mask = aftertouchMappings_[static_cast<std::size_t>(scene & (kScenes - 1))];
    mask = exchangeBits(mask, static_cast<int>(i), static_cast<int>(j));
    auto& bank = banks_[static_cast<std::size_t>(scene & (kScenes - 1))];
    std::swap(bank[i], bank[j]);
    std::swap(p[i], p[j]); // the image's setParams then finds them unchanged: no reconfigure
    if (! live)
        return;
    if (! identicalUnrouted_)
        std::swap(lfo_[i], lfo_[j]);
    std::swap(locks_[i], locks_[j]);
    std::swap(applied_[i], applied_[j]);
    std::swap(applied2_[i], applied2_[j]);
    std::swap(appliedEnvelope_[i], appliedEnvelope_[j]);
    std::swap(appliedAftertouch_[i], appliedAftertouch_[j]);
    std::swap(envelope_[i], envelope_[j]);
    std::swap(velocity_[i], velocity_[j]);
    std::swap(offsets_[i], offsets_[j]);
    pluginMask_ = exchangeBits(pluginMask_, static_cast<int>(i), static_cast<int>(j));
    std::swap(amount_[i], amount_[j]);
    std::swap(speedSet_[i], speedSet_[j]);
    dirty_ = exchangeBits(dirty_, static_cast<int>(i), static_cast<int>(j));
    routed_ = exchangeBits(routed_, static_cast<int>(i), static_cast<int>(j));
}

} // namespace engine::mod
