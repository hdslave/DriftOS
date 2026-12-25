// For what a part of the app works out from the project and the settings alone: without it that is done again on every
// tick of the UI loop, 60 times a second, for the same answer. due() is true when one of the change counters it is given
// moved since it was last true, and on every kRecheck-th call anyway, so a change that no counter tells of still arrives.
// Message thread.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace app
{
template <std::size_t kCounters> class ChangeGate
{
public:
    static constexpr int kRecheck = 15; // a quarter of a second at 60 ticks a second

    bool due(const std::array<std::uint64_t, kCounters>& counters) noexcept
    {
        if (known_ && counters == last_ && ++calls_ < kRecheck)
            return false;
        known_ = true;
        last_ = counters;
        calls_ = 0;
        return true;
    }
    void again() noexcept { known_ = false; } // the next call is due: the work did not finish

private:
    std::array<std::uint64_t, kCounters> last_ {};
    int calls_ = 0;
    bool known_ = false;
};
} // namespace app
