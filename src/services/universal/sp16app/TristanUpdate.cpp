// EMBER16's own settings in a package that DriftOS writes. The stock tree of an imported project keeps them, but the
// stock exporter does not know them: after an edit they would still say what the project was like before, and EMBER16
// would play that. updateTristanExtras reads the tree back as it stands and writes every setting that differs from the
// project. One that cannot be written is removed, so nothing old is left. New MIDI destinations also get a property when none existed before.
#include "services/universal/sp16app/TristanSidecar.h"
#include "services/universal/sp16app/TristanFields.h"

#include "base/NoteRouting.h"
#include "model/AftertouchLaw.h"
#include "model/FollowRule.h"
#include "model/LockEnds.h"
#include "model/Scales.h"
#include "params/MidiFx.h"
#include "params/Params.h"
#include "services/interop/sp16/Exporter.h"
#include "services/interop/sp16/Importer.h"
#include "services/interop/sp16/StepMatrix.h"
#include "services/interop/sp16/StockNames.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace services::interop::sp16
{
namespace
{
using namespace tristan;
using Bytes = std::vector<std::byte>;

void set(Node& node, std::string_view key, Var value)
{
    for (auto& [name, old] : node.props)
        if (name == key)
        {
            old = std::move(value);
            return;
        }
    node.props.emplace_back(std::string(key), std::move(value));
}
void set(Node& node, std::string_view key, int value) { set(node, key, Var::ofInt(value)); }
void erase(Node& node, std::string_view key)
{
    std::erase_if(node.props, [&](const auto& p) { return p.first == key; });
}
void eraseChild(Node& node, std::string_view type)
{
    std::erase_if(node.children, [&](const Node& c) { return c.type == type; });
}
Node* find(Node* node, std::string_view type)
{
    if (node == nullptr)
        return nullptr;
    const auto it = std::ranges::find(node->children, type, &Node::type);
    return it == node->children.end() ? nullptr : &*it;
}
bool has(const Node* node, std::string_view key) { return property(node, key) != nullptr; }

void append(Bytes& out, std::uint32_t value, int bytes)
{
    for (int i = 0; i < bytes; ++i)
        out.push_back(static_cast<std::byte>(value >> (8 * i) & 0xffu));
}

// ── effects ──────────────────────────────────────────────────────────────────────────────────────────────────────

bool delayEffect(model::EffectType t) { return t == model::EffectType::InsertDelay || t == model::EffectType::SendDelay; }

// What an InsertFxN node can hold of a slot. `options`: compare the two option strings too.
bool sameEffect(const model::EffectSlot& a, const model::EffectSlot& b, const bool options = true)
{
    if (a.type != b.type)
        return false;
    if (a.type == model::EffectType::Off)
        return true;
    const auto shift = [](const model::EffectSlot& s) {
        return s.shiftParams.value_or(std::array<double, base::kKnobs> {});
    };
    return a.bypass == b.bypass && a.sync == b.sync && a.params == b.params && shift(a) == shift(b) &&
           (! options || (a.type1 == b.type1 && (delayEffect(a.type) || a.type2 == b.type2)));
}

Var optionText(model::EffectType type, int which, int value)
{
    using T = model::EffectType;
    std::optional<std::string_view> text;
    switch (type)
    {
        case T::MultiModeFilter: text = which == 1 ? names::spelling(value, names::kMmf1) : names::spelling(value, names::kMmf2); break;
        case T::LoFi: text = which == 1 ? names::spelling(value, names::kLoFi1) : names::spelling(value, names::kLoFi2); break;
        case T::Compressor:
            text = which == 1 ? names::spelling(value, names::kCompressorKnee) : names::spelling(value, names::kCompressorDetector);
            break;
        case T::ParametricEq2: text = names::spelling(value, names::kEqBand); break;
        case T::Ducker:
            if (which == 1)
                return Var::ofString("SourceTrack" + std::to_string(std::clamp(value, 0, base::kTracks - 1) + 1));
            break;
        default: break;
    }
    return Var::ofString(std::string(text.value_or("FilterTypeOff")));
}

// False: EMBER16 has no effect like it.
bool writeEffect(Node& node, const model::EffectSlot& slot)
{
    using T = model::EffectType;
    const auto name = effectName(slot.type);
    if (name.empty())
        return false;
    auto values = slot.params;
    if (slot.type == T::Transient) // knob 5 MIX and knob 6 CLIP there, knob 6 MIX and an option here
    {
        values[4] = slot.params[5];
        values[5] = slot.type1 != 0 ? 1.0 : 0.0;
    }
    std::vector<Var> pairs;
    for (const double v : values)
        pairs.push_back(Var::ofArray({Var::ofString("None"), Var::ofDouble(v)}));
    set(node, "effectType", Var::ofString(std::string(name)));
    set(node, "bBypass", Var::ofBool(slot.bypass));
    set(node, "bSync", Var::ofBool(slot.sync));
    set(node, "bType1", optionText(slot.type, 1, slot.type1));
    set(node, "bType2", optionText(slot.type, 2, slot.type2));
    set(node, "params", Var::ofArray(std::move(pairs)));
    erase(node, "sp16Params");
    if (slot.shiftParams)
    {
        std::vector<Var> extra;
        for (const double v : *slot.shiftParams)
            extra.push_back(Var::ofDouble(v));
        set(node, "sp16Params", Var::ofArray(std::move(extra)));
    }
    return true;
}

// ── patterns ─────────────────────────────────────────────────────────────────────────────────────────────────────

std::string list(std::span<const int> values)
{
    std::string out;
    for (const int v : values)
        out += (out.empty() ? "" : ",") + std::to_string(v);
    return out;
}

void writeLoops(Node& node, const model::TrackLoops& loops)
{
    std::array<int, base::kTracks> length {}, start {}, rate {};
    for (std::size_t t = 0; t < length.size(); ++t)
    {
        length[t] = loops.length[t];
        start[t] = loops.start[t];
        rate[t] = static_cast<int>(loops.rate[t]);
    }
    const auto put = [&](std::string_view key, const auto& values, const int usual) {
        if (std::ranges::all_of(values, [&](int v) { return v == usual; }))
            erase(node, key);
        else
            set(node, key, Var::ofString(list(values)));
    };
    put("sp16appLength", length, 0);
    put("sp16appStart", start, 0);
    put("sp16appRate", rate, static_cast<int>(model::TrackRate::Sixteenth));
    if (loops.reset == model::PhaseReset {})
        erase(node, "sp16appReset");
    else
        set(node, "sp16appReset", static_cast<int>(loops.reset));
}

bool sameLoops(const model::TrackLoops& a, const model::TrackLoops& b)
{
    return a.length == b.length && a.start == b.start && a.rate == b.rate && a.reset == b.reset;
}

void writeRule(Node& node, const model::FollowRule& rule)
{
    if (rule.on())
        set(node, "sp16xFollow", static_cast<int>(model::packFollow(rule)));
    else
        erase(node, "sp16xFollow");
}

void writeTrackRules(Node& node, const model::Pattern& pattern)
{
    Bytes out;
    bool any = false;
    for (const auto& rule : pattern.trackFollow)
    {
        append(out, rule.on() ? static_cast<std::uint32_t>(model::packFollow(rule)) : 0u, 4);
        any = any || rule.on();
    }
    if (any)
        set(node, "sp16xFollowTracks", Var::ofBinary(std::move(out)));
    else
        erase(node, "sp16xFollowTracks");
}

struct LockEnd
{
    int step = 0, track = 0;
    model::LockSlot slot {};
    int mode = 0;
    friend auto operator<=> (const LockEnd&, const LockEnd&) = default;
};
std::vector<LockEnd> lockEnds(const model::Pattern& pattern)
{
    std::vector<LockEnd> out;
    for (const auto& lock : pattern.locks)
        if (const int mode = model::lockend::of(lock.change); mode != model::lockend::kStep)
            out.push_back({lock.step, lock.track, lock.slot, mode});
    std::ranges::sort(out);
    return out;
}

void writeLockEnds(Node& node, const model::Scene& scene, const model::Pattern& pattern)
{
    constexpr int kFirstWord = 3, kEndWord = 3 + kLockWords; // the record's three header words come first
    Bytes out;
    for (const auto& end : lockEnds(pattern))
    {
        const auto& track = scene.tracks[static_cast<std::size_t>(end.track)];
        auto slot = end.slot;
        if (const int unit = model::fxLockUnit(slot);
            unit >= 0 && track.insertFx[static_cast<std::size_t>(unit)].type == model::EffectType::Transient)
        {
            if (slot != model::fxLockSlot(unit, 5) && slot >= model::fxLockSlot(unit, 4))
                continue;
            if (slot == model::fxLockSlot(unit, 5)) // MIX is its knob 5
                slot = model::fxLockSlot(unit, 4);
        }
        for (int word = kFirstWord; word < kEndWord; ++word)
            if (lockSlotOfWord(track.type, word) == slot)
            {
                append(out,
                       static_cast<std::uint32_t>(end.step) << 12 | static_cast<std::uint32_t>(end.track) << 8 |
                           static_cast<std::uint32_t>(word) << 2 | static_cast<std::uint32_t>(end.mode),
                       4);
                break;
            }
    }
    if (out.empty())
        erase(node, "sp16appLockModes");
    else
        set(node, "sp16appLockModes", Var::ofBinary(std::move(out)));
}

// ── motion ───────────────────────────────────────────────────────────────────────────────────────────────────────

constexpr unsigned kSubsteps = 8;
constexpr int kMotionIds[] = {10, 30, 31, 32}; // PITCH, VOLUME, PAN, SEND: the lanes that both apps have

std::string motionKey(int id)
{
    for (const std::string_view key : {"playback.pitch", "track.volume", "track.pan", "send.amount"})
        if (modulationId(key) == id)
            return std::string(key);
    return {};
}

const model::MotionLane* laneOf(const model::Track& track, int pattern, std::string_view param)
{
    const auto it = std::ranges::find_if(track.motion, [&](const auto& lane) {
        return lane.pattern == pattern && lane.param == param && lane.device.empty() && ! lane.points.empty();
    });
    return it == track.motion.end() ? nullptr : &*it;
}

bool sameMotion(const model::Scene& a, const model::Scene& b, int pattern)
{
    for (std::size_t t = 0; t < a.tracks.size(); ++t)
        for (const int id : kMotionIds)
        {
            const auto key = motionKey(id);
            const auto *x = laneOf(a.tracks[t], pattern, key), *y = laneOf(b.tracks[t], pattern, key);
            if ((x == nullptr) != (y == nullptr) || (x != nullptr && (x->points != y->points || x->enabled != y->enabled)))
                return false;
        }
    return true;
}

// The lanes of sp16appMotion that this app has no lane for, as they are. Nothing: the data is not what is expected.
std::optional<Bytes> otherLanes(const Bytes& in)
{
    if (in.size() < 2 || in[0] != std::byte {'M'} || (in[1] != std::byte {1} && in[1] != std::byte {2}))
        return std::nullopt;
    const auto read = [&](std::size_t at, unsigned count) {
        std::uint32_t v = 0;
        for (unsigned i = 0; i < count; ++i)
            v |= std::to_integer<std::uint32_t>(in[at + i]) << (8 * i);
        return v;
    };
    constexpr std::size_t kLaneHead = 7, kRunHead = 4, kPoint = 4;
    Bytes out;
    std::size_t at = 2;
    while (at < in.size())
    {
        if (in.size() - at < kLaneHead)
            return std::nullopt;
        const auto begin = at;
        const auto id = static_cast<int>(read(at + 1, 4));
        const auto runs = read(at + 5, 2);
        at += kLaneHead;
        for (unsigned run = 0; run < runs; ++run)
        {
            if (in.size() - at < kRunHead)
                return std::nullopt;
            const std::size_t points = read(at + 2, 2);
            at += kRunHead;
            if (points > (in.size() - at) / kPoint)
                return std::nullopt;
            at += points * kPoint;
        }
        if (std::ranges::find(kMotionIds, id) == std::end(kMotionIds))
            out.insert(out.end(), in.begin() + static_cast<std::ptrdiff_t>(begin), in.begin() + static_cast<std::ptrdiff_t>(at));
    }
    return out;
}

// `kept`: otherLanes.
void writeMotion(Node& node, const model::Scene& scene, int pattern, const Bytes& kept)
{
    // Version 2 reorders EQ destinations. Keep the source header with its untouched lanes.
    const auto* source = property(&node, "sp16appMotion");
    Bytes out {std::byte {'M'}, source && source->bin.size() >= 2 ? source->bin[1] : std::byte {1}};
    for (std::size_t t = 0; t < scene.tracks.size(); ++t)
        for (const int id : kMotionIds)
        {
            const auto* lane = laneOf(scene.tracks[t], pattern, motionKey(id));
            if (lane == nullptr)
                continue;
            std::vector<std::pair<unsigned, float>> points; // one for each eighth of a step
            for (const auto& p : lane->points)
            {
                const auto slot = static_cast<unsigned>(std::lround(std::max(0.0, p.position) * kSubsteps));
                const auto value = static_cast<float>(id == kMotionIds[0] ? p.value * 100.0 : p.value);
                if (! points.empty() && slot <= points.back().first)
                    points.back().second = value;
                else
                    points.emplace_back(slot, value);
            }
            Bytes runs;
            unsigned count = 0;
            for (std::size_t i = 0; i < points.size();)
            {
                std::size_t end = i + 1;
                while (end < points.size() && points[end].first == points[end - 1].first + 1)
                    ++end;
                append(runs, points[i].first, 2);
                append(runs, static_cast<std::uint32_t>(end - i), 2);
                for (; i < end; ++i)
                    append(runs, std::bit_cast<std::uint32_t>(points[i].second), 4);
                ++count;
            }
            append(out, static_cast<std::uint32_t>(t) | (lane->enabled ? 0u : 0x80u), 1);
            append(out, static_cast<std::uint32_t>(id), 4);
            append(out, count, 2);
            out.insert(out.end(), runs.begin(), runs.end());
        }
    out.insert(out.end(), kept.begin(), kept.end());
    if (out.size() == 2)
        erase(node, "sp16appMotion");
    else
        set(node, "sp16appMotion", Var::ofBinary(std::move(out)));
}

// ── steps after 64 ───────────────────────────────────────────────────────────────────────────────────────────────

constexpr std::size_t kLater = static_cast<std::size_t>(kStepCount); // the first step that is not in the stock matrix
static_assert(base::kStepsPerPattern == 2 * kStepCount);

bool sameLaterSteps(const model::Pattern& a, const model::Pattern& b)
{
    for (std::size_t t = 0; t < a.cells.size(); ++t)
        if (! std::equal(a.cells[t].begin() + kStepCount, a.cells[t].end(), b.cells[t].begin() + kStepCount))
            return false;
    const auto later = [](const model::Pattern& p) {
        std::vector<model::StepLock> out;
        for (auto lock : p.locks)
            if (lock.step >= kLater)
            {
                lock.change = {}; // sp16appLockModes has these
                out.push_back(lock);
            }
        std::ranges::sort(out, model::StepLock::before);
        return out;
    };
    return later(a) == later(b);
}

// The project's steps 65 to 128 in the first four bars, as the stock exporter writes them.
Result<Node> laterStepsTree(const model::Project& project)
{
    auto moved = std::make_unique<model::Project>(project);
    for (auto& scene : moved->scenes)
        for (auto& pattern : scene.patterns)
        {
            for (auto& cells : pattern.cells)
                std::move(cells.begin() + kStepCount, cells.end(), cells.begin());
            std::erase_if(pattern.locks, [](const model::StepLock& l) { return l.step < kLater; });
            for (auto& lock : pattern.locks)
                lock.step = static_cast<std::uint8_t>(lock.step - kLater);
            for (auto& cells : pattern.cells)
                std::fill(cells.begin() + kStepCount, cells.end(), model::StepCell {});
            pattern.length = kStepCount;
        }
    moved->origin = {};
    auto out = exportTree(*moved, nullptr);
    if (! out)
        return out.error();
    return std::move(out->tree);
}

constexpr std::size_t kMostLater = 192; // lint-ok: 256 steps less the stock 64

// sp16appSteps as it is, inflated. Nothing: not what this app knows, so it is left alone.
std::optional<Bytes> laterStepsRaw(const Var& value)
{
    if (value.t != Var::T::Binary)
        return std::nullopt;
    if (value.bin.empty())
        return Bytes {};
    constexpr std::size_t kPerStep = static_cast<std::size_t>(kTrackCount) * kRecordBytes;
    auto raw = inflateZlib(value.bin, kMostLater * kPerStep);
    if (! raw || raw->size() % kPerStep != 0)
        return std::nullopt;
    return std::move(raw.value());
}

// `before`: laterStepsRaw. What it has after step 128 stays.
std::optional<Bytes> laterStepsBlob(const Node* pattern, const Bytes& before)
{
    const auto* steps = property(pattern, "Steps");
    if (steps == nullptr || steps->t != Var::T::Binary)
        return std::nullopt;
    auto records = decodeSteps(steps->bin);
    if (! records)
        return std::nullopt;
    for (auto& r : records.value())
        if (r.programmed())
            r.value2 += kStepCount; // its place in the whole pattern
    const auto near = encodeStepsRaw(records.value());
    constexpr std::size_t kNearBytes = static_cast<std::size_t>(kStepCount) * kRecordBytes;
    const auto oldBytes = before.size() / kTrackCount;
    Bytes out;
    for (std::size_t t = 0; t < static_cast<std::size_t>(kTrackCount); ++t)
    {
        const auto from = near.begin() + static_cast<std::ptrdiff_t>(t * kNearBytes);
        out.insert(out.end(), from, from + static_cast<std::ptrdiff_t>(kNearBytes));
        if (oldBytes > kNearBytes)
        {
            const auto tail = before.begin() + static_cast<std::ptrdiff_t>(t * oldBytes);
            out.insert(out.end(), tail + static_cast<std::ptrdiff_t>(kNearBytes), tail + static_cast<std::ptrdiff_t>(oldBytes));
        }
    }
    constexpr int kLevel = 6;
    return deflateZlib(out, kLevel);
}

// ── the project ──────────────────────────────────────────────────────────────────────────────────────────────────

struct Update
{
    Node& tree;
    const model::Project& now;  // what the package must say
    const model::Project& read; // what the tree says
    bool write = true;          // false: remove what still differs
    bool laterReaders = true;   // the project was imported by a version that reads all of the settings below
    MigrationReport& report;
    int changed = 0;
    std::optional<Node> later {}; // laterStepsTree, made when a pattern needs it

    // Writes a group of settings that differs, or removes it. `nearest`: what was written is as near as the format
    // comes (a motion point has a fixed place, a step no micro-timing), and stays although it still differs.
    template <typename Write, typename Remove>
    void group(bool same, std::string_view what, const std::string& where, Write&& writing, Remove&& removing,
               bool nearest = false)
    {
        if (same || (nearest && ! write))
            return;
        ++changed;
        if (write && writing())
            return;
        removing();
        if (! write)
            report.add(Severity::Lost, where, "EMBER16's " + std::string(what), "", "DriftOS's value does not fit there: removed",
                       Evidence::Documented);
    }

    // DriftOS has something here that EMBER16 has no place for. Returns false: remove what was there.
    bool noPlace(std::string_view what, const std::string& where)
    {
        report.add(Severity::Lost, where, "EMBER16's " + std::string(what), "", "EMBER16 has no such value: removed",
                   Evidence::Documented);
        return false;
    }

    void project();
    void scene(Node& node, int index);
    void track(Node& node, const model::Track& to, const model::Track& from, const std::string& where);
    void pattern(Node& node, std::string_view scene, const model::Scene& to, const model::Scene& from, int index,
                 const std::string& where);
    void aftertouch(Node& ribbon);
    void effectNode(Node& parent, std::string_view type, const model::EffectSlot& to, const model::EffectSlot& from,
                    const std::string& where, bool extension);
    void controls(Node* page, const std::array<model::MidiControl, base::kKnobs>& to, bool toBypass,
                  const std::array<model::MidiControl, base::kKnobs>& from, bool fromBypass, const std::string& where);
};

void Update::aftertouch(Node& ribbon)
{
    for (std::size_t i = 0; i < now.ribbon.aftertouch.size(); ++i)
    {
        const auto n = std::to_string(i);
        const auto &to = now.ribbon.aftertouch[i], &from = read.ribbon.aftertouch[i];
        if (! has(&ribbon, "modAtDest" + n) && ! has(&ribbon, "modAtRelease" + n))
            continue;
        const auto clear = [&] {
            for (const std::string_view key : {"modAtDest", "modAtTop", "modAtBottom", "modAtRelease"})
                erase(ribbon, std::string(key) + n);
        };
        group(to == from, "aftertouch assignment", "RibbonData.modAt" + n, [&] {
            const int id = modulationId(to.target);
            if (id == 0)
                return ! to.target.empty() && noPlace("aftertouch assignment", "RibbonData.modAt" + n);
            const int lo = id == 10 ? -24 : (id == 31 ? -64 : 0), hi = id == 10 ? 24 : (id == 31 ? 63 : (id >= 100 ? 99 : 127));
            const auto shown = [&](double v) { return lo + static_cast<int>(std::lround(v * (hi - lo))); };
            set(ribbon, "modAtDest" + n, id);
            set(ribbon, "modAtTop" + n, shown(to.top));
            set(ribbon, "modAtBottom" + n, shown(to.bottom));
            if (const int ms = model::aftertouch::releaseMs(to.release); to.release > 0 && ms > 0)
                set(ribbon, "modAtRelease" + n, ms);
            else
                erase(ribbon, "modAtRelease" + n);
            return true;
        }, clear);
    }
    if (has(&ribbon, "modAtRelease"))
        group(now.ribbon.aftertouchRelease == read.ribbon.aftertouchRelease, "AT RELEASE", "RibbonData.modAtRelease", [&] {
            const int ms = model::aftertouch::releaseMs(now.ribbon.aftertouchRelease);
            if (ms < 0)
                return false;
            set(ribbon, "modAtRelease", ms);
            return true;
        }, [&] { erase(ribbon, "modAtRelease"); });
}

void Update::project()
{
    if (has(&tree, "sp16appXyOut"))
    {
        const auto& a = now.midi.output;
        const auto& b = read.midi.output;
        const bool same = a.xyChannel == b.xyChannel && a.xyX == b.xyX && a.xyY == b.xyY && a.xyTouch == b.xyTouch;
        group(same, "XY MIDI", "Project.sp16appXyOut", [&] {
            set(tree, "sp16appXyOut", Var::ofString(std::string(a.xyChannel ? "on=1;ch=" : "on=0;ch=") +
                std::to_string(std::max(0, a.xyChannel - 1)) + ";x=" + std::to_string(a.xyX) +
                ";y=" + std::to_string(a.xyY) + ";t=" + std::to_string(a.xyTouch)));
            return true;
        }, [&] { erase(tree, "sp16appXyOut"); });
    }
    if (has(&tree, "masterKey"))
        group(now.settings.masterKey == read.settings.masterKey, "master key", "Project.masterKey", [&] {
            const int key = now.settings.masterKey; // 1 = 1A, 2 = 1B, 3 = 2A
            if (key < 1)
                return false;
            set(tree, "masterKey", Var::ofString(std::to_string((key + 1) / 2) + (key % 2 != 0 ? "A" : "B")));
            return true;
        }, [&] { erase(tree, "masterKey"); });
    if (string(&tree, "sp16BusFx") == "BOTH")
        group(now.settings.sendIntoMaster == read.settings.sendIntoMaster, "BOTH bus mode", "Project.sp16BusFx",
              [] { return false; }, [&] { erase(tree, "sp16BusFx"); });
    if (auto* ribbon = find(&tree, "RibbonData"))
        aftertouch(*ribbon);
    for (auto& child : tree.children)
        if (indexed(child, "SceneData", base::kScenes))
            scene(child, *splitSuffix(child.type).second);
}

void Update::scene(Node& node, int index)
{
    const auto &to = now.scenes[static_cast<std::size_t>(index)], &from = read.scenes[static_cast<std::size_t>(index)];
    const auto where = scenePath(index);
    if (has(&node, "sp16xFollow"))
        group(to.follow == from.follow, "scene follow action", where + " › sp16xFollow", [&] {
            writeRule(node, to.follow);
            return true;
        }, [&] { erase(node, "sp16xFollow"); });
    for (const auto& [name, was, is] : {std::tuple {"MasterFx", &from.masterFx, &to.masterFx},
                                        std::tuple {"SendFx", &from.sendFx, &to.sendFx}})
        if (auto* bus = find(&node, name); bus != nullptr)
        {
            if (find(bus, "Sp16BusFx") != nullptr) // it counts while the stock effect is Off
                effectNode(*bus, "Sp16BusFx", *is, *was, where + " › " + name, true);
            else
                effectNode(node, name, *is, *was, where, false);
        }
    for (auto& c : node.children)
        if (indexed(c, "TrackData", base::kTracks))
        {
            const int t = *splitSuffix(c.type).second;
            track(c, to.tracks[static_cast<std::size_t>(t)], from.tracks[static_cast<std::size_t>(t)], trackPath(index, t));
        }
        else if (indexed(c, "PatternData", base::kPatterns))
        {
            const int p = *splitSuffix(c.type).second;
            pattern(c, node.type, to, from, p, where + " › Pattern " + std::to_string(p + 1));
        }
}

// `extension`: a node that only EMBER16 has (FX3, Sp16BusFx). The others are stock's: the exporter has written every
// effect stock knows, and left EMBER16's name in a slot that it takes for unchanged.
void Update::effectNode(Node& parent, std::string_view type, const model::EffectSlot& to, const model::EffectSlot& from,
                        const std::string& where, bool extension)
{
    auto* node = find(&parent, type);
    if (node == nullptr || (! extension && ! ownEffect(string(node, "effectType")) && ! has(node, "sp16Params")))
        return;
    const auto* option = property(node, "bType1");
    const bool options = laterReaders || option == nullptr || option->t != Var::T::String;
    const auto busStock = type == "Sp16BusFx" && ! string(&parent, "effectType").empty() && string(&parent, "effectType") != "Off" &&
                          string(&parent, "effectType") != "FxType_Off";
    group(sameEffect(to, from, options) && ! busStock, "effect", where + " › " + std::string(type), [&] {
        if (busStock || (! extension && ! ownEffect(effectName(to.type)) && ! ownEffect(string(node, "effectType"))))
            return false;
        return writeEffect(*node, to) || (to.type != model::EffectType::Off && noPlace("effect", where + " › " + std::string(type)));
    }, [&] {
        if (extension)
            return eraseChild(parent, type);
        erase(*node, "sp16Params");
        if (ownEffect(string(node, "effectType")))
            set(*node, "effectType", Var::ofString("Off"));
    });
}

void Update::controls(Node* page, const std::array<model::MidiControl, base::kKnobs>& to, bool toBypass,
                      const std::array<model::MidiControl, base::kKnobs>& from, bool fromBypass, const std::string& where)
{
    if (page == nullptr)
        return;
    group(toBypass == fromBypass, "CC page", where + ".MidiBypassFlg", [&] {
        set(*page, "MidiBypassFlg", Var::ofBool(toBypass));
        return true;
    }, [&] { erase(*page, "MidiBypassFlg"); });
    for (std::size_t i = 0; i < to.size(); ++i)
    {
        const auto n = std::to_string(i + 1);
        const auto &c = to[i], &old = from[i];
        const auto plain = "param" + n, own = "sp16Param" + n;
        const auto unbind = [&] {
            for (const std::string_view key : {"Bind", "Value", "Guide"})
                erase(*page, own + std::string(key));
        };
        const bool same = c.mode == old.mode && c.number == old.number && c.value == old.value && c.active == old.active;
        group(same, "CC control", where + "." + plain, [&] {
            const bool bound = c.mode != model::MidiControlMode::Cc7;
            set(*page, plain + "Active", Var::ofBool(c.active));
            if (! bound)
            {
                set(*page, plain + "CcNo", c.number);
                set(*page, plain + "Value", c.value);
            }
            if (c.mode == old.mode && c.number == old.number && ! string(page, own + "Bind").empty())
                set(*page, own + "Value", c.value); // the same control: its own range and name stay
            else
                unbind();
            if (bound && string(page, own + "Bind").empty())
            {
                const bool nrpn = c.mode == model::MidiControlMode::Nrpn;
                const int high = nrpn ? c.number / 128 : c.number, low = nrpn ? c.number % 128 : c.number + 32;
                set(*page, own + "Bind", Var::ofString(std::to_string(static_cast<int>(c.mode) + 1) + "," + std::to_string(high) +
                                                       "," + std::to_string(low) + ",0,16383,0,0"));
                set(*page, own + "Value", c.value);
            }
            return true;
        }, [&] {
            unbind();
            set(*page, plain + "Active", Var::ofBool(false));
        });
    }
}

void Update::track(Node& node, const model::Track& to, const model::Track& from, const std::string& where)
{
    effectNode(node, "InsertFx0", to.insertFx[0], from.insertFx[0], where, false);
    effectNode(node, "InsertFx1", to.insertFx[1], from.insertFx[1], where, false);
    effectNode(node, "InsertFx2", to.insertFx[2], from.insertFx[2], where, true);
    if (auto* send = find(&node, "SendData"); has(send, "sp16SendMode"))
        group(to.send.postFader == from.send.postFader, "send mode", where + " › SendData.sp16SendMode", [&] {
            set(*send, "sp16SendMode", Var::ofString(to.send.postFader ? "POST" : "PRE"));
            return true;
        }, [&] { erase(*send, "sp16SendMode"); });
    if (auto* lfo = find(&node, "LfoData"))
    {
        const auto at = where + " › LfoData";
        const auto ints = [&](std::string_view what, bool same, std::vector<std::pair<std::string, int>> values, bool fits = true) {
            group(same, what, at + "." + values.front().first, [&] {
                if (fits)
                    for (const auto& [key, value] : values)
                        set(*lfo, key, value);
                return fits || noPlace(what, at + "." + values.front().first);
            }, [&] {
                for (const auto& [key, value] : values)
                    erase(*lfo, key);
            });
        };
        if (has(lfo, "ampDecay") || has(lfo, "ampSustain"))
            ints("amp decay", to.ampEnv.decay == from.ampEnv.decay && to.ampEnv.sustain == from.ampEnv.sustain,
                 {{"ampDecay", to.ampEnv.decay}, {"ampSustain", to.ampEnv.sustain}});
        if (integer(lfo, "atDestination") != 0)
        {
            const bool midi = to.type == model::TrackType::Midi || to.type == model::TrackType::As1;
            const bool on = midi ? to.midi.padAftertouchMode != 0 : to.lfo.useAftertouchMappings;
            const bool same = midi ? to.midi.padAftertouchMode == from.midi.padAftertouchMode
                                   : to.type != model::TrackType::Sample ||
                                         to.lfo.useAftertouchMappings == from.lfo.useAftertouchMappings;
            ints("aftertouch switch", same,
                 {{"atDestination", 1}, {"atDepth", midi && to.midi.padAftertouchMode == 2 ? 1 : 0}}, on);
        }
        const auto stretch = [&](std::string_view flag, model::StretchMode mode, const auto& keys, const auto& values,
                                 const auto& old) {
            if (! has(lfo, flag))
                return;
            const bool on = to.playback.stretch == mode;
            std::vector<std::pair<std::string, int>> out {{std::string(flag), (integer(lfo, flag) & ~1) | (on ? 1 : 0)}};
            for (std::size_t k = 0; k < keys.size(); ++k)
                out.emplace_back(std::string(keys[k]), values[k]);
            ints("time stretch", on == (from.playback.stretch == mode) && values == old, std::move(out));
        };
        stretch("grainOn", model::StretchMode::Grain, kGrainNames, to.playback.grain, from.playback.grain);
        stretch("waveOn", model::StretchMode::Wave, kWaveNames, to.playback.wave, from.playback.wave);
        if (has(lfo, "destination2"))
        {
            const int id = destinationId(to.lfo.destination2, to);
            ints("second LFO destination", to.lfo.destination2 == from.lfo.destination2 && to.lfo.depth2 == from.lfo.depth2,
                 {{"destination2", id}, {"depth2", to.lfo.depth2}}, id != 0 || to.lfo.destination2.empty());
        }
        if (has(lfo, "envDestination"))
        {
            const int id = destinationId(to.lfo.envelopeDestination, to);
            ints("envelope destination",
                 to.lfo.envelopeDestination == from.lfo.envelopeDestination && to.lfo.envelopeDepth == from.lfo.envelopeDepth &&
                     to.lfo.envelopeDecay == from.lfo.envelopeDecay,
                 {{"envDestination", id}, {"envDepth", to.lfo.envelopeDepth}, {"envDecay", to.lfo.envelopeDecay}},
                 id != 0 || to.lfo.envelopeDestination.empty());
        }
    }
    auto *scale = find(&node, "ScaleSetting"), *midiScale = find(&node, "ScaleSettingMidi");
    if (has(scale, "keyFollow"))
        group(to.masterKeyFollow == from.masterKeyFollow, "key follow", where + " › ScaleSetting.keyFollow", [&] {
            if (to.masterKeyFollow == 0)
                return false;
            set(*scale, "keyFollow", to.masterKeyFollow == 1 ? 1 : 0);
            return true;
        }, [&] { erase(*scale, "keyFollow"); });
    if (integer(midiScale, "sp16DrumOn") != 0 || integer(scale, "sp16DrumOn") != 0)
    {
        const bool on = to.midiScale.type == model::scales::kDrumMap;
        const bool same = on == (from.midiScale.type == model::scales::kDrumMap) &&
                          (! on || to.midiScale.drumNotes == from.midiScale.drumNotes);
        group(same, "drum map", where + " › ScaleSettingMidi.sp16DrumMap", [&] {
            if (! on)
                return false;
            std::string notes;
            for (const auto note : to.midiScale.drumNotes)
                notes += (notes.empty() ? "" : " ") + (note == model::scales::kDrumOff ? std::string("-1") : std::to_string(note));
            set(midiScale != nullptr && has(midiScale, "sp16DrumMap") ? *midiScale : scale != nullptr && has(scale, "sp16DrumMap")
                                                                           ? *scale : (midiScale != nullptr ? *midiScale : *scale),
                "sp16DrumMap", Var::ofString(notes));
            return true;
        }, [&] {
            for (auto* n : {scale, midiScale})
                if (n != nullptr)
                    erase(*n, "sp16DrumOn");
        });
    }
    if (auto* mix = find(&node, "Sp16MidiMix"))
        for (std::size_t i = 0; i < kMixValues.size(); ++i)
        {
            group(to.midi.mixValue[i] == from.midi.mixValue[i], "MIDI mixer value", where + " › Sp16MidiMix." + std::string(kMixValues[i]), [&] {
                set(*mix, kMixValues[i], to.midi.mixValue[i] - (i == 1 ? 64 : 0)); // PAN is −64 to 63 there
                return true;
            }, [&] { erase(*mix, kMixValues[i]); });
            group(to.midi.mixCc[i] == from.midi.mixCc[i], "MIDI mixer CC", where + " › Sp16MidiMix." + std::string(kMixNumbers[i]), [&] {
                set(*mix, kMixNumbers[i], to.midi.mixCc[i]);
                return true;
            }, [&] { erase(*mix, kMixNumbers[i]); });
        }
    auto* midi = find(&node, "MidiTrackData");
    controls(find(midi, "Sp16MidiCc3Data"), to.midi.cc3, to.midi.cc3Bypass, from.midi.cc3, from.midi.cc3Bypass,
             where + " › Sp16MidiCc3Data");
    controls(find(midi, "Sp16MidiCc4Data"), to.midi.cc4, to.midi.cc4Bypass, from.midi.cc4, from.midi.cc4Bypass,
             where + " › Sp16MidiCc4Data");
    if (auto* chain = find(&node, "Sp16MidiFx"))
    {
        for (int s = 0; s < model::kMidiFxSlots; ++s)
        {
            const auto &is = to.midiFx[static_cast<std::size_t>(s)], &was = from.midiFx[static_cast<std::size_t>(s)];
            const auto drop = [&] {
                std::erase_if(chain->children, [&](const Node& c) { return c.type == "Slot" && integer(&c, "index", -1) == s; });
            };
            group(is.type == was.type && is.values == was.values && is.bypass == was.bypass, "MIDI FX", where + " › Sp16MidiFx", [&] {
                const auto* d = is.type == 0 ? nullptr : params::midifx::def(static_cast<params::midifx::Type>(is.type));
                if (d == nullptr || d->type > params::midifx::Type::Chance || d->treeName.empty())
                    return false;
                drop();
                Node slot {"Slot", {{"index", Var::ofInt(s)}, {"type", Var::ofString(std::string(d->treeName))}}, {}};
                for (int k = 0; k < d->count; ++k)
                    slot.props.emplace_back("p" + std::to_string(k), Var::ofInt(is.values[static_cast<std::size_t>(k)]));
                if (is.bypass)
                    slot.props.emplace_back("bBypass", Var::ofInt(1));
                chain->children.push_back(std::move(slot));
                return true;
            }, drop);
        }
        if (chain->children.empty())
            eraseChild(node, "Sp16MidiFx");
    }
}

void Update::pattern(Node& node, std::string_view scene, const model::Scene& toScene, const model::Scene& fromScene, int index,
                     const std::string& where)
{
    const auto &to = toScene.patterns[static_cast<std::size_t>(index)], &from = fromScene.patterns[static_cast<std::size_t>(index)];
    if (has(&node, "sp16appLength") || has(&node, "sp16appStart") || has(&node, "sp16appRate") || has(&node, "sp16appReset"))
        group(sameLoops(to.loops, from.loops), "track loops", where + " › sp16appLength", [&] {
            writeLoops(node, to.loops);
            return true;
        }, [&] { writeLoops(node, {}); });
    if (has(&node, "sp16xFollow"))
        group(to.follow == from.follow, "follow action", where + " › sp16xFollow", [&] {
            writeRule(node, to.follow);
            return true;
        }, [&] { erase(node, "sp16xFollow"); });
    if (has(&node, "sp16xFollowTracks"))
        group(to.trackFollow == from.trackFollow, "track follow actions", where + " › sp16xFollowTracks", [&] {
            writeTrackRules(node, to);
            return true;
        }, [&] { erase(node, "sp16xFollowTracks"); });
    const auto updateTrackMask = [&](const char* key, const auto& after, const auto& before) {
        if (!has(&node, key))
            return;
        group(after == before, "pattern mute/solo", where + " › " + key, [&] {
            int bits = 0x10000;
            for (std::size_t j = 0; j < after.size(); ++j)
                if (after[j])
                    bits |= 1 << j;
            set(node, key, bits);
            return true;
        }, [&] { erase(node, key); });
    };
    updateTrackMask("sp16appMutes", to.trackMutes, from.trackMutes);
    updateTrackMask("sp16appSolos", to.trackSolos, from.trackSolos);
    if (has(&node, "sp16appMfxOff"))
        group(to.midiFxOff == from.midiFxOff, "MIDI FX OFF", where + " › sp16appMfxOff", [&] {
            int mask = 0;
            for (std::size_t t = 0; t < to.midiFxOff.size(); ++t)
                mask |= to.midiFxOff[t] ? 1 << t : 0;
            if (mask != 0)
                set(node, "sp16appMfxOff", mask);
            return mask != 0;
        }, [&] { erase(node, "sp16appMfxOff"); });
    if (has(&node, "sp16appLockModes"))
        group(lockEnds(to) == lockEnds(from), "lock end modes", where + " › sp16appLockModes", [&] {
            writeLockEnds(node, toScene, to);
            return true;
        }, [&] { erase(node, "sp16appLockModes"); }, true);
    const auto* motion = property(&node, "sp16appMotion");
    if (const auto kept = motion != nullptr && motion->t == Var::T::Binary ? otherLanes(motion->bin) : std::nullopt)
        group(sameMotion(toScene, fromScene, index), "recorded motion", where + " › sp16appMotion", [&] {
            writeMotion(node, toScene, index, *kept);
            return true;
        }, [&] { erase(node, "sp16appMotion"); }, true);
    if (! laterReaders)
        return;
    if (has(&node, "sp16appPatternLength")) // EMBER16 has it only where the stock length is 64
        group(to.length >= kStepCount && to.length == std::max(from.length, kStepCount), "pattern length",
              where + " › sp16appPatternLength", [&] {
            if (to.length <= kStepCount)
                return false;
            set(node, "sp16appPatternLength", to.length);
            return true;
        }, [&] { erase(node, "sp16appPatternLength"); });
    const auto* steps = property(&node, "sp16appSteps");
    if (const auto before = steps != nullptr ? laterStepsRaw(*steps) : std::nullopt)
        group(sameLaterSteps(to, from), "steps after 64", where + " › sp16appSteps", [&] {
            if (! later)
                if (auto made = laterStepsTree(now); made)
                    later = std::move(made.value());
            const auto* there = child(child(later ? &*later : nullptr, scene), node.type);
            auto blob = laterStepsBlob(there, *before);
            if (blob)
                set(node, "sp16appSteps", Var::ofBinary(std::move(*blob)));
            return blob.has_value();
        }, [&] { erase(node, "sp16appSteps"); }, true);
}
} // namespace

bool writeTristanRoutes(Node& tree, const model::Project& project, int sourceScene)
{
    bool routed = false;
    for (auto& scene : tree.children)
    {
        if (!indexed(scene, "SceneData", base::kScenes))
            continue;
        const int s = sourceScene < 0 ? *splitSuffix(scene.type).second : sourceScene;
        if (s >= base::kScenes || (sourceScene >= 0 && scene.type != "SceneData0"))
            continue;
        const auto& tracks = project.scenes[static_cast<unsigned>(s)].tracks;
        for (auto& node : scene.children)
        {
            if (!indexed(node, "TrackData", base::kTracks))
                continue;
            const auto t = static_cast<unsigned>(*splitSuffix(node.type).second);
            const auto& track = tracks[t];
            const auto& m = track.midi;
            const int thru = m.pluginThru < 0 ? project.midi.output.pluginThru[t] : m.pluginThru;
            // A legacy project may still have the original, more precise route in its foreign tree.
            if (m.pluginThru >= 0 || (track.type == model::TrackType::Plugin && thru && !has(&node, "sp16xPluginThru")))
            {
                if (thru > 0 && thru <= base::kTracks + base::kMidiChannels)
                    set(node, "sp16xPluginThru", Var::ofString(thru <= base::kTracks ?
                        "T" + std::to_string(thru) : "M" + std::to_string(thru - base::kTracks)));
                else if (has(&node, "sp16xPluginThru"))
                    set(node, "sp16xPluginThru", Var::ofString(""));
            }
            if (const int dest = base::partTrack(m.notesTo))
                set(node, "sp16xNoteRoute", Var::ofString("T" + std::to_string(dest) +
                    "C" + std::to_string(base::partChannel(m.notesTo))));
            else if (!m.notesTo && has(&node, "sp16xNoteRoute"))
                set(node, "sp16xNoteRoute", Var::ofString(""));
            routed |= (model::isExternalMidi(track.type) && m.notesTo) ||
                      (track.type == model::TrackType::Plugin && (thru || m.captureTo > 0));
        }
    }
    return routed;
}

Result<void> updateTristanExtras(Node& tree, const model::Project& project, MigrationReport& report)
{
    // Earlier importers did not read all of these settings: what they left out would look like an edit.
    writeTristanRoutes(tree, project);
    if (! holdsTristanSettings(tree) || project.origin.format != "sp16-prj" ||
        project.origin.importer < kStockCompressorOptionsImporterVersion)
        return {};
    for (const bool write : {true, false})
    {
        auto read = importTree(tree);
        if (! read)
            return read.error();
        restoreTristanInline(tree, *read->project);
        Update update {tree, project, *read->project, write, project.origin.importer >= kEmberSequenceImporterVersion, report};
        update.project();
        if (update.changed == 0)
            break;
    }
    return {};
}
} // namespace services::interop::sp16
