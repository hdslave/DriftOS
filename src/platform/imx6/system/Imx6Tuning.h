// The unit's system tuning (plan §7.1): the unit's core map (audio alone on core 1, the engine's helpers on core 3, the
// control threads on core 2, UI and render on core 0), the core mask widened (the boot scripts start us on core 0),
// the interrupts placed beside their threads (io/IrqPlan.h), the panel's and the strip's transfer kthreads moved to the
// control core once they exist, memory locked. restore() gives every moved interrupt back the cores it had.
//
// Locking the memory reads the whole program from the stick, more than half a second of waiting. A thread of its own
// does it from apply() on, while the start goes on with what needs the processor; finish() waits for the rest of it.
//
// Settings: realtime=off, thread_map=…, irq_pinning=0 (leave the interrupts alone), lock_memory=0.
#pragma once

#include "base/os/Thread.h"
#include "hal/Platform.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace platform::imx6
{
class Imx6Tuning final : public hal::SystemTuning
{
public:
    explicit Imx6Tuning(const hal::PlatformSettings& settings, std::string procRoot = "/proc")
        : settings_(settings), proc_(std::move(procRoot))
    {
    }
    base::threads::ThreadMap threadMap() const override { return base::threads::unitThreadMap(); }
    hal::TuningReport apply(base::threads::ThreadMap& map) override;
    std::string finish() override;
    void restore() noexcept override;

    // Moves the panel's and the strip's FIFO transfer kthreads onto `cores` (bit n = core n); how many moved.
    int pinInputDriverThreads(std::uint64_t cores) noexcept;

private:
    hal::PlatformSettings settings_;
    std::string proc_;
    std::vector<std::pair<int, std::string>> movedIrqs_; // the interrupt and its smp_affinity before the move
    bool locks_ = false, locked_ = false;                 // apply() began to lock the memory; how that ended
    base::os::Thread locker_;                             // last: joined before what it writes to goes
};
} // namespace platform::imx6
