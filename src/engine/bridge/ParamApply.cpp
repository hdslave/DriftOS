#include "engine/bridge/ParamApply.h"

#include "engine/Engine.h"
#include "params/MasterKey.h"

#include <cmath>

namespace engine::bridge
{
namespace
{
using params::ParamId;

int roundi(float v) noexcept { return std::isfinite(v) ? static_cast<int>(std::lround(v)) : 0; }
template <class T> T clampTo(float v, int lo, int hi) noexcept
{
    const int i = roundi(v);
    return static_cast<T>(i < lo ? lo : (i > hi ? hi : i));
}
bool on(float v) noexcept { return v >= 0.5f; }

struct Where
{
    int scene = 0, track = 0;
    bool ok = false;
};
Where trackOf(base::Scope s) noexcept
{
    if (! s.isTrack())
        return {};
    return {s.scene.value() & (kScenes - 1), s.track.value() & (kTracks - 1), true};
}
Where sceneOf(base::Scope s) noexcept
{
    if (! s.scene.valid())
        return {};
    return {s.scene.value() & (kScenes - 1), 0, true};
}

// A strip field of (scene, track): the mixer's per-scene table (it applies the current scene's itself).
bool strip(Engine& e, Where w, ParamId id, float v) noexcept
{
    auto p = e.mixer().strip(w.scene, w.track);
    switch (id)
    {
        case ParamId::TrackVolume: p.volume = clampTo<std::uint8_t>(v, 0, 127); break; // lint-ok: the knob range
        case ParamId::TrackPan: p.pan = clampTo<std::int8_t>(v, -64, 64); break;       // lint-ok: the pan range
        case ParamId::TrackMute: p.mute = on(v); break;
        case ParamId::TrackSolo: p.solo = on(v); break;
        case ParamId::TrackMuteMode: p.stopSteps = roundi(v) == static_cast<int>(model::MuteMode::Steps); break;
        case ParamId::SendAmount: p.send = clampTo<std::uint8_t>(v, 0, 127); break; // lint-ok: the knob range
        case ParamId::SendChannel: p.sendChannel = clampTo<std::uint8_t>(v, 0, 1); break;
        case ParamId::SendPostFader: p.sendPostFader = on(v); break;
        default: return false;
    }
    e.mixer().setStrip(w.scene, w.track, p, 0);
    return true;
}

bool lfo(Engine& e, Where w, ParamId id, float v) noexcept
{
    auto p = e.lfos().params(w.scene, w.track);
    switch (id)
    {
        case ParamId::LfoSpeed: p.speed = model::lfo::clampSpeed(v); break;
        case ParamId::LfoDepth: p.depth = clampTo<std::uint8_t>(v, 0, 127); break;      // lint-ok: the knob range
        case ParamId::LfoDepth2: p.depth2 = clampTo<std::int8_t>(v, -64, 63); break; // lint-ok: the signed second depth
        case ParamId::EnvelopeModDepth: p.envelopeDepth = clampTo<std::int8_t>(v, -64, 63); break; // lint-ok: signed depth
        case ParamId::EnvelopeModAttack: p.envelopeAttack = clampTo<std::uint8_t>(v, 0, 127); break; // lint-ok: knob range
        case ParamId::EnvelopeModHold: p.envelopeHold = clampTo<std::uint8_t>(v, 0, 127); break; // lint-ok: knob range
        case ParamId::EnvelopeModDecay: p.envelopeDecay = clampTo<std::uint8_t>(v, 0, 127); break; // lint-ok: knob range
        case ParamId::PadAftertouchMappings: p.useAftertouchMappings = on(v); break;
        case ParamId::PadAftertouchDepth: p.aftertouchDepth = clampTo<std::int8_t>(v, -64, 63); break; // lint-ok: signed depth
        case ParamId::LfoPhase: p.phase = clampTo<std::uint8_t>(v, 0, 127); break;      // lint-ok: the knob range
        case ParamId::LfoRandomSeeds: p.randomStart = clampTo<std::uint8_t>(v, 0, 127); break; // lint-ok: the knob
        case ParamId::LfoShape: p.shape = static_cast<mod::LfoShape>(clampTo<int>(v, 0, mod::kLfoShapes - 1)); break;
        case ParamId::LfoTriggerMode: p.mode = static_cast<model::LfoTriggerMode>(clampTo<int>(v, 0, 2)); break;
        case ParamId::LfoTriggerOn: p.triggerOn = static_cast<model::LfoTriggerOn>(clampTo<int>(v, 0, 2)); break;
        case ParamId::LfoSync: p.sync = on(v); break;
        case ParamId::LfoBypass: p.bypass = on(v); break;
        default: return false;
    }
    e.lfos().setParams(w.scene, w.track, p);
    return true;
}

bool output(Engine& e, mix::RoutingParam p, base::Scope scope, float v) noexcept
{
    return e.outputs().set(p, scope, v);
}
} // namespace

bool applyParam(Engine& e, ParamId id, base::Scope scope, float v) noexcept
{
    const Where t = trackOf(scope);
    if (id >= ParamId::DrumNote1 && id <= ParamId::DrumNote16 && t.ok)
    {
        e.router().setDrumNote(t.scene, t.track, static_cast<int>(id) - static_cast<int>(ParamId::DrumNote1),
                               clampTo<std::uint8_t>(v, 0, model::scales::kDrumOff));
        return true;
    }

    // ---- the router's track settings (type, trigger, choke, input, scales, NOTE 1, transpose)
    if (const auto f = notes::trackFieldOf(id); f != notes::TrackField::Count)
    {
        if (! t.ok)
            return false;
        e.router().setTrackParam(t.scene, t.track, f, v);
        e.midi().setTrackParam(t.scene, t.track, id, v); // NOTE 1 is also what the MIDI stage sends
        if (id == ParamId::TrackType)
            // A track's gate belongs to its type, as the scene image sets it. A live type change must set it too:
            // a track switched from SAMPLE to PLUGIN would otherwise keep gate 0, and every step it plays would go
            // without its Off and never end (its LENGTH locks are read only over a positive track gate).
            e.sequencer().setGateSteps(
                t.scene, t.track,
                notes::gateStepsOf(e.router().settings(t.scene, t.track).type,
                                   static_cast<double>(e.midi().track(t.scene, t.track).length)));
        return true;
    }
    // ---- sample playback (the engine's per-scene table)
    if (const auto f = voice::playbackFieldOf(id); f != voice::PlaybackField::Count)
    {
        if (! t.ok)
            return false;
        e.setPlaybackField(t.scene, t.track, f, v);
        return true;
    }
    // ---- amp envelope
    if (const auto f = mod::ampEnvFieldOf(id); f != mod::AmpEnvField::Count)
    {
        if (! t.ok)
            return false;
        auto p = e.envelope(t.scene, t.track);
        if (mod::applyParam(p, f, v))
            e.setEnvelope(t.scene, t.track, p);
        if (id == ParamId::EnvVelocitySensitive) // also a PLUGIN track's (midi_rt/TxTrack)
            e.midi().setTrackParam(t.scene, t.track, id, v);
        return true;
    }

    switch (id)
    {
        // ---- mixer strip
        case ParamId::TrackVolume:
        case ParamId::TrackPan:
        case ParamId::TrackMute:
        case ParamId::TrackSolo:
        case ParamId::TrackMuteMode:
        case ParamId::SendAmount:
        case ParamId::SendChannel:
        case ParamId::SendPostFader: return t.ok && strip(e, t, id, v);

        // ---- LFO
        case ParamId::LfoSpeed:
        case ParamId::LfoDepth:
        case ParamId::LfoDepth2:
        case ParamId::EnvelopeModDepth:
        case ParamId::EnvelopeModAttack:
        case ParamId::EnvelopeModHold:
        case ParamId::EnvelopeModDecay:
        case ParamId::PadAftertouchMappings:
        case ParamId::PadAftertouchDepth:
        case ParamId::LfoPhase:
        case ParamId::LfoRandomSeeds:
        case ParamId::LfoShape:
        case ParamId::LfoTriggerMode:
        case ParamId::LfoTriggerOn:
        case ParamId::LfoSync:
        case ParamId::LfoBypass: return t.ok && lfo(e, t, id, v);

        // ---- sequencer and ratchets
        case ParamId::SeqOffset:
            if (! t.ok)
                return false;
            e.sequencer().setTrackOffset(t.scene, t.track, roundi(v));
            return true;
        case ParamId::SeqCondition:
            if (! t.ok)
                return false;
            e.sequencer().setTrackCondition(t.scene, t.track, roundi(v));
            return true;
        case ParamId::SeqProbability:
            if (! t.ok)
                return false;
            e.sequencer().setTrackProbability(t.scene, t.track, roundi(v));
            return true;
        case ParamId::SeqGenOn:
        case ParamId::SeqGenHits:
        case ParamId::SeqGenLength:
        case ParamId::SeqGenRotate:
        case ParamId::SeqGenPart:
        case ParamId::SeqGenWoggle:
        case ParamId::SeqGenRate:
        case ParamId::SeqGenSmooth:
        case ParamId::SeqGenDisturb:
        case ParamId::SeqGenBurst:
        case ParamId::SeqGenKit:
        case ParamId::SeqGenKitCell:
        case ParamId::SeqGenFixed:
        case ParamId::SeqGenActivity:
        case ParamId::SeqGenPocket:
        case ParamId::SeqGenMaxCount:
        case ParamId::SeqGenResponse:
        case ParamId::SeqGenListen:
        case ParamId::SeqGenRelation:
        case ParamId::SeqGenPhrase:
        case ParamId::SeqGenBalance:
        case ParamId::SeqGenPins:
        case ParamId::SeqGenRests:
        case ParamId::SeqGenHitDepth:
        case ParamId::SeqGenTurnDepth:
        case ParamId::SeqGenVelDepth:
        case ParamId::SeqGenFeel:
        case ParamId::SeqGenPhraseReact:
        case ParamId::SeqGenStyle:
        case ParamId::SeqGenBeat:
        case ParamId::SeqGenNextBeat:
        case ParamId::SeqGenMorph:
        case ParamId::SeqGenTravel:
        case ParamId::SeqGenMine:
        case ParamId::SeqGenRoll:
        case ParamId::SeqGenRoute:
        case ParamId::SeqGenSeed:
        case ParamId::SeqGenCell:
        case ParamId::SeqGenToHits:
        case ParamId::SeqGenToRotate:
        case ParamId::SeqGenToVel:
        case ParamId::SeqGenInput:
        case ParamId::SeqGenDrift:
        case ParamId::SeqGenClock:
        case ParamId::SeqGenGroove:
        case ParamId::SeqGenFreeRate:
        case ParamId::SeqGenKey:
        case ParamId::SeqGenScale:
        case ParamId::SeqGenChord1:
        case ParamId::SeqGenChord2:
        case ParamId::SeqGenChord3:
        case ParamId::SeqGenChord4:
        case ParamId::SeqGenOctave:
        case ParamId::SeqGenNoteLength:
        case ParamId::SeqGenMotion:
        case ParamId::SeqGenTones:
        case ParamId::SeqGenLine:
        case ParamId::SeqGenSampleKey:
        {
            if (! t.ok)
                return false;
            auto g = e.sequencer().generative(t.scene, t.track);
            const int n = roundi(v);
            if (id == ParamId::SeqGenOn) g.enabled = on(v);
            else if (id == ParamId::SeqGenHits) g.hits = static_cast<std::uint8_t>(n);
            else if (id == ParamId::SeqGenLength) g.length = static_cast<std::uint8_t>(n);
            else if (id == ParamId::SeqGenRotate) g.rotate = static_cast<std::uint8_t>(n);
            else if (id == ParamId::SeqGenPart) g.part = static_cast<std::uint8_t>(n);
            else if (id == ParamId::SeqGenWoggle) g.woggle = static_cast<std::uint8_t>(n);
            else if (id == ParamId::SeqGenRate) g.rate = static_cast<std::uint8_t>(n);
            else if (id == ParamId::SeqGenSmooth) g.smooth = static_cast<std::uint8_t>(n);
            else if (id == ParamId::SeqGenDisturb) g.disturb = static_cast<std::uint8_t>(n);
            else if (id == ParamId::SeqGenKit) g.role = model::kit::checked(n);
            else if (id == ParamId::SeqGenKitCell)
                g.kitCell = on(v);
            else if (id == ParamId::SeqGenFixed)
                g.fixed = on(v);
            else if (id == ParamId::SeqGenActivity)
                g.activity = static_cast<std::uint8_t>(std::clamp(n, 0, 100));
            else if (id == ParamId::SeqGenPocket)
                g.pocket = static_cast<std::int8_t>(std::clamp(n, -24, 24));
            else if (id == ParamId::SeqGenMaxCount)
                g.maxCount = static_cast<std::uint8_t>(std::clamp(n, 1, 4));
            else if (id == ParamId::SeqGenResponse)
                g.response = static_cast<std::uint8_t>(std::clamp(n, 0, 100));
            else if (id == ParamId::SeqGenListen)
                g.listen = static_cast<std::uint8_t>(std::clamp(n, 0, 16));
            else if (id == ParamId::SeqGenRelation)
                g.relation = static_cast<std::uint8_t>(std::clamp(n, 0, 3));
            else if (id == ParamId::SeqGenPhrase)
                g.phrase = static_cast<std::uint8_t>(std::clamp(n, 0, 255));
            else if (id == ParamId::SeqGenBalance)
                g.balance = static_cast<std::uint8_t>(std::clamp(n, 0, 100));
            else if (id == ParamId::SeqGenPins)
                g.pins = static_cast<std::uint16_t>(std::clamp(n, 0, 65535));
            else if (id == ParamId::SeqGenRests)
                g.rests = static_cast<std::uint16_t>(std::clamp(n, 0, 65535));
            else if (id == ParamId::SeqGenHitDepth)
                g.hitDepth = static_cast<std::uint8_t>(std::clamp(n, 0, 100));
            else if (id == ParamId::SeqGenTurnDepth)
                g.turnDepth = static_cast<std::uint8_t>(std::clamp(n, 0, 100));
            else if (id == ParamId::SeqGenVelDepth)
                g.velDepth = static_cast<std::uint8_t>(std::clamp(n, 0, 100));
            else if (id == ParamId::SeqGenFeel)
            {
                g.amount = static_cast<std::uint8_t>(std::clamp(n, 0, 100));
                g.refeel();
            }
            else if (id == ParamId::SeqGenPhraseReact)
                g.phraseReact = on(v);
            else if (id == ParamId::SeqGenStyle)
            {
                g.style = static_cast<std::uint8_t>(std::clamp(n, 0, static_cast<int>(model::kGenStyles.size()) - 1));
                g.refeel();
            }
            else if (id == ParamId::SeqGenBeat)
                g.beat = static_cast<std::uint8_t>(std::clamp(n, 0, model::kGenBeatPicks - 1));
            else if (id == ParamId::SeqGenNextBeat)
                g.nextBeat = static_cast<std::uint8_t>(std::clamp(n, 0, model::kGenBeatPicks - 1));
            else if (id == ParamId::SeqGenMorph)
                g.morph = static_cast<std::uint8_t>(std::clamp(n, 0, 100));
            else if (id == ParamId::SeqGenTravel)
                g.travel = static_cast<std::uint8_t>(std::clamp(n, 0, static_cast<int>(model::kGenTravels.size()) - 1));
            else if (id == ParamId::SeqGenMine)
                g.mine = on(v);
            else if (id == ParamId::SeqGenRoll) g.roll = static_cast<std::uint8_t>(std::clamp(n, 0, 100));
            else if (id == ParamId::SeqGenBurst) g.burst = static_cast<std::uint8_t>(n);
            else if (id == ParamId::SeqGenRoute) g.route = static_cast<std::uint8_t>(n);
            else if (id == ParamId::SeqGenSeed) g.seed = static_cast<std::uint8_t>(n);
            else if (id == ParamId::SeqGenCell) g.cell = static_cast<std::uint8_t>(std::clamp(n, 0, model::kGenCells - 1));
            else if (id == ParamId::SeqGenInput) g.input = static_cast<std::uint8_t>(std::clamp(n, 0, 1));
            else if (id == ParamId::SeqGenDrift) g.drift = static_cast<std::uint8_t>(std::clamp(n, 0, 100));
            else if (id == ParamId::SeqGenClock) g.clock = static_cast<std::uint8_t>(std::clamp(n, 0, 1));
            else if (id == ParamId::SeqGenGroove) g.groove = on(v);
            else if (id == ParamId::SeqGenKey) g.key = static_cast<std::uint8_t>(n);
            else if (id == ParamId::SeqGenScale) g.scale = static_cast<std::uint8_t>(n);
            else if (id >= ParamId::SeqGenChord1 && id <= ParamId::SeqGenChord4)
                g.chords[static_cast<std::size_t>(id) - static_cast<std::size_t>(ParamId::SeqGenChord1)] =
                    static_cast<std::uint8_t>(n);
            else if (id == ParamId::SeqGenOctave) g.octave = static_cast<std::int8_t>(n);
            else if (id == ParamId::SeqGenNoteLength) g.noteLength = static_cast<std::uint8_t>(n);
            else if (id == ParamId::SeqGenMotion) g.motion = static_cast<std::uint8_t>(n);
            else if (id == ParamId::SeqGenTones) g.tones = static_cast<std::uint8_t>(n);
            else if (id == ParamId::SeqGenLine) g.line = static_cast<std::uint8_t>(n);
            else if (id == ParamId::SeqGenSampleKey) g.sampleKey = static_cast<std::uint8_t>(n);
            else if (id == ParamId::SeqGenFreeRate)
                g.freeRate = static_cast<std::uint8_t>(
                    std::clamp(n, 0, static_cast<int>(model::kGenFreeHz.size()) - 1));
            else
            {
                const auto bit = id == ParamId::SeqGenToHits     ? engine::seq::kGenToHits
                                 : id == ParamId::SeqGenToRotate ? engine::seq::kGenToRotate
                                                                 : engine::seq::kGenToVel;
                g.dest = static_cast<std::uint8_t>(on(v) ? g.dest | bit : g.dest & ~bit);
            }
            e.sequencer().setGenerative(t.scene, t.track, g);
            return true;
        }
        case ParamId::SeqRetriggerCount:
        case ParamId::SeqRetriggerSpeed:
        {
            if (! t.ok)
                return false;
            const auto r = e.perf().trackRetrig(t.scene, t.track);
            const bool count = id == ParamId::SeqRetriggerCount;
            e.perf().setRetrig(t.scene, t.track, count ? roundi(v) : r.count, count ? r.speedIndex : roundi(v));
            return true;
        }
        case ParamId::MidiLength:
            // The gate of note tracks (steps); sample tracks have none (their Off is the envelope's).
            if (! t.ok)
                return false;
            e.sequencer().setGateSteps(t.scene, t.track,
                                       notes::gateStepsOf(e.router().settings(t.scene, t.track).type,
                                                          static_cast<double>(v)));
            e.midi().setTrackParam(t.scene, t.track, id, v);
            return true;

        // ---- outputs
        case ParamId::TrackOutput: return t.ok && output(e, mix::RoutingParam::OutAssign, scope, v);
        case ParamId::TrackDirectOut:
            return t.ok && output(e, mix::RoutingParam::DirectAssign, scope, v);
        case ParamId::TrackThruBypass: return t.ok && output(e, mix::RoutingParam::ThruBypass, scope, v);
        case ParamId::RoutingAssign:
            return sceneOf(scope).ok &&
                   output(e, mix::RoutingParam::AssignMode, base::Scope::ofScene(scope.scene), v);
        case ParamId::RoutingHeadphone:
            return sceneOf(scope).ok &&
                   output(e, mix::RoutingParam::HeadphoneCue, base::Scope::ofScene(scope.scene), v);
        case ParamId::RoutingFxMode:
        {
            const Where s = sceneOf(scope);
            if (! s.ok)
                return false;
            e.setFxMode(s.scene, roundi(v));
            return true;
        }

        // ---- scene
        case ParamId::SceneBpm:
        {
            const Where s = sceneOf(scope);
            if (! s.ok)
                return false;
            e.switcher().setSceneBpm(s.scene, v > 0.0f ? v : 0.0f);
            return true;
        }

        case ParamId::SceneMasterVolume:
        {
            const Where s = sceneOf(scope);
            if (! s.ok)
                return false;
            e.mixer().setSceneMasterVolume(s.scene, roundi(v));
            return true;
        }

        // ---- project
        case ParamId::ProjectMasterVolumePerScene: e.mixer().setMasterVolumePerScene(on(v)); return true;
        case ParamId::ProjectMasterVolume: e.mixer().setGlobal(mix::GlobalParam::MasterVolume, v); return true;
        case ParamId::ProjectSendVolume: e.mixer().setGlobal(mix::GlobalParam::SendReturnVolume, v); return true;
        case ParamId::ProjectSendIntoMaster: e.mixer().setGlobal(mix::GlobalParam::SendIntoMaster, v); return true;
        case ParamId::ProjectHeadphoneVolume:
            e.mixer().setGlobal(mix::GlobalParam::HeadphoneVolume, v);
            e.outputs().setHeadphoneVolume(v);
            return true;
        case ParamId::ProjectMonitorVolume:
            return output(e, mix::RoutingParam::MonitorLevel, base::Scope::project(), v);
        case ParamId::ProjectSoftLimiter:
            e.mixer().setGlobal(mix::GlobalParam::SoftLimiter, on(v) ? 1.0f : 0.0f);
            e.sampling().setLimiter(on(v));
            return true;
        case ParamId::ProjectSwing: e.sequencer().setSwing(roundi(v)); return true;
        case ParamId::ProjectRetriggerSwing: e.perf().setRetriggerSwing(on(v)); return true;
        case ParamId::ProjectMasterKey: // MIDI FX: the scale of PITCH / NOTE ECHO with SCALE ON
        {
            const int key = clampTo<int>(v, 0, params::masterKey::kLast);
            e.midiFx().setKey(key == 0 ? -1 : params::masterKey::pitchClass(key), params::masterKey::minor(key));
            return true;
        }
        case ParamId::ProjectTempo:
            if (! (v > 0.0f))
                return false;
            e.transport().setTempo(static_cast<double>(v));
            return true;
        case ParamId::ProjectPatternQuantize:
            e.switcher().setUnit(static_cast<seq::SwitchUnit>(clampTo<int>(v, 0, 4)));
            return true;
        case ParamId::ProjectPadQuantize: // the record QUANTIZE of live hits (SEQ-042)
            e.sequencer().setRecordQuantize(static_cast<model::QuantizeUnit>(
                clampTo<int>(v, 0, static_cast<int>(model::QuantizeUnit::Eighth))));
            return true;
        case ParamId::ProjectPadStartsSequence: e.sequencer().setPadStartsSequence(on(v)); return true;
        case ParamId::ProjectLiveQuantize: // the grid index arrives with ControlId::LiveQuant (app/views/FrameArea)
            e.liveQuant().setEnabled(on(v));
            return true;
        case ParamId::ProjectMode2000: e.setMode2000(on(v)); return true;
        case ParamId::ProjectStockPlayback: e.setStockPlayback(on(v)); return true;
        case ParamId::ProjectPlayArrangement: e.arranger().setSongMode(on(v)); return true;
        case ParamId::RibbonPitchBottom: e.setRibbonPitch(false, roundi(v)); return true;
        case ParamId::RibbonPitchTop: e.setRibbonPitch(true, roundi(v)); return true;

        // ---- no engine effect here: UI-only values, the recorder's own settings and lock-only values (they reach
        // the engine as step locks). The MIDI track's transmit values go to the MIDI stage (midi_rt/TxTrack).
        default: return t.ok && e.midi().setTrackParam(t.scene, t.track, id, v);
    }
}

bool applyLfoDestination(Engine& e, base::Scope scope, int dest) noexcept
{
    const Where t = trackOf(scope);
    if (! t.ok)
        return false;
    auto p = e.lfos().params(t.scene, t.track);
    p.destination = dest >= 0 && dest < params::kParamCount ? static_cast<params::ParamId>(dest) : mod::kNoDest;
    e.lfos().setParams(t.scene, t.track, p);
    return true;
}
} // namespace engine::bridge
