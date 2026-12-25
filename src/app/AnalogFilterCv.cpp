#include "app/AnalogFilterCv.h"

#include "base/Log.h"
#include "base/os/Time.h"
#include "base/os/WaitWord.h"
#include "engine/Engine.h"
#include "hal/Audio.h"

#include <cmath>

namespace app
{
bool AnalogFilterCv::start(const base::threads::ThreadMap& map, engine::Engine& engine, hal::AnalogLoop& board)
{
    stop();
    engine_ = &engine;
    stopping_.store(false, std::memory_order_relaxed);
    auto result = base::threads::spawn(
        map, base::threads::Role::DevMgr,
        [this, &engine, &board]
        {
            double smooth = -1.0;
            constexpr double kPanelIntervalMs = 8.0, kSlewMs = 50.0;
            constexpr std::int64_t kIdleNs = 1'000'000'000; // looks again once a second whatever happened
            const double coefficient = 1.0 - std::exp(-kPanelIntervalMs / kSlewMs);
            auto& turns = engine.analogFxTurns();
            for (;;)
            {
                const auto seen = turns.load(std::memory_order_acquire); // before everything it tells of
                if (stopping_.load(std::memory_order_relaxed))
                    break;
                const int cutoff = engine.analogFxHighpass();
                const int value = panel_.load(std::memory_order_relaxed);
                // Smooth panel pot moves. The insert has its own control rate, including fast modulation.
                if (smooth < 0.0 || cutoff >= 0)
                    smooth = static_cast<double>(cutoff >= 0 ? cutoff : value);
                else
                    smooth += coefficient * (static_cast<double>(value) - smooth);
                const bool arrived = board.setHighpassCv(static_cast<std::uint16_t>(std::lround(smooth)));
                // 500 Hz while an insert owns the DAC, including for the fastest (40 Hz) track LFO. A panel move is
                // smoothed at its own interval; once the DAC has it nothing changes until a knob or an insert says so.
                constexpr double kThere = 0.01; // a hundredth of a DAC step
                if (cutoff >= 0)
                    base::os::sleepForNs(2'000'000);
                else if (! arrived || std::abs(static_cast<double>(value) - smooth) > kThere)
                    base::os::sleepForNs(8'000'000);
                else
                    base::os::waitWhileEqual(turns, seen, kIdleNs);
            }
        },
        "filter-cv");
    if (! result)
    {
        APP_LOG_WARN("afs", "CV writer: %s", result.error().message.c_str());
        engine_ = nullptr;
        return false;
    }
    writer_ = std::move(result.value());
    return true;
}

void AnalogFilterCv::setPanelCutoff(int value) noexcept
{
    if (panel_.exchange(value, std::memory_order_relaxed) != value)
        wake();
}

void AnalogFilterCv::wake() noexcept
{
    if (engine_ == nullptr)
        return;
    auto& turns = engine_->analogFxTurns();
    turns.fetch_add(1, std::memory_order_release);
    base::os::wakeOne(turns);
}

void AnalogFilterCv::stop()
{
    stopping_.store(true, std::memory_order_relaxed);
    wake();
    writer_.join();
    engine_ = nullptr;
}
} // namespace app
