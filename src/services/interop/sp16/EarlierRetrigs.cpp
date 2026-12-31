#include "services/interop/sp16/EarlierRetrigs.h"

#include "base/RetriggerRates.h"
#include "services/interop/sp16/Importer.h"
#include "services/interop/sp16/PrjBundle.h"
#include "services/interop/sp16/StepMatrix.h"
#include "services/interop/sp16/StockIR.h"
#include "services/universal/sp16app/TristanFields.h"
#include "services/universal/sp16app/TristanSidecar.h"

#include <algorithm>
#include <array>
#include <bit>
#include <bitset>
#include <map>
#include <memory>
#include <string_view>

namespace services::interop::sp16
{
namespace fs = std::filesystem;
namespace
{
constexpr auto kSpeed = model::LockSlot::RetriggerSpeed;
using Tracks = std::bitset<base::kTracks>;
using StepBits = std::array<std::uint64_t, base::kTracks>; // the steps of a stock pattern that hold something, by track

struct Speed // of the stock file, as the project's importer read it and as this one does
{
    int was = model::SequencerSettings {}.retriggerSpeed, is = was;
};

struct StockTrack
{
    std::string_view sample; // its URL
    int count = 1;
    Speed speed;
    bool retriggers = false; // on its own RETRIGGER CNT or on that of a step
};

struct StockPattern
{
    StepBits steps {};
    std::map<std::pair<std::size_t, int>, Speed> speeds; // the locks, by track and step
};

struct StockScene
{
    std::array<StockTrack, base::kTracks> tracks;
    std::array<StockPattern, base::kPatterns> patterns;
};
using StockScenes = std::array<StockScene, base::kScenes>;

// What `file` says about retriggers. The words of a pattern that cannot be read are left out, as the import leaves them.
std::unique_ptr<StockScenes> retrigsOf(const ir::Project& file, int importer)
{
    constexpr std::size_t kCountSlot = 11, kSpeedSlot = 12; // the lock words, on every kind of track
    constexpr int kFormatVersion = 3;
    StockProjectLayout earlier;
    earlier.retrig = importer < kNineRetrigsImporterVersion ? StockRetrigLayout::SixSteps : StockRetrigLayout::Steps;
    if (importer < kStockSequencerImporterVersion)
        earlier.sequencer = StockSequencerLayout::Legacy;
    const int lastRate = earlier.retrig == StockRetrigLayout::SixSteps ? 5 : base::retrig::kCount - 1;
    const auto version = file.props.versionNo ? static_cast<int>(*file.props.versionNo) : kFormatVersion;
    auto out = std::make_unique<StockScenes>();
    for (std::size_t s = 0; s < base::kScenes; ++s)
    {
        const auto& scene = file.scenes[s];
        if (! scene)
            continue;
        auto& to = (*out)[s];
        for (std::size_t t = 0; t < base::kTracks; ++t)
        {
            const auto& track = scene->tracks[t];
            if (! track)
                continue;
            if (track->playback && track->playback->url)
                to.tracks[t].sample = *track->playback->url;
            if (! track->seq)
                continue;
            if (const auto& count = track->seq->retriggerCount)
                to.tracks[t].count = static_cast<int>(std::clamp<std::int64_t>(*count, 1, 16));
            to.tracks[t].retriggers = to.tracks[t].count > 1;
            auto& speed = to.tracks[t].speed;
            if (const auto& value = track->seq->retriggerSpeed)
                speed = {readRetrigSpeed(*value, earlier.retrig).value_or(speed.was),
                         readRetrigSpeed(*value, StockRetrigLayout::Stock).value_or(speed.is)};
        }
        for (std::size_t p = 0; p < base::kPatterns; ++p)
        {
            const auto& pattern = scene->patterns[p];
            if (! pattern || ! pattern->steps || (version == kFormatVersion && pattern->steps->bin == emptySteps()))
                continue;
            const auto records = readSteps(pattern->steps->bin, version);
            if (! records)
                continue;
            for (std::size_t t = 0; t < base::kTracks; ++t)
                for (int step = 0; step < kStepCount; ++step)
                {
                    const auto& record = records.value()[recordIndex(step, static_cast<int>(t))];
                    const bool locks = record.hasLocks();
                    if (record.programmed() || locks)
                        to.patterns[p].steps[t] |= std::uint64_t {1} << step;
                    if (! locks)
                        continue;
                    if (const auto& word = record.slots[kCountSlot]; ! word.empty && word.value22 > 1)
                        to.tracks[t].retriggers = true;
                    if (const auto& word = record.slots[kSpeedSlot]; ! word.empty)
                        to.patterns[p].speeds[{t, step}] = {std::clamp(readRetrigSpeed(word.value22, earlier), 0, lastRate),
                                                            readRetrigSpeed(word.value22, {})};
                }
        }
    }
    return out;
}

Tracks retriggering(const model::Scene& scene) noexcept
{
    Tracks out;
    for (std::size_t t = 0; t < base::kTracks; ++t)
        out[t] = scene.tracks[t].seq.retriggerCount > 1 || std::ranges::any_of(scene.patterns, [t](const auto& pattern) {
                     return std::ranges::any_of(pattern.cells[t], [](const auto& cell) { return cell.retrig > 1; });
                 });
    for (const auto& pattern : scene.patterns)
        for (const auto& lock : pattern.locks)
            if (lock.slot == model::LockSlot::RetriggerCount && lock.value > 1 && lock.track < base::kTracks)
                out.set(lock.track);
    return out;
}

StepBits stepsOf(const model::Pattern& pattern) noexcept
{
    StepBits out {};
    for (std::size_t t = 0; t < base::kTracks; ++t)
        for (std::size_t step = 0; step < static_cast<std::size_t>(kStepCount); ++step)
            if (pattern.cells[t][step].trig != model::Trig::Off)
                out[t] |= std::uint64_t {1} << step;
    return out;
}

struct Likeness // of steps here to steps of the file
{
    int shared = 0, stock = 0, all = 0;
    void add(std::uint64_t here, std::uint64_t there) noexcept
    {
        shared += std::popcount(here & there);
        stock += std::popcount(there);
        all += std::popcount(here | there);
    }
    bool above(const Likeness& o) const noexcept { return shared * std::max(o.all, 1) > o.shared * std::max(all, 1); }
};
enum class Holds : std::uint8_t { HalfOfThePart, HalfOfBoth }; // a scene or track may have more patterns now than its part had

// Which of the `count` parts of the file is most like a part of the project: `home`, unless another is more like it.
template <typename Of> std::size_t mostAlike(std::size_t count, std::size_t home, Holds least, Of likeness)
{
    auto best = home;
    Likeness most = likeness(home);
    for (std::size_t i = 0; i < count; ++i)
        if (const Likeness l = likeness(i);
            l.shared > 0 && 2 * l.shared >= (least == Holds::HalfOfBoth ? l.all : l.stock) && l.above(most))
        {
            best = i;
            most = l;
        }
    return best;
}

// Corrects the speeds of scene `s`; returns how many changed.
int correct(model::Scene& scene, std::size_t s, const StockScenes& file)
{
    constexpr std::size_t kTracks = base::kTracks, kPatterns = base::kPatterns;
    std::array<StepBits, kPatterns> steps;
    for (std::size_t p = 0; p < kPatterns; ++p)
        steps[p] = stepsOf(scene.patterns[p]);
    const auto from = mostAlike(file.size(), s, Holds::HalfOfThePart, [&](std::size_t other) {
        Likeness l;
        for (std::size_t p = 0; p < kPatterns; ++p)
            for (std::size_t t = 0; t < kTracks; ++t)
                l.add(steps[p][t], file[other].patterns[p].steps[t]);
        return l;
    });
    const auto here = retriggering(scene);
    // Where the file does not retrigger, the retriggers were made here, at the speed they play.
    const auto stockTrack = [&](std::size_t place, std::size_t t) -> const StockTrack* {
        const auto& track = file[place / kTracks].tracks[place % kTracks];
        return ! here[t] || track.retriggers ? &track : nullptr;
    };
    int count = 0;
    const auto set = [&count](auto& value, int speed) {
        count += static_cast<int>(value) != speed;
        value = speed;
    };
    std::array<std::size_t, kTracks> origins {}; // the track of the file: its scene × kTracks + its number
    for (std::size_t t = 0; t < kTracks; ++t)
    {
        auto& track = scene.tracks[t];
        const std::string_view sample = track.playback.sample;
        origins[t] = from * kTracks + t;
        if (here[t] && sample.starts_with("sp16:")) // it went with its sample
            origins[t] = mostAlike(file.size() * kTracks, origins[t], Holds::HalfOfThePart, [&](std::size_t other) {
                Likeness l;
                const auto& there = file[other / kTracks];
                if (there.tracks[other % kTracks].sample == sample.substr(5))
                    for (std::size_t p = 0; p < kPatterns; ++p)
                        l.add(steps[p][t], there.patterns[p].steps[other % kTracks]);
                return l;
            });
        for (const auto place : {origins[t], s * kTracks + t})
            if (const auto* stock = stockTrack(place, t); stock != nullptr && track.seq.retriggerSpeed == stock->speed.was)
            {
                set(track.seq.retriggerSpeed, stock->speed.is);
                break;
            }
    }
    for (std::size_t p = 0; p < kPatterns; ++p)
    {
        auto& locks = scene.patterns[p].locks;
        if (std::ranges::none_of(locks, [](const auto& lock) { return lock.slot == kSpeed; }))
            continue;
        const auto like = mostAlike(file.size() * kPatterns, from * kPatterns + p, Holds::HalfOfBoth, [&](std::size_t other) {
            Likeness l;
            for (std::size_t t = 0; t < kTracks; ++t)
                l.add(steps[p][t], file[other / kPatterns].patterns[other % kPatterns].steps[t]);
            return l;
        });
        for (auto& lock : locks)
        {
            if (lock.slot != kSpeed || lock.rollShape != 0 || lock.track >= kTracks)
                continue;
            struct Place
            {
                std::size_t scene, pattern, track;
            };
            const auto origin = origins[lock.track];
            for (const auto& place : {Place {like / kPatterns, like % kPatterns, lock.track},
                                      Place {origin / kTracks, p, origin % kTracks}, Place {s, p, lock.track}})
            {
                const auto& speeds = file[place.scene].patterns[place.pattern].speeds;
                if (const auto there = speeds.find({place.track, lock.step});
                    there != speeds.end() && lock.value == there->second.was &&
                    stockTrack(place.scene * kTracks + place.track, lock.track) != nullptr)
                {
                    set(lock.value, there->second.is);
                    break;
                }
            }
        }
    }
    return count;
}

// DriftOS's settings, or the name of them that EMBER16's sidecar keeps.
bool holdsDriftSettings(const Node& node)
{
    return std::ranges::any_of(node.props, [](const auto& prop) {
               return prop.first == kInlineExtras || (prop.second.t == Var::T::String && prop.second.s == kInlineExtras);
           }) || std::ranges::any_of(node.children, holdsDriftSettings);
}

bool holdsTristanEffect(const Node& node)
{
    return tristan::ownEffect(tristan::string(&node, "effectType")) || std::ranges::any_of(node.children, holdsTristanEffect);
}

// The project was made in DriftOS and came as a package: it has the settings in the file, or had them beside it. The
// bundle keeps those beside it like the ones it made of EMBER16's.
bool madeHere(const ExportSource& source, const fs::path& bundle)
{
    if (source.tree->prop(kInlineExtras) != nullptr)
        return true;
    if (! source.foreignSidecar.empty())
    {
        const auto foreign = readContainer(source.foreignSidecar);
        return foreign && holdsDriftSettings(foreign.value());
    }
    std::error_code ec;
    const auto own = fs::file_size(bundle / kOriginalSidecarFile, ec);
    return ! ec && own > 0 && ! holdsTristanSettings(*source.tree) && ! holdsTristanEffect(*source.tree);
}
} // namespace

int correctRetrigSpeeds(store::OpenedProject& opened, const fs::path& bundle)
{
    auto& project = *opened.project;
    auto& corrected = project.origin.stockRetrigs;
    if (project.origin.format != "sp16-prj" || project.origin.importer >= kStockRetrigImporterVersion ||
        corrected == kAllStockRetrigs ||
        std::ranges::none_of(project.scenes, [](const auto& scene) { return retriggering(scene).any(); }))
        return 0;
    const auto source = readExportSource(project, bundle);
    if (! source || ! source->tree || madeHere(source.value(), bundle))
        return 0;
    const auto file = std::make_unique<ir::Project>();
    MigrationReport report;
    if (! ir::read(*source->tree, *file, report))
        return 0;
    const auto stock = retrigsOf(*file, project.origin.importer);
    int count = 0;
    for (std::size_t s = 0; s < project.scenes.size(); ++s)
    {
        if ((corrected >> s & 1) != 0)
            continue;
        const int changed = correct(project.scenes[s], s, *stock);
        count += changed;
        if (opened.unreadScenes.test(s)) // it stays on the disk as it is, for the next open to correct
            continue;
        corrected |= 1 << s;
        opened.migrated.project = true;
        if (changed > 0)
            opened.migrated.scenes.set(s);
    }
    return count;
}
} // namespace services::interop::sp16
