// Where the unit's interrupts and driver kthreads run (plan §7.1 "SystemTuning"): the audio DMA (sdma) beside the
// audio thread on core 1; UART2 (DIN MIDI), the SPI controllers (panel, strip) and the USB host (EHCI) beside the
// control threads on core 2; the Ethernet controller ("enet") beside the DriftNet sender on core 2; every other
// interrupt on core 0. The panel's and the strip's FIFO-98 transfer kthreads
// (they appear once their timers start) go to core 2 too. Pure parsing of /proc text; the writes are Imx6Tuning's.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace platform::imx6::io
{
struct IrqLine
{
    int irq = -1;
    std::string name; // the action names at the end of the /proc/interrupts line ("sdma", "spi_imx", "ehci_hcd:usb1")
};
// The numbered lines of a /proc/interrupts text (IPI, LOC, Err … rows are skipped).
std::vector<IrqLine> parseInterrupts(std::string_view text);

struct IrqRule
{
    const char* match; // a substring of the name
    int irq;           // or this number (−1 = by name only)
    int core;
};
// UART2 is irq 59 (32 + 27, MX6Q_INT_UART2): every i.MX UART asks for its interrupt under the same driver name.
// The unit's Ethernet driver (Linux 3.0 fec) finishes every sent frame in its interrupt, under the lock the sending
// thread takes for each frame, and frees the frame there. On core 0 that is a lock, a buffer and a socket handed
// between two cores for each of the sender's six packets a millisecond, and an interrupt to the UI core each time.
inline constexpr int kEthernetCore = 2;
inline constexpr IrqRule kIrqRules[] = {
    {"sdma", -1, 1}, {nullptr, 59, 2}, {"spi_imx", -1, 2}, {"ehci", -1, 2}, {"enet", -1, kEthernetCore},
};
// The core of one line under kIrqRules (0 when no rule matches).
int irqCore(const IrqLine& line) noexcept;

// One thread of /proc/<pid>/stat: its name, scheduling policy and real-time priority.
struct ThreadStat
{
    std::string comm;
    int rtPriority = 0;
    int policy = 0; // 1 = SCHED_FIFO, 2 = SCHED_RR
    bool ok = false;
};
ThreadStat parseStat(std::string_view stat);
// A driver transfer kthread of the panel or the strip: a FIFO thread whose name names the SPI input drivers.
bool isInputDriverThread(const ThreadStat& s) noexcept;
} // namespace platform::imx6::io
