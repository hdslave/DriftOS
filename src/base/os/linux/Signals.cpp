#include "base/os/Signals.h"

#include "base/os/Thread.h"
#include "base/os/Time.h"
#include "base/os/WaitWord.h"

#include <atomic>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <initializer_list>
#include <mutex>
#include <utility>
#include <sys/signalfd.h>
#include <unistd.h>

namespace base::os
{
TerminationRequests::TerminationRequests() noexcept
{
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGTERM);
    sigaddset(&set, SIGINT);
    sigaddset(&set, SIGHUP);
    // Blocked in this thread; threads created afterwards inherit the mask, so only the signalfd sees them.
    if (::pthread_sigmask(SIG_BLOCK, &set, nullptr) == 0)
        handle_ = ::signalfd(-1, &set, SFD_NONBLOCK | SFD_CLOEXEC);
}

TerminationRequests::~TerminationRequests()
{
    if (handle_ >= 0)
        ::close(handle_);
}

int TerminationRequests::consume() noexcept
{
    signalfd_siginfo info {};
    if (handle_ < 0 || ::read(handle_, &info, sizeof info) != static_cast<ssize_t>(sizeof info))
        return 0;
    return static_cast<int>(info.ssi_signo);
}

namespace
{
int crashFd = -1;
const char* const* crashContext = nullptr;
std::atomic<int> crashExit {-1}; // exitOnCrash's status, -1 = the signal's default action
std::atomic<const char*> crashReceipt {nullptr};
static_assert(std::atomic<int>::is_always_lock_free && std::atomic<const char*>::is_always_lock_free);

void writeStr(const char* s) noexcept
{
    if (s == nullptr)
        return;
    [[maybe_unused]] const ssize_t n = ::write(crashFd, s, std::strlen(s));
}

void leaveFile(const char* path, const char* text) noexcept
{
    const int fd = ::open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0)
        return;
    [[maybe_unused]] const ssize_t n = ::write(fd, text, std::strlen(text));
    ::close(fd);
}

// First of all, as anything after it can hang on the drive: the launcher goes on without the program then.
void leaveReceipt(const char* why) noexcept
{
    const char* receipt = crashReceipt.load();
    if (receipt == nullptr)
        return;
    constexpr char kSuffix[] = ".power";
    char path[256];
    const std::size_t length = std::strlen(receipt);
    if (length + sizeof kSuffix <= sizeof path)
    {
        std::memcpy(path, receipt, length);
        std::memcpy(path + length, kSuffix, sizeof kSuffix);
        leaveFile(path, why);
    }
    leaveFile(receipt, "");
}

void onCrash(int sig) noexcept
{
    const int status = crashExit.load();
    if (status >= 0)
        leaveReceipt("it crashed\n");
    char num[4] = {static_cast<char>('0' + sig / 10 % 10), static_cast<char>('0' + sig % 10), '\n', '\0'};
    writeStr("crash: signal ");
    writeStr(num);
    if (crashContext != nullptr && *crashContext != nullptr)
    {
        writeStr("context: ");
        writeStr(*crashContext);
        writeStr("\n");
    }
    ::fsync(crashFd);
    if (status >= 0)
        ::_exit(status);
    ::signal(sig, SIG_DFL);
    ::raise(sig);
}

// The limit of exitOnCrash, guarded by exitMutex.
std::mutex exitMutex;
ExitLimit exitLimit;
std::int64_t exitStartedNs = 0, exitMovedNs = 0;
std::uint64_t exitWritten = 0;
std::atomic<std::uint32_t> exitArmed {0}; // the watch thread sleeps while it is 0

void watchExit() noexcept
{
    constexpr std::int64_t kSecond = 1'000'000'000;
    for (;;)
    {
        if (waitWhileEqual(exitArmed, 0); exitArmed.load() != 0)
            waitWhileEqual(exitArmed, 1, kSecond / 4);
        const std::scoped_lock lock(exitMutex); // a cancel comes before this or after the exit
        if (exitArmed.load() == 0)
            continue;
        const auto now = monotonicNs();
        if (exitLimit.written != nullptr)
            if (const auto written = exitLimit.written(); written != exitWritten)
            {
                exitWritten = written;
                exitMovedNs = now;
            }
        if (now - exitMovedNs < exitLimit.quietSeconds * kSecond &&
            (exitLimit.written == nullptr || now - exitStartedNs < exitLimit.mostSeconds * kSecond))
            continue;
        leaveReceipt("switching off took too long\n");
        if (crashReceipt.load() == nullptr)
            writeStr("switching off took too long\n");
        ::_exit(crashExit.load());
    }
}
} // namespace

void installCrashReporter(int fd, const char* const* context) noexcept
{
    crashFd = fd;
    crashContext = context;
    struct sigaction sa {};
    sa.sa_handler = &onCrash;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESETHAND;
    for (int s : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT})
        ::sigaction(s, &sa, nullptr);
}

void startExitWatch() noexcept
{
    // Never joined: it ends with the process. gnu::used: nothing reads the pointer, and without it an optimized build
    // drops the pointer, so that the leak checker takes the thread's object for lost.
    [[maybe_unused, gnu::used]] static const Thread* const watch = []
    {
        ThreadSpec spec;
        spec.name = "exit-watch";
        spec.sched = SchedClass::Realtime; // a busy loop elsewhere must not hold it up
        spec.priority = 60;
        auto started = Thread::start(std::move(spec), &watchExit);
        return started ? new Thread(std::move(started).value()) : nullptr;
    }();
}

void exitOnCrash(int status, ExitLimit limit, const char* receipt) noexcept
{
    startExitWatch();
    const std::scoped_lock lock(exitMutex);
    crashReceipt = receipt;
    crashExit = status;
    exitLimit = limit;
    exitStartedNs = exitMovedNs = monotonicNs();
    exitWritten = limit.written != nullptr ? limit.written() : 0;
    exitArmed = 1;
    wakeAll(exitArmed);
}

void extendExitOnCrash() noexcept
{
    const std::scoped_lock lock(exitMutex);
    exitStartedNs = exitMovedNs = monotonicNs();
}

void cancelExitOnCrash() noexcept
{
    const std::scoped_lock lock(exitMutex);
    crashExit = -1;
    exitArmed = 0;
    wakeAll(exitArmed);
}
} // namespace base::os
