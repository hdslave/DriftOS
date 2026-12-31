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
#include <optional>
#include <string_view>
#include <vector>

namespace services::interop::sp16
{
namespace fs = std::filesystem;
namespace
{
constexpr auto kSpeed = model::LockSlot::RetriggerSpeed, kCount = model::LockSlot::RetriggerCount;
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
    struct Lock : Speed
    {
        int count = 0; // the RETRIGGER CNT of its step, if that is locked
    };
    std::map<std::pair<std::size_t, int>, Lock> speeds; // by track and step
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
    const bool known = file.props.versionNo && stepLayout(static_cast<int>(*file.props.versionNo)) != nullptr;
    const int version = known ? static_cast<int>(*file.props.versionNo) : kFormatVersion; // as the import reads others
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
                    if (const auto &word = record.slots[kSpeedSlot], &count = record.slots[kCountSlot]; ! word.empty)
                        to.patterns[p].speeds[{t, step}] = {{std::clamp(readRetrigSpeed(word.value22, earlier), 0, lastRate),
                                                             readRetrigSpeed(word.value22, {})},
                                                            count.empty ? 0 : count.value22};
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
            if (lock.slot == kCount && lock.value > 1 && lock.track < base::kTracks)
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
    int shared = 0, used = 0, all = 0; // `used`: on the tracks of patterns that the file uses. More may have been added since
    void add(std::uint64_t here, std::uint64_t there) noexcept
    {
        const int both = std::popcount(here | there);
        shared += std::popcount(here & there);
        used += there != 0 ? both : 0;
        all += both;
    }
    bool half() const noexcept { return shared > 0 && 2 * shared >= used; }
    bool above(const Likeness& o) const noexcept { return shared * std::max(o.all, 1) > o.shared * std::max(all, 1); }
};

// Which of the `count` parts of the file a part of the project came from: `home`, unless the steps of another are more
// alike. Of parts that are as alike it is the one with the most speeds that are still here.
template <typename Steps, typename Speeds>
std::size_t originOf(std::size_t count, std::size_t home, Steps steps, Speeds speeds)
{
    auto best = home;
    Likeness most = steps(home);
    for (std::size_t i = 0; i < count; ++i)
        if (const Likeness l = steps(i); i != best && l.half() &&
                                         (l.above(most) || (! most.above(l) && speeds(i) > speeds(best))))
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
    struct Lock
    {
        std::size_t pattern, track;
        model::StepLock* lock;
    };
    std::vector<Lock> locks;
    std::array<StepBits, kPatterns> steps;
    std::array<std::optional<std::string_view>, kTracks> samples; // as the file names them; none: not of the file
    for (std::size_t p = 0; p < kPatterns; ++p)
    {
        steps[p] = stepsOf(scene.patterns[p]);
        for (auto& lock : scene.patterns[p].locks)
            if (lock.slot == kSpeed && lock.rollShape == 0 && lock.track < kTracks)
                locks.push_back({p, lock.track, &lock});
    }
    for (std::size_t t = 0; t < kTracks; ++t)
        if (const std::string_view sample = scene.tracks[t].playback.sample; sample.empty() || sample.starts_with("sp16:"))
            samples[t] = sample.substr(sample.empty() ? 0 : 5);
    // The file's speed for a lock, and whether a speed is that one: as it was read then, or at its own place (`home`) also
    // as it is right, since someone may have put it right by hand.
    const auto ofLock = [](const Lock& lock, const StockPattern& there, std::size_t track) -> const StockPattern::Lock* {
        const auto it = there.speeds.find({track, lock.lock->step});
        return it != there.speeds.end() ? &it->second : nullptr;
    };
    const auto isLock = [&](const Lock& lock, const StockPattern& there, std::size_t track, bool home) {
        const auto* speed = ofLock(lock, there, track);
        return speed != nullptr && (lock.lock->value == speed->was || (home && lock.lock->value == speed->is));
    };
    const auto isTrack = [&](std::size_t t, const StockTrack& there, bool home) {
        const int speed = scene.tracks[t].seq.retriggerSpeed;
        return speed == there.speed.was || (home && speed == there.speed.is);
    };

    const auto from = originOf(
        file.size(), s,
        [&](std::size_t other) {
            Likeness l;
            int sampled = 0, kept = 0; // a beat like it on other samples is another one
            for (std::size_t t = 0; t < kTracks; ++t)
            {
                const auto& sample = file[other].tracks[t].sample;
                const int before = l.used;
                for (std::size_t p = 0; p < kPatterns; ++p)
                    l.add(steps[p][t], file[other].patterns[p].steps[t]);
                if (sample.empty() || l.used == before)
                    continue;
                ++sampled;
                kept += samples[t] == sample;
            }
            return kept > 0 && 2 * kept >= sampled ? l : Likeness {0, l.used, l.all};
        },
        [&](std::size_t other) {
            int n = 0;
            for (std::size_t t = 0; t < kTracks; ++t)
                n += isTrack(t, file[other].tracks[t], other == s);
            return n;
        });
    const auto here = retriggering(scene);
    // Where the file does not retrigger, the retriggers were made here, at the speed they play.
    const auto madeHere = [&](std::size_t t, const StockTrack& there) { return here[t] && ! there.retriggers; };
    int count = 0;
    const auto set = [&count](auto& value, int speed) {
        count += static_cast<int>(value) != speed;
        value = speed;
    };
    std::array<std::size_t, kTracks> origins {}; // the track of the file: its scene × kTracks + its number
    const auto trackAt = [&](std::size_t place) -> const StockTrack& { return file[place / kTracks].tracks[place % kTracks]; };
    for (std::size_t t = 0; t < kTracks; ++t)
    {
        origins[t] = from * kTracks + t;
        if (here[t] && samples[t] && ! samples[t]->empty()) // it went with its sample
            origins[t] = originOf(
                file.size() * kTracks, origins[t],
                [&](std::size_t other) {
                    Likeness l;
                    if (trackAt(other).sample == samples[t])
                        for (std::size_t p = 0; p < kPatterns; ++p)
                            l.add(steps[p][t], file[other / kTracks].patterns[p].steps[other % kTracks]);
                    return l;
                },
                [&](std::size_t other) {
                    const bool home = other == s * kTracks + t;
                    return std::ranges::count_if(locks, [&](const Lock& lock) {
                               return lock.track == t &&
                                      isLock(lock, file[other / kTracks].patterns[lock.pattern], other % kTracks, home);
                           }) + isTrack(t, trackAt(other), home);
                });
        for (const auto place : {origins[t], s * kTracks + t})
            if (const auto& speed = trackAt(place).speed;
                scene.tracks[t].seq.retriggerSpeed == speed.was && ! madeHere(t, trackAt(place)))
            {
                set(scene.tracks[t].seq.retriggerSpeed, speed.is);
                break;
            }
    }
    std::array<std::size_t, kPatterns> patterns {}; // the pattern of the file: its scene × kPatterns + its number
    const auto patternAt = [&](std::size_t place) -> const StockPattern& {
        return file[place / kPatterns].patterns[place % kPatterns];
    };
    for (std::size_t p = 0; p < kPatterns; ++p)
        if (std::ranges::any_of(locks, [p](const Lock& lock) { return lock.pattern == p; }))
            patterns[p] = originOf(
                file.size() * kPatterns, from * kPatterns + p,
                [&](std::size_t other) {
                    Likeness l;
                    for (std::size_t t = 0; t < kTracks; ++t)
                        l.add(steps[p][t], patternAt(other).steps[t]);
                    // One step among others says little, unless it has the file's RETRIGGER CNT too.
                    const bool own = other == from * kPatterns + p;
                    const bool same = l.shared != 1 || l.all <= 2 || own || std::ranges::any_of(locks, [&](const Lock& lock) {
                        const auto* there = lock.pattern == p ? ofLock(lock, patternAt(other), lock.track) : nullptr;
                        const auto* locked = scene.patterns[p].lock(lock.lock->step, lock.lock->track, kCount);
                        return there != nullptr && there->count == (locked != nullptr ? locked->value : 0);
                    });
                    return same ? l : Likeness {0, l.used, l.all};
                },
                [&](std::size_t other) {
                    return std::ranges::count_if(locks, [&](const Lock& lock) {
                        return lock.pattern == p && isLock(lock, patternAt(other), lock.track, other == s * kPatterns + p);
                    });
                });
    for (const auto& lock : locks)
    {
        struct Place
        {
            std::size_t scene, pattern, track;
        };
        const auto like = patterns[lock.pattern], origin = origins[lock.track];
        for (const auto& place : {Place {like / kPatterns, like % kPatterns, lock.track},
                                  Place {origin / kTracks, lock.pattern, origin % kTracks}, Place {s, lock.pattern, lock.track}})
        {
            const auto& there = file[place.scene];
            if (const auto* speed = ofLock(lock, there.patterns[place.pattern], place.track);
                speed != nullptr && lock.lock->value == speed->was && ! madeHere(lock.track, there.tracks[place.track]))
            {
                set(lock.lock->value, speed->is);
                break;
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
bool madeInDriftOS(const ExportSource& source, const fs::path& bundle)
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
    if (! source || ! source->tree || madeInDriftOS(source.value(), bundle))
        return 0;
    const auto file = std::make_unique<ir::Project>();
    MigrationReport report;
    if (! ir::read(*source->tree, *file, report))
        return 0;
    const auto stock = retrigsOf(*file, project.origin.importer);
    int count = 0;
    for (std::size_t s = 0; s < project.scenes.size(); ++s)
    {
        if ((corrected >> s & 1) != 0 || opened.unreadScenes.test(s)) // it waits until it can be read whole
            continue;
        const int changed = correct(project.scenes[s], s, *stock);
        count += changed;
        corrected |= 1 << s;
        opened.migrated.project = true;
        if (changed > 0)
            opened.migrated.scenes.set(s);
    }
    return count;
}
} // namespace services::interop::sp16
