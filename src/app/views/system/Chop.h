#pragma once

#include "base/Result.h"

#include <atomic>
#include <filesystem>
#include <string_view>
#include <vector>

namespace app::chop
{
enum class Mode { Equal, BeatGrid, Transient, Manual };

struct Options
{
    Mode mode = Mode::Equal;
    int parts = 16;
    double bpm = 120.0;
    double beats = 1.0;
    double firstSeconds = 0.0;
    int sensitivity = 50;
    bool normalize = false;
    bool zeroSnap = false;
    std::vector<double> cutsSeconds;
};

struct Progress
{
    std::atomic<bool> cancelled {false};
    std::atomic<float> fraction {0.0f};
};

struct Output
{
    std::filesystem::path folder;
    int files = 0;
    int over64Seconds = 0;
};

// Worker thread. Stages and publishes one new folder of WAV slices, leaving the input file untouched.
base::Result<Output> exportSlices(const std::filesystem::path& input, const std::filesystem::path& directory,
                                  const Options&, Progress&);
base::Result<std::filesystem::path> normalizeCopy(const std::filesystem::path& input, Progress&);
base::Result<std::vector<double>> parseCuts(std::string_view text);
} // namespace app::chop
