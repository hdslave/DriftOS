// The FPU mode is a CPU-architecture matter, the same on every OS of that architecture.
#include "base/os/Fpu.h"

#if defined(__x86_64__)
 #include <xmmintrin.h>
#endif

namespace base::os
{
#if defined(__arm__)
namespace
{
unsigned readFpscr() noexcept
{
    unsigned v;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(v));
    return v;
}
void writeFpscr(unsigned v) noexcept { __asm__ volatile("vmsr fpscr, %0" : : "r"(v)); }
constexpr unsigned kFz = 1u << 24;
// FPSCR control: AHP 26, DN 25, FZ 24, RMode 23:22, Stride 21:20, Len 18:16, IDE 15, IXE…IOE 12:8.
constexpr unsigned kControl = 0x07F79F00u;
} // namespace
void setDenormalsFlushToZero(bool on) noexcept { writeFpscr(on ? (readFpscr() | kFz) : (readFpscr() & ~kFz)); }
bool denormalsFlushToZero() noexcept { return (readFpscr() & kFz) != 0; }
KeepFpuMode::KeepFpuMode() noexcept : before_(readFpscr() & kControl) {}
KeepFpuMode::~KeepFpuMode()
{
    const auto now = readFpscr();
    if ((now & kControl) != before_)
        writeFpscr((now & ~kControl) | before_);
}
#elif defined(__aarch64__)
namespace
{
unsigned long readFpcr() noexcept
{
    unsigned long v;
    __asm__ volatile("mrs %0, fpcr" : "=r"(v));
    return v;
}
void writeFpcr(unsigned long v) noexcept { __asm__ volatile("msr fpcr, %0" : : "r"(v)); }
constexpr unsigned long kFz = 1ul << 24;
// FPCR control: AHP 26, DN 25, FZ 24, RMode 23:22, FZ16 19, IDE 15, IXE…IOE 12:8, NEP/AH/FIZ 2:0 (FEAT_AFP; read
// as zero without it, and written back as read).
constexpr unsigned long kControl = 0x07C89F07ul;
} // namespace
void setDenormalsFlushToZero(bool on) noexcept { writeFpcr(on ? (readFpcr() | kFz) : (readFpcr() & ~kFz)); }
bool denormalsFlushToZero() noexcept { return (readFpcr() & kFz) != 0; }
KeepFpuMode::KeepFpuMode() noexcept : before_(static_cast<std::uint32_t>(readFpcr() & kControl)) {}
KeepFpuMode::~KeepFpuMode()
{
    const auto now = readFpcr();
    if ((now & kControl) != before_)
        writeFpcr((now & ~kControl) | before_);
}
#elif defined(__x86_64__)
namespace
{
constexpr unsigned kFtzDaz = 0x8040; // FTZ (bit 15) | DAZ (bit 6)
constexpr unsigned kControl = 0xFFC0; // FTZ 15, RC 14:13, the exception masks 12:7, DAZ 6
// The x87 control word (precision, rounding, exception masks) in the high half: fesetround sets both units.
std::uint32_t readControl() noexcept
{
    std::uint16_t cw;
    __asm__ volatile("fnstcw %0" : "=m"(cw));
    return (_mm_getcsr() & kControl) | (std::uint32_t {cw} << 16);
}
} // namespace
void setDenormalsFlushToZero(bool on) noexcept
{
    _mm_setcsr(on ? (_mm_getcsr() | kFtzDaz) : (_mm_getcsr() & ~kFtzDaz));
}
bool denormalsFlushToZero() noexcept { return (_mm_getcsr() & kFtzDaz) == kFtzDaz; }
KeepFpuMode::KeepFpuMode() noexcept : before_(readControl()) {}
KeepFpuMode::~KeepFpuMode()
{
    const auto now = readControl();
    if (now == before_)
        return;
    if ((now & 0xFFFFu) != (before_ & 0xFFFFu))
        _mm_setcsr((_mm_getcsr() & ~kControl) | (before_ & 0xFFFFu));
    if ((now >> 16) != (before_ >> 16))
    {
        const auto cw = static_cast<std::uint16_t>(before_ >> 16);
        __asm__ volatile("fldcw %0" : : "m"(cw));
    }
}
#else
KeepFpuMode::KeepFpuMode() noexcept = default;
KeepFpuMode::~KeepFpuMode() = default;
void setDenormalsFlushToZero(bool) noexcept {}
bool denormalsFlushToZero() noexcept { return false; }
#endif
} // namespace base::os
