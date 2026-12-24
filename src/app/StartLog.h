// Where a start's time goes: one log line with the milliseconds of each step (Bootstrap.cpp names them in order; a step
// runs from the end of the one before), up to the first picture on the screen and what waits until after it. It answers
// "why did this start take long?" from a log alone. UI thread.
#pragma once

#include "base/os/Time.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace app
{
class StartLog
{
public:
    static constexpr int kMaxSteps = 24;

    explicit StartLog(std::int64_t nowNs = base::os::monotonicNs()) noexcept : begunNs_(nowNs), lastNs_(nowNs) {}

    // The step that just ended. `name` must outlive the log (a literal).
    void step(const char* name, std::int64_t nowNs = base::os::monotonicNs()) noexcept
    {
        if (count_ < kMaxSteps)
            steps_[static_cast<std::size_t>(count_++)] = {name, nowNs - lastNs_};
        lastNs_ = nowNs;
    }
    // The first picture is on the screen.
    void picture(std::int64_t nowNs = base::os::monotonicNs()) noexcept
    {
        step("first picture", nowNs);
        pictureNs_ = nowNs - begunNs_;
        before_ = count_;
    }
    // "1440 ms to the first picture: platform 52, …, first picture 40; then MIDI ports 110, …"
    std::string text() const
    {
        std::string out = pictureNs_ < 0 ? "no picture yet" : milliseconds(pictureNs_) + " ms to the first picture";
        for (int i = 0; i < count_; ++i)
        {
            const auto& s = steps_[static_cast<std::size_t>(i)];
            out += i == 0 ? ": " : i == before_ ? "; then " : ", ";
            out += s.name;
            out += ' ' + milliseconds(s.ns);
        }
        return out;
    }

private:
    struct Step
    {
        const char* name = "";
        std::int64_t ns = 0;
    };
    static std::string milliseconds(std::int64_t ns) { return std::to_string((ns + 500'000) / 1'000'000); }

    std::array<Step, kMaxSteps> steps_ {};
    int count_ = 0, before_ = -1;
    std::int64_t begunNs_, lastNs_, pictureNs_ = -1;
};
} // namespace app
