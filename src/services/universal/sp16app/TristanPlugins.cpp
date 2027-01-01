// EMBER16's PLUGIN tracks: a SAMPLE track for stock firmware (trackMode "Sample") with four more properties: sp16xPlugin
// (the CLAP id, "" = none chosen), sp16xPluginFile, sp16xPluginName and sp16xPluginState (the plug-in's own clap.state).
// Both apps load the same CLAP plug-ins, so the id and the state mean the same here. Its notes are the track's steps: key
// 60, or 60 plus the semitones of the step's PITCH lock over the track's PITCH.
#include "services/universal/sp16app/TristanSidecar.h"
#include "services/universal/sp16app/TristanFields.h"

#include "base/Sha256.h"
#include "base/os/File.h"
#include "services/interop/sp16/Importer.h"
#include "services/store/ProjectPluginIds.h"

#include <algorithm>
#include <charconv>
#include <cmath>

namespace services::interop::sp16
{
namespace
{
using namespace tristan;
using Bytes = std::vector<std::byte>;

constexpr std::string_view kId = "sp16xPlugin", kFile = "sp16xPluginFile", kName = "sp16xPluginName", kState = "sp16xPluginState";
constexpr std::string_view kContent = "sha256:";
constexpr std::size_t kMostState = std::size_t {16} << 20; // lint-ok: 16 MiB, far more than any plug-in's state

// JUCE's text form of a memory block: its size, ".", then 6 bits a character, the lowest first.
constexpr std::string_view kDigits = ".ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+";
constexpr std::size_t kDigitBits = 6;

std::optional<Bytes> readBlock(std::string_view text)
{
    std::size_t size = 0;
    const auto r = std::from_chars(text.data(), text.data() + text.size(), size);
    const auto dot = static_cast<std::size_t>(r.ptr - text.data());
    if (r.ec != std::errc {} || dot >= text.size() || text[dot] != '.' || size > kMostState)
        return std::nullopt;
    text.remove_prefix(dot + 1);
    if (text.size() != (size * 8 + kDigitBits - 1) / kDigitBits)
        return std::nullopt;
    Bytes out(size);
    for (std::size_t i = 0; i < text.size(); ++i)
    {
        const auto digit = kDigits.find(text[i]);
        if (digit == std::string_view::npos)
            return std::nullopt;
        for (std::size_t b = 0; b < kDigitBits; ++b)
            if (const auto at = i * kDigitBits + b; at < size * 8 && (digit >> b & 1u) != 0)
                out[at / 8] |= static_cast<std::byte>(1u << (at % 8));
    }
    return out;
}

std::string writeBlock(std::span<const std::byte> bytes)
{
    auto out = std::to_string(bytes.size()) + ".";
    const auto digits = (bytes.size() * 8 + kDigitBits - 1) / kDigitBits;
    for (std::size_t i = 0; i < digits; ++i)
    {
        std::size_t digit = 0;
        for (std::size_t b = 0; b < kDigitBits; ++b)
            if (const auto at = i * kDigitBits + b; at < bytes.size() * 8)
                digit |= static_cast<std::size_t>(std::to_integer<unsigned>(bytes[at / 8]) >> (at % 8) & 1u) << b;
        out += kDigits[digit];
    }
    return out;
}

bool pluginTrack(const Node& track)
{
    const auto mode = string(&track, "trackMode");
    return property(&track, kId) != nullptr && (mode.empty() || mode == "Sample" || mode == "TrackMode_Sample");
}

// Calls `use` for each PLUGIN track of the sixteen scenes.
template <typename Tree, typename Use>
void eachTrack(Tree& root, Use&& use, bool includeNew = false)
{
    for (auto& scene : root.children)
        if (indexed(scene, "SceneData", base::kScenes))
            for (auto& track : scene.children)
                if (indexed(track, "TrackData", base::kTracks) && (includeNew || pluginTrack(track)))
                    use(track, *splitSuffix(scene.type).second, *splitSuffix(track.type).second);
}

model::PluginInstrument instrumentOf(const Node& track, bool& unreadable)
{
    model::PluginInstrument out;
    out.id = string(&track, kId);
    out.name = string(&track, kName);
    out.bypass = integer(&track, "sp16xPluginBypass") != 0;
    store::codec::migrateProjectPlugin(out);
    if (const auto text = string(&track, kState); ! text.empty() && ! out.id.empty())
    {
        const auto state = readBlock(text);
        unreadable = ! state;
        if (state && ! state->empty())
            out.state = base::Sha256::contentId(*state);
    }
    return out;
}

void set(Node& node, std::string_view key, std::string value)
{
    for (auto& [name, old] : node.props)
        if (name == key)
        {
            old = Var::ofString(std::move(value));
            return;
        }
    node.props.emplace_back(std::string(key), Var::ofString(std::move(value)));
}
void erase(Node& node, std::string_view key)
{
    std::erase_if(node.props, [&](const auto& p) { return p.first == key; });
}

// The key of a step without a PITCH lock does not follow the track's PITCH there. Here the lock counts from C4 too, so
// they agree while the track's own PITCH is 0.
bool pitchedNotes(const model::Scene& scene, int track)
{
    return std::ranges::any_of(scene.patterns, [&](const model::Pattern& p) {
        return std::ranges::any_of(p.locks, [&](const model::StepLock& l) {
            return l.track == track && l.slot == model::LockSlot::Pitch;
        });
    });
}
} // namespace

int restoreTristanPlugins(const Node& stock, model::Project& project, MigrationReport* report)
{
    int applied = 0;
    eachTrack(stock, [&](const Node& node, int s, int t) {
        auto& scene = project.scenes[static_cast<std::size_t>(s)];
        auto& track = scene.tracks[static_cast<std::size_t>(t)];
        if (track.type != model::TrackType::Sample)
            return;
        bool unreadable = false;
        track.type = model::TrackType::Plugin;
        track.plugin = instrumentOf(node, unreadable);
        track.midi.notes = model::MidiTrack {}.notes;
        track.midi.length = model::MidiTrack {}.length;
        track.midi.strum = 0;
        track.ampEnv.velocitySensitive = true; // it always plays the step's velocity
        ++applied;
        const auto where = trackPath(s, t);
        if (unreadable && report != nullptr)
        {
            report->add(Severity::Lost, where + "." + std::string(kState), "the plug-in's state", "its defaults",
                        "the state could not be read (kept in the source)", Evidence::Documented);
            report->unused("the sound of a plug-in");
        }
        if (track.playback.pitchCents != 0 && pitchedNotes(scene, t) && report != nullptr)
            report->add(Severity::Approx, where + ".sp16xPlugin", "PITCH locks above the track's PITCH", "PITCH locks above C4",
                        "the plug-in's notes with a PITCH lock are moved by the track's PITCH", Evidence::Documented);
    });
    return applied;
}

std::vector<std::pair<std::string, Bytes>> tristanPluginStates(const Node& stock, std::span<const std::byte> sidecar,
                                                              const model::Project& project)
{
    std::vector<std::string> wanted;
    for (const auto& scene : project.scenes)
        for (const auto& track : scene.tracks)
            if (track.type == model::TrackType::Plugin && track.plugin.state.starts_with(kContent))
                wanted.push_back(track.plugin.state);
    std::vector<std::pair<std::string, Bytes>> out;
    if (wanted.empty())
        return out;
    const auto take = [&](const Var& value) {
        auto state = value.t == Var::T::String ? readBlock(value.s) : std::nullopt;
        if (! state)
            return;
        const auto id = base::Sha256::contentId(*state);
        const auto name = std::string(kPluginStateFolder) + "/" + id.substr(kContent.size()) + ".clapstate";
        if (std::ranges::find(wanted, id) != wanted.end() && std::ranges::find(out, name, &std::pair<std::string, Bytes>::first) == out.end())
            out.emplace_back(name, std::move(*state));
    };
    eachTrack(stock, [&](const Node& node, int, int) {
        if (const auto* value = property(&node, kState))
            take(*value);
    });
    if (const auto kept = readContainer(sidecar))
        for (const auto& c : kept->children)
            for (const auto& p : c.children)
                if (c.type == "Ex" && p.type == "P" && string(&p, "k") == kState)
                    if (const auto* value = property(&p, "v"))
                        take(*value);
    return out;
}

void updateTristanPlugins(Node& tree, const model::Project& project, const std::filesystem::path& states, MigrationReport& report, int sourceScene)
{
    eachTrack(tree, [&](Node& node, int s, int t) {
        if (sourceScene >= 0 && (s != 0 || sourceScene >= base::kScenes))
            return;
        const auto& to = project.scenes[static_cast<std::size_t>(sourceScene < 0 ? s : sourceScene)].tracks[static_cast<std::size_t>(t)];
        const auto where = trackPath(s, t);
        if (to.type != model::TrackType::Plugin)
        {
            if (!property(&node, kId))
                return;
            erase(node, "sp16xPluginBypass");
            for (const auto key : {kId, kFile, kName, kState})
                erase(node, key);
            return;
        }
        bool unreadable = false;
        const auto from = instrumentOf(node, unreadable);
        const bool changed = to.plugin.id != from.id;
        if (changed || !property(&node, kId))
        {
            // EMBER16's CLAP registry resolves a missing filename by descriptor ID. Never
            // associate the previous plug-in's file or state with a replacement.
            set(node, kId, to.plugin.id);
            set(node, kName, to.plugin.name);
            erase(node, kFile);
            erase(node, kState);
        }
        if (to.plugin.bypass)
        {
            erase(node, "sp16xPluginBypass");
            node.props.emplace_back("sp16xPluginBypass", Var::ofBool(true));
        }
        else
            erase(node, "sp16xPluginBypass");
        // The original sidecar can still name the file and descriptor used before this project was imported.
        if (const auto* entry = store::codec::projectPluginRename(string(&node, kId)))
        {
            set(node, kId, from.id);
            set(node, kName, from.name);
            if (string(&node, kFile) == entry->oldFile)
                set(node, kFile, std::string(entry->file));
        }
        if (to.plugin.state == from.state)
        {
            if (changed && !to.plugin.state.empty())
                report.add(Severity::Lost, where + "." + std::string(kState), "previous instrument state", "",
                           "state belongs to another plug-in", Evidence::Observed);
            return;
        }
        if (to.plugin.state.empty())
            return erase(node, kState);
        if (!to.plugin.state.starts_with(kContent) || to.plugin.state.size() != kContent.size() + 64 ||
            to.plugin.state.find_first_not_of("0123456789abcdef", kContent.size()) != std::string::npos)
        {
            report.add(Severity::Lost, where + "." + std::string(kState), "invalid instrument state reference", "",
                       "state not exported", Evidence::Observed);
            return;
        }
        const auto file = states / (to.plugin.state.substr(kContent.size()) + ".clapstate");
        const auto bytes = base::os::readFile(file.string(), kMostState);
        if (bytes && base::Sha256::contentId(bytes.value()) == to.plugin.state)
            set(node, kState, writeBlock(bytes.value()));
        else
            report.add(Severity::Lost, where + "." + std::string(kState), "the plug-in's sound", "as it was in EMBER16",
                       "DriftOS's own state of the plug-in was not found", Evidence::Observed);
    }, true);
}
} // namespace services::interop::sp16
