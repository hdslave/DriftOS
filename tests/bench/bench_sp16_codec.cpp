#include "bench/harness/Bench.h"

#include "platform/imx6/io/CodecMap.h"

#include <array>

BENCH(sp16_output_words, 25000)
{
    using namespace platform::imx6;
    constexpr int frames = 64;
    std::array<std::array<float, frames>, 8> signals{};
    std::array<const float*, 8> channels{};
    for (std::size_t ch = 0; ch < channels.size(); ++ch)
    {
        for (int frame = 0; frame < frames; ++frame)
            signals[ch][static_cast<std::size_t>(frame)] =
                0.03125f * static_cast<float>(frame - 32) + 0.031f * static_cast<float>(ch);
        channels[ch] = signals[ch].data();
    }
    std::array<std::int16_t, frames * boards::kMainPcmChannels> tdm{};
    std::array<std::int32_t, frames * 2> phones{};
    io::PhonesOutput phonesOutput;
    state.run(
        [&]
        {
            io::packTdm(channels, frames, boards::kTdmMap, -0.5f, tdm.data());
            phonesOutput.pack(channels[0], channels[1], frames, -0.5f, phones.data());
            bench::doNotOptimize(tdm.data());
            bench::doNotOptimize(phones.data());
        });
}
