#pragma once

#include "base/Result.h"
#include "dsp/stretch/PaulStretcher.h"

#include <cstdint>
#include <functional>

namespace app::chop
{
struct Progress;
using ReadAudio = std::function<base::Result<void>(int, float* const*)>;
using EmitAudio = std::function<bool(std::int64_t, int, const float*, const float*)>;

// Reads exactly the available input, pads the last analysis windows and emits only the requested prefix.
base::Result<void> renderPaulStretch(dsp::stretch::PaulStretcher&, dsp::stretch::PaulSettings, int channels,
                                     std::int64_t sourceFrames, std::int64_t outputFrames,
                                     const ReadAudio&, const EmitAudio&, Progress&);

// The reader zero-pads past the slice end. Only the requested prefix is rendered for audition.
base::Result<void> renderAudio(double rate, int channels, std::int64_t sourceFrames,
                               double durationRatio, double semitones, std::int64_t outputFrames,
                               ReadAudio read, const EmitAudio& emit, Progress&);
}
