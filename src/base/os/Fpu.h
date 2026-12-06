// Floating-point mode of the calling thread: denormals flushed to zero on every DSP thread (FPSCR.FZ on ARMv7 —
// which also makes VFP behave like NEON and avoids the Cortex-A9's slow denormal traps —, FPCR.FZ on AArch64,
// MXCSR FTZ|DAZ on x86-64).
#pragma once

#include <cstdint>

namespace base::os
{
void setDenormalsFlushToZero(bool on) noexcept;
bool denormalsFlushToZero() noexcept;

// Preserve the host's floating-point flush mode across calls into third-party DSP.
class KeepDenormalMode
{
public:
    KeepDenormalMode() noexcept;
    ~KeepDenormalMode();
    KeepDenormalMode(const KeepDenormalMode&) = delete;
    KeepDenormalMode& operator=(const KeepDenormalMode&) = delete;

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
