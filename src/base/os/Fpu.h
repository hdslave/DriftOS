// Floating-point mode of the calling thread: denormals flushed to zero on every DSP thread (FPSCR.FZ on ARMv7 —
// which also makes VFP behave like NEON and avoids the Cortex-A9's slow denormal traps —, FPCR.FZ on AArch64,
// MXCSR FTZ|DAZ on x86-64).
#pragma once

#include <cstdint>

namespace base::os
{
void setDenormalsFlushToZero(bool on) noexcept;
bool denormalsFlushToZero() noexcept;

// Preserve the calling thread's floating-point control state across calls into third-party DSP: flush to zero, default
// NaN, the rounding mode, the trap enables (on ARMv7 also the VFP vector length and stride, on x86-64 also the x87
// control word). A plug-in that changes any of them would otherwise change every later track on the same thread, and
// which tracks share a thread depends on the fork-join split. The cumulative exception flags and the compare flags are
// not restored.
class KeepFpuMode
{
public:
    KeepFpuMode() noexcept;
    ~KeepFpuMode();
    KeepFpuMode(const KeepFpuMode&) = delete;
    KeepFpuMode& operator=(const KeepFpuMode&) = delete;

private:
    std::uint32_t before_ = 0;
};

class ScopedDenormalsOff
{
public:
    ScopedDenormalsOff() noexcept : previous_(denormalsFlushToZero()) { setDenormalsFlushToZero(true); }
    ~ScopedDenormalsOff() { setDenormalsFlushToZero(previous_); }
    ScopedDenormalsOff(const ScopedDenormalsOff&) = delete;
    ScopedDenormalsOff& operator= (const ScopedDenormalsOff&) = delete;

private:
    bool previous_;
};
} // namespace base::os
