#include "app/AnalogFilterCv.h"

#include "base/Log.h"
#include "base/os/Time.h"
#include "engine/Engine.h"
#include "hal/Audio.h"

#include <cmath>

namespace app
{
bool AnalogFilterCv::start(const base::threads::ThreadMap& map, const engine::Engine& engine, hal::AnalogLoop& board)
{
    stop();
    stopping_.store(false, std::memory_order_relaxed);
    auto result = base::threads::spawn(
        map, base::threads::Role::DevMgr,
        [this, &engine, &board]
        {
            double smooth = -1.0;
            constexpr double kPanelIntervalMs = 8.0, kSlewMs = 50.0;
            const double coefficient = 1.0 - std::exp(-kPanelIntervalMs / kSlewMs);
            while (! stopping_.load(std::memory_order_relaxed))
            {
                const int cutoff = engine.analogFxHighpass();
                const int value = panel_.load(std::memory_order_relaxed);
                // Smooth panel pot moves. The insert has its own control rate, including fast modulation.
                if (smooth < 0.0 || cutoff >= 0)
                    smooth = static_cast<double>(cutoff >= 0 ? cutoff : value);
                else
                    smooth += coefficient * (static_cast<double>(value) - smooth);
                board.setHighpassCv(static_cast<std::uint16_t>(std::lround(smooth)));
                // 500 Hz while an insert owns the DAC, including for the fastest (40 Hz) track LFO.
                base::os::sleepForNs(cutoff >= 0 ? 2'000'000 : 8'000'000);
            }
        },
        "filter-cv");
    if (! result)
    {
        APP_LOG_WARN("afs", "CV writer: %s", result.error().message.c_str());
        return false;
    }
    writer_ = std::move(result.value());
    return true;
}

void AnalogFilterCv::stop()
{
    stopping_.store(true, std::memory_order_relaxed);
    writer_.join();
}
} // namespace app
