// UNIVERSAL PROJECT LOADING: what a chunk's content shows of the app that wrote it. Each source app's file finds its own
// shapes (sources/*.cpp); this file finds this app's: the members freesp16 and LiveSP16 do not have (they keep them
// unread when they rewrite a chunk this app saved, so on their own they say "this app wrote it at some point", and a
// shape only they write, which this app drops on a save, says who wrote it last; a value of theirs this app keeps says
// only that they wrote it at some point: Trace::freesp16Carried).
#include "services/universal/RawTree.h"
#include "services/universal/Sources.h"

#include <initializer_list>

namespace services::universal
{
namespace
{
using raw::tag;
using raw::Value;

bool anyOf(const Value* map, std::initializer_list<int> tags)
{
    if (map == nullptr)
        return false;
    for (const int t : tags)
        if (raw::has(*map, t))
            return true;
    return false;
}
const Value* member(const Value& map, int key) { return raw::at(map, key); }

bool trackShowsUs(const Value& t)
{
    using model::Track;
    if (anyOf(&t, {tag<&Track::midiFx>(), tag<&Track::directOut>(), tag<&Track::insertOrder>(), tag<&Track::sendB>(),
                  tag<&Track::synthInput>()}))
        return true;
    // Not MASTER KEY FOLLOW (28): freesp16 writes its DIRECT OUT there (sources/Freesp16.cpp).
    if (anyOf(member(t, tag<&Track::playback>()), {tag<&model::Playback::grain>(), tag<&model::Playback::wave>()}))
        return true;
    if (anyOf(member(t, tag<&Track::ampEnv>()),
              {tag<&model::AmpEnvelope::decay>(), tag<&model::AmpEnvelope::sustain>(),
               tag<&model::AmpEnvelope::velocityToAttack>(), tag<&model::AmpEnvelope::velocityToLevel>()}))
        return true;
    if (anyOf(member(t, tag<&Track::seq>()),
              {tag<&model::SequencerSettings::probability>(), tag<&model::SequencerSettings::condition>()}))
        return true;
    if (const auto* s = member(t, tag<&Track::slices>()))
    {
        if (anyOf(s, {tag<&model::SliceSettings::gridStart>(), tag<&model::SliceSettings::colours>(),
                      tag<&model::SliceSettings::sounds>()}))
            return true;
        if (const auto* o = raw::at(*s, tag<&model::SliceSettings::padOffset>()); o != nullptr && o->isInt())
            return true;
    }
    if (const auto* s = member(t, tag<&Track::midiScale>()))
    {
        if (anyOf(s, {tag<&model::MidiScale::degreeOffset>(), tag<&model::MidiScale::drumMapName>(),
                      tag<&model::MidiScale::drumNames>()}))
            return true;
        if (const auto* d = raw::at(*s, tag<&model::MidiScale::drumNotes>()); d != nullptr && d->isArray())
            return true;
    }
    if (anyOf(member(t, tag<&Track::send>()), {tag<&model::Send::postFader>()}))
        return true;
    using model::Lfo;
    if (anyOf(member(t, tag<&Track::lfo>()),
              {tag<&Lfo::destination2>(), tag<&Lfo::depth2>(), tag<&Lfo::envelopeDestination>(),
               tag<&Lfo::envelopeDepth>(), tag<&Lfo::envelopeDecay>(), tag<&Lfo::aftertouchDestination>(),
               tag<&Lfo::aftertouchDepth>(), tag<&Lfo::useAftertouchMappings>(),
               tag<&Lfo::envelopeAttack>(), tag<&Lfo::envelopeHold>()}))
        return true;
    using model::MidiTrack;
    if (anyOf(member(t, tag<&Track::midi>()),
              {tag<&MidiTrack::padAftertouchMode>(), tag<&MidiTrack::cc3>(), tag<&MidiTrack::cc4>(),
               tag<&MidiTrack::cc3Bypass>(), tag<&MidiTrack::cc4Bypass>(), tag<&MidiTrack::mixValue>(),
               tag<&MidiTrack::mixCc>(), tag<&MidiTrack::synthPreset>(), tag<&MidiTrack::guideLabels>()}))
        return true;
    bool lane = false;
    if (const auto* motion = member(t, tag<&Track::motion>()))
        raw::eachListed(*motion,
                        [&](const Value& l) { lane |= raw::has(l, tag<&model::MotionLane::enabled>()); });
    return lane;
}

// Effect numbers past freesp16's last (PING PONG, 20); LiveSP16's last is PLUGIN (14).
constexpr std::int64_t kLastTheirEffect = 20;
bool ourEffect(const Value& fx)
{
    const auto* type = raw::at(fx, tag<&model::EffectSlot::type>());
    return type != nullptr && type->isInt() && type->asInt() > kLastTheirEffect;
}

bool effectShowsUs(const Value& slot)
{
    if (raw::has(slot, tag<&model::EffectSlot::preset>()) || ourEffect(slot))
        return true;
    if (anyOf(raw::at(slot, tag<&model::EffectSlot::plugin>()),
              {tag<&model::PluginFx::xyParams>(), tag<&model::PluginFx::xySymbols>()}))
        return true;
    if (const auto* s = raw::at(slot, tag<&model::EffectSlot::shiftParams>()); s != nullptr && s->isArray())
        return true;
    bool memory = false;
    if (const auto* m = raw::at(slot, tag<&model::EffectSlot::memory>()))
        raw::eachListed(*m,
                        [&](const Value& e)
                        {
                            memory |= raw::has(e, tag<&model::EffectSettings::preset>()) || ourEffect(e);
                            if (const auto* s = raw::at(e, tag<&model::EffectSettings::shiftParams>()))
                                memory |= s->isArray();
                        });
    return memory;
}
} // namespace

void driftOsTrace(int chunk, const Value& v, Trace& trace)
{
    if (chunk < 0)
    {
        using model::Project;
        const auto* settings = member(v, tag<&Project::settings>());
        trace.driftOs |= anyOf(settings, {tag<&model::ProjectSettings::masterKey>(),
                                            tag<&model::ProjectSettings::sendIntoMaster>(),
                                            tag<&model::ProjectSettings::stockSwing>(),
                                            tag<&model::ProjectSettings::mode2000>(),
                                            tag<&model::ProjectSettings::stockPlayback>(),
                                            tag<&model::ProjectSettings::retriggerSwing>()});
        trace.driftOs |= anyOf(member(v, tag<&Project::origin>()), {tag<&model::ProjectOrigin::nativeEnvelopeTiming>(),
                                                                    tag<&model::ProjectOrigin::stockRetrigs>()});
        if (const auto* ribbon = member(v, tag<&Project::ribbon>()))
        {
            trace.driftOs |= anyOf(ribbon, {tag<&model::RibbonSettings::aftertouch>(),
                                              tag<&model::RibbonSettings::aftertouchRelease>()});
            if (const auto* user = raw::at(*ribbon, tag<&model::RibbonSettings::user>())) // {bank: {item: RibbonItem}}
                raw::eachIndexed(*user,
                                 [&](int, const Value& bank)
                                 {
                                     raw::eachIndexed(bank,
                                                      [&](int, const Value& item)
                                                      {
                                                          trace.driftOs |=
                                                              raw::has(item, tag<&model::RibbonItem::release>());
                                                      });
                                 });
        }
        return;
    }
    trace.driftOs |= anyOf(&v, {tag<&model::Scene::stockEnvelopeTiming>(), tag<&model::Scene::follow>(),
                                tag<&model::Scene::rackFx>(), tag<&model::Scene::sendFxExtra>(),
                                tag<&model::Scene::sendBFx>(), tag<&model::Scene::masterFxExtra>(),
                                tag<&model::Scene::sendOrder>(), tag<&model::Scene::masterOrder>(),
                                tag<&model::Scene::stockMixerLocks>(), tag<&model::Scene::stockOffsets>()});
    raw::eachTrack(v, [&](int, const Value& t) { trace.driftOs |= trackShowsUs(t); });
    raw::eachEffectSlot(v, [&](const std::string&, const Value& slot) { trace.driftOs |= effectShowsUs(slot); });
    raw::eachPattern(v,
                     [&](int, const Value& p)
                     {
                         using model::Pattern;
                         trace.driftOs |= anyOf(&p, {tag<&Pattern::follow>(), tag<&Pattern::trackFollow>(),
                                                       tag<&Pattern::midiFxOff>()});
                         if (const auto* loops = raw::at(p, tag<&Pattern::loops>()); loops != nullptr && loops->isMap())
                             trace.driftOs = true;
                     });
}

Trace traceOf(int chunk, const Value& value)
{
    Trace t;
    driftOsTrace(chunk, value, t);
    sources::familyTrace(chunk, value, t);
    sources::freesp16Trace(chunk, value, t);
    sources::liveSp16Trace(chunk, value, t);
    return t;
}
} // namespace services::universal
