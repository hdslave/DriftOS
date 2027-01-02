#include "engine/scene/SceneImage.h"

#include "engine/fx/FxModel.h"
#include "engine/notes/TrackSettings.h"
#include "model/BarMode.h"
#include "model/KitNotes.h"
#include "model/MusicTime.h"
#include "model/Project.h"
#include "model/GenerateKit.h"
#include "model/Scales.h"
#include "model/StepCondition.h"
#include "params/Params.h"

#include <algorithm>
#include <cmath>
#include <string_view>

namespace engine::scene
{
namespace
{
template <class T> T clampTo(double v, int lo, int hi) noexcept
{
    if (! std::isfinite(v))
        return static_cast<T>(lo);
    const long r = std::lround(v);
    return static_cast<T>(std::clamp<long>(r, lo, hi));
}

constexpr int kEnvAttackMax = 127, kEnvTimeMax = 128; // hold / release 128 = INFINITY (model/EnvTime.h)
constexpr int kKnobMax = 127;
} // namespace

// DRUM MACHINE: the drums of the track's kit and the note each plays. Off without the mode, or on a track that cannot
// play a kit.
seq::drums::Kit drumKitOf(const model::Track& track) noexcept
{
    seq::drums::Kit kit;
    if (! track.seq.gen.drums || ! model::drums::canPlayKit(track))
        return kit;
    kit.on = true;
    kit.off = static_cast<std::uint8_t>(track.seq.gen.drumsOff);
    kit.transpose = clampTo<std::int8_t>(track.seq.transpose, -kKnobMax, kKnobMax);
    for (int d = 0; d < seq::drums::kDrums; ++d)
        kit.notes[static_cast<std::size_t>(d)] = static_cast<std::int8_t>(model::drums::kitNote(track, d));
    return kit;
}

// FNV-1a over the strings PluginHost mounts a PLUGIN track's plug-in from (reconcile: the preset is the sound only
// without a state), each ended by a zero byte.
std::uint64_t pluginKeyOf(const model::Track& track) noexcept
{
    if (track.type != model::TrackType::Plugin)
        return 0;
    const auto& p = track.plugin;
    std::uint64_t h = 14695981039346656037ull;
    const auto add = [&](std::string_view s)
    {
        for (const char c : s)
            h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ull;
        h *= 1099511628211ull; // the zero byte
    };
    add(p.id);
    add(p.state);
    add(p.state.empty() ? std::string_view {p.preset} : std::string_view {});
    return h;
}

TrackModulation modulationOf(const model::Track& t) noexcept
{
    TrackModulation im;
    const auto lfoDestination = [&](std::string_view key) {
        const auto* spec = params::find(key);
        if (spec == nullptr || ! spec->has(params::kLfoTarget) ||
            (params::isSampleRegionLfoTarget(spec->id) && t.type != model::TrackType::Sample))
            return mod::kNoDest;
        return spec->id;
    };
    const bool midiOut = t.type == model::TrackType::Midi || t.type == model::TrackType::As1;
    const auto secondDestination = [&](std::string_view key) {
        const auto id = lfoDestination(key);
        if (params::isStepLfoTarget(id))
            return id;
        return midiOut || key.starts_with("midi.") ? mod::kNoDest : id;
    };
    const auto envelopeOrPressureDestination = [&](std::string_view key) {
        const auto id = secondDestination(key);
        if (params::isStepLfoTarget(id) || params::isSampleRegionLfoTarget(id))
            return mod::kNoDest;
        if (id == mod::kNoDest || t.type == model::TrackType::Sample)
            return id;
        const auto group = params::spec(id).group;
        return group == "MIXER" || group == "FX" ? id : mod::kNoDest;
    };
    im.lfo = mod::LfoParams::fromModel(t.lfo, lfoDestination(t.lfo.destination), secondDestination(t.lfo.destination2),
                                     envelopeOrPressureDestination(t.lfo.envelopeDestination),
                                     envelopeOrPressureDestination(t.lfo.aftertouchDestination));
    for (const auto& link : t.lfo.links)
    {
        if (link.source < 0 || link.source > 3 || ! link.enabled)
            continue;
        base::RouteTarget target;
        if (! link.key.empty())
        {
            const auto id = link.source == 1 ? secondDestination(link.key) : envelopeOrPressureDestination(link.key);
            if (id == mod::kNoDest || params::isStepLfoTarget(id))
                continue;
            target.id = static_cast<std::uint32_t>(id);
        }
        else
        {
            if (link.pluginId.empty() || link.insert < -1 || link.insert >= base::kInsertsPerTrack ||
                (link.insert < 0 && (t.type != model::TrackType::Plugin || t.plugin.id != link.pluginId)) ||
                ! (link.low < link.high))
                continue;
            target = {base::routeToken(link.pluginId), base::routeToken(link.symbol), link.paramId,
                      link.insert, link.low, link.high};
            if (! target.plugin)
                continue;
        }
        auto& bank = im.routes;
        unsigned n = 0;
        while (n < bank.count && bank.entries[n].target != target)
            ++n;
        if (n == bank.entries.size())
            continue;
        if (n == bank.count)
            bank.entries[bank.count++].target = target;
        auto& entry = bank.entries[n];
        entry.depth[static_cast<unsigned>(link.source)] = static_cast<float>(std::clamp(link.depth, -100, 100)) * 0.01f;
        if (link.source == 1)
            entry.via = static_cast<float>(std::clamp(link.via, 0, 100)) * 0.01f;
        if (link.source == 2)
            bank.envelope = true;
    }
    return im;
}

notes::mfx::TrackImage midiFxOf(const model::Track& t) noexcept
{
    notes::mfx::TrackImage out {};
    for (int k = 0; k < model::kMidiFxSlots; ++k)
    {
        const auto& src = t.midiFx[static_cast<std::size_t>(k)];
        auto& dst = out[static_cast<std::size_t>(k)];
        const auto type = params::midifx::def(src.type) != nullptr ? static_cast<params::midifx::Type>(src.type)
                                                                   : params::midifx::Type::None;
        dst.type = static_cast<std::uint8_t>(type);
        dst.bypass = src.bypass;
        if (type == params::midifx::Type::Grid)
            for (std::size_t j = 0; j < dst.groove.size(); ++j)
                dst.groove[j] = params::midifx::clampValue(type, 1 + static_cast<int>(j % 4), src.groove[j]);
        for (int v = 0; v < model::kMidiFxValues; ++v)
            dst.values[static_cast<std::size_t>(v)] =
                params::midifx::clampValue(type, v, src.values[static_cast<std::size_t>(v)]);
    }
    return out;
}

TrackImage trackImageOf(const model::Track& t, bool stockEnvelopeTiming, double bpm) noexcept
{
    TrackImage im;
    im.type = t.type;
    im.pluginKey = pluginKeyOf(t);
    im.triggerMode = t.triggerMode;
    im.chokeGroup = clampTo<std::uint8_t>(t.chokeGroup, 0, notes::kChokeGroups);
    im.input = clampTo<std::uint8_t>(t.inputSource, 0, model::input::kCodeMax);
    // A damaged value is OFF, as SourceBank::setSynthInput takes it.
    im.synthInput = static_cast<std::uint8_t>(model::input::synthInputCode(t.synthInput) < 0 ? 0 : t.synthInput);
    im.scaleType = clampTo<std::uint8_t>(t.padScale.type, 0, UINT8_MAX);
    im.keyShift = clampTo<std::int8_t>(t.padScale.keyShift, INT8_MIN, INT8_MAX);
    im.scaleArea = clampTo<std::int8_t>(t.padScale.windowOffset, model::scales::kMinWindow, model::scales::kMaxWindow);
    im.midiScaleType = clampTo<std::uint8_t>(t.midiScale.type, 0, UINT8_MAX);
    im.midiScaleArea = clampTo<std::int8_t>(t.midiScale.position, model::scales::kMinWindow, model::scales::kMaxWindow);
    im.midiScaleDegreeOffset = clampTo<std::int8_t>(t.midiScale.degreeOffset, model::scales::kMinMidiDegreeOffset,
                                                   model::scales::kMaxMidiDegreeOffset);
    im.midiScaleRoot = clampTo<std::uint8_t>(t.midiScale.rootNote, 0, kKnobMax);
    for (std::size_t i = 0; i < im.drumNotes.size(); ++i)
        im.drumNotes[i] = std::min(t.midiScale.drumNotes[i], model::scales::kDrumOff);
    im.transpose = clampTo<std::int8_t>(t.seq.transpose, -24, 24); // lint-ok: ±2 octaves (A p.50)
    im.midiNote = clampTo<std::uint8_t>(t.midi.notes[0], 0, kKnobMax);
    im.outAssign = static_cast<std::uint8_t>(t.output);
    im.directOut = static_cast<std::uint8_t>(t.directOut);
    im.thruBypass = t.thruBypass;

    auto& p = im.playback;
    p.region.start = std::max<std::int64_t>(0, t.playback.start);
    p.region.loopStart = std::max<std::int64_t>(0, t.playback.loopStart);
    p.region.length = t.playback.length > 0 ? t.playback.length : model::playback::kWholeSample;
    p.region.loop = t.playback.loop;
    p.region.reverse = t.playback.reverse;
    p.pitchCents = static_cast<float>(t.playback.pitchCents);
    p.bypass = t.playback.bypass;
    p.stretch = t.playback.stretch;
    voice::setField(p, voice::PlaybackField::SourceBpm, static_cast<float>(t.playback.sourceBpm));
    for (int k = 0; k < voice::kGrainKnobs; ++k) // through setField: the knob's range
        voice::setField(p, static_cast<voice::PlaybackField>(static_cast<int>(voice::PlaybackField::GrainJitter) + k),
                        static_cast<float>(t.playback.grain[static_cast<std::size_t>(k)]));
    for (int k = 0; k < voice::kWaveKnobs; ++k)
        voice::setField(p, static_cast<voice::PlaybackField>(static_cast<int>(voice::PlaybackField::WavePosition) + k),
                        static_cast<float>(t.playback.wave[static_cast<std::size_t>(k)]));

    auto& e = im.env;
    e.attack = clampTo<std::uint8_t>(t.ampEnv.attack * kEnvAttackMax, 0, kEnvAttackMax);
    e.hold = clampTo<std::uint8_t>(t.ampEnv.hold * kEnvTimeMax, 0, kEnvTimeMax);
    e.release = clampTo<std::uint8_t>(t.ampEnv.release * kEnvTimeMax, 0, kEnvTimeMax);
    e.velocity = clampTo<std::uint8_t>(t.ampEnv.volume, 0, kKnobMax);
    e.decay = clampTo<std::uint8_t>(t.ampEnv.decay, 0, kKnobMax);
    e.sustain = clampTo<std::uint8_t>(t.ampEnv.sustain, 0, kKnobMax);
    e.velocityToAttack = clampTo<std::uint8_t>(t.ampEnv.velocityToAttack, 0, 100);
    e.velocityToLevel = clampTo<std::uint8_t>(t.ampEnv.velocityToLevel, 0, 100);
    e.velocitySensitive = t.ampEnv.velocitySensitive;
    e.retrigger = t.ampEnv.retrigger;
    e.sync = t.ampEnv.sync;
    e.stockTiming = stockEnvelopeTiming;
    e.bypass = t.ampEnv.bypass;
    e.attackCurve = t.ampEnv.attackCurve;
    e.releaseCurve = t.ampEnv.releaseCurve;

    auto& s = im.strip;
    s.volume = clampTo<std::uint8_t>(t.volume, 0, kKnobMax);
    s.pan = clampTo<std::int8_t>(t.pan, -64, 64); // lint-ok: the pan range
    s.mute = t.mute;
    s.solo = t.solo;
    s.send = clampTo<std::uint8_t>(t.send.amount, 0, kKnobMax);
    s.sendChannel = clampTo<std::uint8_t>(t.send.channel, 0, 1);
    s.sendPostFader = t.send.postFader;
    s.stopSteps = t.muteMode == model::MuteMode::Steps;

    const auto modulation = modulationOf(t);
    im.lfo = modulation.lfo;
    im.routes = modulation.routes;

    im.retrig.count = clampTo<std::uint8_t>(t.seq.retriggerCount, 1, seq::kMaxRetrigCount);
    im.retrig.speedIndex = clampTo<std::uint8_t>(t.seq.retriggerSpeed, 0, seq::kRetrigSpeeds - 1);
    im.gateSteps = notes::gateStepsOf(t.type, t.midi.length);
    im.midi = midi_rt::txTrackOf(t.midi);
    // Generic MIDI, whatever key is stored. A track that leaves it takes its new type one message before its preset, and
    // must not play as the AS-1, one note at a time, in between.
    if (t.type == model::TrackType::Midi)
        im.midi.as1Profile = false;
    im.midi.velocitySensitive = t.ampEnv.velocitySensitive; // TRACK SETTING VELOCITY of a PLUGIN track
    im.offset48 = clampTo<std::int16_t>(t.seq.offset, -model::musictime::kMaxOffset, model::musictime::kMaxOffset);
    im.midiFx = midiFxOf(t);
    im.condition = static_cast<std::uint8_t>(model::condition::checked(t.seq.condition));
    im.probability = clampTo<std::uint8_t>(t.seq.probability, 0, 100); // lint-ok: a percentage
    // FREE RATE's period is worked out at the project's tempo (bpm); the sequencer re-times it as the tempo moves.
    im.generative = seq::specFrom(t.seq.gen, bpm);
    im.drumKit = drumKitOf(t);
    im.generative.drums = im.drumKit.on;
    im.generative.sounds = soundsOf(t);
    if (t.isFrozen())
    {
        const auto& loop = *t.plugin.frozen;
        const auto pad = static_cast<std::size_t>(std::clamp(loop.padPattern, 0, base::kPatterns - 1));
        // Every recorded hit must reopen the print after a choke, even with an ALWAYS override on the step.
        im.condition = model::condition::kAlways;
        im.generative.enabled = false;
        im.type = model::TrackType::Sample;
        im.triggerMode = model::TriggerMode::OneShot;
        im.playback = {};
        im.playback.region.start = loop.start[pad];
        im.playback.region.length = loop.length[pad];
        im.env.bypass = true;
        im.playback.printed = true;
    }
    return im;
}

seq::Sounds soundsOf(const model::Track& t) noexcept
{
    if (t.type == model::TrackType::Sample)
        return t.playback.stretch == model::StretchMode::Off ? seq::Sounds::Sample : seq::Sounds::OneSample;
    return t.usesAs1() ? seq::Sounds::OneKey : seq::Sounds::Keys;
}

bool frozenImageSets(params::ParamId id) noexcept
{
    // The frozen branch above: TRIG, the whole playback (the print's region), the envelope bypassed. TRACK TYPE too,
    // but a change of it makes the track no longer frozen, and EngineSync installs the scene's image again for it.
    return id == params::ParamId::TrackTriggerMode || id == params::ParamId::SeqGenOn ||
           id == params::ParamId::SeqCondition ||
           voice::playbackFieldOf(id) != voice::PlaybackField::Count ||
           mod::ampEnvFieldOf(id) == mod::AmpEnvField::Bypass;
}

std::unique_ptr<SceneImage> buildSceneImage(const model::Project& project, int scene, const fxbank::FxSlotBank& fx,
                                            std::uint32_t quirkMask, int maxSteps) // rt-ok: message thread / worker
{
    auto im = std::make_unique<SceneImage>(); // rt-ok: message thread / worker
    const int s = scene & (base::kScenes - 1);
    const auto& sc = project.scenes[static_cast<std::size_t>(s)];
    im->scene = static_cast<std::uint8_t>(s);
    im->stockMidiGateTiming = project.origin.usesStockTiming();
    im->bpm = sc.bpm ? static_cast<float>(*sc.bpm) : 0.0f;
    im->masterVolume = sc.masterVolume;
    im->follow = model::normalisedRule(sc.follow);
    const auto stockEnvelopeTiming = project.stockEnvelopeTiming(s);
    for (std::size_t t = 0; t < base::kTracks; ++t)
    {
        im->tracks[t] = trackImageOf(sc.tracks[t], stockEnvelopeTiming, project.settings.tempo);
        auto& gen = im->tracks[t].generative;
        gen.sampleRole = model::kit::detect(project, sc.tracks[t]);
        if (gen.role == model::kit::Auto)
            gen.role = gen.sampleRole;
    }
    for (int p = 0; p < base::kPatterns; ++p)
    {
        const auto& pat = sc.patterns[static_cast<std::size_t>(p)];
        im->patternLength[static_cast<std::size_t>(p)] = static_cast<std::uint8_t>(model::playedSteps(pat.length, maxSteps));
        std::uint16_t mute = 0, solo = 0, xfB = 0, mfxOff = 0;
        for (int t = 0; t < base::kTracks; ++t)
        {
            xfB = static_cast<std::uint16_t>(xfB | (pat.xfadeB[static_cast<std::size_t>(t)] ? 1u << t : 0u));
            mfxOff = static_cast<std::uint16_t>(mfxOff | (pat.midiFxOff[static_cast<std::size_t>(t)] ? 1u << t : 0u));
            mute = static_cast<std::uint16_t>(mute | (pat.trackMutes[static_cast<std::size_t>(t)] ? 1u << t : 0u));
            solo = static_cast<std::uint16_t>(solo | (pat.trackSolos[static_cast<std::size_t>(t)] ? 1u << t : 0u));
        }
        im->patternMute[static_cast<std::size_t>(p)] = mute;
        im->patternSolo[static_cast<std::size_t>(p)] = solo;
        im->patternXfadeB[static_cast<std::size_t>(p)] = xfB;
        im->patternMidiFxOff[static_cast<std::size_t>(p)] = mfxOff;
    }
    im->assignMode = sc.routing.assignMode;
    im->headphoneCue = clampTo<std::uint8_t>(sc.routing.headphoneSource, 0, UINT8_MAX);
    im->afs = afsConfigOf(sc.afs ? *sc.afs : project.settings.afs);
    im->fx = fxbank::sceneState(project, s, fx, quirkMask);
    return im;
}
afs::AfsConfig afsConfigOf(const model::AfsSettings& a) noexcept
{
    afs::AfsConfig c;
    c.active = a.enabled;
    const bool master = a.route() == model::AfsRouteMode::Master || a.sendTrack < 0 || a.sendTrack >= base::kTracks;
    c.track = static_cast<std::int8_t>(master ? -1 : a.sendTrack);
    c.postFx = ! master && a.route() == model::AfsRouteMode::Post;
    return c;
}
} // namespace engine::scene
