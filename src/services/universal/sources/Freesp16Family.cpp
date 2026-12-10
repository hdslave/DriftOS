// UNIVERSAL PROJECT LOADING › freesp16 and LiveSP16: what both apps changed the same way since this app forked from
// freesp16 v2 (LiveSP16 takes freesp16's model from upstream). Checked against the revisions in upstreams.tsv.
//
// Their members at other tags than fields.def's:
//   PadScale 4       AREA: the scale degree pad 1 plays, −24…+12 (here windowOffset 3 counts pages of 16 degrees)
//   PadScale 3       an older page value they no longer read (left in a file they saved before they moved AREA)
//   MidiScale 4      AREA, the same degree (here position 2 counts pages and degreeOffset 5 adds degrees; 4 = drumNotes)
//   MidiScale 2      the older page value, unread
//   EffectSettings 7, EffectSlot 10    the preset mark (here 8 and 11; 7 and 10 hold the SHIFT page's knobs)
//
// Members of this app's they keep unread when they rewrite a chunk this app saved, which must not outlive their edits:
//   MidiScale 5      degreeOffset: their AREA replaces it, AREA 0 (not written) too
//   SliceSettings 4  padOffset (an integer): it takes the place of windowOffset here, which is the AREA they edit
//   SliceSettings 5  gridStart: they lay the slice grid from the sample's start
//   EffectSettings 8, EffectSlot 11    this app's preset mark: with none of theirs, they showed no preset
//
// Laws whose meaning changed with no change of tag:
//   ATTACK, HOLD, RELEASE   their time table for all three stages (units of a 1/16 note at 120 BPM, 125 ms; with SYNC
//                           1/16 notes of the tempo), linear between knots. This app's stock timing (Scene::
//                           stockEnvelopeTiming, which every converted scene gets) plays the same HOLD and RELEASE except
//                           index 127 (65 units there, 64 here), and an ATTACK that meets theirs at 0–96, 105, 119 and
//                           127 but is drawn through other knots between (model/EnvTime.cpp): ATTACK moves to the index
//                           whose time is nearest, the same with SYNC (both scale the table by 120 / BPM). The stock
//                           timing brings the unit's other envelope details too, which they do not have (noted once an
//                           open): an idle sample track's note starts 1 ms late, a VELOCITY 0 lock starts from silence,
//                           and a linear release ends one frame apart.
//   LFO SPEED, SYNC off     0.01 · 4000^(v/127) Hz there, faster as v rises; a cycle of 1/16 s + 15.9375 s · (v/127)²
//                           here, slower as v rises (model/LfoLaw.h). SYNC's divisions for 0–127 are the same; they
//                           play this app's 128 and 129 (256 and 512 STEPS, kept unread) as 127.
#include "model/EnvTime.h"
#include "model/LfoLaw.h"
#include "model/Scales.h"
#include "services/universal/RawTree.h"
#include "services/universal/Sources.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <tuple>

namespace services::universal::sources
{
namespace
{
using raw::tag;
using raw::Value;
namespace env = model::ampenv;

// Their tags (see the top of the file).
constexpr int kTheirArea = 4;
constexpr int kTheirOldPadPage = 3;
constexpr int kTheirOldMidiPage = 2;
constexpr int kTheirSlotPreset = 10;
constexpr int kTheirSettingsPreset = 7;
constexpr int kTheirMinArea = -24, kTheirMaxArea = 12;

// Their envelope table (freesp16's model/EnvTime.cpp): (index, units), linear between knots. HOLD and RELEASE end with
// 126 → 64 and 127 → 65 units.
struct Knot
{
    int index;
    double units;
};
constexpr Knot kTheirAttack[] = {{0, 0}, {20, 1}, {30, 2}, {60, 8}, {92, 16}, {98, 19}, {111, 32}, {127, 64}};
constexpr double kTheirUnitSeconds = 0.125;
constexpr int kStockLastIndex = 127;      // HOLD / RELEASE: 8.125 s there, 8 s here

double theirAttackUnits(int index)
{
    index = std::clamp(index, 0, static_cast<int>(env::kMaxFiniteIndex));
    const Knot* k = kTheirAttack;
    while (k[1].index < index)
        ++k;
    return k->units + (k[1].units - k->units) * (index - k->index) / (k[1].index - k->index);
}

struct Attack
{
    int index = 0;
    bool approximate = false; // more than 10 % from their time
    double theirs = 0.0, ours = 0.0; // seconds at 120 BPM
};
// Their ATTACK index as the index of this app's stock timing whose time is nearest (in proportion: the ear hears times
// by their ratio). SYNC scales both tables by 120 / BPM, so the same index serves.
Attack attackIndex(int theirs)
{
    Attack a;
    a.theirs = theirAttackUnits(theirs) * kTheirUnitSeconds;
    if (a.theirs <= 0.0)
        return a; // 0 ms here too
    double best = 1e300;
    for (int i = 1; i <= env::kMaxFiniteIndex; ++i)
    {
        const double s = env::envSecondsExact(env::EnvStage::Attack, static_cast<std::uint8_t>(i), false, 120.0, true);
        if (const double d = std::abs(std::log(s / a.theirs)); d < best)
        {
            best = d;
            a.index = i;
            a.ours = s;
        }
    }
    a.approximate = best > std::log(1.1);
    return a;
}

struct Speed
{
    double value = 0.0;
    bool outside = false; // their rate is beyond this app's free range (1/16…16 Hz): the nearest end
    double theirHz = 0.0;
};
constexpr double kKnobMax = static_cast<double>(model::lfo::kKnobMax);
constexpr double kShortestCycle = static_cast<double>(model::lfo::kShortestCycle),
                 kCycleSpan = static_cast<double>(model::lfo::kCycleSpan);
Speed lfoSpeed(double theirs)
{
    const double v = std::clamp(theirs, 0.0, kKnobMax);
    Speed s;
    s.theirHz = 0.01 * std::pow(4000.0, v / kKnobMax);
    double x2 = (1.0 / s.theirHz - kShortestCycle) / kCycleSpan; // (v/127)² here
    s.outside = x2 < 0.0 || x2 > 1.0;
    x2 = std::clamp(x2, 0.0, 1.0);
    s.value = std::round(kKnobMax * 10.0 * std::sqrt(x2)) / 10.0; // the knob's fine step
    return s;
}

std::string seconds(double s)
{
    char buf[32];
    if (s < 1.0)
        std::snprintf(buf, sizeof buf, "%.1f ms", s * 1000.0);
    else
        std::snprintf(buf, sizeof buf, "%.2f s", s);
    return buf;
}
std::string hertz(double hz)
{
    char buf[32];
    std::snprintf(buf, sizeof buf, hz < 1.0 ? "%.3f Hz" : "%.2f Hz", hz);
    return buf;
}

// PadScale: their AREA (the degree pad 1 plays) as a page and KEY SHIFT here. Some AREAs have no page here; then the
// setting that plays the most pads alike (then the smallest total difference) is kept.
void convertPadScale(Value& scale, const std::string& where, Report& report)
{
    const bool stale = raw::erase(scale, kTheirOldPadPage);
    const int area = static_cast<int>(std::clamp<std::int64_t>(raw::intAt(scale, kTheirArea), kTheirMinArea,
                                                               kTheirMaxArea));
    raw::erase(scale, kTheirArea);
    if (stale && area == 0)
        report.add(Severity::Info, where, "SCALE: an older AREA value the other app no longer reads was dropped");
    if (area == 0)
        return;
    const auto mask = model::scales::scaleMask(static_cast<int>(raw::intAt(scale, tag<&model::PadScale::type>())));
    const int key = static_cast<int>(std::clamp<std::int64_t>(raw::intAt(scale, tag<&model::PadScale::keyShift>()),
                                                              model::scales::kMinKeyShift, model::scales::kMaxKeyShift));
    const auto theirs = [&](int pad)
    {
        return model::scales::degreeSemitones(pad + area, mask) +
               model::scales::clampInt(key, model::scales::kMinKeyShift, model::scales::kMaxKeyShift);
    };
    struct Best
    {
        int differing = model::scales::kPads + 1, total = 0, keyMove = 0, page = 0, key = 0;
    } best;
    for (int page = model::scales::kMinWindow; page <= model::scales::kMaxWindow; ++page)
        for (int k = model::scales::kMinKeyShift; k <= model::scales::kMaxKeyShift; ++k)
        {
            int differing = 0, total = 0;
            for (int pad = 0; pad < model::scales::kPads; ++pad)
            {
                const int d = std::abs(model::scales::padSemitones(pad, mask, k, page) - theirs(pad));
                differing += d != 0;
                total += d;
            }
            const Best b {differing, total, std::abs(k - key) + std::abs(page), page, k};
            if (std::tie(b.differing, b.total, b.keyMove) < std::tie(best.differing, best.total, best.keyMove))
                best = b;
        }
    raw::setInt(scale, tag<&model::PadScale::windowOffset>(), best.page);
    raw::setInt(scale, tag<&model::PadScale::keyShift>(), best.key);
    const auto what = "SCALE AREA " + std::to_string(area) + ": AREA " + std::to_string(best.page) + ", KEY " +
                      std::to_string(best.key);
    if (best.differing == 0)
        report.add(Severity::Info, where, what + " (the same notes)");
    else
        report.add(Severity::Approx, where,
                   what + " (" + std::to_string(best.differing) + " of " + std::to_string(model::scales::kPads) +
                       " pads play other notes: this app moves AREA by pages)");
}

// MidiScale: their AREA is exactly position 0 with that many degrees added. An AREA of 0 is not written, and then a
// degreeOffset this app had saved (which they keep unread) must go too: they played the pads without it.
void convertMidiScale(Value& scale, const std::string& where, Report& report)
{
    if (const auto* drums = raw::at(scale, kTheirArea); drums != nullptr && drums->isArray())
        return; // this app's drum map: they drop a member of theirs that is not an integer, so the scale is this app's
    // This app's DRUM MAP (a type past their last scale) without its pad notes: they played it CHROMATIC.
    if (raw::intAt(scale, tag<&model::MidiScale::type>()) == model::scales::kDrumMap)
    {
        raw::setInt(scale, tag<&model::MidiScale::type>(), 0);
        report.add(Severity::Info, where, "MIDI SCALE: DRUM MAP without its pad notes played CHROMATIC there, here too");
    }
    const bool stale = raw::erase(scale, kTheirOldMidiPage);
    const auto* area = raw::at(scale, kTheirArea); // after the erase, which moves the map's members
    if (area == nullptr)
    {
        if (stale)
            report.add(Severity::Info, where, "MIDI SCALE: an older AREA value the other app no longer reads was dropped");
        if (raw::erase(scale, tag<&model::MidiScale::degreeOffset>()))
            report.add(Severity::Info, where, "MIDI SCALE: AREA 0 there, so the AREA this app had saved was dropped");
        return;
    }
    const auto degrees = std::clamp<std::int64_t>(area->isInt() ? area->asInt() : 0, kTheirMinArea, kTheirMaxArea);
    raw::erase(scale, kTheirArea);
    raw::setInt(scale, tag<&model::MidiScale::degreeOffset>(), degrees);
}

// SliceSettings: a padOffset this app had saved (an integer; they keep it unread) would override the AREA they edited,
// and a gridStart would move the grid they laid from the sample's start.
void dropSliceMembers(Value& slices, const std::string& where, Report& report)
{
    if (const auto* offset = raw::at(slices, tag<&model::SliceSettings::padOffset>()); offset != nullptr && offset->isInt())
    {
        // (LiveSP16's slice colours are an array there: sources/LiveSp16.cpp)
        raw::erase(slices, tag<&model::SliceSettings::padOffset>());
        report.add(Severity::Info, where, "SLICE AREA: the AREA they set replaces the one this app had saved");
    }
    if (raw::intAt(slices, tag<&model::SliceSettings::gridStart>()) != 0)
        report.add(Severity::Info, where, "SLICES: the grid starts at the sample's start, as they laid it");
    raw::erase(slices, tag<&model::SliceSettings::gridStart>());
}

// A preset mark at their tag moves to this app's (theirs is what they showed last); with none of theirs, a mark of this
// app's (kept unread) goes: they showed no preset. Returns whether one went.
bool movePreset(Value& map, int theirs, int ours)
{
    auto* mark = raw::at(map, theirs);
    if (mark == nullptr || ! mark->isMap())
        return raw::erase(map, ours);
    Value moved = std::move(*mark);
    raw::erase(map, theirs);
    map.set(ours, std::move(moved));
    return false;
}
} // namespace

void familyTrace(int chunk, const Value& v, Trace& trace)
{
    if (chunk < 0)
        return; // project.cbor: no member of theirs moved
    raw::eachTrack(v,
                   [&](int, const Value& track)
                   {
                       // The pad AREA (PadScale 4) is not one: this app keeps it unread through its own save.
                       if (const auto* s = raw::at(track, tag<&model::Track::midiScale>()))
                           if (const auto* a = raw::at(*s, kTheirArea))
                               trace.family |= a->isInt(); // drumNotes here (an array)
                   });
    raw::eachEffectSlot(v,
                        [&](const std::string&, const Value& slot)
                        {
                            if (const auto* p = raw::at(slot, kTheirSlotPreset))
                                trace.family |= p->isMap(); // shiftParams here (an array)
                            if (const auto* memory = raw::at(slot, tag<&model::EffectSlot::memory>()))
                                raw::eachListed(*memory,
                                                [&](const Value& settings)
                                                {
                                                    if (const auto* p = raw::at(settings, kTheirSettingsPreset))
                                                        trace.family |= p->isMap();
                                                });
                        });
}

void familyRaw(int chunk, Value& v, Report& report)
{
    if (chunk < 0)
        return;
    raw::eachTrack(v,
                   [&](int track, Value& t)
                   {
                       const auto where = trackWhere(chunk, track);
                       if (auto* s = raw::at(t, tag<&model::Track::padScale>()))
                           convertPadScale(*s, where, report);
                       if (auto* s = raw::at(t, tag<&model::Track::midiScale>()))
                           convertMidiScale(*s, where, report);
                       if (auto* s = raw::at(t, tag<&model::Track::slices>()))
                           dropSliceMembers(*s, where, report);
                   });
    int presets = 0;
    raw::eachEffectSlot(v,
                        [&](const std::string&, Value& slot)
                        {
                            presets += movePreset(slot, kTheirSlotPreset, tag<&model::EffectSlot::preset>());
                            if (auto* memory = raw::at(slot, tag<&model::EffectSlot::memory>()))
                                raw::eachListed(*memory,
                                                [&](Value& settings)
                                                {
                                                    presets += movePreset(settings, kTheirSettingsPreset,
                                                                          tag<&model::EffectSettings::preset>());
                                                });
                        });
    if (presets > 0)
        report.add(Severity::Info, sceneWhere(chunk),
                   std::to_string(presets) + " effect preset names this app had saved were dropped: the other app "
                                             "showed none there");
}

void familyScene(model::Scene& scene, int index, Report& report)
{
    scene.stockEnvelopeTiming = true; // their HOLD and RELEASE (familyNotes: what else it brings)
    const auto where = sceneWhere(index);
    int attacksMoved = 0, speedsOutside = 0, longSyncs = 0;
    const auto attackNote = [&](const std::string& at, const char* what, int theirs, const Attack& a, bool sync)
    {
        if (a.approximate)
            report.add(Severity::Approx, at,
                       std::string(what) + " " + std::to_string(theirs) + (sync ? " (SYNC)" : "") + " played " +
                           seconds(a.theirs) + ", here " + std::to_string(a.index) + " plays " + seconds(a.ours) +
                           (sync ? " at 120 BPM" : ""));
        else if (a.index != theirs)
            ++attacksMoved;
    };
    const auto stockEndNote = [&](const std::string& at, const char* what)
    {
        report.add(Severity::Approx, at,
                   std::string(what) + " 127 played 65 sixteenth notes (8.125 s at 120 BPM), here 64 (8 s)");
    };
    // SYNC: this app's 128 and 129 (256 and 512 STEPS) played as 127 there. SYNC off: their rate, by this app's law.
    const auto speed = [&](double value, bool sync, bool drives)
    {
        if (sync)
        {
            longSyncs += value > kKnobMax;
            return std::min(value, kKnobMax);
        }
        const auto s = lfoSpeed(value);
        speedsOutside += s.outside && drives;
        return s.value;
    };

    for (int t = 0; t < base::kTracks; ++t)
    {
        auto& track = scene.tracks[static_cast<std::size_t>(t)];
        const auto at = trackWhere(index, t);
        auto& e = track.ampEnv;
        if (const int theirs = env::indexFromStored(env::EnvStage::Attack, e.attack); theirs > 0)
        {
            const auto a = attackIndex(theirs);
            attackNote(at, "ATTACK", theirs, a, e.sync);
            e.attack = env::storedFromIndex(env::EnvStage::Attack, static_cast<std::uint8_t>(a.index));
        }
        if (env::indexFromStored(env::EnvStage::Hold, e.hold) == kStockLastIndex)
            stockEndNote(at, "HOLD");
        if (env::indexFromStored(env::EnvStage::Release, e.release) == kStockLastIndex)
            stockEndNote(at, "RELEASE");

        auto& lfo = track.lfo;
        const bool drives = ! lfo.destination.empty() || ! lfo.destination2.empty();
        if (! lfo.sync)
        {
            const auto s = lfoSpeed(static_cast<double>(lfo.speed));
            if (s.outside && drives)
                report.add(Severity::Approx, at,
                           "LFO SPEED played " + hertz(s.theirHz) + ", here the nearest this app has (" +
                               hertz(static_cast<double>(model::lfo::speedHz(static_cast<float>(s.value)))) + ")");
            lfo.speed = s.value;
        }
        else
            lfo.speed = speed(lfo.speed, true, drives);

        // A modulation of the track aimed at ATTACK moves it by this app's times.
        for (const auto member : model::kTrackModDestinations) // DEST, DEST 2, the envelope's, aftertouch's
            if (lfo.*member == "env.attack")
                report.add(Severity::Approx, at, "a modulation moves ATTACK, whose times are this app's here");

        for (auto& lane : track.motion)
        {
            if (lane.param == "env.attack")
                for (auto& p : lane.points)
                    p.value = attackIndex(static_cast<int>(std::lround(p.value))).index;
            else if (lane.param == "lfo.speed")
                for (auto& p : lane.points)
                    p.value = speed(p.value, lfo.sync, drives);
        }
    }

    for (int p = 0; p < base::kPatterns; ++p)
        for (auto& lock : scene.patterns[static_cast<std::size_t>(p)].locks)
        {
            if (lock.track >= base::kTracks)
                continue;
            const auto& track = scene.tracks[lock.track];
            const auto at = trackWhere(index, lock.track) + " › PATTERN " + std::to_string(p + 1) + " STEP " +
                            std::to_string(lock.step + 1);
            const int value = static_cast<int>(std::lround(lock.value));
            switch (lock.slot)
            {
                case model::LockSlot::Attack:
                {
                    const auto a = attackIndex(value);
                    attackNote(at, "ATTACK lock", value, a, track.ampEnv.sync);
                    lock.value = a.index;
                    break;
                }
                case model::LockSlot::Hold:
                case model::LockSlot::Release:
                    if (value == kStockLastIndex)
                        stockEndNote(at, lock.slot == model::LockSlot::Hold ? "HOLD lock" : "RELEASE lock");
                    break;
                case model::LockSlot::LfoSpeed:
                    lock.value = speed(lock.value, track.lfo.sync,
                                       ! track.lfo.destination.empty() || ! track.lfo.destination2.empty());
                    break;
                default:
                    break;
            }
        }
    if (attacksMoved > 0)
        report.add(Severity::Info, where,
                   "ATTACK: " + std::to_string(attacksMoved) +
                       " values moved to the nearest time this app has (within 10 %)");
    if (speedsOutside > 0)
        report.add(Severity::Approx, where,
                   "LFO SPEED: " + std::to_string(speedsOutside) +
                       " step locks or motion points played a rate beyond this app's free range: the nearest end");
    if (longSyncs > 0)
        report.add(Severity::Info, where,
                   "LFO SPEED (SYNC): " + std::to_string(longSyncs) +
                       " values this app had saved past 127 (256 or 512 STEPS) played as 127 there, 127 here");
}

void familyNotes(Report& report)
{
    report.add(Severity::Approx, "",
               "envelopes play this app's stock timing (their HOLD and RELEASE), with its other details: an idle sample "
               "track's note starts 1 ms late, a VELOCITY 0 lock starts from silence, a linear release ends one frame "
               "apart");
}
} // namespace services::universal::sources
