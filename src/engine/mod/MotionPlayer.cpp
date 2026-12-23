#include "engine/mod/MotionPlayer.h"

#include "engine/ExchangeBits.h"
#include "model/BarMode.h"
#include "model/MusicTime.h"
#include "model/PluginMotion.h"
#include "params/Params.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>
#include <vector>

namespace engine::mod
{
namespace
{
// The set and its storage in one allocation owner (message thread only).
struct OwnedMotion final : MotionSet // rt-ok: built and destroyed on the message thread
{
    std::vector<MotionLaneData> laneStore;              // rt-ok: message thread
    std::vector<PluginMotionLane> pluginStore;          // rt-ok: message thread
    std::vector<std::vector<MotionPoint>> pointStore;   // rt-ok: message thread
};

// The points a lane plays, sorted by position; `value01` normalises a value into the parameter's range.
template <typename Normalise>
std::vector<MotionPoint> playedPoints(const model::MotionLane& lane, Normalise value01) // rt-ok: message thread
{
    std::vector<MotionPoint> pts; // rt-ok: message thread
    pts.reserve(lane.points.size()); // rt-ok: message thread
    for (const auto& p : lane.points)
        if (std::isfinite(p.position) && std::isfinite(p.value))
            pts.push_back({static_cast<float>(p.position), static_cast<float>(value01(p.value))}); // rt-ok: message thread
    std::stable_sort(pts.begin(), pts.end(), [](const MotionPoint& a, const MotionPoint& b) { return a.step < b.step; });
    return pts;
}
} // namespace

const MotionSet* buildMotion(const model::Scene& scene, int pattern, int maxSteps) // rt-ok: message thread
{
    const int pi = pattern & (base::kPatterns - 1);
    auto set = std::make_unique<OwnedMotion>(); // rt-ok: message thread
    set->length = std::clamp(model::playedSteps(scene.patterns[static_cast<std::size_t>(pi)].length, maxSteps),
                             base::kMinPatternSteps, base::kStepsPerPattern);
    for (int t = 0; t < kTracks; ++t)
    {
        for (const auto& lane : scene.tracks[static_cast<std::size_t>(t)].motion)
        {
            if (lane.pattern != pi || ! lane.enabled || lane.points.empty())
                continue;
            if (const auto plugin = model::pluginmotion::parse(lane.param))
            {
                const auto first = set->pluginFirst[static_cast<std::size_t>(t)];
                if (! (lane.low < lane.high) || set->pluginStore.size() - first >= base::kPluginLanes)
                    continue;
                const auto range = model::pluginmotion::targetOf(lane);
                auto pts = playedPoints(lane, [&](double v) { return (range.clamp(v) - lane.low) / (lane.high - lane.low); });
                if (pts.empty())
                    continue;
                const auto id = plugin->id();
                set->pointStore.push_back(std::move(pts)); // rt-ok: message thread
                set->pluginStore.push_back({{base::routeToken(plugin->plugin), // rt-ok: message thread
                                             id ? 0 : base::routeToken(plugin->parameter), id.value_or(UINT32_MAX),
                                             plugin->insert, lane.low, lane.high},
                                            lane.stepped, set->pointStore.back()});
                continue;
            }
            const params::ParamSpec* spec = params::find(lane.param);
            if (spec == nullptr)
                continue; // a key this build does not know: kept in the model, not played
            auto pts = playedPoints(lane, [spec](double v) { return spec->normalised(spec->clamp(v)); });
            if (pts.empty())
                continue;
            MotionLaneData d;
            d.track = static_cast<std::uint8_t>(t);
            d.dest = spec->id;
            d.stepped = spec->type == params::ParamType::Enum || spec->type == params::ParamType::Bool;
            d.midiRow = static_cast<std::int8_t>(midiMotionRow(d.dest));
            d.seams = d.midiRow >= 0 && std::adjacent_find(pts.begin(), pts.end(), [](const MotionPoint& a,
                                                                                      const MotionPoint& b) {
                                            return a.step == b.step;
                                        }) != pts.end();
            set->pointStore.push_back(std::move(pts)); // rt-ok: message thread
            d.points = set->pointStore.back();
            set->laneStore.push_back(d); // rt-ok: message thread
        }
        set->pluginFirst[static_cast<std::size_t>(t) + 1] = static_cast<std::uint16_t>(set->pluginStore.size());
    }
    if (set->laneStore.empty() && set->pluginStore.empty())
        return nullptr;
    // pointStore's inner vectors never move their buffers once filled (moved, not copied): the spans stay valid.
    set->lanes = set->laneStore;
    set->plugins = set->pluginStore;
    return set.release();
}

void destroyMotion(const MotionSet* set) noexcept
{
    delete static_cast<const OwnedMotion*>(set); // rt-ok: message thread
}

namespace
{
// The last seam (two points at one step) in (from, to) of sorted points: its step, else `otherwise`.
double seamIn(std::span<const MotionPoint> pts, double from, double to, double otherwise) noexcept
{
    std::size_t lo = 0, hi = pts.size(); // the first point after `from`
    while (lo < hi)
    {
        const std::size_t mid = (lo + hi) / 2;
        if (static_cast<double>(pts[mid].step) <= from)
            lo = mid + 1;
        else
            hi = mid;
    }
    double at = otherwise;
    for (std::size_t j = lo; j + 1 < pts.size() && static_cast<double>(pts[j].step) < to; ++j)
        if (pts[j + 1].step == pts[j].step)
            at = static_cast<double>(pts[j].step);
    return at;
}
} // namespace

float motionValueAt(std::span<const MotionPoint> pts, bool stepped, double step) noexcept
{
    if (pts.empty())
        return 0.0f;
    const auto s = static_cast<float>(step);
    if (s <= pts.front().step)
        return pts.front().value01;
    if (s >= pts.back().step)
        return pts.back().value01;
    // The last point at or before s (binary search over a sorted, fixed span).
    std::size_t lo = 0, hi = pts.size() - 1;
    while (hi - lo > 1)
    {
        const std::size_t mid = (lo + hi) / 2;
        (pts[mid].step <= s ? lo : hi) = mid;
    }
    const MotionPoint& a = pts[lo];
    const MotionPoint& b = pts[hi];
    if (stepped || b.step <= a.step)
        return a.value01;
    const float f = (s - a.step) / (b.step - a.step);
    return a.value01 + (b.value01 - a.value01) * f;
}

float pluginMotionAt(std::span<const MotionPoint> pts, bool stepped, double step) noexcept
{
    if (stepped && ! pts.empty() && static_cast<float>(step) < pts.front().step)
        return pts.back().value01;
    return motionValueAt(pts, stepped, step);
}

int midiMotionRow(params::ParamId id) noexcept
{
    using params::ParamId;
    constexpr std::array<ParamId, kMidiMotionRows> kRows {
        ParamId::MidiPitchBend, ParamId::MidiAftertouch, ParamId::Cc1P3Value, ParamId::Cc1P4Value, ParamId::Cc1P5Value,
        ParamId::Cc1P6Value, ParamId::Cc2P1Value, ParamId::Cc2P2Value, ParamId::Cc2P3Value, ParamId::Cc2P4Value,
        ParamId::Cc2P5Value, ParamId::Cc2P6Value, ParamId::Cc3P1Value, ParamId::Cc3P2Value, ParamId::Cc3P3Value,
        ParamId::Cc3P4Value, ParamId::Cc3P5Value, ParamId::Cc3P6Value, ParamId::Cc4P1Value, ParamId::Cc4P2Value,
        ParamId::Cc4P3Value, ParamId::Cc4P4Value, ParamId::Cc4P5Value, ParamId::Cc4P6Value};
    for (int r = 0; r < kMidiMotionRows; ++r)
        if (kRows[static_cast<std::size_t>(r)] == id)
            return r;
    return -1;
}

bool MotionPlayer::midiValue(int track, params::ParamId dest, int& value) const noexcept
{
    const int r = midiMotionRow(dest);
    if (r < 0 || track < 0 || track >= kTracks || (midiMask_[static_cast<std::size_t>(track)] >> r & 1u) == 0)
        return false;
    value = midi_[static_cast<std::size_t>(track)][static_cast<std::size_t>(r)];
    return true;
}

std::span<const base::PluginMotion> MotionPlayer::pluginLanes(int track) const noexcept
{
    const auto t = static_cast<std::size_t>(track & (kTracks - 1));
    if ((pluginTracks_ >> t & 1u) == 0)
        return {};
    return std::span<const base::PluginMotion>(pluginValues_).subspan(pluginFirst_[t],
                                                                      std::size_t {pluginFirst_[t + 1]} - pluginFirst_[t]);
}

void MotionPlayer::playPlugins(const MotionSet* set, double steps) noexcept
{
    pluginBefore_ = std::exchange(pluginTracks_, 0u);
    if (set == nullptr || set->plugins.empty())
        return;
    pluginFirst_ = set->pluginFirst;
    for (std::size_t i = 0; i < set->plugins.size() && i < pluginValues_.size(); ++i)
    {
        const auto& lane = set->plugins[i];
        const auto& range = lane.target;
        const double v = range.low + static_cast<double>(pluginMotionAt(lane.points, lane.stepped, steps)) *
                                         (range.high - range.low);
        pluginValues_[i] = {range, lane.stepped ? std::round(v) : v, lane.stepped};
    }
    for (std::size_t t = 0; t < static_cast<std::size_t>(kTracks); ++t)
        if (pluginFirst_[t] != pluginFirst_[t + 1])
            pluginTracks_ |= 1u << t;
}

void MotionPlayer::releaseAll(ModMatrix& matrix) noexcept
{
    playPlugins(nullptr, 0.0);
    if (hasMidi_)
    {
        midiMask_.fill(0);
        hasMidi_ = false;
    }
    slot_ = -1;
    if (takenCount_ > 0)
    {
        taken_.fill({});
        takenCount_ = 0;
    }
    for (int i = 0; i < count_; ++i)
        matrix.clear(pub_[static_cast<std::size_t>(i)].track, pub_[static_cast<std::size_t>(i)].dest, ModSource::Motion);
    count_ = 0;
}

void MotionPlayer::process(const BlockContext& ctx, const BlockBuffers::Timing& timing, ModMatrix& matrix) noexcept
{
    const MotionSet* set = ctx.playing && ! timing.preCount ? installed(timing.scene, timing.pattern) : nullptr;
    if (set == nullptr && count_ == 0 && ! hasMidi_ && takenCount_ == 0 && pluginMask() == 0)
    {
        slot_ = -1;
        return;
    }
    int n = 0;
    if (hasMidi_)
    {
        midiMask_.fill(0);
        hasMidi_ = false;
    }
    slot_ = -1;
    if (takenCount_ > 0)
        endTakeOvers(set, ctx, timing);
    if (set == nullptr)
        playPlugins(nullptr, 0.0);
    else
    {
        const double len = set->length > 0 ? set->length : 1;
        double steps = (ctx.ppqStart - timing.patternStartPpq) / model::musictime::kQuartersPerStep;
        steps = std::fmod(steps, len);
        if (steps < 0.0)
            steps += len;
        playhead_ = steps;
        slot_ = static_cast<int>(std::floor(steps * kSlotsPerStep));
        playPlugins(set, steps);
        // MIDI rows leave with the track's triggers (MidiStage): in a block that holds a pass start (the pattern's wrap,
        // or a switch's boundary ahead of the block start) they take the value at that start, so the step-1 trigger
        // sends the lane's first value, not the last one of the pass before. A seam inside the block (two points at one
        // step: a frozen pattern's pass start) counts the same way.
        double midiSteps = steps;
        bool passStart = false;
        {
            const double passQ = len * model::musictime::kQuartersPerStep;
            const double rel = ctx.ppqStart - timing.patternStartPpq, relEnd = ctx.ppqEnd - timing.patternStartPpq;
            passStart = rel < 0.0 || relEnd > (std::floor(rel / passQ) + 1.0) * passQ;
            if (passStart)
                midiSteps = 0.0;
        }
        const double stepsEnd = steps + (ctx.ppqEnd - ctx.ppqStart) / model::musictime::kQuartersPerStep;
        for (const auto& lane : set->lanes)
        {
            if (live(lane.track, lane.dest, timing.scene) || taken(lane.track, lane.dest))
                continue; // being recorded or taken over: released below, the knob is heard
            if (const int row = lane.midiRow; row >= 0)
            {
                const auto t = static_cast<std::size_t>(lane.track & (kTracks - 1));
                const double at = lane.seams && ! passStart ? seamIn(lane.points, steps, stepsEnd, steps) : midiSteps;
                const double v = params::spec(lane.dest).fromNormalised(static_cast<double>(motionValueAt(lane, at)));
                midi_[t][static_cast<std::size_t>(row)] = static_cast<std::int16_t>(std::lround(v));
                midiMask_[t] |= 1u << row;
                hasMidi_ = true;
                continue; // sent by the MIDI stage with the track's triggers, never through the matrix
            }
            if (n == kMaxPublished)
                break;
            if (matrix.set(lane.track, lane.dest, ModSource::Motion, ModKind::Override, motionValueAt(lane, steps)))
                next_[static_cast<std::size_t>(n++)] = {lane.track, lane.dest};
            else
                ++refused_;
        }
    }
    // Released: what was published last block and is not any more.
    for (int i = 0; i < count_; ++i)
    {
        const Published& p = pub_[static_cast<std::size_t>(i)];
        bool kept = false;
        for (int j = 0; j < n && ! kept; ++j)
            kept = next_[static_cast<std::size_t>(j)].track == p.track && next_[static_cast<std::size_t>(j)].dest == p.dest;
        if (! kept)
            matrix.clear(p.track, p.dest, ModSource::Motion);
    }
    std::copy_n(next_.begin(), n, pub_.begin());
    count_ = n;
}
void MotionPlayer::setLive(int track, params::ParamId dest, bool on, int scene) noexcept
{
    if (track < 0 || track >= kTracks || dest >= kNoDest)
        return;
    const auto ti = static_cast<std::size_t>(track);
    const auto sc = static_cast<std::uint8_t>(scene & (kScenes - 1));
    auto& slots = live_[ti];
    for (auto& d : slots)
        if (d.dest == dest && d.scene == sc)
        {
            if (! on)
            {
                d = {};
                --liveCount_[ti];
            }
            return;
        }
    if (on)
        for (auto& d : slots)
            if (d.dest == kNoDest)
            {
                d = {dest, sc};
                ++liveCount_[ti];
                return;
            }
}

// A take-over ends with the pass it was taken in: the PPQ that pass began at changes (the next pass, a switch to
// another pattern), or nothing plays (STOP, the pre-count, a pattern without lanes).
void MotionPlayer::endTakeOvers(const MotionSet* set, const BlockContext& ctx, const BlockBuffers::Timing& timing) noexcept
{
    if (takenCount_ == 0)
        return;
    double pass = 0.0;
    if (set != nullptr)
    {
        const double quarters = (set->length > 0 ? set->length : 1) * model::musictime::kQuartersPerStep;
        pass = timing.patternStartPpq + std::floor((ctx.ppqStart - timing.patternStartPpq) / quarters) * quarters;
    }
    for (auto& t : taken_)
    {
        if (t.dest == kNoDest)
            continue;
        if (set == nullptr)
        {
            t = {};
            --takenCount_;
        }
        else if (! t.placed)
            t = {t.track, timing.scene, timing.pattern, t.dest, true, pass};
        else if (t.scene != timing.scene || t.pattern != timing.pattern || std::fabs(t.pass - pass) > 1e-9)
        {
            t = {};
            --takenCount_;
        }
    }
}

void MotionPlayer::setTaken(int track, params::ParamId dest, bool on) noexcept
{
    if (track < 0 || track >= kTracks || dest >= kNoDest)
        return;
    for (auto& t : taken_)
        if (t.dest == dest && t.track == track)
        {
            if (! on)
            {
                t = {};
                --takenCount_;
            }
            return; // taken again in its pass: it keeps that pass
        }
    if (on)
        for (auto& t : taken_)
            if (t.dest == kNoDest)
            {
                t = {static_cast<std::uint8_t>(track), 0, 0, dest, false, 0.0};
                ++takenCount_;
                return;
            }
}

bool MotionPlayer::taken(int track, params::ParamId dest) const noexcept
{
    if (takenCount_ == 0 || dest >= kNoDest)
        return false;
    return std::any_of(taken_.begin(), taken_.end(),
                       [&](const Taken& t) { return t.dest == dest && t.track == (track & (kTracks - 1)); });
}

bool MotionPlayer::live(int track, params::ParamId dest, int scene) const noexcept
{
    if (dest >= kNoDest)
        return false;
    const auto ti = static_cast<std::size_t>(track & (kTracks - 1));
    if (liveCount_[ti] == 0)
        return false;
    const auto sc = static_cast<std::uint8_t>(scene & (kScenes - 1));
    const auto& slots = live_[ti];
    return std::any_of(slots.begin(), slots.end(), [&](const Live& d) { return d.dest == dest && d.scene == sc; });
}

void MotionPlayer::exchangeTracks(int scene, int a, int b, bool current) noexcept
{
    const auto ia = static_cast<std::size_t>(a & (kTracks - 1)), ib = static_cast<std::size_t>(b & (kTracks - 1));
    const auto sc = static_cast<std::uint8_t>(scene & (kScenes - 1));
    // A move being recorded rests on the track it moved with, in its scene only (the other scenes' stay).
    std::array<Live, kMaxLive> fromA {}, fromB {};
    int na = 0, nb = 0;
    for (auto& d : live_[ia])
        if (d.dest != kNoDest && d.scene == sc)
            fromA[static_cast<std::size_t>(na++)] = std::exchange(d, Live {});
    for (auto& d : live_[ib])
        if (d.dest != kNoDest && d.scene == sc)
            fromB[static_cast<std::size_t>(nb++)] = std::exchange(d, Live {});
    const auto put = [](std::array<Live, kMaxLive>& slots, const std::array<Live, kMaxLive>& add, int n) {
        int i = 0;
        for (auto& d : slots)
            if (i < n && d.dest == kNoDest)
                d = add[static_cast<std::size_t>(i++)]; // no room (other scenes' fill it): it plays on
    };
    put(live_[ia], fromB, nb);
    put(live_[ib], fromA, na);
    const auto countLive = [](const std::array<Live, kMaxLive>& slots) noexcept {
        std::uint8_t c = 0;
        for (const auto& d : slots)
            if (d.dest != kNoDest)
                ++c;
        return c;
    };
    liveCount_[ia] = countLive(live_[ia]);
    liveCount_[ib] = countLive(live_[ib]);
    if (! current)
        return;
    for (int i = 0; i < count_; ++i)
    {
        auto& p = pub_[static_cast<std::size_t>(i)];
        p.track = static_cast<std::uint8_t>(exchangedTrack(p.track, a, b));
    }
    std::swap(midi_[ia], midi_[ib]);
    std::swap(midiMask_[ia], midiMask_[ib]);
    pluginTracks_ = exchangeBits(pluginTracks_, a & (kTracks - 1), b & (kTracks - 1));
    for (auto& t : taken_) // a take-over lasts its pass on the track it moved with (one not yet placed: any scene's)
        if (t.dest != kNoDest && (! t.placed || t.scene == (scene & (kScenes - 1))))
            t.track = static_cast<std::uint8_t>(exchangedTrack(t.track, a, b));
}

} // namespace engine::mod
