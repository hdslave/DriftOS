#include "services/universal/sp16app/TristanSidecar.h"
#include "services/universal/sp16app/TristanFields.h"

#include "base/Limits.h"
#include "model/FollowRule.h"
#include "model/LockEnds.h"
#include "model/AftertouchLaw.h"
#include "model/Scales.h"
#include "base/NoteRouting.h"
#include "params/MidiFx.h"
#include "params/Params.h"
#include "services/interop/sp16/Importer.h"
#include "services/interop/sp16/StepMatrix.h"
#include "services/interop/sp16/StockNames.h"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace services::interop::sp16
{
namespace tristan
{
const Node* child(const Node* n, std::string_view name)
{
    if (n == nullptr)
        return nullptr;
    const auto it = std::find_if(n->children.begin(), n->children.end(), [&](const Node& c) { return c.type == name; });
    return it == n->children.end() ? nullptr : &*it;
}

const Var* property(const Node* node, std::string_view key) { return node == nullptr ? nullptr : node->prop(key); }

std::string_view string(const Node* node, std::string_view key)
{
    const auto* v = property(node, key);
    return v != nullptr && v->t == Var::T::String ? std::string_view(v->s) : std::string_view {};
}

int integer(const Node* node, std::string_view key, int fallback)
{
    const auto* v = property(node, key);
    if (v == nullptr)
        return fallback;
    if (v->isBool())
        return v->t == Var::T::True ? 1 : 0;
    if (! v->isNumber() || ! std::isfinite(v->number()) || v->number() < -32768 || v->number() > 32767)
        return fallback;
    return static_cast<int>(v->number());
}

bool indexed(const Node& node, std::string_view type, int limit)
{
    const auto [name, index] = splitSuffix(node.type);
    return name == type && index && *index >= 0 && *index < limit;
}
} // namespace tristan

namespace
{
using tristan::child;
using tristan::indexed;
using tristan::integer;
using tristan::ownEffect;
using tristan::property;
using tristan::string;
using ExtrasMask = std::set<std::pair<std::string, std::string>>;
using Hashes = std::map<std::string, std::uint64_t>;

std::string pathOf(std::string_view parent, std::string_view name)
{
    return parent.empty() ? std::string(name) : std::string(parent) + "/" + std::string(name);
}

struct Fingerprint
{
    // The initial value and multiplier are fixed by the version 1 wire format.
    std::uint64_t value = 1469598103934665603ull;
    void byte(unsigned char b) { value = (value ^ b) * 1099511628211ull; }
    void text(std::string_view s)
    {
        for (char b : s)
            byte(static_cast<unsigned char>(b));
        byte(0);
    }
    void encoded(const Var& v)
    {
        for (auto b : encodeVar(v))
            byte(std::to_integer<unsigned char>(b));
    }
};

bool positionProperty(std::string_view key)
{
    return key == "projectFilePath" || key == "sceneIndex" || key == "patternIndex";
}

void hashUnit(const Node& n, std::string_view path, const ExtrasMask& mask, Fingerprint& h, Hashes& units)
{
    h.text(n.type);
    for (const auto& [name, value] : n.props)
    {
        if ((path.empty() && positionProperty(name)) || mask.contains({std::string(path), name}))
            continue;
        h.text(name);
        h.encoded(value);
    }
    for (const auto& c : n.children)
    {
        const auto next = pathOf(path, c.type);
        if (mask.contains({next, {}}))
            continue;
        const bool separate = (path.empty() && (indexed(c, "SceneData", base::kScenes) ||
                                                splitSuffix(c.type).first == "ArrangementData")) ||
                              (path.find('/') == std::string_view::npos && path.starts_with("SceneData") &&
                               (indexed(c, "TrackData", base::kTracks) || indexed(c, "PatternData", base::kPatterns)));
        if (separate)
        {
            Fingerprint unit;
            hashUnit(c, next, mask, unit, units);
            units.emplace(next, unit.value);
        }
        else
            hashUnit(c, next, mask, h, units);
    }
}

std::string unitOf(std::string_view path)
{
    if (path.starts_with("ArrangementData"))
        return std::string(path.substr(0, path.find('/')));
    if (! path.starts_with("SceneData"))
        return {};
    const auto sceneEnd = path.find('/');
    if (sceneEnd == std::string_view::npos)
        return std::string(path);
    const auto leaf = path.substr(sceneEnd + 1);
    return std::string(path.substr(0, leaf.starts_with("TrackData") || leaf.starts_with("PatternData")
                                         ? path.find('/', sceneEnd + 1) : sceneEnd));
}

Node* target(Node& tree, std::string_view path)
{
    Node* n = &tree;
    while (! path.empty())
    {
        const auto sep = path.find('/');
        const auto key = path.substr(0, sep);
        const auto at = std::find_if(n->children.begin(), n->children.end(), [&](const Node& c) { return c.type == key; });
        if (at == n->children.end())
            return nullptr;
        n = &*at;
        if (sep == std::string_view::npos)
            break;
        path.remove_prefix(sep + 1);
    }
    return n;
}

bool significant(const Node* n, std::string_view path, const model::Project& project)
{
    if (n == nullptr)
        return false;
    if (! string(child(n, "PlaybackData"), "audioSourceUrl").empty())
        return true;
    const auto slash = path.find('/');
    if (slash == std::string_view::npos || ! indexed(*n, "PatternData", base::kPatterns))
        return false;
    const auto [prefix, scene] = splitSuffix(path.substr(0, slash));
    if (prefix != "SceneData" || ! scene || *scene < 0 || *scene >= base::kScenes)
        return false;
    const auto pattern = *splitSuffix(n->type).second;
    const auto& p = project.scenes[static_cast<std::size_t>(*scene)].patterns[static_cast<std::size_t>(pattern)];
    return ! p.locks.empty() || std::any_of(p.cells.begin(), p.cells.end(), [](const auto& track) {
        return std::any_of(track.begin(), track.end(), [](const auto& step) { return ! step.empty(); });
    });
}

int camelot(std::string_view text)
{
    if (text.size() < 2 || text.size() > 3 || (text.back() != 'A' && text.back() != 'B'))
        return 0;
    int n = 0;
    const auto end = text.data() + text.size() - 1;
    const auto r = std::from_chars(text.data(), end, n);
    return r.ec == std::errc{} && r.ptr == end && n >= 1 && n <= 12 ? 2 * n - (text.back() == 'A' ? 1 : 0) : 0;
}

template <typename Array> void fxValues(const Var* value, Array& slots)
{
    if (value == nullptr || value->t != Var::T::Array)
        return;
    for (std::size_t k = 0; k < std::min(value->a.size(), slots.size()); ++k)
    {
        const auto& v = value->a[k];
        const auto* n = v.t == Var::T::Array && v.a.size() == 2 ? &v.a[1] : &v;
        if (n->isNumber() && std::isfinite(n->number()))
            slots[k] = std::clamp(n->number(), 0.0, 1.0);
    }
}

// Send/Master's own node, FX1/FX2, FX3, and SP-16 APP's Sp16BusFx (an insert effect on a bus).
enum class Unit { Bus, Insert, Extension, BusInsert };

// An effectType without the prefix a tree may spell it with (the stock importer accepts the same two).
std::string_view bareType(std::string_view name) noexcept
{
    for (const std::string_view prefix : {"FxType_", "EffectType_"})
        if (name.starts_with(prefix))
            return name.substr(prefix.size());
    return name;
}

// The effects as SP-16 APP names them, and those of them that stock firmware has no name for.
constexpr std::pair<std::string_view, model::EffectType> kEffectNames[] {
    {"Chorus", model::EffectType::Chorus}, {"Flanger", model::EffectType::Flanger}, {"Phaser", model::EffectType::Phaser},
    {"ParametricEq", model::EffectType::ParametricEq2}, {"MultiModeFilter", model::EffectType::MultiModeFilter},
    {"Delay", model::EffectType::InsertDelay}, {"Reverb", model::EffectType::Reverb}, {"LoFi", model::EffectType::LoFi},
    {"Distortion", model::EffectType::Distortion}, {"Compressor", model::EffectType::Compressor},
    {"Ducker", model::EffectType::Ducker}, {"RingMod", model::EffectType::RingMod}, {"Tremolo", model::EffectType::Tremolo},
    {"AutoPan", model::EffectType::AutoPan}, {"AutoWah", model::EffectType::AutoWah}, {"TapeEcho", model::EffectType::TapeEcho},
    {"Sp16Limiter", model::EffectType::Limiter}, {"Sp16ChannelEq", model::EffectType::ChannelEq},
    {"Sp16ParamEq", model::EffectType::ParametricEqFour}, {"Sp16Transient", model::EffectType::Transient},
    {"InsertDelay", model::EffectType::InsertDelay}, {"2BandEQ", model::EffectType::ParametricEq2} // its insert names (FX3, Sp16BusFx)
};
const auto* effectNamed(std::string_view name) { return std::ranges::find(kEffectNames, name, [](const auto& row) { return row.first; }); }
// An option of an effect: a number, or for the effects stock firmware has the word it saves ("FilterTypeHighPass").
int effectOption(const Node* n, int which, model::EffectType type)
{
    using T = model::EffectType;
    const auto key = which == 1 ? "bType1" : "bType2";
    const auto text = string(n, key);
    if (text.empty())
        return integer(n, key);
    const auto named = [&](const auto& table) {
        const auto* row = std::ranges::find(table, text, [](const auto& entry) { return std::string_view(entry.text); });
        return row == std::end(table) ? 0 : row->value;
    };
    switch (type)
    {
        case T::MultiModeFilter: return which == 1 ? named(names::kMmf1) : named(names::kMmf2);
        case T::LoFi: return which == 1 ? named(names::kLoFi1) : named(names::kLoFi2);
        case T::Compressor: return which == 1 ? named(names::kCompressorKnee) : named(names::kCompressorDetector);
        case T::ParametricEq2: return named(names::kEqBand);
        case T::Ducker:
            if (constexpr std::string_view kSource = "SourceTrack"; which == 1 && text.starts_with(kSource))
            {
                int track = 0;
                const auto digits = text.substr(kSource.size());
                std::from_chars(digits.data(), digits.data() + digits.size(), track);
                return std::clamp(track, 1, base::kTracks) - 1;
            }
            return 0;
        default: return 0;
    }
}

bool effect(const Node* n, model::EffectSlot& slot, Unit unit)
{
    using T = model::EffectType;
    const auto* found = effectNamed(bareType(string(n, "effectType")));
    // A track insert's "Reverb" is the SP-16 APP plate; the Send and Master buses keep REVERB.
    auto type = found == std::end(kEffectNames) ? T::Off : found->second;
    if (type == T::Reverb && unit != Unit::Bus)
        type = T::PlateReverb;
    // FX3 is read on each pass, but a TRANSIENT once: its knobs were moved the first time (still restored).
    const bool again = unit == Unit::Extension && type == T::Transient && slot.type == T::Transient;
    bool changed = found != std::end(kEffectNames) && again;
    const bool fresh = slot.type == T::Off && (unit == Unit::BusInsert || type >= T::RingMod);
    if (found != std::end(kEffectNames) && ! again && (unit == Unit::Extension || fresh))
    {
        slot.type = type;
        slot.bypass = integer(n, "bBypass") != 0;
        slot.sync = integer(n, "bSync") != 0;
        slot.type1 = effectOption(n, 1, type);
        const bool delay = type == T::InsertDelay || type == T::SendDelay; // their second option, KILL INPUT, is ours
        slot.type2 = delay ? 0 : effectOption(n, 2, type);
        fxValues(property(n, "params"), slot.params);
        if (type == T::Transient) // SP-16 APP: knob 5 MIX, knob 6 CLIP (0 / 1); here MIX is knob 6, CLIP the option
        {
            const double clip = slot.params[5];
            slot.params[5] = slot.params[4];
            slot.params[4] = 0.0;
            slot.type1 = clip >= 0.5 ? 1 : 0;
        }
        changed = true;
    }
    if (const auto* extra = property(n, "sp16Params"); extra != nullptr && extra->t == Var::T::Array && slot.type != T::Off)
    {
        if (! slot.shiftParams)
            slot.shiftParams.emplace();
        fxValues(extra, *slot.shiftParams);
        changed = true;
    }
    return changed;
}

// The step locks of a TRANSIENT that came from SP-16 APP: its knob 5 (MIX) is knob 6 here, and its knob 6 (CLIP) is an
// option here, which no lock reaches. Returns the CLIP locks dropped.
int moveTransientLocks(model::Scene& scene, int track, int unit)
{
    const auto mix = model::fxLockSlot(unit, 4), clip = model::fxLockSlot(unit, 5);
    int dropped = 0;
    for (auto& pattern : scene.patterns)
    {
        const auto ours = [&](const model::StepLock& l) { return l.track == track; };
        dropped += static_cast<int>(
            std::erase_if(pattern.locks, [&](const model::StepLock& l) { return ours(l) && l.slot == clip; }));
        for (auto& l : pattern.locks)
            if (ours(l) && l.slot == mix)
                l.slot = clip;
        std::sort(pattern.locks.begin(), pattern.locks.end(), model::StepLock::before);
    }
    return dropped;
}

// A note, once: the .prj.sp16x pass after the inline one finds the same extras again.
void note(MigrationReport* report, Severity s, std::string path, std::string stock, std::string mapped, std::string rule,
          Evidence e = Evidence::Documented)
{
    if (report == nullptr)
        return;
    for (const auto& i : report->items())
        if (i.path == path && i.stockValue == stock && i.rule == rule)
            return;
    report->add(s, std::move(path), std::move(stock), std::move(mapped), std::move(rule), e);
}

// One of EMBER16's own settings that this reader does not use, with the words the screen has for it ("" = not worth a
// message: a label or a place in the app). `key` is what the report calls it.
struct Unread
{
    std::string_view key, shown;
};

// The names EMBER16 gives its own settings, apart from the few that look like stock ones (ownSetting).
bool ownName(std::string_view name) { return name.starts_with("sp16") || name.starts_with("Sp16"); }

std::optional<Unread> unread(std::string_view name)
{
    static constexpr std::string_view kRead[] = {
        "sp16BusFx", "Sp16BusFx", "sp16Params", "sp16SendMode", "sp16DrumOn", "sp16DrumMap", "sp16DrumGuide", "Sp16MidiMix",
        "Sp16MidiFx", "Sp16MidiCc3Data", "Sp16MidiCc4Data", "sp16appLength", "sp16appStart", "sp16appRate", "sp16appReset",
        "sp16appXyOut", "sp16xPluginThru", "sp16xNoteRoute", "sp16appMutes", "sp16appSolos", "sp16appMfxOff", "sp16appLockModes", "sp16appMotion", "sp16xFollow", "sp16xFollowTracks", "sp16appPatternLength",
        "sp16appSteps", "sp16xPlugin", "sp16xPluginFile", "sp16xPluginName", "sp16xPluginState", "sp16xPluginBypass"};
    if (! ownName(name) || std::ranges::find(kRead, name) != std::end(kRead))
        return std::nullopt;
    static constexpr Unread kUnread[] = {
        {"sp16appEuclid", "Euclid"},
        {"sp16appGen", "generated steps"},      {"sp16appSeed", "generated steps"},  {"sp16appRhythm", "own rhythms"},
        {"sp16appMixLocks", "MIDI mixer locks"}, {"sp16appMod", "MOD matrix"},       {"sp16appXyRoute", "XY pad routes"},
        {"sp16appChords", "chords"},            {"sp16appPadChords", "chords"},      {"sp16Target", "strip targets"},
        {"sp16Guide", {}},                      {"sp16xImportFollow", {}},           {"sp16xSceneIndex", {}},
        {"sp16xPatternIndex", {}},              {"sp16xBanks", "song parts in banks B–D"}};
    if (const auto* u = std::ranges::find(kUnread, name, &Unread::key); u != std::end(kUnread))
        return *u;
    // Names with a number, and those that belong together.
    static constexpr Unread kGroups[] = {{"Sp16xSceneData", "scenes in banks B–D"}, {"Sp16xPatternData", "patterns in banks B–D"},
                                         {"sp16xPluginFx", "plug-in effects"}};
    for (const auto& u : kGroups)
        if (name.starts_with(u.key))
            return u;
    if (name.starts_with("sp16Param")) // CC3 and CC4: the binding and its value are read, the synth's own name is not
        return name.ends_with("Guide") ? std::optional(Unread {"sp16ParamGuide", {}}) : std::nullopt;
    return Unread {name, "other settings"};
}

bool blank(const Var& v)
{
    return v.t == Var::T::Void || v.t == Var::T::Undefined || (v.t == Var::T::String && v.s.empty()) ||
           (v.t == Var::T::Binary && v.bin.empty()) || (v.t == Var::T::Array && v.a.empty());
}

// Whether a scene or pattern of a further bank has a step or a sample. EMBER16 also keeps the empty ones it opened.
bool used(const Node& node)
{
    if (const auto* steps = node.prop("Steps"); steps != nullptr && steps->t == Var::T::Binary && steps->bin != emptySteps())
        if (const auto records = readSteps(steps->bin, kStepLayouts[2].version);
            records && std::ranges::any_of(records.value(), [](const auto& r) { return r.programmed() || r.hasLocks(); }))
            return true;
    return ! string(&node, "audioSourceUrl").empty() || ! string(&node, "sp16xPlugin").empty() ||
           std::ranges::any_of(node.children, used);
}

// Patterns of up to 256 steps: PatternData's sp16appPatternLength is the length where the stock one says 64, and
// sp16appSteps holds the steps after 64 of the 16 tracks, one track after another, in records like the stock matrix's (zlib).
// Here a pattern ends at kStepsPerPattern. Returns the records of its steps 65 to 128 in the stock matrix's order, or nothing.
struct LaterSteps
{
    std::vector<StepRecord> records;
    bool cut = false; // something follows step 128
};

std::optional<LaterSteps> laterSteps(const Node& pattern)
{
    constexpr std::size_t kPerStep = kTrackCount * kRecordBytes, kMost = 192; // lint-ok: 256 steps less the stock 64
    const auto* v = property(&pattern, "sp16appSteps");
    if (v == nullptr || v->t != Var::T::Binary || v->bin.empty())
        return std::nullopt;
    const auto raw = inflateZlib(v->bin, kMost * kPerStep);
    if (! raw || raw->empty() || raw->size() % kPerStep != 0)
        return std::nullopt;
    const auto steps = raw->size() / kPerStep;
    LaterSteps out;
    out.records.assign(static_cast<std::size_t>(kStepCount) * kTrackCount, StepRecord::emptyRecord());
    static_assert(base::kStepsPerPattern == 2 * kStepCount);
    for (int track = 0; track < kTrackCount; ++track)
        for (std::size_t step = 0; step < steps; ++step)
        {
            const auto at = (static_cast<std::size_t>(track) * steps + step) * kRecordBytes;
            auto record = decodeRecord(std::span(raw.value()).subspan(at).first<kRecordBytes>());
            const bool on = record.trigger >= 0 && record.trigger < kTrackCount;
            if (! on && ! record.hasLocks())
                continue;
            if (step >= static_cast<std::size_t>(kStepCount))
            {
                out.cut = true;
                continue;
            }
            record.trigger = on ? track : kEmptyTrigger;
            record.value2 = on ? static_cast<int>(step) : kEmptyValue2;
            checkValidity(record);
            out.records[recordIndex(static_cast<int>(step), track)] = record;
        }
    return out;
}

// It is longer than a pattern can be here.
bool cutAtLimit(const Node& pattern)
{
    if (integer(&pattern, "Length") == kStepCount && integer(&pattern, "sp16appPatternLength") > base::kStepsPerPattern)
        return true;
    const auto later = laterSteps(pattern);
    return later && later->cut;
}

// Report every setting of EMBER16 that this reader leaves out, once for the whole project: the same key can be on many
// patterns and again in the sidecar.
void noteUnsupported(const Node& root, const model::Project& project, MigrationReport& report)
{
    std::map<std::string_view, std::pair<Unread, int>> found; // how many
    bool ember = false;
    const auto check = [&](std::string_view key, const bool empty) {
        ember = ember || key.starts_with("sp16app") || key.starts_with("sp16x");
        if (const auto u = unread(key); u && ! empty)
            ++found.try_emplace(u->key, *u, 0).first->second.second;
    };
    int cut = 0;
    const auto visit = [&](const auto& self, const Node& node) -> void {
        // A 14-bit CC or NRPN on the stock CC1 and CC2 pages: only their plain CC is read.
        if (node.type == "MidiCc1Data" || node.type == "MidiCc2Data")
            for (int k = 1; k <= base::kKnobs; ++k)
                if (const auto bind = string(&node, "sp16Param" + std::to_string(k) + "Bind"); ! bind.empty() && bind[0] != '1')
                    ++found.try_emplace("sp16ParamBind", Unread {"sp16ParamBind", "synth controls on CC1 and CC2"}, 0)
                          .first->second.second;
        if (indexed(node, "PatternData", base::kPatterns) && cutAtLimit(node))
            ++cut;
        const bool bank = node.type.starts_with("Sp16xSceneData") || node.type.starts_with("Sp16xPatternData");
        check(node.type, bank && ! used(node));
        for (const auto& [name, value] : node.props)
            check(name, blank(value));
        for (const auto& c : node.children)
            if (! bank) // one line for the bank, not for all that is in it
                self(self, c);
    };
    visit(visit, root);
    for (const auto& [key, entry] : found)
    {
        const auto& [what, count] = entry;
        note(&report, what.shown.empty() ? Severity::Info : Severity::Lost, "EMBER16", std::string(key),
             what.shown.empty() ? "not used here" : "not available here",
             what.shown.empty() ? "kept in the source" : "kept in the source, not applied to playback");
        if (! what.shown.empty())
            report.unused(std::string(what.shown));
    }
    if (cut > 0)
    {
        note(&report, Severity::Lost, "EMBER16", "sp16appSteps", std::to_string(cut) + " patterns end at step 128",
             "a pattern has up to " + std::to_string(base::kStepsPerPattern) + " steps here");
        report.unused("pattern bars 9–16");
    }
    if (! ember)
        return;
    // Word 25 (slot 22 after the three record headers) is also a stock lock. Its presence alone cannot
    // identify an EMBER16 probability. Keep the stock reading and flag the ambiguity once.
    for (const auto& scene : project.scenes)
        for (const auto& pattern : scene.patterns)
            for (const auto& lock : pattern.locks)
                if (lock.slot == model::LockSlot::Slice || lock.slot == model::LockSlot::Cc2P6)
                {
                    note(&report, Severity::Info, "EMBER16", "step word 25", "stock SLICE or CC2 P6",
                         "this word can also mean EMBER16 probability, which DriftOS cannot identify reliably",
                         Evidence::Assumed);
                    return;
                }
}

// SP-16 APP clips TRANSIENT's output after its MIX; here CLIP is inside the effect, before the slot's MIX. They differ
// only with CLIP on and MIX below 100 %, on the knob or (an insert's) in a step lock.
void noteTransientClip(MigrationReport* report, const model::EffectSlot& slot, const std::string& where,
                       const model::Scene* scene = nullptr, int track = -1, int unit = -1)
{
    constexpr std::size_t kMix = 5;
    if (slot.type != model::EffectType::Transient || slot.type1 == 0)
        return;
    bool below = slot.params[kMix] < 1.0;
    if (scene != nullptr)
        for (const auto& pattern : scene->patterns)
            for (const auto& l : pattern.locks)
                below |= l.track == track && l.slot == model::fxLockSlot(unit, static_cast<int>(kMix)) && l.value < 1.0;
    if (below)
        note(report, Severity::Approx, where + " › TRANSIENT", "CLIP after MIX", "CLIP before MIX",
             "EMBER16 soft-clips the mixed signal before output. DriftOS clips before the slot's MIX.");
}

std::string modulationTarget(int id)
{
    switch (id)
    {
        case 10: return "playback.pitch";
        case 20: return "env.velocity";
        case 21: return "env.attack";
        case 22: return "env.hold";
        case 23: return "env.release";
        case 30: return "track.volume";
        case 31: return "track.pan";
        case 32: return "send.amount";
        case 35: return "env.decay";
        case 36: return "env.sustain";
        case 37: return "playback.grain.jitter"; // 37–42: SP-16 APP's GRAIN knobs, knob order
        case 38: return "playback.grain.speed";
        case 39: return "playback.grain.size";
        case 40: return "playback.grain.density";
        case 41: return "playback.grain.spray";
        case 42: return "playback.grain.spread";
        case 43: return "playback.wave.position"; // 43–48: SP-16 APP's WAVE knobs (45, FRAME SIZE, is never a target)
        case 44: return "playback.wave.scan";
        case 46: return "playback.wave.morph";
        case 47: return "playback.wave.detune";
        case 48: return "playback.wave.tone";
        default: break;
    }
    const auto slot = id / 100;
    if (const auto t = lfoTarget(slot == 3 ? id - 100 : id); t && t->effect != model::EffectType::Off)
    {
        std::string name = t->key;
        if (slot == 3 && name.starts_with("fx2."))
            name[2] = '3';
        return name;
    }
    return {};
}

// A destination of SP-16 APP's track LFO (DEST 2) or envelope, with the effect whose knob it is (Off for the others):
// SP-16 APP moves a knob only while its slot holds that effect. Besides the stock ids (modulationTarget), its own
// offsets 56–94 of FX1–FX3 for the effects it added, and 400 + 36 · (uid − 1) + 12 · slot + k for its one-file
// effects (CHANNEL EQ 1, PARAM EQ 2, TRANSIENT 3; k 6–11 are SHIFT knobs, which no destination reaches here).
struct ModTarget
{
    std::string key;
    model::EffectType effect = model::EffectType::Off;
};

std::optional<ModTarget> lfoDestination(int id)
{
    using T = model::EffectType;
    const auto key = [](int slot, int knob) { return "fx" + std::to_string(slot + 1) + ".p" + std::to_string(knob + 1); };
    if (id >= 100 && id < 400 && id % 100 >= 56)
    {
        struct Row
        {
            int first;
            T type;
            std::array<int, base::kKnobs> knob;
        };
        static constexpr Row kRows[] = {
            {56, T::PlateReverb, {0, 1, 2, 3, 4, 5}}, {62, T::TapeEcho, {0, 1, 2, 3, 4, 5}},
            {68, T::RingMod, {0, 1, 2, 5, -1, -1}},   {74, T::Tremolo, {0, 1, 2, 3, -1, -1}},
            {80, T::AutoPan, {0, 1, 2, -1, -1, -1}},  {86, T::AutoWah, {0, 1, 2, 3, 5, -1}},
            {92, T::Limiter, {0, 1, 2, -1, -1, -1}}};
        const int slot = id / 100 - 1, off = id % 100;
        for (const auto& r : kRows)
            if (off >= r.first && off < r.first + base::kKnobs && r.knob[static_cast<std::size_t>(off - r.first)] >= 0)
                return ModTarget {key(slot, r.knob[static_cast<std::size_t>(off - r.first)]), r.type};
        return std::nullopt;
    }
    if (id >= 400 && id <= 999)
    {
        const int r = id - 400, uid = r / 36 + 1, slot = r % 36 / 12, k = r % 12;
        const T type = uid == 1 ? T::ChannelEq : (uid == 2 ? T::ParametricEqFour : (uid == 3 ? T::Transient : T::Off));
        if (type == T::Off || k >= base::kKnobs || (type == T::Transient && k == 5))
            return std::nullopt; // an effect this app does not have, a SHIFT knob, or TRANSIENT's CLIP (an option here)
        return ModTarget {key(slot, type == T::Transient && k == 4 ? 5 : k), type}; // TRANSIENT's MIX is knob 6 here
    }
    if (const auto stock = modulationTarget(id); ! stock.empty())
    {
        const auto t = lfoTarget(id / 100 == 3 ? id - 100 : id);
        return ModTarget {stock, t ? t->effect : model::EffectType::Off};
    }
    return std::nullopt;
}

bool commaInts(std::string_view value, std::span<int> numbers, char delimiter)
{
    for (int& n : numbers)
    {
        while (value.starts_with(' '))
            value.remove_prefix(1);
        if (value.empty())
            return false;
        const auto r = std::from_chars(value.data(), value.data() + value.size(), n);
        if (r.ec != std::errc{})
            return false;
        value.remove_prefix(static_cast<std::size_t>(r.ptr - value.data()));
        if (value.starts_with(delimiter))
            value.remove_prefix(1);
        else if (&n != &numbers.back())
            return false;
    }
    return value.empty();
}

// `skipped`, when given, counts the lanes that have no place here and those cut at the longest pattern.
int restoreMixMotion(const Node& pattern, model::Scene& scene, int index, int* skipped = nullptr)
{
    const auto* raw = property(&pattern, "sp16appMotion");
    if (raw == nullptr || raw->t != Var::T::Binary)
        return 0;
    const auto& bytes = raw->bin;
    if (bytes.size() < 2 || bytes[0] != std::byte{'M'} || (bytes[1] != std::byte{1} && bytes[1] != std::byte{2}))
    {
        if (skipped)
            ++*skipped;
        return 0;
    }
    constexpr unsigned kSubsteps = 8, kNativeSlots = kSubsteps * base::kStepsPerPattern;
    constexpr std::size_t kMaxLanes = 64; // lint-ok: the v1 format's pattern lane limit
    std::size_t at = 2;
    const auto take = [&](unsigned count) {
        std::uint32_t value = 0;
        for (unsigned i = 0; i < count; ++i)
            value |= std::to_integer<std::uint32_t>(bytes[at++]) << (8 * i);
        return value;
    };
    std::vector<std::pair<unsigned, model::MotionLane>> decoded;
    std::size_t lanes = 0;
    int left = 0;
    while (at < bytes.size())
    {
        if (bytes.size() - at < 7 || ++lanes > kMaxLanes)
            return 0;
        const auto flags = take(1);
        const auto dest = take(4);
        const auto count = take(2);
        const auto track = flags & 0x7fu;
        if (track >= scene.tracks.size())
            return 0;
        model::MotionLane lane;
        lane.pattern = index;
        lane.enabled = (flags & 0x80u) == 0;
        const auto* spec = dest == 10 || dest == 30 || dest == 31 || dest == 32
                               ? params::find(modulationTarget(static_cast<int>(dest))) : nullptr;
        if (spec != nullptr)
            lane.param = spec->key;
        unsigned end = 0;
        bool cut = spec == nullptr && count != 0;
        for (unsigned run = 0; run < count; ++run)
        {
            if (bytes.size() - at < 4)
                return 0;
            const auto start = take(2), length = take(2);
            if (length == 0 || start < end || length > (bytes.size() - at) / 4)
                return 0;
            end = start + length;
            for (auto slot = start; slot < end; ++slot)
            {
                const double value = static_cast<double>(std::bit_cast<float>(take(4)));
                if (spec != nullptr && slot < kNativeSlots && std::isfinite(value))
                    lane.points.push_back({static_cast<double>(slot) / kSubsteps,
                                           spec->clamp(dest == 10 ? value / 100.0 : value)});
                cut = cut || slot >= kNativeSlots;
            }
        }
        left += cut;
        if (! lane.points.empty())
            decoded.emplace_back(track, std::move(lane));
    }
    for (auto& [track, lane] : decoded)
    {
        auto& target = scene.tracks[track].motion;
        const auto found = std::find_if(target.begin(), target.end(), [&lane](const auto& old) {
            return old.pattern == lane.pattern && old.param == lane.param;
        });
        if (found == target.end())
            target.push_back(std::move(lane));
        else
            *found = std::move(lane);
    }
    if (skipped != nullptr)
        *skipped += left;
    return static_cast<int>(decoded.size());
}

// A list property of up to 16 comma-separated integers ("1,0,12"), each clamped to [lo, hi]; false when absent.
bool intList(const Node* node, std::string_view key, std::span<int, base::kTracks> out, int lo, int hi)
{
    auto text = string(node, key);
    if (text.empty())
        return false;
    for (int& n : out)
    {
        while (text.starts_with(' '))
            text.remove_prefix(1);
        if (text.empty())
            break;
        int v = 0;
        const auto r = std::from_chars(text.data(), text.data() + text.size(), v);
        if (r.ec == std::errc {})
            n = std::clamp(v, lo, hi);
        const auto comma = text.find(',');
        if (comma == std::string_view::npos)
            break;
        text.remove_prefix(comma + 1);
    }
    return true;
}

// POLYMETER: a PatternData's track loops, RATE and RESET (sp16appLength / sp16appStart / sp16appRate, 16 values each;
// sp16appReset). Loops longer than the native limit are clamped; one that then no longer fits plays the whole pattern.
int restoreTrackLoops(const Node& pattern, model::Pattern& to)
{
    std::array<int, base::kTracks> length {}, start {}, rate {};
    rate.fill(static_cast<int>(model::TrackRate::Sixteenth));
    // Each list is read whether or not another is there.
    const bool hasLength = intList(&pattern, "sp16appLength", length, 0, base::kStepsPerPattern);
    const bool hasStart = intList(&pattern, "sp16appStart", start, 0, base::kStepsPerPattern - 1);
    const bool hasRate = intList(&pattern, "sp16appRate", rate, 0, 5); // lint-ok: the six RATE values
    const bool any = hasLength || hasStart || hasRate;
    const bool reset = property(&pattern, "sp16appReset") != nullptr;
    if (! any && ! reset)
        return 0;
    for (std::size_t t = 0; t < base::kTracks; ++t)
    {
        to.loops.length[t] = static_cast<std::uint8_t>(length[t]);
        to.loops.start[t] = static_cast<std::uint8_t>(start[t]);
        to.loops.rate[t] = static_cast<model::TrackRate>(rate[t]);
    }
    to.loops.reset = static_cast<model::PhaseReset>(std::clamp(integer(&pattern, "sp16appReset"), 0, 6)); // lint-ok: RESET values
    return 1;
}

// FOLLOW ACTIONS: a packed rule (sp16xFollow on a SceneData or PatternData: action | bars << 7 | count << 8 |
// chance << 16 | target << 24, model/FollowRule.h) and a PatternData's 16 track rules (sp16xFollowTracks: 64 bytes, each
// rule little-endian). Another app's banks: a GOTO past pattern (scene) 16 is OFF; a track rule has no STOP.
model::FollowRule followRule(std::uint32_t packed, MigrationReport* report)
{
    const auto rule = model::unpackFollow(static_cast<std::int32_t>(packed));
    if (! rule.on() && static_cast<model::FollowAction>(packed & 0x7fu) == model::FollowAction::Goto)
    {
        note(report, Severity::Lost, "EMBER16", "sp16xFollow", "OFF", "a GOTO to a pattern or scene in banks B–D");
        if (report != nullptr)
            report->unused("follow actions to banks B–D");
    }
    return rule;
}
int restoreFollow(const Node& node, model::FollowRule& to, MigrationReport* report)
{
    const auto* v = property(&node, "sp16xFollow");
    if (v == nullptr || ! v->isNumber())
        return 0;
    to = followRule(static_cast<std::uint32_t>(static_cast<std::int64_t>(v->number())), report);
    return 1;
}
int restoreTrackFollow(const Node& pattern, model::Pattern& to, MigrationReport* report)
{
    constexpr std::size_t kRuleBytes = 4; // lint-ok: one packed 32-bit rule
    const auto* v = property(&pattern, "sp16xFollowTracks");
    if (v == nullptr || v->t != Var::T::Binary || v->bin.size() < base::kTracks * kRuleBytes)
        return 0;
    for (std::size_t t = 0; t < base::kTracks; ++t)
    {
        std::uint32_t u = 0;
        for (std::size_t b = 0; b < kRuleBytes; ++b)
            u |= static_cast<std::uint32_t>(std::to_integer<unsigned char>(v->bin[t * kRuleBytes + b])) << (8 * b);
        auto r = followRule(u, report);
        if (r.action == model::FollowAction::Stop)
            r.action = model::FollowAction::Off;
        to.trackFollow[t] = r;
    }
    return 1;
}

// SP-16 APP's MIDI FX: SceneDataN/TrackDataM/Sp16MidiFx holds one Slot per used slot (index, type = the effect's tree
// name, p0..p11 = its values, bBypass); an absent slot is empty.
int midiFx(const Node* node, model::Track& track)
{
    if (node == nullptr)
        return 0;
    namespace fxp = params::midifx;
    int applied = 0;
    for (const auto& slot : node->children)
    {
        const int s = integer(&slot, "index", -1);
        const auto* d = slot.type == "Slot" ? fxp::byTreeName(string(&slot, "type")) : nullptr;
        if (d == nullptr || d->type > fxp::Type::Chance || s < 0 || s >= model::kMidiFxSlots)
            continue;
        auto& out = track.midiFx[static_cast<std::size_t>(s)];
        out = {};
        out.type = static_cast<int>(d->type);
        const auto defaults = fxp::defaults(d->type);
        for (int k = 0; k < d->count; ++k)
        {
            const auto i = static_cast<std::size_t>(k);
            out.values[i] = fxp::clampValue(d->type, k, integer(&slot, "p" + std::to_string(k), defaults[i]));
        }
        out.bypass = integer(&slot, "bBypass") != 0;
        ++applied;
    }
    return applied;
}

// SP-16 APP's lock end modes (PatternData property sp16appLockModes): 4 bytes per entry, little endian, step << 12 |
// track << 8 | word << 2 | mode (1 LATCH, 2 RING), word = the lock's word in the stock step record. A mode goes to the
// lock this importer read from that word, when that lock exists and its slot has the mode here (model/LockEnds.h; RING
// on the insert knobs only).
// Run after the TRANSIENT locks moved (moveTransientLocks): a TRANSIENT's MIX mode goes to its lock's new slot, and
// its CLIP mode to none, on every pass.
int restoreLockEnds(const Node& pattern, model::Scene& scene, int index)
{
    const auto* raw = property(&pattern, "sp16appLockModes");
    if (raw == nullptr || raw->t != Var::T::Binary || raw->bin.size() % 4 != 0)
        return 0;
    auto& pat = scene.patterns[static_cast<std::size_t>(index)];
    int applied = 0;
    for (std::size_t at = 0; at + 4 <= raw->bin.size(); at += 4)
    {
        std::uint32_t e = 0;
        for (std::size_t i = 0; i < 4; ++i)
            e |= std::to_integer<std::uint32_t>(raw->bin[at + i]) << (8 * i);
        const int mode = static_cast<int>(e & 3u), word = static_cast<int>(e >> 2 & 63u);
        const int track = static_cast<int>(e >> 8 & 15u), step = static_cast<int>(e >> 12 & 0xffu);
        if ((mode != model::lockend::kLatch && mode != model::lockend::kRing) || step >= base::kStepsPerPattern)
            continue;
        auto slot = tristan::lockSlotOfWord(scene.tracks[static_cast<std::size_t>(track)].type, word);
        if (! slot)
            continue;
        if (const int unit = model::fxLockUnit(*slot);
            unit >= 0 && scene.tracks[static_cast<std::size_t>(track)].insertFx[static_cast<std::size_t>(unit)].type ==
                             model::EffectType::Transient)
        {
            const int knob = static_cast<int>(*slot) - static_cast<int>(model::fxLockSlot(unit, 0));
            if (knob == 5)
                continue; // CLIP: no lock here
            if (knob == 4)
                slot = model::fxLockSlot(unit, 5); // MIX
        }
        const bool allowed = mode == model::lockend::kRing ? model::fxLockUnit(*slot) >= 0
                                                           : ((model::lockend::modes(*slot) >> mode) & 1u) != 0;
        const auto* lock = pat.lock(step, track, *slot);
        if (! allowed || lock == nullptr)
            continue;
        auto changed = *lock;
        changed.change = model::lockend::change(mode);
        pat.setLock(changed);
        ++applied;
    }
    return applied;
}

// SP-16 APP's per-pattern MIDI FX OFF: PatternData's sp16appMfxOff, one bit per track.
int midiFxOff(const Node& pattern, model::Pattern& p)
{
    const auto* v = property(&pattern, "sp16appMfxOff");
    if (v == nullptr || ! v->isNumber() || ! std::isfinite(v->number()) || v->number() < 0 || v->number() > 65535)
        return 0;
    const auto mask = static_cast<std::uint32_t>(v->number());
    for (int t = 0; t < base::kTracks; ++t)
        p.midiFxOff[static_cast<std::size_t>(t)] = ((mask >> t) & 1u) != 0;
    return mask != 0 ? 1 : 0;
}

int controls(const Node* page, std::span<model::MidiControl> bank, bool& bypass)
{
    if (page == nullptr)
        return 0;
    bypass = integer(page, "MidiBypassFlg") != 0;
    for (std::size_t i = 0; i < bank.size(); ++i)
    {
        auto& c = bank[i];
        const auto suffix = std::to_string(i + 1);
        const auto plain = "param" + suffix;
        c.active = integer(page, plain + "Active") != 0;
        c.number = std::clamp(integer(page, plain + "CcNo"), 0, 127);
        c.value = std::clamp(integer(page, plain + "Value"), 0, 127);
        const auto ext = "sp16Param" + suffix;
        const auto binding = string(page, ext + "Bind");
        if (binding.empty())
            continue;
        std::array<int, 7> b {};
        if (! commaInts(binding, b, ',') || b[0] < 1 || b[0] > 3 ||
            b[1] < 0 || b[1] > 127 || b[2] < 0 || b[2] > 127 ||
            (b[0] == 2 && (b[1] > 31 || b[2] != b[1] + 32)) ||
            (b[0] == 3 && b[4] <= 127))
        {
            c.active = false; // a saved binding takes precedence over its stock CC fallback
            continue;
        }
        c.mode = static_cast<model::MidiControlMode>(b[0] - 1);
        c.number = b[0] == 3 ? b[1] * 128 + b[2] : b[1];
        c.value = std::clamp(integer(page, ext + "Value", c.value), 0, b[0] == 1 ? 127 : 16383);
    }
    return 1;
}
} // namespace

namespace tristan
{
bool ownEffect(std::string_view name)
{
    const auto* row = effectNamed(bareType(name));
    return row != std::end(kEffectNames) && row->second >= model::EffectType::RingMod;
}

std::string_view effectName(model::EffectType type)
{
    if (type == model::EffectType::PlateReverb)
        return "Reverb";
    if (type == model::EffectType::InsertDelay)
        return "FxType_InsertDelay";
    if (type == model::EffectType::ParametricEq2)
        return "FxType_2BandEQ";
    if (type == model::EffectType::Reverb) // a track insert's and Sp16BusFx's "Reverb" is the plate
        return {};
    const auto* row = std::ranges::find(kEffectNames, type, [](const auto& r) { return r.second; });
    return row == std::end(kEffectNames) ? std::string_view {} : row->first;
}

int modulationId(std::string_view key)
{
    constexpr int kEnd = 400; // lint-ok: past the last stock-like number (FX3's knobs are 300 to 355)
    for (int id = 1; ! key.empty() && id < kEnd; ++id)
        if (modulationTarget(id) == key)
            return id;
    return 0;
}

int destinationId(std::string_view key, const model::Track& holds)
{
    constexpr int kEnd = 1000; // lint-ok: past the last number of its own effects
    for (int id = 1; ! key.empty() && id < kEnd; ++id)
        if (const auto target = lfoDestination(id); target && target->key == key)
            if (target->effect == model::EffectType::Off ||
                holds.insertFx[static_cast<std::size_t>(key[2] - '1')].type == target->effect)
                return id;
    return 0;
}

// The lock a word of the stock step record holds as this importer reads it (sampleLockRules / midiLockRules; words
// 26–37 = FX1 and FX2 knobs 1–6), or none.
std::optional<model::LockSlot> lockSlotOfWord(model::TrackType type, int word)
{
    constexpr int kFxWords = 26, kRecordStart = 3;
    if (word >= kFxWords && word < kFxWords + 2 * base::kKnobs)
        return static_cast<model::LockSlot>(static_cast<int>(model::LockSlot::Fx1P1) + word - kFxWords);
    const bool midi = type == model::TrackType::Midi || type == model::TrackType::As1;
    for (const auto& rule : midi ? midiLockRules() : sampleLockRules())
        if (rule.slot == word - kRecordStart)
            return rule.target;
    return std::nullopt;
}
} // namespace tristan

void noteTristanSettings(const Node& stock, const model::Project& project, MigrationReport& report)
{
    noteUnsupported(stock, project, report);
}

int restoreTristanSequence(const Node& stock, model::Project& project)
{
    // The stock importer reads the later steps too, as those of a project of their own.
    Node later;
    later.type = stock.type;
    later.props.emplace_back("versionNo", Var::ofInt(kStepLayouts[2].version));
    int applied = 0;
    struct Place
    {
        std::size_t scene = 0, pattern = 0;
    };
    std::vector<Place> places;
    for (const auto& source : stock.children)
    {
        if (! indexed(source, "SceneData", base::kScenes))
            continue;
        const auto s = static_cast<std::size_t>(*splitSuffix(source.type).second);
        Node scene {source.type, {}, {}};
        for (const auto& c : source.children)
        {
            if (! indexed(c, "PatternData", base::kPatterns))
                continue;
            const auto p = static_cast<std::size_t>(*splitSuffix(c.type).second);
            auto& pattern = project.scenes[s].patterns[p];
            if (pattern.length > kStepCount || pattern.hasSequenceAfter(kStepCount)) // read before, or longer here already
                continue;
            const int length = integer(&c, "Length") == kStepCount ? integer(&c, "sp16appPatternLength") : 0;
            const auto steps = laterSteps(c);
            if (length > kStepCount)
            {
                pattern.length = std::min(length, base::kStepsPerPattern);
                ++applied;
            }
            if (! steps)
                continue;
            scene.children.push_back({c.type, {{"Steps", Var::ofBinary(encodeSteps(steps->records))}}, {}});
            places.push_back({s, p});
        }
        if (scene.children.empty())
            continue;
        for (const auto& c : source.children) // what a lock's words mean depends on the kind of track
            if (indexed(c, "TrackData", base::kTracks))
            {
                Node track {c.type, {}, {}};
                if (const auto* mode = c.prop("trackMode"))
                    track.props.emplace_back("trackMode", *mode);
                if (const auto* midi = child(&c, "MidiTrackData"))
                    track.children.push_back(*midi);
                scene.children.push_back(std::move(track));
            }
        later.children.push_back(std::move(scene));
    }
    if (! places.empty())
        if (const auto read = importTree(later); read)
            for (const auto& at : places)
            {
                const auto& from = read->project->scenes[at.scene].patterns[at.pattern];
                auto& to = project.scenes[at.scene].patterns[at.pattern];
                for (std::size_t t = 0; t < from.cells.size(); ++t)
                    std::copy_n(from.cells[t].begin(), kStepCount, to.cells[t].begin() + kStepCount);
                for (auto lock : from.locks)
                {
                    lock.step = static_cast<std::uint8_t>(lock.step + kStepCount);
                    to.setLock(lock);
                }
                ++applied;
            }
    return applied;
}

int restoreTristanInline(const Node& stock, model::Project& p, MigrationReport* report)
{
    if (report)
        noteUnsupported(stock, p, *report);
    int applied = restoreTristanSequence(stock, p), motionLeft = 0;
    auto& output = p.midi.output;
    const auto decimal = [](std::string_view text, int fallback) {
        if (text.empty())
            return fallback;
        int value = 0;
        const auto end = text.data() + text.size();
        const auto r = std::from_chars(text.data(), end, value);
        return r.ec == std::errc{} && r.ptr == end ? value : fallback;
    };
    if (auto xy = string(&stock, "sp16appXyOut"); !xy.empty())
    {
        int on = 0, channel = 0, x = 85, y = 86, touch = -1;
        while (!xy.empty())
        {
            const auto sep = xy.find(';');
            const auto part = xy.substr(0, sep);
            if (part.starts_with("on="))
                on = decimal(part.substr(3), 0);
            else if (part.starts_with("ch="))
                channel = decimal(part.substr(3), -1);
            else if (part.starts_with("x="))
                x = decimal(part.substr(2), 85);
            else if (part.starts_with("y="))
                y = decimal(part.substr(2), 86);
            else if (part.starts_with("t="))
                touch = decimal(part.substr(2), -1);
            if (sep == xy.npos)
                break;
            xy.remove_prefix(sep + 1);
        }
        output.xyChannel = on == 1 && channel >= 0 && channel < base::kMidiChannels ? channel + 1 : 0;
        output.xyX = x >= -1 && x <= 119 ? x : 85;
        output.xyY = y >= -1 && y <= 119 ? y : 86;
        output.xyTouch = touch >= -1 && touch <= 119 ? touch : -1;
        ++applied;
    }
    const bool bothBuses = string(&stock, "sp16BusFx") == "BOTH";
    if (bothBuses)
    {
        p.settings.sendIntoMaster = true;
        ++applied;
    }
    if (const int key = camelot(string(&stock, "masterKey")); key != 0)
    {
        p.settings.masterKey = key;
        ++applied;
    }
    if (const auto* ribbon = child(&stock, "RibbonData"))
        for (std::size_t i = 0; i < p.ribbon.aftertouch.size(); ++i)
        {
            const auto suffix = std::to_string(i);
            const int dest = integer(ribbon, "modAtDest" + suffix);
            const auto key = modulationTarget(dest);
            const auto* spec = key.empty() ? nullptr : params::find(key);
            if (spec == nullptr || ! params::isAftertouchTarget(*spec))
            {
                if (dest != 0) // its own effects' knobs among them: their value ranges are not read here
                    note(report, Severity::Lost, "RibbonData.modAtDest" + suffix, "int " + std::to_string(dest), "—",
                         "no matching aftertouch destination here");
                continue;
            }
            const int lo = dest == 10 ? -24 : (dest == 31 ? -64 : 0);
            const int hi = dest == 10 ? 24 : (dest == 31 ? 63 : (dest >= 100 ? 99 : 127));
            const auto normalized = [&](std::string_view keyName, int fallback)
            {
                const int value = std::clamp(integer(ribbon, std::string(keyName) + suffix, fallback), lo, hi);
                return static_cast<double>(value - lo) / (hi - lo);
            };
            p.ribbon.aftertouch[i] = {key, normalized("modAtTop", hi), normalized("modAtBottom", lo)};
            ++applied;
        }
    // AT RELEASE in ms: the project's, a place's (0 = the project's).
    if (const auto* ribbon = child(&stock, "RibbonData"))
    {
        namespace at = model::aftertouch;
        if (property(ribbon, "modAtRelease") != nullptr)
        {
            p.ribbon.aftertouchRelease = at::releaseIndexNear(std::max(0, integer(ribbon, "modAtRelease")));
            ++applied;
        }
        for (std::size_t i = 0; i < p.ribbon.aftertouch.size(); ++i)
            if (const int ms = integer(ribbon, "modAtRelease" + std::to_string(i)); ms > 0)
            {
                p.ribbon.aftertouch[i].release = at::releaseIndexNear(ms);
                ++applied;
            }
    }
    for (const auto& source : stock.children)
    {
        if (! indexed(source, "SceneData", base::kScenes))
            continue;
        const int sceneIndex = *splitSuffix(source.type).second;
        auto& scene = p.scenes[static_cast<std::size_t>(sceneIndex)];
        const auto sceneWhere = "Scene " + std::to_string(sceneIndex + 1);
        if (bothBuses)
            scene.routing.fxMode = model::FxMode::Both;
        // A bus effect SP-16 APP added (an insert effect on a bus) is its Sp16BusFx child, read while the stock node
        // says Off (the stock importer leaves such a bus Off; a second pass finds it set and leaves it).
        const auto unknown = [&](const Node* n, const std::string& where)
        {
            const auto name = bareType(string(n, "effectType"));
            if (report == nullptr || name.empty() || name == "Off" || effectNamed(name) != std::end(kEffectNames))
                return;
            note(report, Severity::Lost, where + " › " + n->type, std::string(name), "OFF", "an effect this version does not know");
            report->unused("an effect");
        };
        const auto bus = [&](std::string_view node, model::EffectSlot& slot)
        {
            const auto* stockNode = child(&source, node);
            const auto type = bareType(string(stockNode, "effectType")); // none = Off, as SP-16 APP reads it
            const auto* ours = type.empty() || type == "Off" ? child(stockNode, "Sp16BusFx") : nullptr;
            unknown(ours != nullptr ? ours : stockNode, sceneWhere + (ours != nullptr ? " › " + std::string(node) : ""));
            return ours != nullptr ? effect(ours, slot, Unit::BusInsert) : effect(stockNode, slot, Unit::Bus);
        };
        applied += bus("MasterFx", scene.masterFx);
        applied += bus("SendFx", scene.sendFx);
        noteTransientClip(report, scene.masterFx, sceneWhere + " › MasterFx");
        noteTransientClip(report, scene.sendFx, sceneWhere + " › SendFx");
        applied += restoreFollow(source, scene.follow, report);
        std::vector<std::pair<int, int>> transients; // (track, insert) set to SP-16 APP's TRANSIENT
        std::vector<std::pair<const Node*, int>> patterns; // their lock modes go on after the TRANSIENT locks moved
        for (const auto& t : source.children)
        {
            if (indexed(t, "PatternData", base::kPatterns))
            {
                const int index = *splitSuffix(t.type).second;
                // The validity bit distinguishes an explicit all-off mask from an unsaved one.
                auto& pat = scene.patterns[static_cast<std::size_t>(index)];
                const auto mask = [&](std::string_view key, auto& flags) {
                    const auto* saved = property(&t, key);
                    if (!saved || !saved->isNumber() || !std::isfinite(saved->number()) ||
                        saved->number() < 65536 || saved->number() > 131071)
                        return;
                    const auto bits = static_cast<unsigned>(saved->number());
                    if (!(bits & 0x10000u))
                        return;
                    for (std::size_t j = 0; j < flags.size(); ++j)
                        flags[j] = (bits & (1u << j)) != 0;
                    ++applied;
                };
                mask("sp16appMutes", pat.trackMutes);
                mask("sp16appSolos", pat.trackSolos);
                applied += restoreMixMotion(t, scene, index, &motionLeft);
                applied += restoreTrackLoops(t, scene.patterns[static_cast<std::size_t>(index)]);
                applied += restoreFollow(t, scene.patterns[static_cast<std::size_t>(index)].follow, report);
                applied += restoreTrackFollow(t, scene.patterns[static_cast<std::size_t>(index)], report);
                applied += midiFxOff(t, scene.patterns[static_cast<std::size_t>(index)]);
                patterns.emplace_back(&t, index);
                continue;
            }
            if (! indexed(t, "TrackData", base::kTracks))
                continue;
            const int trackIndex = *splitSuffix(t.type).second;
            auto& track = scene.tracks[static_cast<std::size_t>(trackIndex)];
            if (property(&t, "sp16xPluginThru"))
            {
                const auto dest = string(&t, "sp16xPluginThru");
                const int n = dest.empty() ? 0 : decimal(dest.substr(1), 0);
                const bool valid = dest.empty() || ((dest.front() == 'M' || dest.front() == 'T') && n >= 1 && n <= base::kTracks);
                const int route = valid && n ? n + (dest.front() == 'M' ? base::kTracks : 0) : 0;
                if (valid)
                {
                    track.midi.pluginThru = route;
                    ++applied;
                }
                else
                    note(report, Severity::Lost, sceneWhere + " › Track " + std::to_string(trackIndex + 1),
                         "sp16xPluginThru", std::string(dest), "invalid Note Thru destination");
            }
            if (property(&t, "sp16xNoteRoute"))
            {
                const auto dest = string(&t, "sp16xNoteRoute");
                const auto split = dest.find('C');
                const int part = dest.starts_with("T") && split != dest.npos ? decimal(dest.substr(1, split - 1), 0) : 0;
                const int ch = split != dest.npos ? decimal(dest.substr(split + 1), 0) : 0;
                if (dest.empty() || (part >= 1 && part <= base::kTracks && ch >= 1 && ch <= base::kMidiChannels))
                {
                    track.midi.notesTo = dest.empty() ? 0 : base::part(part, ch);
                    ++applied;
                }
                else
                {
                    track.midi.notesTo = base::kLastPart + 1; // disconnected, never send malformed routes to MIDI OUT
                    note(report, Severity::Lost, sceneWhere + " › Track " + std::to_string(trackIndex + 1),
                         "sp16xNoteRoute", std::string(dest), "invalid part destination, silenced");
                }
            }
            if (const auto tap = string(child(&t, "SendData"), "sp16SendMode"); tap == "PRE" || tap == "POST")
            {
                track.send.postFader = tap == "POST";
                ++applied;
            }
            const auto insert = [&](std::string_view node, int unit, Unit kind)
            {
                auto& slot = track.insertFx[static_cast<std::size_t>(unit)];
                // Once: a second pass (the .prj.sp16x copy after the inline extras) finds the locks already moved.
                const bool before = slot.type == model::EffectType::Transient;
                unknown(child(&t, node), sceneWhere + " › Track " + std::to_string(trackIndex + 1));
                const bool set = effect(child(&t, node), slot, kind);
                if (set && ! before && slot.type == model::EffectType::Transient)
                    transients.emplace_back(trackIndex, unit);
                return set;
            };
            applied += insert("InsertFx0", 0, Unit::Insert);
            applied += insert("InsertFx1", 1, Unit::Insert);
            applied += insert("InsertFx2", 2, Unit::Extension);
            const auto* lfo = child(&t, "LfoData");
            if (property(lfo, "ampDecay") != nullptr || property(lfo, "ampSustain") != nullptr)
            {
                track.ampEnv.decay = std::clamp(integer(lfo, "ampDecay"), 0, 127);
                track.ampEnv.sustain = std::clamp(integer(lfo, "ampSustain"), 0, 127);
                ++applied;
            }
            if (track.type == model::TrackType::Sample && integer(lfo, "atDestination") != 0)
            {
                track.lfo.useAftertouchMappings = true;
                ++applied;
            }
            if (property(lfo, "grainOn") != nullptr) // TIME STRETCH GRAIN: SP-16 APP keeps it on LfoData
            {
                // grainOn bit 0 = the track plays GRAIN; the knobs in SP-16 APP's order (its SCATTER is JITTER, its
                // SCAN is SPEED). The stock TIME STRETCH of such a track reads Off.
                using tristan::kGrainNames;
                for (std::size_t k = 0; k < std::size(kGrainNames); ++k)
                    if (property(lfo, kGrainNames[k]) != nullptr)
                    {
                        const bool speed = k == 1; // −64 … 63, the others 0 … 127
                        track.playback.grain[k] = std::clamp(integer(lfo, kGrainNames[k]), speed ? -64 : 0, speed ? 63 : 127);
                    }
                if ((integer(lfo, "grainOn") & 1) != 0)
                    track.playback.stretch = model::StretchMode::Grain;
                ++applied;
            }
            if (property(lfo, "waveOn") != nullptr) // TIME STRETCH WAVE: on LfoData too, GRAIN's way
            {
                // waveOn bit 0 = the track plays WAVE (SP-16 APP switches GRAIN off when WAVE goes on); the knobs in
                // this port's order.
                using tristan::kWaveNames;
                constexpr int kLo[] = {0, -64, 0, 0, 0, 0}, kHi[] = {127, 63, 5, 127, 127, 127};
                for (std::size_t k = 0; k < std::size(kWaveNames); ++k)
                    if (property(lfo, kWaveNames[k]) != nullptr)
                        track.playback.wave[k] = std::clamp(integer(lfo, kWaveNames[k]), kLo[k], kHi[k]);
                if ((integer(lfo, "waveOn") & 1) != 0)
                    track.playback.stretch = model::StretchMode::Wave;
                ++applied;
            }
            const auto destination = [&](std::string_view prop)
            {
                const int id = integer(lfo, prop);
                const auto target = lfoDestination(id);
                const auto at = sceneWhere + " › Track " + std::to_string(trackIndex + 1) + " › LfoData." + std::string(prop);
                if (id != 0 && ! target)
                {
                    note(report, Severity::Lost, at, "int " + std::to_string(id), "—", "no matching destination here");
                    return std::string();
                }
                // Kept as the stock import keeps DEST 1: here it moves the knob of whatever effect the slot holds.
                if (target && target->effect != model::EffectType::Off &&
                    track.insertFx[static_cast<std::size_t>(target->key[2] - '1')].type != target->effect)
                    note(report, Severity::Approx, at, "int " + std::to_string(id), target->key,
                         "the knob of another effect than the slot holds");
                return target ? target->key : std::string();
            };
            if (property(lfo, "destination2") != nullptr)
            {
                track.lfo.destination2 = destination("destination2");
                track.lfo.depth2 = std::clamp(integer(lfo, "depth2"), -64, 63);
                ++applied;
            }
            if (property(lfo, "envDestination") != nullptr)
            {
                track.lfo.envelopeDestination = destination("envDestination");
                track.lfo.envelopeDepth = std::clamp(integer(lfo, "envDepth"), -64, 63);
                track.lfo.envelopeDecay = std::clamp(integer(lfo, "envDecay", 64), 0, 127);
                ++applied;
            }
            if (integer(lfo, "atDestination") != 0 && (track.type == model::TrackType::Midi || track.type == model::TrackType::As1))
            {
                track.midi.padAftertouchMode = integer(lfo, "atDepth") == 1 ? 2 : 1;
                ++applied;
            }
            const auto* scale = child(&t, "ScaleSetting");
            const auto* midiScale = child(&t, "ScaleSettingMidi");
            if (property(scale, "keyFollow") != nullptr)
            {
                track.masterKeyFollow = integer(scale, "keyFollow") != 0 ? 1 : 2;
                ++applied;
            }
            if (integer(midiScale, "sp16DrumOn") != 0 || integer(scale, "sp16DrumOn") != 0)
            {
                const auto* map = property(midiScale, "sp16DrumMap") != nullptr ? midiScale : scale;
                std::array<int, base::kPads> parsed {};
                track.midiScale.drumNotes = model::scales::kDefaultDrumNotes;
                if (commaInts(string(map, "sp16DrumMap"), parsed, ' '))
                    for (std::size_t i = 0; i < parsed.size(); ++i)
                        track.midiScale.drumNotes[i] = parsed[i] < 0 ? model::scales::kDrumOff
                                                                    : static_cast<std::uint8_t>(std::min(parsed[i], 127));
                track.midiScale.type = model::scales::kDrumMap;
                ++applied;
                // The drum machine whose sound names label the pads (a file of its MIDI guide library): not read.
                for (const auto* node : {midiScale, scale})
                    if (const auto guide = string(node, "sp16DrumGuide"); ! guide.empty())
                    {
                        note(report, Severity::Approx,
                             sceneWhere + " › Track " + std::to_string(trackIndex + 1) + " › " + std::string(node->type) +
                                 ".sp16DrumGuide",
                             std::string(guide), "—", "the pads keep the drum machine's notes, not its names");
                        break;
                    }
            }
            const auto* mix = child(&t, "Sp16MidiMix");
            constexpr auto& values = tristan::kMixValues;
            constexpr auto& numbers = tristan::kMixNumbers;
            for (std::size_t i = 0; i < values.size(); ++i)
            {
                if (property(mix, values[i]) != nullptr)
                {
                    const int v = integer(mix, values[i]);
                    track.midi.mixValue[i] = i == 1 ? std::clamp(v, -64, 63) + 64 : std::clamp(v, 0, 127);
                    ++applied;
                }
                if (property(mix, numbers[i]) != nullptr)
                {
                    track.midi.mixCc[i] = std::clamp(integer(mix, numbers[i]), -1, 127);
                    ++applied;
                }
            }
            const auto* midi = child(&t, "MidiTrackData");
            applied += controls(child(midi, "Sp16MidiCc3Data"), track.midi.cc3, track.midi.cc3Bypass);
            applied += controls(child(midi, "Sp16MidiCc4Data"), track.midi.cc4, track.midi.cc4Bypass);
            applied += midiFx(child(&t, "Sp16MidiFx"), track);
        }
        for (const auto& [track, unit] : transients)
        {
            const auto where = sceneWhere + " › Track " + std::to_string(track + 1) + " › InsertFx" + std::to_string(unit);
            const int dropped = moveTransientLocks(scene, track, unit);
            if (dropped > 0)
                note(report, Severity::Lost, where + " › TRANSIENT", std::to_string(dropped) + " CLIP step locks", "—",
                     "CLIP is an option here, which no step lock reaches");
        }
        for (const auto& [node, index] : patterns)
            applied += restoreLockEnds(*node, scene, index);
        for (int track = 0; track < base::kTracks; ++track)
            for (int unit = 0; unit < base::kInsertsPerTrack; ++unit)
                noteTransientClip(report, scene.tracks[static_cast<std::size_t>(track)].insertFx[static_cast<std::size_t>(unit)],
                                  sceneWhere + " › Track " + std::to_string(track + 1) + " › InsertFx" + std::to_string(unit),
                                  &scene, track, unit);
    }
    if (motionLeft > 0)
    {
        note(report, Severity::Lost, "EMBER16", "sp16appMotion", std::to_string(motionLeft) + " recorded lanes left out",
             "only PITCH, VOLUME, PAN and SEND have a lane here, up to step " + std::to_string(base::kStepsPerPattern));
        if (report != nullptr)
            report->unused("some recorded motion");
    }
    return applied;
}

Result<Node> withTristanExtras(std::span<const std::byte> bytes, const Node& stock, const model::Project& project)
{
    using R = Result<Node>;
    Limits limits;
    limits.maxChildren = kTristanSidecarMaxChildren;
    const auto decoded = readContainer(bytes, limits);
    if (! decoded)
        return decoded.error();
    const auto& sc = decoded.value();
    const auto* extras = child(&sc, "Ex");
    const auto* fingerprints = child(&sc, "Fp");
    if (sc.type != "Sp16xSidecar" || integer(&sc, "v") != 1 || extras == nullptr ||
        fingerprints == nullptr || fingerprints->children.empty())
        return R::failure("Expected an EMBER16 version 1 sidecar");

    // The extension records identify fields and children omitted from the saved fingerprint.
    ExtrasMask mask;
    for (const auto& e : extras->children)
    {
        const auto path = string(&e, "p");
        if (e.type == "P" && ! string(&e, "k").empty())
            mask.emplace(std::string(path), string(&e, "k"));
        else if (e.type == "N" && e.children.size() == 1)
            mask.emplace(pathOf(path, e.children[0].type), std::string{});
    }
    Hashes actual;
    Fingerprint root;
    hashUnit(stock, {}, mask, root, actual);
    actual.emplace("", root.value);
    Node scratch = stock;
    std::set<std::string> matches;
    int distinctive = 0, matchingDistinctive = 0;
    for (const auto& u : fingerprints->children)
    {
        const std::string name(string(&u, "n"));
        const auto code = string(&u, "h");
        if (u.type != "U" || code.empty())
            return R::failure("An EMBER16 sidecar fingerprint is invalid");
        std::uint64_t expected = 0;
        const auto h = std::from_chars(code.data(), code.data() + code.size(), expected, 16);
        if (h.ec != std::errc{} || h.ptr != code.data() + code.size())
            return R::failure("An EMBER16 sidecar fingerprint is invalid");
        const auto found = actual.find(name);
        const bool match = found != actual.end() && found->second == expected;
        if (match)
            matches.insert(name);
        if (! name.empty() && significant(target(scratch, name), name, project))
        {
            ++distinctive;
            matchingDistinctive += match;
        }
    }
    if (matches.size() != fingerprints->children.size() &&
        (matchingDistinctive == 0 || matchingDistinctive * 2 < distinctive))
        return R::failure("The EMBER16 sidecar does not match this stock project");
    for (const auto& e : extras->children)
    {
        const auto path = string(&e, "p");
        if (const auto unit = unitOf(path); ! unit.empty() && ! matches.contains(unit))
            continue;
        auto* n = target(scratch, path);
        if (n == nullptr)
            continue;
        if (e.type == "P")
        {
            const auto key = string(&e, "k");
            if (const auto* v = property(&e, "v"); ! key.empty() && v != nullptr && n->prop(key) == nullptr)
                n->props.emplace_back(key, *v);
        }
        else if (e.type == "N" && e.children.size() == 1 && child(n, e.children[0].type) == nullptr)
            n->children.push_back(e.children[0]);
    }
    return scratch;
}

Result<int> restoreTristanSidecar(std::span<const std::byte> bytes, const Node& stock, model::Project& project,
                                  MigrationReport* report)
{
    const auto tree = withTristanExtras(bytes, stock, project);
    if (! tree)
        return tree.error();
    return restoreTristanInline(tree.value(), project, report);
}

namespace
{
// EMBER16's settings in the stock tree: its own names, and the few that look like stock ones.
bool ownSetting(std::string_view parent, std::string_view name)
{
    const auto node = splitSuffix(parent).first;
    if (ownName(name))
        return true;
    if (node == "ProjectData")
        return name == "masterKey";
    if (node == "RibbonData")
        return name.starts_with("modAt");
    if (node == "TrackData")
        return name == "InsertFx2";
    if (node == "ScaleSetting" || node == "ScaleSettingMidi")
        return name == "keyFollow";
    if (node != "LfoData")
        return false;
    constexpr std::string_view kLfo[] = {"ampDecay", "ampSustain", "atDestination", "atDepth", "destination2", "depth2"};
    return std::ranges::find(kLfo, name) != std::end(kLfo) || name.starts_with("grain") || name.starts_with("wave") ||
           name.starts_with("env");
}

// The parts of a scene that EMBER16's sidecar keeps or drops as a whole.
bool ownUnit(const Node& node)
{
    return indexed(node, "SceneData", base::kScenes) || indexed(node, "TrackData", base::kTracks) ||
           indexed(node, "PatternData", base::kPatterns) || splitSuffix(node.type).first == "ArrangementData";
}

bool holdsOwn(const Node& node)
{
    return std::ranges::any_of(node.props, [&](const auto& p) { return ownSetting(node.type, p.first); }) ||
           std::ranges::any_of(node.children, [&](const Node& c) {
               return ownSetting(node.type, c.type) || (! ownUnit(c) && holdsOwn(c));
           });
}

void removeOwn(Node& node)
{
    std::erase_if(node.props, [&](const auto& p) { return ownSetting(node.type, p.first); });
    std::erase_if(node.children, [&](const Node& c) { return ownSetting(node.type, c.type); });
    for (auto& c : node.children)
        if (! ownUnit(c))
            removeOwn(c);
}

// An effect of EMBER16's that stock firmware read as OFF: as stock saved it.
void asStockShows(Node& package, const Node& saved)
{
    if (const auto was = bareType(string(&package, "effectType")), is = bareType(string(&saved, "effectType"));
        ownEffect(was) && (is.empty() || is == "Off"))
        package.props = saved.props;
    for (auto& c : package.children)
        if (const auto* there = child(&saved, c.type); there != nullptr && ! ownUnit(c))
            asStockShows(c, *there);
}
} // namespace

bool holdsTristanSettings(const Node& node)
{
    return holdsOwn(node) ||
           std::ranges::any_of(node.children, [](const Node& c) { return ownUnit(c) && holdsTristanSettings(c); });
}

void dropMissingExtras(Node& package, const Node& saved)
{
    if (! holdsOwn(saved))
        removeOwn(package);
    asStockShows(package, saved);
    for (auto& c : package.children)
        if (ownUnit(c))
            if (const auto* there = child(&saved, c.type); there != nullptr)
                dropMissingExtras(c, *there);
}
} // namespace services::interop::sp16
