// Message thread only (allocates): the `rt-ok` lines are the builder's own storage.
#include "engine/seq/PatternData.h"

#include "base/RetriggerRates.h"

#include "model/BarMode.h"
#include "model/MusicTime.h"
#include "model/Pattern.h"

#include <atomic>
#include <algorithm>
#include <cmath>
#include <vector>

namespace engine::seq
{
namespace
{
// The owner: PatternData first (what the slot points at), then the storage its LockSets point into.
struct PatternObject final : PatternData
{
    struct Storage
    {
        std::string id, symbol; // rt-ok: message-thread builder
        std::vector<base::PluginLane::Point> points; // rt-ok: message-thread builder storage
    };
    std::vector<model::MidiNote> roll; // rt-ok: message-thread builder storage
    std::vector<Storage> owners; // rt-ok: message-thread builder storage
    std::vector<base::PluginLane> lanes; // rt-ok: message-thread builder storage
    std::vector<notes::LockSet> sets;  // rt-ok: message-thread builder storage
    std::vector<float> values;         // rt-ok: message-thread builder storage
    std::vector<std::uint8_t> change;  // rt-ok: message-thread builder storage
};

constexpr int slot(model::LockSlot s) noexcept { return static_cast<int>(s); }
constexpr int kMaxOffset = model::musictime::kMaxOffset; // OFF SET ±47 (1/48 step)
} // namespace

std::uint16_t trackMask(std::span<const bool, base::kTracks> flags) noexcept
{
    std::uint16_t m = 0;
    for (int t = 0; t < base::kTracks; ++t)
        if (flags[static_cast<std::size_t>(t)])
            m = static_cast<std::uint16_t>(m | (1u << t));
    return m;
}

const PatternData* buildPattern(const model::Pattern& in, int maxSteps, std::uint16_t frozenTracks,
                                const PrintRegions& prints)
{
    auto* p = new PatternObject; // rt-ok: message-thread builder (the swap's object)
    PatternData& d = *p;
    d.length = static_cast<std::uint8_t>(model::playedSteps(in.length, maxSteps));
    d.frozenTracks = frozenTracks;
    d.prints = prints;
    d.trackMutes = trackMask(in.trackMutes);
    d.trackSolos = trackMask(in.trackSolos);
    d.xfadeB = trackMask(in.xfadeB);
    d.midiFxOff = trackMask(in.midiFxOff);
    d.midiPrograms = in.midiPrograms;
    for (const auto& note : in.midiNotes)
        if (note.valid() && note.start < d.length * model::MidiNote::ticks)
        {
            const auto bit = static_cast<std::uint16_t>(1u << note.track);
            d.stepTracks[static_cast<std::size_t>(note.step(d.length))] |= bit;
            d.tracksWithSteps |= bit;
            p->roll.push_back(note); // rt-ok: message-thread builder storage
            d.pianoTracks |= static_cast<std::uint16_t>(1u << note.track);
        }
    std::stable_sort(p->roll.begin(), p->roll.end(), [&](const auto& x, const auto& y) {
        return std::tuple(x.step(d.length), x.track, x.start) < std::tuple(y.step(d.length), y.track, y.start);
    });
    d.piano = p->roll;
    if (! in.pluginClips.empty())
    {
        static std::atomic<std::uint64_t> revision {0};
        d.clipRevision = revision.fetch_add(1, std::memory_order_relaxed) + 1;
        const auto capacity = std::min(in.pluginClips.size(), std::size_t(base::kTracks * base::kPluginLanes));
        p->owners.reserve(capacity); // rt-ok: message-thread builder
        p->lanes.reserve(capacity); // rt-ok: message-thread builder
        for (unsigned t = 0; t < static_cast<unsigned>(base::kTracks); ++t)
        {
            const auto first = p->lanes.size();
            for (const auto& c : in.pluginClips)
            {
                if (c.track != static_cast<int>(t) || ! c.enabled || c.pluginId.empty() || c.insert < -1 ||
                    c.insert >= base::kInsertsPerTrack || ! (c.low < c.high) || c.points.empty() ||
                    p->lanes.size() - first >= base::kPluginLanes)
                    continue;
                auto& storage = p->owners.emplace_back(); // rt-ok: message-thread builder
                storage.id = c.pluginId;
                storage.symbol = c.symbol;
                for (const auto& point : c.points)
                    if (point.step >= 0 && point.step < d.length && std::isfinite(point.value) &&
                        point.value >= c.low && point.value <= c.high &&
                        (storage.points.empty() || storage.points.back().step < point.step))
                        storage.points.push_back({point.step, point.value, point.latch}); // rt-ok: message-thread builder
                if (storage.points.empty())
                {
                    p->owners.pop_back();
                    continue;
                }
                p->lanes.push_back({c.insert, storage.id, storage.symbol, c.paramId, c.low, c.high, c.stepped, // rt-ok: message-thread builder
                                    storage.points});
            }
            if (p->lanes.size() != first)
            {
                d.clips[t] = std::span<const base::PluginLane>(p->lanes).subspan(first);
                d.clipTracks |= static_cast<std::uint16_t>(1u << t);
            }
        }
    }

    // One LockSet per locked (step, track): the model keeps its locks sorted by (step, track, slot).
    std::array<std::array<std::uint16_t, base::kTracks>, base::kStepsPerPattern> index {};
    for (auto& row : index)
        row.fill(kNoLockIndex);
    std::size_t sets = 0;
    for (std::size_t i = 0; i < in.locks.size(); ++i)
    {
        const auto& l = in.locks[i];
        if (l.step >= base::kStepsPerPattern || l.track >= base::kTracks || static_cast<int>(l.slot) >= kLockSlots)
            continue;
        if (index[l.step][l.track] == kNoLockIndex)
            index[l.step][l.track] = static_cast<std::uint16_t>(sets++);
    }
    p->sets.resize(sets);                                      // rt-ok: message-thread builder
    p->values.assign(sets * kLockSlots, 0.0f);                 // rt-ok: message-thread builder
    p->change.assign(sets * kLockSlots, 0);                    // rt-ok: message-thread builder
    for (std::size_t i = 0; i < sets; ++i)
        p->sets[i] = notes::LockSet {0, p->values.data() + i * kLockSlots, p->change.data() + i * kLockSlots, 0};
    for (const auto& l : in.locks)
    {
        if (l.step >= base::kStepsPerPattern || l.track >= base::kTracks || static_cast<int>(l.slot) >= kLockSlots)
            continue;
        const auto k = index[l.step][l.track];
        if (l.slot == model::LockSlot::RetriggerSpeed && l.rollShape <= base::retrig::kLastRoll)
            d.cells[l.step][l.track].setRollShape(l.rollShape);
        const int s = slot(l.slot);
        auto& set = p->sets[k];
        set.set(s);
        p->values[k * kLockSlots + static_cast<std::size_t>(s)] = static_cast<float>(l.value);
        // RING exists for the insert knobs only (the FX bank's tail); elsewhere it plays as STEP, since the other
        // consumers read any non-zero change as held.
        const auto change =
            l.change == model::LockChange::Ring && model::fxLockUnit(l.slot) < 0 ? model::LockChange::Revert : l.change;
        p->change[k * kLockSlots + static_cast<std::size_t>(s)] = static_cast<std::uint8_t>(change);
    }
    d.locks = std::span<const notes::LockSet>(p->sets.data(), p->sets.size());

    for (int s = 0; s < base::kStepsPerPattern; ++s)
        for (int t = 0; t < base::kTracks; ++t)
        {
            const auto& m = in.cells[static_cast<std::size_t>(t)][static_cast<std::size_t>(s)];
            StepCell& c = d.cells[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)];
            c.lockIndex = index[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)];
            const notes::LockSet* lk = d.lockOf(c);
            float v = 0.0f;
            if (lk != nullptr && lk->get(slot(model::LockSlot::Offset), v))
            {
                c.offset48 =
                    static_cast<std::int8_t>(std::clamp(static_cast<int>(std::lround(v)), -kMaxOffset, kMaxOffset));
                c.flags |= StepCell::kOwnOffset;
            }
            else if (m.offset != 0)
            {
                c.offset48 = static_cast<std::int8_t>(std::clamp<int>(m.offset, -kMaxOffset, kMaxOffset));
                c.flags |= StepCell::kOwnOffset;
            }
            if (lk != nullptr && lk->get(slot(model::LockSlot::RetriggerCount), v))
                c.retrigCount = static_cast<std::uint8_t>(std::clamp(static_cast<int>(std::lround(v)), 1, 16)); // lint-ok: RETRIGGER CNT 1–16
            else if (m.retrig != 0)
                c.retrigCount = m.retrig;
            if (lk != nullptr && lk->get(slot(model::LockSlot::RetriggerSpeed), v))
                c.retrigSpeed = static_cast<std::uint8_t>(std::clamp(static_cast<int>(std::lround(v)), 0, base::retrig::kCount - 1) + 1);
            // A generated note can also use an empty step's offset and zero-velocity lock.
            if (s < d.length)
            {
                const auto track = static_cast<std::uint16_t>(1u << t);
                if (c.offset48 != 0)
                    d.stepOffsetTracks |= track;
                if (m.trig != model::Trig::Half && lk != nullptr && lk->get(slot(model::LockSlot::Velocity), v) &&
                    v == 0.0f)
                {
                    c.flags |= StepCell::kZeroVelocity;
                    d.zeroVelocityTracks |= track;
                }
            }
            if (m.empty())
                continue;
            c.velocity = static_cast<std::uint8_t>(std::clamp<int>(m.velocity, 1, 127));
            c.kind = m.trig == model::Trig::Half    ? notes::NoteKind::Half
                     : m.trig == model::Trig::Param ? notes::NoteKind::LockOnly
                                                    : notes::NoteKind::On;
            if (s < d.length) // steps kept beyond LENGTH cannot play or attract a follow action
            {
                const auto track = static_cast<std::uint16_t>(1u << t);
                d.stepTracks[static_cast<std::size_t>(s)] |= track;
                d.tracksWithSteps |= track;
            }
        }

    // POLYMETER: the tracks with a loop or rate of their own.
    d.reset = in.loops.reset;
    for (int t = 0; t < base::kTracks; ++t)
    {
        const auto i = static_cast<std::size_t>(t);
        namespace tl = model::trackloop;
        auto& g = d.grids[i];
        g = tl::gridOf(d.length, in.loops.start[i], in.loops.length[i], in.loops.rate[i], in.loops.reset);
        g.conditionPasses = tl::conditionPasses(d.length, in.loops.conditionLength[i]);
        if (in.midiFxOff[i] && in.printedStepLfo[i])
            d.frozenStepLfos = static_cast<std::uint16_t>(d.frozenStepLfos | (1u << t));
        if (in.generatorFrozen(i))
            d.frozenGenerators = static_cast<std::uint16_t>(d.frozenGenerators | (1u << t));
        if (tl::ownGrid(d.length, {g.start, g.length}, in.loops.rate[i]))
            d.ownGridMask = static_cast<std::uint16_t>(d.ownGridMask | (1u << t));
        d.steps.fold(t, g.length, g.step == model::musictime::kQuartersPerStep,
                     [&](int step)
                     {
                         const auto& c = d.cells[static_cast<std::size_t>(g.stepOf(step))][i];
                         return c.velocity != 0 && c.kind != notes::NoteKind::LockOnly && ! c.zeroVelocity();
                     });
    }
    d.steps.printed = d.frozenGenerators;

    // FOLLOW ACTIONS: the rules in range (a track has no STOP), and the tracks with steps.
    d.follow = model::normalisedRule(in.follow);
    for (int t = 0; t < base::kTracks; ++t)
    {
        const auto i = static_cast<std::size_t>(t);
        auto r = model::normalisedRule(in.trackFollow[i]);
        if (r.action == model::FollowAction::Stop)
            r.action = model::FollowAction::Off;
        d.trackFollow[i] = r;
    }
    return p;
}

void destroyPattern(const void* object) noexcept
{
    delete static_cast<const PatternObject*>(static_cast<const PatternData*>(object)); // rt-ok: message thread (retire)
}
} // namespace engine::seq
