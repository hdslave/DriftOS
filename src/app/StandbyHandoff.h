// The unit's standby (the POWER key, AUTO STANDBY) through the boot menu that started the program (its standby
// handoff, github.com/freesp16/bootmenu docs/apps.md): the menu passes a fresh receipt path in BOOTMENU_STANDBY_READY.
// The program writes everything to storage and checks each write, creates the receipt, quits and exits with status
// 76. The launcher needs both: it then releases the program's storage, syncs and unmounts the stick, and only then
// sends the panel the standby that cuts the power. The program never cuts the power itself, with the stick mounted.
// Timer protocol 1 keeps a muted frame running. Protocol 2 hands off the current panel frame in RAM alongside
// the receipt, and distinguishes a physical POWER request (recheck after sync) from a software request.
//
// A request is refused, and the program stays on with the reason in the log and on the screen, when the launcher
// offers no handoff (an older boot menu, or none), when a write fails (the project stays open and unsaved; the next
// request writes again) or when the receipt cannot be created. Message thread.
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
    // Every write the standby needs, each one checked; the first failure is what the screen shows.
    using Persist = std::function<base::Result<void>()>;

    // `receipt`: the variable's value; empty or relative = the launcher offers no handoff.
    explicit StandbyHandoff(std::string receipt, std::string_view protocol = {});

    bool offered() const noexcept { return offered_ && mode_ != Mode::Unsupported; }
    bool keepTimer() const noexcept { return mode_ == Mode::Timer || mode_ == Mode::Panel; }
    bool preservePanel() const noexcept { return mode_ == Mode::Panel; }
    // Called after the reader stops. A failed or missing handoff must prevent exit status 76.
    bool savePanel(std::span<const std::uint8_t> frame) const;
    // The POWER key or AUTO STANDBY asked; the next frame takes it (several asks before it are one).
    void request() noexcept { requested_ = true; }
    bool takeRequest() noexcept { return std::exchange(requested_, false); }
    // Runs `persist`, then creates the receipt. Ok: quit and exit with kExitCode. A failure leaves no receipt.
    base::Result<void> prepare(const Persist& persist, bool byKey = false);
    bool ready() const noexcept { return ready_; }

private:
    std::string receipt_;
    bool offered_ = false;
    enum class Mode { Legacy, Timer, Panel, Unsupported };
    Mode mode_ = Mode::Legacy;
    bool requested_ = false, ready_ = false;
};
} // namespace app
