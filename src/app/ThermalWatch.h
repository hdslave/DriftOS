// The SP-16 warns once at 80 °C and rearms below 75 °C. The sensor is read every five seconds.
// UI thread.
#pragma once

#include <cmath>
#include <optional>
#include <string>

namespace app
{
class ThermalWatch
{
public:
    static constexpr float kCautionC = 80.0f, kClearC = 75.0f;
    static constexpr double kPeriodMs = 5000.0;

    // The toast to show now, if any; `read` gives the temperature in °C (nullopt: no sensor).
    template <class Read> std::optional<std::string> poll(double nowMs, Read&& read)
    {
        if (nowMs < nextMs_)
            return std::nullopt;
        nextMs_ = nowMs + kPeriodMs;
        const std::optional<float> c = read();
        if (! c)
            return std::nullopt;
        if (hot_ && *c < kClearC)
            hot_ = false;
        else if (! hot_ && *c >= kCautionC)
        {
            hot_ = true;
            return "The processor is at " + std::to_string(std::lround(*c)) + "°C: let the unit cool down";
        }
        return std::nullopt;
    }
    bool hot() const noexcept { return hot_; }

private:
    double nextMs_ = 0.0;
    bool hot_ = false;
};
} // namespace app
