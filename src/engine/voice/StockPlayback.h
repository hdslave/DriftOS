#pragma once

#include "dsp/SampleBuffer.h"
#include "engine/voice/InterpKernels.h"

#include <array>

namespace engine::voice
{
struct StockPlayback
{
    void resetFilters() noexcept { channels = {}; }
    void tone(float* const out[2], int frames, int channelCount, kernels::Fixed step) noexcept;

    // The fractional part of the last emitted frame, in the head's direction of travel.
    std::uint32_t phase = 0;

private:
    struct Channel
    {
        std::array<float, 2> input{};
        std::array<float, 2> output{};
        float dc = 0.0f;
    };
    std::array<Channel, 2> channels{};
    float gain = 1.0f;
};

kernels::Fixed readStockFrames(const dsp::SampleBuffer& buffer, kernels::Fixed pos, kernels::Fixed step,
                               float* const out[2], int frames) noexcept;
} // namespace engine::voice
