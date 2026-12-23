#include "domain/SliceEdits.h"

#include "base/ZeroCrossing.h"
#include "domain/ModelSlots.h"
#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "edit/SetValue.h"
#include "model/Project.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace domain::slice
{
namespace
{
const model::SliceSettings& settingsOf(const model::Project& p, int scene, int track) noexcept
{
    return p.scenes[static_cast<std::size_t>(scene & (base::kScenes - 1))]
        .tracks[static_cast<std::size_t>(track & (base::kTracks - 1))]
        .slices;
}

bool commit(edit::CommandBus& bus, int scene, int track, model::SliceSettings next, std::string_view label,
            edit::Coalesce c, std::uint64_t subkey = 0)
{
    return bus.execute(edit::makeSetValue(label, sliceValue(scene & (base::kScenes - 1), track & (base::kTracks - 1)),
                                          std::move(next), c, subkey));
}

// Which slices the pads play says where the user is, not what they made: it is saved with the scene, but UNDO passes
// it over.
class ShowSlices final : public edit::Command
{
public:
    ShowSlices(int scene, int track, model::SliceSettings next)
        : Command(edit::CommandKind::Other),
          slot_(sliceValue(scene & (base::kScenes - 1), track & (base::kTracks - 1))), next_(std::move(next))
    {
    }
    std::string_view label() const override { return "PADS"; }
    void apply(model::Project& p) override { slot_.get(p, slot_.where) = next_; }
    std::unique_ptr<edit::Command> inverse(const model::Project&) const override { return nullptr; } // no undo step
    void collectChanges(edit::ChangeSet& changes) const override { changes.add(slot_.where); }
    std::size_t sizeBytes() const override { return sizeof(*this) + edit::heapBytes(next_); }

private:
    edit::ExchangeSlot<model::SliceSettings> slot_;
    model::SliceSettings next_;
};

// The stored (tag, frame) pair of a point (its index in pairs), −1 for an unmoved grid point.
int storedPair(const model::SliceSettings& s, const SlicePoint& pt) noexcept
{
    for (std::size_t i = 0; i + 1 < s.grids.size(); i += 2)
    {
        if (pt.grid >= 0 && s.grids[i] == pt.grid)
            return static_cast<int>(i / 2);
        if (pt.grid < 0 && s.grids[i] == kAddedTag && s.grids[i + 1] == pt.frame)
            return static_cast<int>(i / 2);
    }
    return -1;
}

void erasePair(model::SliceSettings& s, int pair)
{
    const auto at = s.grids.begin() + 2 * pair;
    s.grids.erase(at, at + 2);
}

void trimColours(model::SliceSettings& s)
{
    while (! s.colours.empty() && s.colours.back() == -1)
        s.colours.pop_back();
}

void trimSounds(model::SliceSettings& s)
{
    while (! s.sounds.empty() && s.sounds.back() == model::SliceSound {})
        s.sounds.pop_back();
}

void updateArea(model::SliceSettings& s, int area, int slices) noexcept
{
    auto& position = s.padOffset ? *s.padOffset : s.windowOffset;
    position = std::clamp(area, 0, padArea(s, slices).last);
}

float valueAt(const dsp::SampleBuffer& b, std::int64_t i) noexcept
{
    return b.channels > 1 ? dsp::sampleAt(b, 0, i) + dsp::sampleAt(b, 1, i) : dsp::sampleAt(b, 0, i);
}

std::int64_t frameOnGrid(const model::SliceSettings& s, int g, int count, std::int64_t frames) noexcept
{
    const auto origin = std::clamp<std::int64_t>(s.gridStart, 0, frames - 1);
    return origin + gridFrame(g, count, frames - origin);
}

// Which new slice an old one is, for its step locks, colour and sound. Without a rule it is the slice its start falls in.
struct Follow
{
    std::int64_t reach = 0; // a cut found again up to this many frames away is the same cut (AUTO on ZERO SNAP)
    bool byNumber = false;  // the same cuts, each moved a little (SNAP CUTS TO ZERO)
};
int follow(const SlicePoints& old, std::span<const std::int64_t> starts, int slice, Follow how)
{
    if (how.byNumber)
        return std::min(slice, static_cast<int>(starts.size()) - 1);
    const auto frame = old.start(slice);
    const auto after = std::upper_bound(starts.begin(), starts.end(), frame);
    const auto next = static_cast<int>(after - starts.begin()), in = std::max(0, next - 1);
    const bool later = after != starts.end() && *after - frame <= how.reach &&
                       (next == 0 || *after - frame < frame - starts[static_cast<std::size_t>(in)]);
    return later ? next : in;
}

template <class Changed>
void remappedLocks(const model::Project& project, int scene, int track, const SlicePoints& old,
                   std::span<const std::int64_t> starts, Follow how, Changed changed)
{
    if (starts.empty() || old.count == 0)
        return;
    const auto& patterns = project.scenes[static_cast<std::size_t>(scene)].patterns;
    for (int pattern = 0; pattern < base::kPatterns; ++pattern)
        for (const auto& lock : patterns[static_cast<std::size_t>(pattern)].locks)
        {
            if (lock.track != track || lock.slot != model::LockSlot::Slice || ! std::isfinite(lock.value) ||
                lock.value < 0 || lock.value >= old.count)
                continue;
            const int slice = static_cast<int>(lock.value), next = follow(old, starts, slice, how);
            if (static_cast<double>(next) != lock.value || starts[static_cast<std::size_t>(next)] != old.start(slice))
                changed(pattern, lock, static_cast<double>(next));
        }
}

bool validStarts(std::span<const std::int64_t> starts, std::int64_t frames)
{
    return ! starts.empty() && starts.size() <= static_cast<std::size_t>(kMaxSlices) && starts.front() >= 0 &&
           starts.back() < frames &&
           std::adjacent_find(starts.begin(), starts.end(), std::greater_equal<>{}) == starts.end();
}

// `before` with its slices starting at `starts`: a grid of that many with moved points; colours and sounds stay on
// their cuts.
model::SliceSettings settingsFor(const model::SliceSettings& before, std::span<const std::int64_t> starts,
                                 std::int64_t frames, Follow how = {})
{
    const auto old = slicePoints(before, frames);
    auto next = before;
    next.gridStart = starts.front();
    next.gridCount = static_cast<int>(starts.size());
    next.grids.clear();
    next.colours.assign(starts.size(), -1);
    next.sounds.assign(starts.size(), {});
    for (int i = 0; i < next.gridCount; ++i)
    {
        const auto frame = starts[static_cast<std::size_t>(i)];
        if (frameOnGrid(next, i, next.gridCount, frames) != frame)
            next.grids.insert(next.grids.end(), {static_cast<std::int64_t>(i), frame});
    }
    for (int i = 0; i < old.count; ++i)
    {
        const auto at = static_cast<std::size_t>(follow(old, starts, i, how));
        if (! how.byNumber && std::abs(starts[at] - old.start(i)) > how.reach)
            continue; // a cut that is gone takes its colour and sound along
        if (const int colour = colourOverride(before, i); colour >= 0)
            next.colours[at] = colour;
        if (static_cast<std::size_t>(i) < before.sounds.size() && before.sounds[static_cast<std::size_t>(i)] != model::SliceSound {})
            next.sounds[at] = before.sounds[static_cast<std::size_t>(i)];
    }
    trimColours(next);
    trimSounds(next);
    updateArea(next, next.padOffset.value_or(next.windowOffset), next.gridCount);
    return next;
}

// The settings and the slice step locks that follow their cuts to the new numbers, as one undo step.
bool commitStarts(edit::CommandBus& bus, int scene, int track, model::SliceSettings next,
                  std::span<const std::int64_t> starts, std::int64_t frames, std::string_view label, Follow how = {})
{
    const auto old = slicePoints(settingsOf(bus.project(), scene, track), frames);
    auto group = std::make_unique<edit::CommandGroup>(std::string(label));
    group->add(edit::makeSetValue(label, sliceValue(scene & (base::kScenes - 1), track & (base::kTracks - 1)),
                                  std::move(next), edit::Coalesce::No));
    remappedLocks(bus.project(), scene & (base::kScenes - 1), track & (base::kTracks - 1), old, starts, how,
                  [&](int pattern, const model::StepLock& lock, double mapped) {
        if (mapped != lock.value)
        {
            const edit::StepAt at {base::SceneIndex {scene & (base::kScenes - 1)}, base::PatternIndex {pattern},
                                   base::TrackIndex {track & (base::kTracks - 1)}, lock.step};
            group->add(std::make_unique<edit::SetStepLock>(at, lock.slot, edit::SetStepLock::Lock {mapped, lock.change},
                                                           edit::Coalesce::No));
        }
    });
    return bus.execute(std::move(group));
}

std::vector<std::int64_t> startsOf(const SlicePoints& pts)
{
    std::vector<std::int64_t> starts;
    for (int i = 0; i < pts.count; ++i)
        starts.push_back(pts.start(i));
    return starts;
}

// One slice's sound with `change` applied to what is stored (its unknown fields stay). False: nothing changed.
template <class Change>
bool editSound(edit::CommandBus& bus, int scene, int track, int slice, std::int64_t frames, std::string_view label,
               edit::Coalesce c, std::uint64_t subkey, Change change)
{
    const auto& cur = settingsOf(bus.project(), scene, track);
    if (slice < 0 || slice >= slicePoints(cur, frames).count)
        return false;
    auto next = cur;
    const auto at = static_cast<std::size_t>(slice);
    if (at >= next.sounds.size())
        next.sounds.resize(at + 1);
    change(next.sounds[at]);
    trimSounds(next);
    return next != cur && commit(bus, scene, track, std::move(next), label, c, subkey);
}
// What consecutive turns merge on, beside movePoint's (1 … 64) and AREA's: one slice's one value.
constexpr std::uint64_t kPitchTurns = 0x2000, kLevelTurns = 0x3000;
} // namespace

int validCount(int count) noexcept
{
    if (count <= 0)
        return kDefaultCount;
    int best = kGridCounts[0];
    for (const int c : kGridCounts)
        if (std::abs(c - count) < std::abs(best - count))
            best = c;
    return best;
}

int gridCountOf(const model::SliceSettings& s) noexcept
{
    return s.gridCount >= 1 && s.gridCount <= kMaxSlices ? s.gridCount : validCount(s.gridCount);
}

SlicePoints slicePoints(const model::SliceSettings& s, std::int64_t frames) noexcept
{
    SlicePoints out;
    out.frames = std::max<std::int64_t>(frames, 0);
    if (frames <= 0)
        return out;
    const int n = gridCountOf(s);
    // Candidates: the grid with its moved points, then the added points.
    std::array<SlicePoint, 2 * kMaxSlices> cand {};
    int m = 0;
    for (int g = 0; g < n; ++g)
        cand[static_cast<std::size_t>(m++)] = {frameOnGrid(s, g, n, frames), static_cast<std::int8_t>(g), false};
    for (std::size_t i = 0; i + 1 < s.grids.size(); i += 2)
    {
        const std::int64_t tag = s.grids[i], frame = s.grids[i + 1];
        if (tag >= 0 && tag < n)
        {
            auto& p = cand[static_cast<std::size_t>(tag)];
            p.frame = frame;
            p.moved = frame != frameOnGrid(s, static_cast<int>(tag), n, frames);
        }
        else if (tag == kAddedTag && m < static_cast<int>(cand.size()))
            cand[static_cast<std::size_t>(m++)] = {frame, -1, false};
    }
    // Stable by frame: a grid point before an added point on the same frame.
    std::stable_sort(cand.begin(), cand.begin() + m,
                     [](const SlicePoint& a, const SlicePoint& b) { return a.frame < b.frame; });
    for (int i = 0; i < m && out.count < kMaxSlices; ++i)
    {
        const SlicePoint& p = cand[static_cast<std::size_t>(i)];
        if (p.frame < 0 || p.frame >= frames)
            continue;
        if (out.count > 0 && p.frame <= out.point[static_cast<std::size_t>(out.count - 1)].frame)
            continue; // a slice is never empty
        out.point[static_cast<std::size_t>(out.count++)] = p;
    }
    return out;
}

int areaCount(int slices) noexcept
{
    return slices <= base::kPads ? 1 : (slices + base::kPads - 1) / base::kPads;
}

int clampArea(int area, int slices) noexcept
{
    return std::clamp(area, 0, areaCount(slices) - 1);
}

PadArea padArea(const model::SliceSettings& s, int slices) noexcept
{
    if (s.padOffset)
    {
        const int last = std::max(0, slices - base::kPads);
        return {std::clamp(*s.padOffset, 0, last), last, 1};
    }
    return {clampArea(s.windowOffset, slices), areaCount(slices) - 1, base::kPads};
}

model::slice::SliceTable buildTable(const model::SliceSettings& s, std::int64_t frames) noexcept
{
    const SlicePoints pts = slicePoints(s, frames);
    model::slice::SliceTable t;
    t.slices = pts.count;
    const auto area = padArea(s, pts.count);
    t.firstPadSlice = area.position * area.stride;
    t.frames = pts.frames;
    for (int i = 0; i < pts.count; ++i)
        t.points[static_cast<std::size_t>(i)] = pts.start(i);
    for (int i = 0; i < std::min(pts.count, static_cast<int>(s.sounds.size())); ++i)
    {
        const auto sound = sliceSound(s, i);
        const auto at = static_cast<std::size_t>(i);
        t.reversed |= std::uint64_t {sound.reverse} << i;
        t.cents[at] = static_cast<std::int16_t>(sound.pitchCents);
        t.gain[at] = levelGain(sound.levelTenths);
    }
    t.points[static_cast<std::size_t>(pts.count)] = pts.frames;
    return t;
}

int editedPoints(const model::SliceSettings& s) noexcept
{
    return static_cast<int>(s.grids.size() / 2);
}

bool canAdd(const model::SliceSettings& s, std::int64_t frames) noexcept
{
    return frames > 1 && slicePoints(s, frames).count < kMaxSlices;
}

bool canDelete(const model::SliceSettings& s, int slice, std::int64_t frames) noexcept
{
    return slice > 0 && slice < slicePoints(s, frames).count;
}

int windowFrames(const dsp::SampleBuffer& b, double ms) noexcept
{
    const double rate = b.sampleRate > 0.0 ? b.sampleRate : 44100.0;
    return static_cast<int>(std::lround(ms * 0.001 * rate));
}

std::int64_t nearestZeroCrossing(const dsp::SampleBuffer& b, std::int64_t frame, int window) noexcept
{
    if (b.data[0] == nullptr)
        return std::max<std::int64_t>(frame, 0);
    return base::zero::nearest(b.frames, frame, std::max(window, 0), [&b](std::int64_t i) { return valueAt(b, i); });
}

bool setCount(edit::CommandBus& bus, int scene, int track, int count, std::int64_t frames)
{
    if (frames <= 0)
        return false;
    const auto& now = settingsOf(bus.project(), scene, track);
    const auto points = slicePoints(now, frames);
    model::SliceSettings s = now;
    s.gridCount = validCount(count);
    if (s.gridCount == 1)
        s.gridStart = 0; // WHOLE SAMPLE
    else if (points.count > 0)
        s.gridStart = points.start(0);
    s.grids.clear();
    const auto grid = slicePoints(s, frames);
    updateArea(s, s.padOffset.value_or(s.windowOffset), grid.count);
    if (s.gridCount != now.gridCount || s.gridStart != now.gridStart || s.grids != now.grids)
    {
        s.colours.clear(); // a new grid assigns new slices
        s.sounds.clear();
    }
    return s != now && commitStarts(bus, scene, track, std::move(s), startsOf(grid), frames, "GRID SLICE");
}

bool movePoint(edit::CommandBus& bus, int scene, int track, int slice, std::int64_t frame, std::int64_t frames)
{
    const auto& cur = settingsOf(bus.project(), scene, track);
    const SlicePoints pts = slicePoints(cur, frames);
    if (slice < 0 || slice >= pts.count)
        return false;
    const std::int64_t lo = slice > 0 ? pts.start(slice - 1) + 1 : 0;
    const std::int64_t hi = pts.end(slice) - 1;
    if (hi < lo)
        return false;
    frame = std::clamp(frame, lo, hi);
    const auto& pt = pts.point[static_cast<std::size_t>(slice)];
    if (frame == pt.frame)
        return false;
    model::SliceSettings s = cur;
    if (const int pair = storedPair(s, pt); pair >= 0)
        erasePair(s, pair);
    if (pt.grid >= 0)
    {
        if (frame != frameOnGrid(s, pt.grid, gridCountOf(s), frames)) // back on the grid = not moved
            s.grids.insert(s.grids.end(), {static_cast<std::int64_t>(pt.grid), frame});
    }
    else
        s.grids.insert(s.grids.end(), {kAddedTag, frame});
    commit(bus, scene, track, std::move(s), "MOVE CUT", edit::Coalesce::Yes, static_cast<std::uint64_t>(slice) + 1);
    return true;
}

bool addPoint(edit::CommandBus& bus, int scene, int track, std::int64_t frame, std::int64_t frames)
{
    const auto& cur = settingsOf(bus.project(), scene, track);
    if (! canAdd(cur, frames) || frame <= 0 || frame >= frames)
        return false;
    const SlicePoints pts = slicePoints(cur, frames);
    int index = 0;
    while (index < pts.count && pts.start(index) < frame)
        ++index;
    if (index < pts.count && pts.start(index) == frame)
        return false; // already a point: a slice is never empty
    model::SliceSettings s = cur;
    if (static_cast<std::size_t>(index) < s.colours.size())
        s.colours.insert(s.colours.begin() + index, -1);
    if (index > 0 && static_cast<std::size_t>(index) <= s.sounds.size()) // both halves keep the slice's sound
        s.sounds.insert(s.sounds.begin() + index, model::SliceSound(s.sounds[static_cast<std::size_t>(index - 1)]));
    else if (index == 0 && ! s.sounds.empty())
        s.sounds.insert(s.sounds.begin(), model::SliceSound {}); // the part before slice 1 had none
    s.grids.insert(s.grids.end(), {kAddedTag, frame});
    auto starts = startsOf(pts);
    starts.insert(starts.begin() + index, frame);
    return commitStarts(bus, scene, track, std::move(s), starts, frames, "CUT SLICE");
}

bool deletePoint(edit::CommandBus& bus, int scene, int track, int slice, std::int64_t frames)
{
    const auto& cur = settingsOf(bus.project(), scene, track);
    if (! canDelete(cur, slice, frames))
        return false;
    const SlicePoints pts = slicePoints(cur, frames);
    auto starts = startsOf(pts);
    starts.erase(starts.begin() + slice);
    const auto& point = pts.point[static_cast<std::size_t>(slice)];
    if (point.grid >= 0) // a grid of one fewer, its other cuts where they are
        return commitStarts(bus, scene, track, settingsFor(cur, starts, frames), starts, frames, "JOIN SLICES");
    model::SliceSettings s = cur;
    const int pair = storedPair(s, point);
    if (pair < 0)
        return false;
    erasePair(s, pair);
    if (static_cast<std::size_t>(slice) < s.colours.size())
    {
        s.colours.erase(s.colours.begin() + slice);
        trimColours(s);
    }
    if (static_cast<std::size_t>(slice) < s.sounds.size())
    {
        s.sounds.erase(s.sounds.begin() + slice);
        trimSounds(s);
    }
    updateArea(s, s.padOffset.value_or(s.windowOffset), pts.count - 1);
    return commitStarts(bus, scene, track, std::move(s), starts, frames, "JOIN SLICES");
}

bool setArea(edit::CommandBus& bus, int scene, int track, int area, std::int64_t frames)
{
    const auto& cur = settingsOf(bus.project(), scene, track);
    model::SliceSettings s = cur;
    const int count = frames > 0 ? slicePoints(s, frames).count : gridCountOf(s);
    updateArea(s, area, count);
    if (s == cur)
        return false;
    return bus.execute(std::make_unique<ShowSlices>(scene, track, std::move(s)));
}

int colourOverride(const model::SliceSettings& s, int slice) noexcept
{
    if (slice < 0 || static_cast<std::size_t>(slice) >= s.colours.size())
        return -1;
    const auto colour = s.colours[static_cast<std::size_t>(slice)];
    return colour >= 0 && colour < model::kPaletteColours ? static_cast<int>(colour) : -1;
}

int sliceColour(const model::SliceSettings& s, int slice) noexcept
{
    const int colour = colourOverride(s, slice);
    return colour >= 0 ? colour : std::max(0, slice) % model::kPaletteColours;
}

bool setSliceColour(edit::CommandBus& bus, int scene, int track, int slice, int colour, std::int64_t frames)
{
    const auto& cur = settingsOf(bus.project(), scene, track);
    if (slice < 0 || slice >= slicePoints(cur, frames).count || colour < -1 || colour >= model::kPaletteColours ||
        colourOverride(cur, slice) == colour)
        return false;
    auto next = cur;
    if (static_cast<std::size_t>(slice) >= next.colours.size())
        next.colours.resize(static_cast<std::size_t>(slice + 1), -1);
    next.colours[static_cast<std::size_t>(slice)] = colour;
    trimColours(next);
    return commit(bus, scene, track, std::move(next), "SLICE COLOR", edit::Coalesce::No);
}

model::SliceSound sliceSound(const model::SliceSettings& s, int slice) noexcept
{
    if (slice < 0 || static_cast<std::size_t>(slice) >= s.sounds.size())
        return {};
    const auto& sound = s.sounds[static_cast<std::size_t>(slice)];
    return {.reverse = sound.reverse,
            .pitchCents = std::clamp(sound.pitchCents, -base::kSlicePitchCents, base::kSlicePitchCents),
            .levelTenths = std::clamp(sound.levelTenths, base::kSliceLevelMin, base::kSliceLevelMax)};
}

model::SliceSound onTop(const model::SliceSound& a, const model::SliceSound& b) noexcept
{
    return {.reverse = a.reverse != b.reverse,
            .pitchCents = std::clamp(a.pitchCents + b.pitchCents, -base::kSlicePitchCents, base::kSlicePitchCents),
            .levelTenths = std::clamp(a.levelTenths + b.levelTenths, base::kSliceLevelMin, base::kSliceLevelMax)};
}

float levelGain(int levelTenths) noexcept
{
    return levelTenths == 0 ? 1.0f : static_cast<float>(std::pow(10.0, levelTenths / 200.0));
}

bool setSliceReverse(edit::CommandBus& bus, int scene, int track, int slice, bool reverse, std::int64_t frames)
{
    return editSound(bus, scene, track, slice, frames, "SLICE REVERSE", edit::Coalesce::No, 0,
                     [reverse](model::SliceSound& s) { s.reverse = reverse; });
}

bool setSlicePitch(edit::CommandBus& bus, int scene, int track, int slice, int cents, std::int64_t frames)
{
    cents = std::clamp(cents, -base::kSlicePitchCents, base::kSlicePitchCents);
    return editSound(bus, scene, track, slice, frames, "SLICE PITCH", edit::Coalesce::Yes,
                     kPitchTurns + static_cast<std::uint64_t>(slice), [cents](model::SliceSound& s) { s.pitchCents = cents; });
}

bool setSliceLevel(edit::CommandBus& bus, int scene, int track, int slice, int tenths, std::int64_t frames)
{
    tenths = std::clamp(tenths, base::kSliceLevelMin, base::kSliceLevelMax);
    return editSound(bus, scene, track, slice, frames, "SLICE LEVEL", edit::Coalesce::Yes,
                     kLevelTurns + static_cast<std::uint64_t>(slice), [tenths](model::SliceSound& s) { s.levelTenths = tenths; });
}

bool resetSliceSound(edit::CommandBus& bus, int scene, int track, int slice, std::int64_t frames)
{
    return editSound(bus, scene, track, slice, frames, "RESET SLICE", edit::Coalesce::No, 0,
                     [](model::SliceSound& s) { s = {}; });
}

bool soundToAllSlices(edit::CommandBus& bus, int scene, int track, int slice, std::int64_t frames)
{
    const auto& cur = settingsOf(bus.project(), scene, track);
    const int count = slicePoints(cur, frames).count;
    if (slice < 0 || slice >= count)
        return false;
    auto next = cur;
    const auto at = static_cast<std::size_t>(slice);
    next.sounds.assign(static_cast<std::size_t>(count), at < cur.sounds.size() ? cur.sounds[at] : model::SliceSound {});
    trimSounds(next);
    return next != cur && commit(bus, scene, track, std::move(next), "USE FOR ALL", edit::Coalesce::No);
}

bool applyGrid(edit::CommandBus& bus, int scene, int track, std::span<const std::int64_t> starts, std::int64_t frames,
               std::int64_t reach)
{
    if (! validStarts(starts, frames))
        return false;
    const auto& before = settingsOf(bus.project(), scene, track);
    auto next = settingsFor(before, starts, frames, {.reach = reach});
    return next != before && commitStarts(bus, scene, track, std::move(next), starts, frames, "AUTO SLICE", {.reach = reach});
}

bool snapToZero(edit::CommandBus& bus, int scene, int track, const dsp::SampleBuffer& buffer)
{
    const auto& before = settingsOf(bus.project(), scene, track);
    const auto pts = slicePoints(before, buffer.frames);
    const int window = windowFrames(buffer, base::zero::kNearMs);
    std::vector<std::int64_t> starts;
    for (int i = 0; i < pts.count; ++i)
    {
        const auto at = pts.start(i);
        const auto snapped = at > 0 ? nearestZeroCrossing(buffer, at, window) : at;
        const bool free = (starts.empty() || snapped > starts.back()) && snapped < pts.end(i);
        starts.push_back(free ? snapped : at); // two cuts never meet on one crossing
    }
    if (! validStarts(starts, buffer.frames))
        return false;
    auto next = settingsFor(before, starts, buffer.frames, {.byNumber = true});
    return next != before &&
           commitStarts(bus, scene, track, std::move(next), starts, buffer.frames, "SNAP CUTS TO ZERO", {.byNumber = true});
}
} // namespace domain::slice
