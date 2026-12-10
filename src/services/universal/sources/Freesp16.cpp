// UNIVERSAL PROJECT LOADING › freesp16 alone (github.com/freesp16/freesp16; revision in upstreams.tsv). What freesp16
// writes that LiveSP16 does not:
//
//   Pattern 7         TRACK LENGTH: 16 integers, 0 = the pattern's LENGTH, else 1–64 steps (here Pattern 7 is POLYMETER's
//                     TrackLoops, a map). A track plays step (run step mod length) from the start of the run: POLYMETER
//                     with that length, start 0, 1/16 and RESET FREE plays the same while the length fits the pattern.
//   Track 28          DIRECT OUT, the track's USB audio output, 0–12: the same list as this app's DIRECT OUT, which is at
//                     30. 28 here is MASTER KEY FOLLOW, 0–2 (AUTO, FOLLOW, OFF), so only 3–12 show freesp16. freesp16
//                     reads this app's MASTER KEY FOLLOW as DIRECT OUT and keeps this app's 30 unread; LiveSP16 keeps
//                     both unread. In a chunk freesp16 surely saved, 28 is DIRECT OUT and replaces 30. This app reads
//                     28 without checking its range, so a save here keeps 3–12: they show only that freesp16 wrote the
//                     chunk at some point, which says which app of the pair a bundle is, never who saved it last.
//   EffectType 15–20  LIMITER, STEREO IMAGER, TRANSIENT SHAPER, FREQ SHIFTER, RESONATOR, PING PONG (here 15–20 are
//                     RING MOD … CHANNEL EQ). STEREO IMAGER, FREQ SHIFTER, RESONATOR and PING PONG are this app's 26–29,
//                     ported from freesp16 with the same knobs. LIMITER and TRANSIENT SHAPER become this app's LIMITER
//                     and TRANSIENT, their knobs converted:
//     LIMITER    k0 GAIN 0…24 dB by 0.5 (here the same fraction plays the same gain; the knob shows whole dB),
//                k1 CEILING the same, k2 RELEASE 10^(0.03·i) ms on 0…100 (here 5…1000 ms, linear), k3 LINK and
//                k4 CLIP (none here: always linked, a hard ceiling)
//     TRANSIENT  k0 ATTACK, k1 SUSTAIN the same steps (their gains differ), k2 TIME 50^(i/100) ms (here SPEED: a 30·10^−v
//                ms detector, 3…30 ms), k3 OUTPUT ±12 dB by 0.5 (here ±15 dB by 0.1), k4 CLIP % (here the CLIP option,
//                type1), k5 MIX the same
#include "model/Enums.h"
#include "services/universal/RawTree.h"
#include "services/universal/Sources.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

namespace services::universal::sources
{
namespace
{
using raw::tag;
using raw::Value;
using model::EffectType;

constexpr int kTheirTrackLength = 7; // Pattern
constexpr int kTheirMaxLength = 64;
constexpr int kTheirDirectOut = 28; // Track
constexpr std::int64_t kLastDirectOut = static_cast<std::int64_t>(model::DirectOut::Ch8);
constexpr std::int64_t kLastKeyFollow = 2; // this app's MASTER KEY FOLLOW at 28: AUTO, FOLLOW, OFF

// Track 28 as this app's DIRECT OUT (30). Saved by freesp16: 28 is its DIRECT OUT. Saved by either app of the pair:
// LiveSP16 keeps this app's MASTER KEY FOLLOW there unread, so only a value past its last is moved. Saved by LiveSP16:
// it kept freesp16's DIRECT OUT unread and played the track through the master, so such a value is dropped.
void moveDirectOut(Value& track, const std::string& where, Saver saver, Report& report)
{
    const bool sure = saver == Saver::Freesp16;
    const auto ours = tag<&model::Track::directOut>();
    const auto* out = raw::at(track, kTheirDirectOut);
    if (out == nullptr || ! out->isInt())
    {
        if (sure && raw::erase(track, ours))
            report.add(Severity::Info, where, "DIRECT OUT: OFF there replaces the one this app had saved");
        else if (! sure && raw::has(track, ours))
            report.add(Severity::Info, where, "DIRECT OUT this app had saved kept; the other app played the track without it");
        return;
    }
    const auto v = out->asInt();
    if (! sure && v >= 0 && v <= kLastKeyFollow)
    {
        if (v > 0)
            report.add(Severity::Info, where,
                       std::string("MASTER KEY FOLLOW ") + (v == 1 ? "FOLLOW" : "OFF") +
                           " kept; had freesp16 saved this track, it was DIRECT OUT " + (v == 1 ? "1-2" : "3-4"));
        return;
    }
    raw::erase(track, kTheirDirectOut);
    if (saver == Saver::LiveSp16)
    {
        report.add(Severity::Info, where,
                   "DIRECT OUT that freesp16 had saved: LiveSP16 played the track through the master, and so does "
                   "this copy");
        if (raw::has(track, ours))
            report.add(Severity::Info, where,
                       "DIRECT OUT this app had saved kept; the other app played the track without it");
        return;
    }
    raw::erase(track, ours);
    if (v < 0 || v > kLastDirectOut)
        report.add(Severity::Info, where, "DIRECT OUT: an output this app does not have, OFF here");
    else if (v > 0)
        track.set(ours, Value(static_cast<long long>(v)));
}

// Their effect numbers 15–20 (freesp16's model/Enums.h).
enum class Theirs : int { Limiter = 15, StereoImager, TransientShaper, FreqShifter, Resonator, PingPong };
constexpr bool theirs(EffectType t) noexcept
{
    const int n = static_cast<int>(t);
    return n >= static_cast<int>(Theirs::Limiter) && n <= static_cast<int>(Theirs::PingPong);
}
const char* theirName(int n) noexcept
{
    switch (static_cast<Theirs>(n))
    {
        case Theirs::Limiter:
            return "LIMITER";
        case Theirs::StereoImager:
            return "STEREO IMAGER";
        case Theirs::TransientShaper:
            return "TRANSIENT SHAPER";
        case Theirs::FreqShifter:
            return "FREQ SHIFTER";
        case Theirs::Resonator:
            return "RESONATOR";
        case Theirs::PingPong:
            break;
    }
    return "PING PONG";
}
const char* ourName(EffectType t) noexcept // this app's effect at their number (when theirs is read as ours)
{
    switch (t)
    {
        case EffectType::RingMod:
            return "RING MOD";
        case EffectType::Tremolo:
            return "TREMOLO";
        case EffectType::AutoPan:
            return "AUTO PAN";
        case EffectType::AutoWah:
            return "AUTO WAH";
        case EffectType::Limiter:
            return "LIMITER";
        default:
            break;
    }
    return "CHANNEL EQ";
}

// Step fractions on a [lo, hi) grid of integer steps (FX-060: v = (i − lo)/(hi − 1 − lo); fx/Knobs.h stepIndex
// rounds v·span + lo).
int stepOf(double v, int lo, int hi) { return static_cast<int>(std::lround(lo + std::clamp(v, 0.0, 1.0) * (hi - 1 - lo))); }
double valueOf(int i, int lo, int hi) { return static_cast<double>(std::clamp(i, lo, hi - 1) - lo) / (hi - 1 - lo); }

// One knob of theirs as this app's knob value; no value: none here (the knob, its locks and motion are dropped).
// `clamped`: theirs is beyond this app's range, so the value is its nearest end.
struct Knob
{
    std::optional<double> value;
    bool clamped = false;
};
using KnobLaw = Knob (*)(double);
Knob same(double v) { return {v}; }
Knob dropped(double) { return {}; }
double limiterReleaseMs(double v) { return std::pow(10.0, 0.03 * stepOf(v, 0, 101)); }
Knob limiterRelease(double v)
{
    const int ms = static_cast<int>(std::lround(limiterReleaseMs(v)));
    return {valueOf(ms, 5, 1001), ms < 5};
}
double transientTimeMs(double v) { return std::pow(50.0, stepOf(v, 0, 101) / 100.0); }
Knob transientSpeed(double v) // TIME (ms) → SPEED (the detector's 30·10^−s ms)
{
    const int s = static_cast<int>(std::lround(100.0 * std::log10(30.0 / transientTimeMs(v))));
    return {valueOf(s, 0, 101), s < 0 || s > 100};
}
Knob transientOutput(double v) // ±12 dB by 0.5 → ±15 dB by 0.1
{
    const double db = stepOf(v, -24, 25) * 0.5;
    return {valueOf(static_cast<int>(std::lround(db * 10.0)), -150, 151)};
}

struct Remap
{
    EffectType to = EffectType::Off;
    bool port = false; // this app's port of their effect: every setting means the same
    std::array<KnobLaw, base::kKnobs> knobs {same, same, same, same, same, same};
};
Remap remapOf(int n)
{
    switch (static_cast<Theirs>(n))
    {
        case Theirs::Limiter:
            return {EffectType::Limiter, false, {same, same, limiterRelease, dropped, dropped, dropped}};
        case Theirs::TransientShaper:
            return {EffectType::Transient, false, {same, same, transientSpeed, transientOutput, dropped, same}};
        case Theirs::StereoImager:
            return {EffectType::StereoImager, true};
        case Theirs::FreqShifter:
            return {EffectType::FreqShifter, true};
        case Theirs::Resonator:
            return {EffectType::Resonator, true};
        case Theirs::PingPong:
            break;
    }
    return {EffectType::PingPong, true};
}

constexpr int kClipOff = 0;
std::string percent(double v)
{
    return std::to_string(stepOf(v, 0, 101)) + " %";
}
std::string ms(double v)
{
    char buf[32];
    std::snprintf(buf, sizeof buf, v < 10.0 ? "%.1f ms" : "%.0f ms", v);
    return buf;
}

// One slot's (or one remembered type's) effect of theirs as this app's. Notes say what did not carry over; a
// remembered type (EffectSlot::memory) does not play, so it gets none.
template <typename Fx>
void remapEffect(Fx& fx, const std::string& where, Report& report, bool remembered)
{
    const int n = static_cast<int>(fx.type);
    const auto r = remapOf(n);
    fx.type = r.to;
    if (r.port)
        return;
    const std::string name = theirName(n);
    const auto old = fx.params;
    fx.type1 = fx.type2 = 0;
    fx.sync = fx.lookAhead = false;
    fx.preset = {}; // one of their presets
    fx.shiftParams.reset();
    for (std::size_t k = 0; k < r.knobs.size(); ++k)
        fx.params[k] = r.knobs[k](old[k]).value.value_or(0.0);
    const int clip = stepOf(old[4], 0, 101);
    if (static_cast<Theirs>(n) == Theirs::TransientShaper)
        fx.type1 = clip > kClipOff ? 1 : 0;
    if (remembered)
        return;
    if (static_cast<Theirs>(n) == Theirs::Limiter)
    {
        if (stepOf(old[3], 0, 101) != 100 || clip != kClipOff)
            report.add(Severity::Lost, where,
                       name + ": LINK " + percent(old[3]) + " and CLIP " + percent(old[4]) +
                           " have no knob here (always linked, a hard ceiling)");
        if (stepOf(old[0], 0, 49) % 2 != 0)
            report.add(Severity::Info, where, name + ": GAIN plays the same; the knob here shows it in whole dB");
        if (limiterRelease(old[2]).clamped)
            report.add(Severity::Approx, where, name + ": RELEASE " + ms(limiterReleaseMs(old[2])) + " is 5 ms here");
        report.add(Severity::Approx, where, name + " plays as this app's LIMITER (its detector differs)");
        return;
    }
    if (clip > kClipOff && clip < 100)
        report.add(Severity::Approx, where, name + ": CLIP " + std::to_string(clip) + " % is CLIP ON here");
    if (transientSpeed(old[2]).clamped)
        report.add(Severity::Approx, where,
                   name + ": TIME " + ms(transientTimeMs(old[2])) + " plays as SPEED " +
                       (transientTimeMs(old[2]) > 30.0 ? "30 ms" : "3 ms") + " here (the end of its range)");
    report.add(Severity::Approx, where, name + " plays as this app's TRANSIENT (its ATTACK and SUSTAIN gains differ)");
}

// The locks and motion of an insert whose effect was converted: each knob by its law, or dropped.
void remapInsertAutomation(model::Scene& scene, int index, int track, int unit, const Remap& r, Report& report)
{
    if (r.port)
        return;
    const auto where = trackWhere(index, track) + " › FX" + std::to_string(unit + 1);
    int droppedLocks = 0, clamped = 0;
    for (auto& pattern : scene.patterns)
    {
        std::vector<model::StepLock> kept;
        kept.reserve(pattern.locks.size());
        for (auto lock : pattern.locks)
        {
            if (lock.track == track && model::fxLockUnit(lock.slot) == unit)
            {
                const auto knob = static_cast<std::size_t>(static_cast<int>(lock.slot) -
                                                           static_cast<int>(model::fxLockSlot(unit, 0)));
                const auto v = r.knobs[knob](lock.value);
                if (! v.value)
                {
                    ++droppedLocks;
                    continue;
                }
                lock.value = *v.value;
                clamped += v.clamped;
            }
            kept.push_back(lock);
        }
        pattern.locks = std::move(kept);
    }
    auto& lanes = scene.tracks[static_cast<std::size_t>(track)].motion;
    const auto key = [&](std::size_t knob) { return "fx" + std::to_string(unit + 1) + ".p" + std::to_string(knob + 1); };
    int droppedLanes = 0;
    std::vector<model::MotionLane> keptLanes;
    keptLanes.reserve(lanes.size());
    for (auto& lane : lanes)
    {
        bool keep = true;
        for (std::size_t k = 0; k < r.knobs.size(); ++k)
            if (lane.param == key(k))
                for (auto& p : lane.points)
                {
                    const auto v = r.knobs[k](p.value);
                    if (! v.value)
                    {
                        keep = false;
                        break;
                    }
                    p.value = *v.value;
                    clamped += v.clamped;
                }
        if (keep)
            keptLanes.push_back(std::move(lane));
        else
            ++droppedLanes;
    }
    lanes = std::move(keptLanes);
    if (droppedLocks > 0 || droppedLanes > 0)
        report.add(Severity::Lost, where,
                   std::to_string(droppedLocks) + " step locks and " + std::to_string(droppedLanes) +
                       " motion lanes on knobs this app does not have were dropped");
    if (clamped > 0)
        report.add(Severity::Approx, where,
                   std::to_string(clamped) + " step locks or motion points beyond this app's range play at its end");
    auto& lfo = scene.tracks[static_cast<std::size_t>(track)].lfo;
    for (std::size_t k = 0; k < r.knobs.size(); ++k)
        if (r.knobs[k] != same)
            for (const auto member : model::kTrackModDestinations) // DEST, DEST 2, the envelope's, aftertouch's
            {
                auto& dest = lfo.*member;
                if (dest != key(k))
                    continue;
                if (r.knobs[k] == dropped)
                {
                    report.add(Severity::Lost, where, "a modulation moved " + key(k) + ", a knob this app does not have");
                    dest.clear();
                }
                else
                    report.add(Severity::Approx, where, "a modulation moves " + key(k) + ", whose law changed");
            }
}

// An effect of theirs that is left as this app's (freesp16 or LiveSP16 unknown, Sources.cpp): only a note.
template <typename Fx>
void keepEffect(const Fx& fx, const std::string& where, Report& report)
{
    report.add(Severity::Approx, where,
               std::string(ourName(fx.type)) + " is read as this app's; in freesp16 it would be " +
                   theirName(static_cast<int>(fx.type)));
}
} // namespace

void freesp16Trace(int chunk, const Value& v, Trace& trace)
{
    if (chunk < 0)
        return;
    raw::eachTrack(v,
                   [&](int, const Value& track)
                   {
                       // This app reads 28 into MASTER KEY FOLLOW without checking its range, so a save here keeps
                       // 3–12: they show freesp16 wrote it at some point, not that it saved it last.
                       if (const auto* out = raw::at(track, kTheirDirectOut); out != nullptr && out->isInt())
                           trace.freesp16Carried |= out->asInt() > kLastKeyFollow && out->asInt() <= kLastDirectOut;
                   });
    raw::eachPattern(v,
                     [&](int, const Value& pattern)
                     {
                         // TrackLoops here (a map). Integers only: a development build of this app (never released)
                         // kept MIDI FX OFF there, an array of booleans.
                         if (const auto* lengths = raw::at(pattern, kTheirTrackLength); lengths != nullptr && lengths->isArray())
                             trace.freesp16 |= ! lengths->asArray().empty() &&
                                               std::all_of(lengths->asArray().begin(), lengths->asArray().end(),
                                                           [](const Value& l) { return l.isInt(); });
                     });
}

void freesp16Raw(int chunk, Value& v, Report& report, Saver saver)
{
    if (chunk < 0)
        return;
    raw::eachTrack(v, [&](int track, Value& t) { moveDirectOut(t, trackWhere(chunk, track), saver, report); });
    static const int kDefaultLength = model::Pattern {}.length;
    raw::eachPattern(
        v,
        [&](int p, Value& pattern)
        {
            const auto* lengths = raw::at(pattern, kTheirTrackLength);
            if (lengths == nullptr || ! lengths->isArray())
                return;
            if (saver == Saver::LiveSp16)
            {
                const auto& a = lengths->asArray();
                if (! a.empty() && std::all_of(a.begin(), a.end(), [](const Value& l) { return l.isInt(); }))
                {
                    raw::erase(pattern, kTheirTrackLength);
                    report.add(Severity::Info, sceneWhere(chunk),
                               "PATTERN " + std::to_string(p + 1) +
                                   ": TRACK LENGTH that freesp16 had saved: LiveSP16 played the pattern without it, "
                                   "and so does this copy");
                }
                return;
            }
            const auto patternLength =
                static_cast<int>(raw::intAt(pattern, tag<&model::Pattern::length>(), kDefaultLength));
            store::cbor::Array ours(base::kTracks, Value(0));
            bool any = false;
            const auto& a = lengths->asArray();
            for (std::size_t t = 0; t < a.size() && t < ours.size(); ++t)
            {
                const int length = static_cast<int>(std::clamp<std::int64_t>(a[t].asInt(), 0, kTheirMaxLength));
                if (length == 0 || length == patternLength)
                    continue;
                if (length > patternLength)
                {
                    report.add(Severity::Approx, trackWhere(chunk, static_cast<int>(t)),
                               "PATTERN " + std::to_string(p + 1) + ": TRACK LENGTH " + std::to_string(length) +
                                   " is longer than the pattern (" + std::to_string(patternLength) +
                                   " steps): it plays the pattern's length");
                    continue;
                }
                ours[t] = length;
                any = true;
            }
            raw::erase(pattern, kTheirTrackLength);
            if (! any)
                return;
            Value loops(store::cbor::Map {});
            loops.set(tag<&model::TrackLoops::length>(), Value(std::move(ours)));
            pattern.set(tag<&model::Pattern::loops>(), std::move(loops));
            if (patternLength % 2 != 0)
                report.add(Severity::Info, sceneWhere(chunk),
                           "PATTERN " + std::to_string(p + 1) + ": TRACK LENGTH plays as POLYMETER; with an odd "
                                                                "pattern length SWING may fall on other steps");
        });
}

KnobFate freesp16Knob(int theirNumber, int knob)
{
    if (knob < 0 || knob >= base::kKnobs)
        return KnobFate::Same;
    const auto law = remapOf(theirNumber).knobs[static_cast<std::size_t>(knob)];
    return law == same ? KnobFate::Same : law == dropped ? KnobFate::Dropped : KnobFate::Changed;
}
const char* freesp16EffectName(int theirNumber) { return theirName(theirNumber); }

void liveSp16Effects(model::Scene& scene, int index, Report& report)
{
    const auto dry = [&](model::EffectSlot& fx, const std::string& where)
    {
        const int n = static_cast<int>(fx.type);
        if (n <= static_cast<int>(EffectType::Plugin))
            return;
        std::string what = "effect " + std::to_string(n);
        if (theirs(fx.type))
            what += " (freesp16's " + std::string(theirName(n)) + ", or this app's " + ourName(fx.type) + ")";
        fx.type = EffectType::Off;
        report.add(Severity::Info, where, what + ": LiveSP16 has no such effect and played the slot dry; OFF here");
    };
    for (int t = 0; t < base::kTracks; ++t)
        for (int unit = 0; unit < base::kInsertsPerTrack; ++unit)
            dry(scene.tracks[static_cast<std::size_t>(t)].insertFx[static_cast<std::size_t>(unit)],
                trackWhere(index, t) + " › FX" + std::to_string(unit + 1));
    dry(scene.sendFx, sceneWhere(index) + " › SEND FX");
    dry(scene.masterFx, sceneWhere(index) + " › MASTER FX");
}

void freesp16Scene(model::Scene& scene, int index, Report& report, bool remapEffects)
{
    for (int t = 0; t < base::kTracks; ++t)
    {
        auto& track = scene.tracks[static_cast<std::size_t>(t)];
        for (int unit = 0; unit < base::kInsertsPerTrack; ++unit)
        {
            auto& slot = track.insertFx[static_cast<std::size_t>(unit)];
            const auto where = trackWhere(index, t) + " › FX" + std::to_string(unit + 1);
            if (! remapEffects)
            {
                if (theirs(slot.type))
                    keepEffect(slot, where, report);
                continue;
            }
            for (auto& m : slot.memory)
                if (theirs(m.type))
                    remapEffect(m, where, report, true);
            if (theirs(slot.type))
            {
                const auto r = remapOf(static_cast<int>(slot.type));
                remapEffect(slot, where, report, false);
                remapInsertAutomation(scene, index, t, unit, r, report);
            }
        }
    }
    for (auto* bus : {&scene.sendFx, &scene.masterFx})
    {
        const auto where = sceneWhere(index) + (bus == &scene.sendFx ? " › SEND FX" : " › MASTER FX");
        if (! remapEffects)
        {
            if (theirs(bus->type))
                keepEffect(*bus, where, report);
            continue;
        }
        for (auto& m : bus->memory)
            if (theirs(m.type))
                remapEffect(m, where, report, true);
        if (theirs(bus->type))
            remapEffect(*bus, where, report, false);
    }
}
} // namespace services::universal::sources
