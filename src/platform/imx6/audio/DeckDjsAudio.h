// Deck's DJS-1000 codec group behind the DriftOS audio HAL.
#pragma once

#include "base/threads/ThreadMap.h"
#include "hal/Audio.h"

#include <string_view>

namespace platform::imx6
{
struct DjsAudioState
{
    std::atomic<float> phonesLevel {0.25f};
    std::atomic<bool> live {false};
};

struct DjsAudioConfig
{
    std::string_view mainPcm, phonesPcm, lineInPcm;
    float mainGain, phonesGain;
    DjsAudioState& state;
};

base::Result<std::unique_ptr<hal::AudioDevice>> openDeckDjsAudio(hal::AudioDeviceInfo info,
                                                               const hal::AudioRequest& request,
                                                               const DjsAudioConfig& config,
                                                               const base::threads::ThreadMap& map);
} // namespace platform::imx6
