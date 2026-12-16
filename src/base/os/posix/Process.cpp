#include "base/os/Process.h"

#include "base/os/Time.h"

#include <cerrno>
#include <climits>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <pthread.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ; // POSIX; <unistd.h> declares it only for _GNU_SOURCE

namespace base::os
{
Result<Child> Child::spawn(const std::string& exe, const std::vector<std::string>& args, const std::string& outputPath)
{
    std::vector<std::string> owned;
    owned.reserve(args.size() + 1);
    owned.push_back(exe);
    owned.insert(owned.end(), args.begin(), args.end());
    std::vector<char*> argv;
    for (auto& a : owned)
        argv.push_back(a.data());
    argv.push_back(nullptr);

    int out = -1;
    if (! outputPath.empty())
    {
        out = ::open(outputPath.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (out < 0)
            return Result<Child>::failure("Could not start a helper process", outputPath + ": " + std::strerror(errno));
    }

    // fork() would write-protect every private page of this large, locked process, and the audio thread would then
    // fault on its next write to each one. A vfork-style start shares the pages until exec instead. glibc before 2.24
    // (the SP-16 runs 2.13) forks when there are file actions unless asked for vfork, and does not block signals
    // while the child runs on our pages: so every signal is blocked across the call, and the child restores our mask
    // just before exec, as a forked child inherited it. The handlers it could still run there are the crash
    // reporter's (Signals.cpp), which write only to their file. A failed exec is reported by posix_spawn on newer
    // glibc and by exit status 127 on older.
    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attr;
    int e = ::posix_spawn_file_actions_init(&actions);
    if (e == 0)
    {
        e = ::posix_spawnattr_init(&attr);
        if (e != 0)
            ::posix_spawn_file_actions_destroy(&actions);
    }
    if (e != 0)
    {
        if (out >= 0)
            ::close(out);
        return Result<Child>::failure("Could not start a helper process", exe + ": " + std::strerror(e));
    }
    sigset_t all, previous;
    sigfillset(&all);
    ::pthread_sigmask(SIG_SETMASK, &all, &previous);
    if (out >= 0)
    {
        if (e == 0)
            e = ::posix_spawn_file_actions_adddup2(&actions, out, 1);
        if (e == 0)
            e = ::posix_spawn_file_actions_adddup2(&actions, out, 2);
    }
    if (e == 0)
        e = ::posix_spawnattr_setsigmask(&attr, &previous);
    if (e == 0)
        e = ::posix_spawnattr_setflags(&attr, POSIX_SPAWN_USEVFORK | POSIX_SPAWN_SETSIGMASK);
    pid_t pid = -1;
    if (e == 0)
        e = ::posix_spawn(&pid, exe.c_str(), &actions, &attr, argv.data(), environ);
    ::pthread_sigmask(SIG_SETMASK, &previous, nullptr);
    ::posix_spawnattr_destroy(&attr);
    ::posix_spawn_file_actions_destroy(&actions);
    if (out >= 0)
        ::close(out);
    if (e != 0)
        return Result<Child>::failure("Could not start a helper process", exe + ": " + std::strerror(e));
    Child c;
    c.pid_ = pid;
    return c;
}

Child::~Child()
{
    if (pid_ > 0 && ! reaped_)
    {
        kill();
        wait(-1);
    }
}

Child::Child(Child&& o) noexcept : pid_(o.pid_), reaped_(o.reaped_) { o.pid_ = -1; }

Child& Child::operator= (Child&& o) noexcept
{
    if (this != &o)
    {
        if (pid_ > 0 && ! reaped_)
        {
            kill();
            wait(-1);
        }
        pid_ = o.pid_;
        reaped_ = o.reaped_;
        o.pid_ = -1;
    }
    return *this;
}

std::optional<int> Child::wait(std::int64_t timeoutNs) noexcept
{
    if (pid_ <= 0)
        return std::nullopt;
    const std::int64_t deadline = timeoutNs < 0 ? INT64_MAX : monotonicNs() + timeoutNs;
    for (;;)
    {
        int status = 0;
        const pid_t r = ::waitpid(static_cast<pid_t>(pid_), &status, timeoutNs < 0 ? 0 : WNOHANG);
        if (r == static_cast<pid_t>(pid_))
        {
            reaped_ = true;
            if (WIFEXITED(status))
                return WEXITSTATUS(status);
            if (WIFSIGNALED(status))
                return 128 + WTERMSIG(status);
            return -1;
        }
        if (r < 0 && errno != EINTR)
            return std::nullopt;
        if (monotonicNs() >= deadline)
            return std::nullopt;
        sleepForNs(2'000'000);
    }
}

void Child::kill() noexcept
{
    if (pid_ > 0 && ! reaped_)
        ::kill(static_cast<pid_t>(pid_), SIGKILL);
}

std::string executablePath()
{
    char buf[PATH_MAX];
    const ssize_t n = ::readlink("/proc/self/exe", buf, sizeof buf - 1);
    return n > 0 ? std::string(buf, static_cast<std::size_t>(n)) : std::string();
}

std::int64_t processId() noexcept { return ::getpid(); }

std::optional<std::string> environment(const char* name)
{
    const char* v = std::getenv(name);
    if (v == nullptr)
        return std::nullopt;
    return std::string(v);
}

std::vector<std::pair<std::string, std::string>> environmentWithPrefix(std::string_view prefix)
{
    std::vector<std::pair<std::string, std::string>> out;
    for (char** e = environ; e != nullptr && *e != nullptr; ++e)
    {
        const std::string_view entry(*e);
        const auto eq = entry.find('=');
        if (eq == std::string_view::npos || ! entry.substr(0, eq).starts_with(prefix))
            continue;
        out.emplace_back(std::string(entry.substr(0, eq)), std::string(entry.substr(eq + 1)));
    }
    return out;
}
int standardInputHandle() noexcept { return STDIN_FILENO; }
bool standardInputIsTerminal() noexcept { return ::isatty(STDIN_FILENO) == 1; }

std::optional<std::string> readStandardInputLine()
{
    std::string line;
    char c = 0;
    for (;;)
    {
        const auto n = ::read(STDIN_FILENO, &c, 1);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return line.empty() ? std::nullopt : std::optional<std::string>(line);
        if (c == '\n')
            return line;
        line.push_back(c);
    }
}
} // namespace base::os
