// The unit's standby (POWER switched off, AUTO STANDBY), through the launcher that started the program (boot/README.md,
// "Power-off"): it passes a fresh receipt path in BOOTMENU_STANDBY_READY.
// The program writes everything to storage, creates the receipt, quits and exits with status 76. The launcher then
// releases the program's storage, syncs and unmounts the stick, and sends the panel the standby that cuts the power.
// Timer protocol 1 keeps a muted frame running. Protocol 2 hands off the current panel frame in RAM alongside
// the receipt, and distinguishes a physical POWER request (recheck after sync) from a software request.
//
// POWER always switches the unit off, as with its own software, and shows no message: a failed write is logged and the
// rest goes on, a running SAVE or file operation gets time only while the disks are busy, and without a launcher that
// takes the request the program asks the panel itself (alone()). Only POWER switched back on keeps the unit on.
// AUTO STANDBY stays on when a write fails. Message thread.
#pragma once

#include "base/Result.h"

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace app
{
class StandbyHandoff
{
public:
    static constexpr const char* kVariable = "BOOTMENU_STANDBY_READY";
    static constexpr const char* kKeepTimerVariable = "BOOTMENU_STANDBY_KEEP_TIMER";
    static constexpr int kExitCode = 76; // saved and the receipt written: the launcher switches the unit off
    static constexpr double kQuietMs = 20'000; // a file operation that moved nothing for this long is given up
    static constexpr double kMostMs = 240'000; // and one that never ends after this
    // What has to be done first. A failure keeps the unit on.
    using Persist = std::function<base::Result<void>()>;

    // `receipt`: the variable's value; empty or relative = the launcher offers no handoff.
    explicit StandbyHandoff(std::string receipt, std::string_view protocol = {});

    bool offered() const noexcept { return offered_ && mode_ != Mode::Unsupported; }
    bool keepTimer() const noexcept { return mode_ == Mode::Timer || mode_ == Mode::Panel; }
    bool preservePanel() const noexcept { return mode_ == Mode::Panel; }
    // The receipt's path for base::os::exitOnCrash; null without a handoff. Valid as long as this object.
    const char* receipt() const noexcept { return offered() ? receipt_.c_str() : nullptr; }

    // POWER (`byKey`) or AUTO STANDBY asked; the next frame takes it (several asks before it are one).
    void request(bool byKey = false) noexcept
    {
        requested_ = true;
        byKey_ = byKey_ || byKey;
    }
    enum class Request { None, Software, Power };
    // The request to act on now. POWER waits while a SAVE or file operation runs (`busy`) and `diskActivity` still
    // changes, kMostMs at most. Switched back on meanwhile (`powerOn`), it is forgotten.
    Request takeRequest(bool busy = false, bool powerOn = false, std::uint64_t diskActivity = 0, double nowMs = 0) noexcept;
    bool requested() const noexcept { return requested_; }
    bool byPower() const noexcept { return requested_ && byKey_; }
    bool waiting() const noexcept { return waiting_; }

    // Runs `persist`, then creates the receipt. Ok: quit; ready() exits with kExitCode, alone() asks the panel itself.
    base::Result<void> prepare(const Persist& persist, bool byKey = false);
    bool ready() const noexcept { return ready_; }
    bool alone() const noexcept { return alone_; }
    void stayOn() noexcept { alone_ = false; } // alone, and POWER is back on
    // Called after the panel's reader stops, with the frame that keeps running. False: the launcher got the plain
    // receipt instead, and asks the panel over a link of its own (for POWER, `receipt`.power has it look at the
    // switch once more).
    bool handOver(std::span<const std::uint8_t> frame);

private:
    std::string receipt_;
    bool offered_ = false;
    enum class Mode { Legacy, Timer, Panel, Unsupported };
    Mode mode_ = Mode::Legacy;
    bool requested_ = false, byKey_ = false, waiting_ = false, ready_ = false, alone_ = false, power_ = false;
    std::uint64_t activity_ = 0;
    double startedMs_ = 0, activeMs_ = 0;
};
} // namespace app
