// The SP-16 high-pass DAC has one writer. Its control rate is independent of the GUI and the audio callback.
#pragma once

#include "base/threads/Spawn.h"

#include <atomic>

namespace engine { class Engine; }
namespace hal { class AnalogLoop; }

namespace app
{
class AnalogFilterCv
{
public:
    ~AnalogFilterCv() { stop(); }
    bool start(const base::threads::ThreadMap&, const engine::Engine&, hal::AnalogLoop&);
    void stop();
    void setPanelCutoff(int value) noexcept { panel_.store(value, std::memory_order_relaxed); }

private:
    std::atomic<int> panel_ {0};
    std::atomic<bool> stopping_ {false};
    base::os::Thread writer_;
};
} // namespace app
