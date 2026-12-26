#pragma once

#include "app/views/system/Chop.h"
#include "services/library/SamplePool.h"

namespace app::track
{
enum class Edit
{
    Save,
    Normalize,
    NormalizeWhole,
    NormalizeTake,
    FadeIn,
    FadeOut,
    Silence,
    ZeroSnap,
    Trim,
    AutoTrim,
    Reverse,
    Paul
};

struct SampleRender
{
    using Frame = std::int64_t;
    Edit op;
    services::library::SampleHandle sample;
    Frame start, length;
    dsp::stretch::PaulSettings paul{};
    bool normalize = true;

    bool trim() const { return op == Edit::Trim || op == Edit::AutoTrim; }
    Frame frames() const;
    std::uint64_t wavBytes() const;
    bool playsFromDrive() const;     // the edited sample is too long to load (services/library/LongSamples.h)
    std::size_t memoryBytes() const; // what it takes when it is loaded
    bool fits(std::int64_t available) const;
    // Worker only. Publishes a new file after a complete write and a final cancellation check.
    base::Result<std::filesystem::path> write(const std::filesystem::path& dir, const std::string& name,
                                              chop::Progress&) const;
};
} // namespace app::track
