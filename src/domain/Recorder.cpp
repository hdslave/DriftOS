#include "domain/Recorder.h"
#include "domain/SceneOps.h"

#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/EngineEvent.h"
#include "model/MusicTime.h"
#include "model/Project.h"
#include "model/RibbonLaw.h"
#include "params/Params.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace domain
{
namespace
{
constexpr int kMaxOffset = 23; // StepCell::offset: −23…+23 of 1/24 step
constexpr double kMaxPitch = 24.0;
constexpr double kCentsPerSemitone = 100.0;

bool noteOut(model::TrackType t) noexcept
{
    return t == model::TrackType::Midi || t == model::TrackType::As1;
}

bool flagOn(const model::Project& p, base::Scope scope, std::string_view key)
{
    const auto* spec = params::find(key);
    return spec != nullptr && params::get(p, spec->id, scope).value_or(0.0) >= 0.5;
}

// A MIDI row (PITCH BEND, AFTER TOUCH, "midi.ccN.pM") that is ACTIVE on a page that is not bypassed.
bool midiRowOn(const model::Project& p, base::Scope scope, std::string_view key)
{
    if (key == "midi.pitchBend")
        return flagOn(p, scope, "midi.pitchBendActive") && ! flagOn(p, scope, "midi.cc1Bypass");
    if (key == "midi.aftertouch")
        return flagOn(p, scope, "midi.aftertouchActive") && ! flagOn(p, scope, "midi.cc1Bypass");
    constexpr std::string_view kRow = "midi.ccN.pM";
    if (key.size() != kRow.size() || ! key.starts_with("midi.cc") || key.substr(8, 2) != ".p" || key[7] < '1' || key[7] > '4')
        return false;
    const std::string page = "midi.cc" + std::string(1, key[7]) + "Bypass";
    return params::find(key) != nullptr && flagOn(p, scope, std::string(key) + ".active") && ! flagOn(p, scope, page);
}

// The strip's PITCH as a MIDI / AS-1 track's pitch bend: centre 64 = 0, linear to +8191 at 127 and −8192 at 0.
double bendOf(int position) noexcept
{
    constexpr int kTop = 8191, kBottom = 8192;
    const int p = model::ribbon::clampPosition(position);
    const int above = model::ribbon::kPositions - 1 - model::ribbon::kCentre;
    return p >= model::ribbon::kCentre ? static_cast<double>(kTop * (p - model::ribbon::kCentre)) / above
                                       : -static_cast<double>(kBottom * (model::ribbon::kCentre - p)) / model::ribbon::kCentre;
}

// The parameter's own value on the track (what it returns to when nothing moves it).
double ownValue(const model::Project& p, int scene, int track, const params::ParamSpec& spec)
{
    return params::get(p, spec.id, base::Scope::ofTrack(base::SceneIndex {scene}, base::TrackIndex {track}))
        .value_or(spec.defaultValue);
}

// What the strip applies to `track` now, by our laws (model/RibbonLaw.h): fn(key, value in the parameter's units).
template <class Fn>
void stripValues(const model::Project& p, int scene, int track, const StripTake& s, Fn&& fn)
{
    using Mode = model::ribbon::Mode;
    const auto& tr = p.scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];
    const auto mode = static_cast<Mode>(s.mode);
    const auto scope = base::Scope::ofTrack(base::SceneIndex {scene}, base::TrackIndex {track});
    if (mode == Mode::Pitch)
    {
        if (noteOut(tr.type))
        {
            if (midiRowOn(p, scope, "midi.pitchBend"))
                fn("midi.pitchBend", params::spec(params::ParamId::MidiPitchBend).clamp(std::round(bendOf(s.position))));
            return;
        }
        if (tr.type != model::TrackType::Sample)
            return;
        const auto& spec = params::spec(params::ParamId::PlaybackPitch);
        const double cents =
            model::ribbon::pitchCents(s.position, p.ribbon.pitchBottomCents, p.ribbon.pitchTopCents);
        fn(spec.key, spec.clamp(ownValue(p, scene, track, spec) + cents / kCentsPerSemitone));
        return;
    }
    if (mode != Mode::User1 && mode != Mode::User2)
        return;
    const auto& items = p.ribbon.user[mode == Mode::User1 ? 0 : 1];
    std::array<const params::ParamSpec*, model::kRibbonItems> seen {};
    std::size_t n = 0;
    for (const auto& item : items)
    {
        const auto* spec = item.target.empty() ? nullptr : params::find(item.target);
        if (spec == nullptr || ! spec->has(params::kStripTarget) || std::find(seen.begin(), seen.begin() + n, spec) != seen.begin() + n)
            continue; // none, or a second item on one parameter (the first one acts)
        seen[n++] = spec;
        if (spec->key.starts_with("midi.") != noteOut(tr.type) || (noteOut(tr.type) && ! midiRowOn(p, scope, spec->key)))
            continue; // a MIDI row on a MIDI / AS-1 track (ACTIVE), the rest on the others
        const float v01 = model::ribbon::userValue(s.position, static_cast<float>(item.bottom), static_cast<float>(item.top));
        fn(spec->key, spec->clamp(spec->fromNormalised(v01)));
    }
}
} // namespace

void Recorder::begin()
{
    if (open_ && bus_.inGroup())
        return;
    bus_.beginGroup("RECORD"); // Performer::undoRecordingPass looks for this label
    open_ = true;
}

bool Recorder::onEvent(const engine::EngineEvent& e, int scene, int pattern)
{
    using Kind = engine::EngineEvent::Kind;
    if (e.kind != Kind::RecordedHit && e.kind != Kind::ErasedStep)
        return false;
    if (e.scene >= 0 && e.pattern >= 0) // the pattern the engine recorded into (a hit heard before a switch)
    {
        scene = e.scene;
        pattern = e.pattern;
    }
    const base::SceneIndex s {((scene % base::kScenes) + base::kScenes) % base::kScenes};
    const base::PatternIndex p {((pattern % base::kPatterns) + base::kPatterns) % base::kPatterns};
    const base::TrackIndex t {e.track % base::kTracks};
    const int step = e.step % base::kStepsPerPattern;
    const edit::StepAt at {s, p, t, step};
    begin();
    if (e.kind == Kind::ErasedStep)
    {
        model::StepCell cell = bus_.project().scenes[static_cast<std::size_t>(s.value())]
                                   .patterns[static_cast<std::size_t>(p.value())]
                                   .cells[static_cast<std::size_t>(t.value())][static_cast<std::size_t>(step)];
        if (cell.trig != model::Trig::Off)
        {
            cell.trig = model::Trig::Off;
            bus_.execute(std::make_unique<edit::SetStepCell>(at, cell));
        }
        ++erased_;
        return true;
    }
    model::StepCell cell;
    cell.trig = model::Trig::Full;
    cell.velocity = static_cast<std::uint8_t>(std::clamp<int>(e.value, 1, 127)); // lint-ok: the MIDI velocity range
    cell.offset = static_cast<std::int8_t>(std::clamp<int>(e.offset24, -kMaxOffset, kMaxOffset));
    bus_.execute(std::make_unique<edit::SetStepCell>(at, cell));
    const auto& track = bus_.project().scenes[static_cast<std::size_t>(s.value())].tracks[static_cast<std::size_t>(t.value())];
    if (e.pitched && track.type == model::TrackType::Sample)
    {
        const auto base = params::get(bus_.project(), params::ParamId::PlaybackPitch, base::Scope::ofTrack(s, t));
        const double v = std::clamp(base.value_or(0.0) + e.semitones, -kMaxPitch, kMaxPitch);
        bus_.execute(std::make_unique<edit::SetStepLock>(at, model::LockSlot::Pitch, edit::SetStepLock::Lock {v}));
    }
    ++recorded_;
    return true;
}

bool motionRecordable(const model::Project& p, int scene, int track, std::string_view key) noexcept
{
    if (scene < 0 || scene >= base::kScenes || track < 0 || track >= base::kTracks)
        return false;
    const auto* spec = params::find(key);
    if (spec == nullptr)
        return false;
    using params::ParamId;
    if (spec->id == ParamId::TrackVolume || spec->id == ParamId::TrackPan || spec->id == ParamId::SendAmount ||
        spec->id == ParamId::PlaybackPitch || params::fxParamUnit(spec->id) >= 0)
        return true;
    const auto type = p.scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)].type;
    return noteOut(type) && midiRowOn(p, base::Scope::ofTrack(base::SceneIndex {scene}, base::TrackIndex {track}), key);
}

bool Recorder::motionRecordable(int scene, int track, std::string_view key) const noexcept
{
    return domain::motionRecordable(bus_.project(), scene, track, key);
}

bool Recorder::recordMotion(int scene, int pattern, int track, std::string_view key, double step, double value)
{
    auto command = scenes::recordMotionPoint(bus_.project(), scene, pattern, track, key, step, value);
    if (! command)
        return false;
    begin();
    return bus_.execute(std::move(command));
}

bool Recorder::where(const MotionClock& c, Where& w) const
{
    if (c.scene < 0 || c.scene >= base::kScenes || c.pattern < 0 || c.pattern >= base::kPatterns ||
        ! std::isfinite(c.heardPpq) || ! std::isfinite(c.patternStartPpq) || c.heardPpq < 0.0)
        return false;
    const int length = std::clamp(bus_.project().scenes[static_cast<std::size_t>(c.scene)]
                                      .patterns[static_cast<std::size_t>(c.pattern)].length,
                                  1, base::kStepsPerPattern);
    // The step being heard in the pass, wrapped (heard trails the render: just after a pass start it is still in the
    // last pass's end).
    double steps = std::fmod((c.heardPpq - c.patternStartPpq) / model::musictime::kQuartersPerStep, length);
    if (steps < 0.0)
        steps += length;
    w.buckets = length * kMotionBuckets;
    w.rel = std::clamp(static_cast<int>(std::floor(steps * kMotionBuckets)), 0, w.buckets - 1);
    w.abs = static_cast<long long>(std::floor(c.heardPpq / model::musictime::kQuartersPerStep * kMotionBuckets));
    return true;
}

void Recorder::eraseBuckets(const Move& m, int from, long long count)
{
    if (count <= 0)
        return;
    const auto erase = [&](int a, int b) { // buckets [a, b) of the pattern
        if (auto command = scenes::eraseMotionSpan(bus_.project(), m.scene, m.pattern, m.track, m.key,
                                                   static_cast<double>(a) / kMotionBuckets,
                                                   static_cast<double>(b) / kMotionBuckets))
        {
            begin();
            bus_.execute(std::move(command));
        }
    };
    if (count >= m.buckets)
    {
        erase(0, m.buckets); // the move went round the whole pattern
        return;
    }
    from = ((from % m.buckets) + m.buckets) % m.buckets;
    const auto end = from + static_cast<int>(count);
    erase(from, std::min(end, m.buckets));
    if (end > m.buckets)
        erase(0, end - m.buckets);
}

// A point of the move at bucket (abs, rel). The buckets between it and the last point lose their old points (the
// playback's line joins the two) when the move went on in between: `still` = they were passed holding one value;
// else when the last point is recent and near (kMotionJoinMs, kMotionJoinBuckets). A move that resumes further on
// leaves what lies between.
void Recorder::put(Move& m, long long abs, int rel, double value, double nowMs, bool still)
{
    const long long gap = abs - m.lastAbs;
    if (gap > 1 && (still || (gap <= kMotionJoinBuckets && nowMs - m.sampleMs < kMotionJoinMs)))
        eraseBuckets(m, m.lastRel + 1, gap - 1);
    recordMotion(m.scene, m.pattern, m.track, m.key, static_cast<double>(rel) / kMotionBuckets, value);
    m.lastAbs = abs;
    m.lastRel = rel;
    m.written = value;
    m.sampleMs = nowMs;
}

// A still stretch ends: its value is written at the last bucket it was seen at (the playback holds, then moves).
void Recorder::flushTail(Move& m)
{
    if (m.tailAbs > m.lastAbs)
        put(m, m.tailAbs, m.tailRel, m.written, m.sampleMs, true);
    m.tailAbs = -1;
}

// The move stands at m.value at bucket `w` (a report or a frame). A bucket keeps the first value it got; a value that
// stays is not written until it changes or the move ends.
void Recorder::sample(Move& m, const Where& w, double nowMs)
{
    if (w.abs <= std::max(m.lastAbs, m.tailAbs))
        return;
    if (m.value == m.written)
    {
        m.tailAbs = w.abs;
        m.tailRel = w.rel;
        m.sampleMs = nowMs;
        return;
    }
    flushTail(m);
    put(m, w.abs, w.rel, m.value, nowMs, false);
}

bool Recorder::motionMove(const MotionClock& c, int track, std::string_view key, double value, double nowMs)
{
    Where w;
    if (track < 0 || track >= base::kTracks || ! std::isfinite(value) || ! where(c, w))
        return false;
    const auto* spec = params::find(key);
    if (spec == nullptr || ! bus_.project().scenes[static_cast<std::size_t>(c.scene)].tracks[static_cast<std::size_t>(track)].motionRec)
        return false;
    value = spec->clamp(value);
    const auto it = std::find_if(moves_.begin(), moves_.end(), [&](const Move& m) {
        return m.scene == c.scene && m.pattern == c.pattern && m.track == track && m.key == key;
    });
    if (it == moves_.end())
    {
        Move m;
        m.scene = c.scene;
        m.pattern = c.pattern;
        m.track = track;
        m.key = std::string(key);
        m.buckets = w.buckets;
        m.lastAbs = w.abs;
        m.lastRel = w.rel;
        m.value = m.written = value;
        m.seenMs = m.sampleMs = nowMs;
        moves_.push_back(std::move(m));
        if (onLive)
            onLive(track, key, true);
        recordMotion(c.scene, c.pattern, track, key, static_cast<double>(w.rel) / kMotionBuckets, value);
        return true;
    }
    Move& m = *it;
    m.ended = false; // a move that had ended goes on: joined by a line from where its hold ended
    m.seenMs = nowMs;
    m.value = value;
    sample(m, w, nowMs);
    return true;
}

void Recorder::forget(std::size_t index)
{
    const Move m = std::move(moves_[index]);
    moves_.erase(moves_.begin() + static_cast<std::ptrdiff_t>(index));
    const bool still = std::any_of(moves_.begin(), moves_.end(), [&m](const Move& o) {
        return o.track == m.track && o.key == m.key; // the same parameter moved in another pattern meanwhile
    });
    if (onLive && ! still)
        onLive(m.track, m.key, false);
}

bool Recorder::moving(int scene, int pattern, int track, std::string_view key) const noexcept
{
    return std::any_of(moves_.begin(), moves_.end(), [&](const Move& m) {
        return ! m.ended && m.scene == scene && m.pattern == pattern && m.track == track && (key.empty() || m.key == key);
    });
}

void Recorder::motionFrame(const MotionClock* c, double nowMs)
{
    for (std::size_t i = moves_.size(); i-- > 0;)
    {
        Move& m = moves_[i];
        Where w;
        const bool here = c != nullptr && m.scene == c->scene && m.pattern == c->pattern && where(*c, w) &&
                          bus_.project().scenes[static_cast<std::size_t>(m.scene)].tracks[static_cast<std::size_t>(m.track)].motionRec;
        if (! here)
        {
            if (! m.ended)
                flushTail(m); // stopped, REC off, another pattern: the move ends where it was
            forget(i);
            continue;
        }
        if (! m.ended)
        {
            sample(m, w, nowMs); // the value held while the move goes on (a change inside a bucket lands on the next)
            if (nowMs - m.seenMs >= kMotionHoldMs)
            {
                flushTail(m);
                m.ended = true;
            }
        }
        else if (nowMs - m.seenMs >= kMotionJoinMs)
            forget(i);
    }
}

void Recorder::stripFrame(const MotionClock* c, const StripTake& s, double nowMs)
{
    stripNow_.clear();
    const auto& p = bus_.project();
    Where w;
    if (c != nullptr && s.position >= 0 && s.targets != 0 && where(*c, w))
        for (int t = 0; t < base::kTracks; ++t)
        {
            if ((s.targets >> t & 1u) == 0 || ! p.scenes[static_cast<std::size_t>(c->scene)].tracks[static_cast<std::size_t>(t)].motionRec)
                continue;
            stripValues(p, c->scene, t, s, [&](std::string_view key, double value) {
                if (motionMove(*c, t, key, value, nowMs))
                    stripNow_.push_back({c->scene, c->pattern, t, std::string(key)});
            });
        }
    for (const auto& l : stripLanes_)
    {
        const bool still = std::any_of(stripNow_.begin(), stripNow_.end(), [&l](const StripLane& n) {
            return n.scene == l.scene && n.pattern == l.pattern && n.track == l.track && n.key == l.key;
        });
        if (still || c == nullptr || c->scene != l.scene || c->pattern != l.pattern)
            continue; // stopped or elsewhere: the move ends where it is
        if (const auto* spec = params::find(l.key))
            motionMove(*c, l.track, l.key, ownValue(p, l.scene, l.track, *spec), nowMs); // where the value returns
    }
    std::swap(stripLanes_, stripNow_);
}

bool Recorder::takeOver(const MotionClock& c, int track, std::string_view key)
{
    if (c.scene < 0 || c.scene >= base::kScenes || track < 0 || track >= base::kTracks || key.empty())
        return false;
    const auto& lanes = bus_.project().scenes[static_cast<std::size_t>(c.scene)].tracks[static_cast<std::size_t>(track)].motion;
    if (std::none_of(lanes.begin(), lanes.end(), [&](const model::MotionLane& l) {
            return l.pattern == c.pattern && l.param == key && l.enabled && ! l.points.empty();
        }))
        return false;
    const auto same = [&](const TakeOver& o) {
        return o.scene == c.scene && o.pattern == c.pattern && o.track == track && o.key == key;
    };
    if (const auto it = std::find_if(takeOvers_.begin(), takeOvers_.end(), same); it != takeOvers_.end())
    {
        if (it->pass == c.patternStartPpq)
            return true; // taken in this pass already
        it->pass = c.patternStartPpq;
    }
    else
        takeOvers_.push_back({c.scene, c.pattern, track, std::string(key), c.patternStartPpq});
    if (onTakeOver)
        onTakeOver(track, key, true);
    return true;
}

void Recorder::takeOverFrame(const MotionClock* c)
{
    for (std::size_t i = 0; i < takeOvers_.size();)
    {
        const auto& o = takeOvers_[i];
        if (c != nullptr && o.scene == c->scene && o.pattern == c->pattern && o.pass == c->patternStartPpq)
        {
            ++i;
            continue;
        }
        if (onTakeOver)
            onTakeOver(o.track, o.key, false);
        takeOvers_.erase(takeOvers_.begin() + static_cast<std::ptrdiff_t>(i));
    }
}

bool Recorder::takenOver(int scene, int pattern, int track, std::string_view key) const noexcept
{
    return std::any_of(takeOvers_.begin(), takeOvers_.end(), [&](const TakeOver& o) {
        return o.scene == scene && o.pattern == pattern && o.track == track && (key.empty() || o.key == key);
    });
}

void Recorder::update(bool armed, bool running)
{
    if (! open_)
        return;
    if (! bus_.inGroup())
    {
        open_ = false; // closed elsewhere (SHIFT + REC's undo ends it first)
        return;
    }
    if (! armed || ! running)
    {
        bus_.endGroup();
        open_ = false;
    }
}
} // namespace domain
