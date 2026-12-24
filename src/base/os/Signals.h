// Process signals: a pollable "please terminate" (SIGTERM/SIGINT/SIGHUP) for the main loop to save and exit cleanly,
// and a crash hook that writes a short, async-signal-safe report to an already open file descriptor.
#pragma once

#include <cstdint>

namespace base::os
{
class TerminationRequests
{
public:
    // Blocks SIGTERM, SIGINT and SIGHUP for the whole process (call before any thread starts) and makes them readable
    // through a pollable handle.
    TerminationRequests() noexcept;
    ~TerminationRequests();
    TerminationRequests(const TerminationRequests&) = delete;
    TerminationRequests& operator= (const TerminationRequests&) = delete;

    bool valid() const noexcept { return handle_ >= 0; }
    int nativeHandle() const noexcept { return handle_; }
    // The signal number received since the last call (0 if none); never blocks.
    int consume() noexcept;

private:
    int handle_ = -1;
};

// On SIGSEGV/SIGBUS/SIGILL/SIGFPE/SIGABRT: writes "crash: signal N\n" and `context` (a static string the program
// keeps current, e.g. the active screen) to `fd`, syncs it, then lets the default action run.
void installCrashReporter(int fd, const char* const* context) noexcept;

// How long a program that is switching off may take: it is ended `quietSeconds` after the last disk write that `written`
// saw, and `mostSeconds` after the call whatever is written. Without `written` only quietSeconds counts.
struct ExitLimit
{
    unsigned quietSeconds = 0;
    unsigned mostSeconds = 0;
    std::uint64_t (*written)() noexcept = nullptr; // changes with every write; must not wait for a disk
};

// From now on a crash ends the process with `status` instead of the signal, and so does still running past `limit`: the
// launcher is told to switch off whatever happens to the program. `receipt` (null: none; must outlive this) is left
// empty first, and beside it `receipt`.power says why. The limit has its own thread, which touches no disk, so a drive
// that no longer answers cannot hold it. Another call replaces the limit. Any thread. Needs installCrashReporter first.
void exitOnCrash(int status, ExitLimit limit, const char* receipt = nullptr) noexcept;
void extendExitOnCrash() noexcept; // the program is alive: both times start again; nothing after a cancelExitOnCrash
void cancelExitOnCrash() noexcept;
// Starts that thread now rather than at the first exitOnCrash. The signals blocked here stay blocked there.
void startExitWatch() noexcept;
} // namespace base::os
