// A stock project that retriggers, and the bundle that an importer before 18 made of it: RETRIGGER SPEED four times too
// fast (interop/sp16/EarlierRetrigs.h).
#pragma once

#include "services/interop/sp16/Importer.h"
#include "services/interop/sp16/PrjBundle.h"
#include "services/interop/sp16/StepMatrix.h"
#include "services/interop/sp16/ValueTreeCodec.h"
#include "services/store/Bundle.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace interop_test
{
struct RetrigTrack
{
    int count, speed;                                        // of the track, the speed as a packed fraction of a beat
    int stepCount, stepSpeed, otherSpeed;                    // on the first step of patterns 1 and 2; -1: none
    std::size_t steps = 64;                                  // of each pattern, the first so many
};

inline services::interop::sp16::Node retrigScene(int index, const std::string& name, const std::vector<RetrigTrack>& tracks,
                                                 const std::vector<std::vector<int>>& patterns)
{
    using namespace services::interop::sp16;
    Node scene {"SceneData" + std::to_string(index), {{"name", Var::ofString(name)}}, {}};
    for (std::size_t t = 0; t < tracks.size(); ++t)
        scene.children.push_back({"TrackData" + std::to_string(t), {},
            {{"PlaybackData",
              {{"audioSourceUrl", Var::ofString(name.empty() ? "" : "$Int0/%Smp/" + name + std::to_string(t) + ".wav")}}, {}},
             {"SequencerData", {{"retriggerCount", Var::ofInt(tracks[t].count)}, {"retriggerSpeed", Var::ofInt(tracks[t].speed)}}, {}}}});
    for (std::size_t p = 0; p < patterns.size(); ++p)
    {
        std::vector records(kStepCount * kTrackCount, StepRecord::emptyRecord());
        for (std::size_t t = 0; t < tracks.size(); ++t)
            for (const int step : std::span(patterns[p]).first(std::min(patterns[p].size(), tracks[t].steps)))
            {
                const int track = static_cast<int>(t), speed = p == 0 ? tracks[t].stepSpeed : tracks[t].otherSpeed;
                auto& record = records[recordIndex(step, track)];
                record.trigger = track;
                record.value2 = step;
                record.typeFlags = 15;
                if (step == patterns[p].front() && tracks[t].stepCount >= 0)
                    record.slots[11] = {0, tracks[t].stepCount, 11, false};
                if (step == patterns[p].front() && speed >= 0)
                    record.slots[12] = {0, speed, 12, false};
            }
        scene.children.push_back({"PatternData" + std::to_string(p), {{"Steps", Var::ofBinary(encodeSteps(records))}}, {}});
    }
    return scene;
}

// Scene 1 has two patterns and a sample on each of six tracks: tracks 0, 1 and 4 retrigger, 2 on its first step only, 3 and
// 5 not at all, though they have a speed. The first step has a speed of its own on all but track 3. Scene 2 has steps, and
// retriggers nothing. Scene 8 is scene 1 at other speeds. Scene 9 has two patterns with the same steps, at other speeds.
// Scene 10 has another beat on the samples of scene 1, and scene 11 has no samples.
inline services::interop::sp16::Node retrigStock()
{
    using namespace services::interop::sp16;
    constexpr int kBeat = 65536; // a packed fraction of a beat: 1 / n
    return {"ProjectData", {{"versionNo", Var::ofInt(3)}},
            {retrigScene(0, "roll",
                         {{3, kBeat + 4, -1, 4, 6}, {4, kBeat + 8, -1, 4, 2}, {1, kBeat + 16, 3, 0, 4}, {1, kBeat + 4, -1, -1, -1},
                          {2, kBeat + 2, -1, 4, 6}, {1, kBeat + 4, -1, 4, 6}},
                         {{0, 8, 16, 24}, {0, 4, 12, 20, 28}}),
             retrigScene(1, "plain", {{1, kBeat + 8, -1, -1, -1}, {1, kBeat + 8, -1, -1, -1}, {1, kBeat + 8, -1, -1, -1}},
                         {{2, 10, 18}, {3, 7}}),
             retrigScene(7, "roll",
                         {{3, kBeat + 8, -1, 8, 2}, {4, kBeat + 2, -1, 2, 4}, {1, kBeat + 8, 3, 2, 8}, {1, kBeat + 8, -1, -1, -1},
                          {2, kBeat + 4, -1, 8, 2}, {1, kBeat + 8, -1, 8, 2}},
                         {{0, 8, 16, 24}, {0, 4, 12, 20, 28}}),
             retrigScene(8, "twin", {{2, kBeat + 4, -1, 4, 8}, {2, kBeat + 8, -1, 8, 4}}, {{0, 6, 22}, {0, 6, 22}}),
             retrigScene(9, "roll", {{3, kBeat + 8, -1, 2, 8}, {4, kBeat + 4, -1, 8, 4}}, {{1, 9, 17}, {5, 13}}),
             retrigScene(10, "", {{3, kBeat + 4, -1, 4, 8}, {4, kBeat + 4, -1, 8, 4}}, {{3, 11, 19}, {7, 15}})}};
}

// The project as the importer of that version read `stock`.
inline std::unique_ptr<model::Project> readBy(int importer, const services::interop::sp16::Node& stock)
{
    using namespace services::interop::sp16;
    StockProjectLayout layout;
    if (importer < kStockRetrigImporterVersion)
        layout.retrig = importer < kNineRetrigsImporterVersion ? StockRetrigLayout::SixSteps : StockRetrigLayout::Steps;
    if (importer < kStockSequencerImporterVersion)
        layout.sequencer = StockSequencerLayout::Legacy;
    auto read = importTree(stock, {.layout = layout});
    REQUIRE(read);
    if (importer < kNineRetrigsImporterVersion) // it had six rates
        for (auto& scene : read->project->scenes)
            for (auto& pattern : scene.patterns)
                for (auto& lock : pattern.locks)
                    if (lock.slot == model::LockSlot::RetriggerSpeed)
                        lock.value = std::min(lock.value, 5.0);
    return std::move(read->project);
}

// `bundle` as that version left it after the import.
inline std::unique_ptr<model::Project> importedBy(int importer, const services::interop::sp16::Node& stock,
                                                  const std::filesystem::path& bundle, std::span<const std::byte> sidecar = {})
{
    using namespace services::interop::sp16;
    auto now = importPrjBytes(writeContainer(stock), "Rolls.prj", bundle, {}, sidecar);
    REQUIRE(now);
    auto project = readBy(importer, stock);
    project->origin = now->project->origin;
    project->origin.importer = importer;
    REQUIRE(services::store::saveBundle(*project, bundle));
    return project;
}
} // namespace interop_test
