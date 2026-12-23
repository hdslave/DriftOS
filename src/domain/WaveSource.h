// What TIME STRETCH WAVE's tables (engine/voice/wave/WaveTable.h) are built from: the tracks of a scene that need one,
// and the part of the sample a track's table holds. The live host (app/WaveTables.h) and RENDER AUDIO (domain/Render.h)
// both ask here, so a file plays the tables the pads play. Message thread.
#pragma once

#include <cstdint>

namespace dsp
{
struct SampleBuffer;
}
namespace model
{
struct Playback;
struct Scene;
} // namespace model

namespace domain::wave
{
// Tracks with equal sources play one table.
struct Source
{
    const dsp::SampleBuffer* buffer = nullptr; // null = no table
    std::uint64_t contentId = 0;
    std::int64_t frames = 0, start = 0, length = 0;
    int size = 0; // the FRAME SIZE knob
    friend bool operator== (const Source&, const Source&) = default;
};

// The tracks of a scene that play WAVE (bit t): those whose TIME STRETCH is WAVE, and those that a step lock or a
// recorded lane of TIME STRETCH sets to WAVE.
std::uint16_t tracksOf(const model::Scene& scene) noexcept;
// The region (START, LENGTH) and FRAME SIZE of a track over the sample it holds; no buffer = no table.
Source sourceOf(const model::Playback& playback, const dsp::SampleBuffer* buffer) noexcept;
} // namespace domain::wave
