// base/os: every service, on the real operating system.
#include "base/os/Cpu.h"
#include "base/os/DynLib.h"
#include "base/os/Event.h"
#include "base/os/Fat.h"
#include "base/os/File.h"
#include "base/os/Fpu.h"
#include "base/os/Memory.h"
#include "base/os/Mutex.h"
#include "base/os/Os.h"
#include "base/os/Paths.h"
#include "base/os/Poller.h"
#include "base/os/Process.h"
#include "base/os/Signals.h"
#include "base/os/Socket.h"
#include "base/os/Thread.h"
#include "base/os/Time.h"
#include "base/os/WaitWord.h"

#include <catch_amalgamated.hpp>

#include <csignal>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cfenv>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <span>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

using namespace base::os;
namespace fs = std::filesystem;

namespace
{
fs::path scratch(const char* name)
{
    const fs::path dir = fs::path(APP_ARTIFACT_DIR) / "base_os";
    fs::create_directories(dir);
    return dir / name;
}

std::span<const std::byte> bytesOf(const std::string& s)
{
    return {reinterpret_cast<const std::byte*>(s.data()), s.size()};
}
} // namespace

TEST_CASE("Os: identifies itself")
{
    REQUIRE(kOs == OsId::Linux);
    REQUIRE(std::string(osName()) == "linux");
}

TEST_CASE("Time: monotonic advances, absolute sleep does not return early")
{
    const auto a = monotonicNs();
    const auto deadline = a + 3'000'000;
    sleepUntilNs(deadline);
    REQUIRE(monotonicNs() >= deadline);
    REQUIRE(wallNs() > 1'400'000'000'000'000'000LL); // after 2014
}

TEST_CASE("Time: raw media clock advances independently or reports unavailable")
{
    const auto a = rawMonotonicNs();
    sleepForNs(1'000'000);
    const auto b = rawMonotonicNs();
    CHECK(((a == -1 && b == -1) || (a >= 0 && b > a)));
}

TEST_CASE("Timer + Poller: periodic expirations wake the poller", "[serial]")
{
    Timer t;
    REQUIRE(t.valid());
    REQUIRE(t.arm(1'000'000, 1'000'000));
    Poller p;
    REQUIRE(p.add(t.nativeHandle(), kReadable, 7));
    PollReady r[4];
    std::uint64_t total = 0;
    const auto start = monotonicNs();
    while (total < 5 && monotonicNs() - start < 1'000'000'000)
    {
        const int n = p.wait(r, 100'000'000);
        REQUIRE(n >= 0);
        for (int i = 0; i < n; ++i)
        {
            REQUIRE(r[i].tag == 7);
            total += t.consume();
        }
    }
    REQUIRE(total >= 5);
    t.disarm();
}

TEST_CASE("Event + Poller: a signal from another thread wakes the poller; consume counts")
{
    Event e;
    REQUIRE(e.valid());
    Poller p;
    REQUIRE(p.add(e.nativeHandle(), kReadable, 1));
    PollReady r[2];
    REQUIRE(p.wait(r, 0) == 0);
    std::thread t([&] {
        sleepForNs(2'000'000);
        e.signal();
        e.signal();
    });
    REQUIRE(p.wait(r, 1'000'000'000) == 1);
    t.join();
    REQUIRE((r[0].mask & kReadable) != 0);
    REQUIRE(e.consume() == 2);
    REQUIRE(e.consume() == 0);
    REQUIRE(p.remove(e.nativeHandle()));
}

TEST_CASE("WaitWord: times out while equal, wakes when changed", "[serial]")
{
    std::atomic<std::uint32_t> word {5};
    const auto t0 = monotonicNs();
    REQUIRE(waitWhileEqual(word, 5, 3'000'000) == WaitResult::TimedOut);
    REQUIRE(monotonicNs() - t0 >= 2'500'000);
    REQUIRE(waitWhileEqual(word, 4, -1) == WaitResult::Woken); // already different

    std::thread t([&] {
        sleepForNs(2'000'000);
        word.store(6);
        wakeAll(word);
    });
    while (word.load() == 5)
        waitWhileEqual(word, 5, 1'000'000'000);
    t.join();
    REQUIRE(word.load() == 6);
}

TEST_CASE("Thread: starts with the spec, reports its id, joins")
{
    std::atomic<std::uint64_t> innerId {0};
    Applied seen;
    ThreadSpec spec;
    spec.name = "os-test";
    spec.sched = SchedClass::Normal;
    spec.priority = 5;
    spec.prefaultStack = true;
    spec.stackBytes = 128 * 1024;
    auto t = Thread::start(spec, [&] { innerId = currentThreadId(); }, [&](const Applied& a) { seen = a; });
    REQUIRE(t.ok());
    const auto id = t.value().id();
    t.value().join();
    REQUIRE(id == innerId.load());
    REQUIRE(seen.niced);
    REQUIRE(seen.priority == 5);
    REQUIRE(realtimePriorityLimit() >= 0);
}

TEST_CASE("Thread: real-time request degrades gracefully without rights")
{
    ThreadSpec spec;
    spec.name = "os-rt";
    spec.sched = SchedClass::Realtime;
    spec.priority = 50;
    Applied seen;
    auto t = Thread::start(spec, [] {}, [&](const Applied& a) { seen = a; });
    REQUIRE(t.ok());
    t.value().join();
    if (realtimePriorityLimit() == 0)
        REQUIRE_FALSE(seen.realtime);
    else
        REQUIRE(seen.realtime);
}

TEST_CASE("PiMutex: mutual exclusion under contention")
{
    PiMutex m;
    int counter = 0;
    std::vector<std::thread> ts;
    for (int i = 0; i < 4; ++i)
        ts.emplace_back([&] {
            for (int k = 0; k < 20'000; ++k)
            {
                std::lock_guard lock(m);
                ++counter;
            }
        });
    for (auto& t : ts)
        t.join();
    REQUIRE(counter == 80'000);
    REQUIRE(m.try_lock());
    m.unlock();
}

TEST_CASE("Memory: page size and prefault")
{
    REQUIRE(pageSize() >= 4096);
    std::vector<unsigned char> buf(3 * pageSize() + 5);
    prefault(buf.data(), buf.size());
    prefaultStack(16 * 1024);
}

namespace
{
// Writes to `pages` fresh anonymous pages, one first-touch fault each. Each writable mapping holds at most 32 pages
// between two inaccessible ones, so no neighbour can join it: too few for a transparent huge page at any page size.
// Smaller huge pages are advised against (a kernel without them refuses the advice: nothing to refuse). qemu-arm does
// not pass the advice on, so there only the size keeps a fault to one page, which holds unless the host turns on
// smaller huge pages for anonymous memory (off by default); its counts also assume the host's pages are the guest's
// 4 KiB. False when a mapping fails (callable off the test's thread).
bool touchFreshPages(std::size_t pages)
{
    constexpr std::size_t kPagesPerMapping = 32;
    for (std::size_t done = 0; done < pages; done += kPagesPerMapping)
    {
        const std::size_t bytes = std::min(kPagesPerMapping, pages - done) * pageSize();
        const std::size_t whole = bytes + 2 * pageSize();
        void* region = ::mmap(nullptr, whole, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (region == MAP_FAILED)
            return false;
        auto* p = static_cast<unsigned char*>(region) + pageSize();
        if (::mprotect(p, bytes, PROT_READ | PROT_WRITE) != 0)
        {
            ::munmap(region, whole);
            return false;
        }
        (void) ::madvise(p, bytes, MADV_NOHUGEPAGE);
        auto* bytesAt = static_cast<volatile unsigned char*>(p);
        for (std::size_t i = 0; i < bytes; i += pageSize())
            bytesAt[i] = 1;
        ::munmap(region, whole);
    }
    return true;
}
} // namespace

TEST_CASE("Memory: what is left, from the kernel's text")
{
    // A kernel before 3.14 does not say it: what is free and the files' pages, and nothing else that looks like them.
    constexpr std::string_view old = "MemTotal:        1000000 kB\n"
                                     "MemFree:          600000 kB\n"
                                     "Buffers:            7000 kB\n"
                                     "Cached:           150000 kB\n"
                                     "SwapCached:            0 kB\n"
                                     "Active:           130000 kB\n"
                                     "Inactive:          90000 kB\n"
                                     "Active(anon):      70000 kB\n"
                                     "Inactive(anon):    11000 kB\n"
                                     "Active(file):      60000 kB\n"
                                     "Inactive(file):    50000 kB\n"
                                     "Unevictable:       40000 kB\n"
                                     "Shmem:             11000 kB\n"
                                     "VmallocTotal:     900000 kB\n";
    CHECK(base::os::availableIn(old) == 710000ull * 1024);
    // From 3.14 the kernel's own answer, whatever else it lists.
    constexpr std::string_view now = "MemTotal:        8000000 kB\n"
                                     "MemFree:          500000 kB\n"
                                     "MemAvailable:    6200000 kB\n"
                                     "Active(file):    3000000 kB\n"
                                     "Inactive(file):  2900000 kB\n";
    CHECK(base::os::availableIn(now) == 6200000ull * 1024); // more than 32 bits hold
    CHECK(base::os::availableIn("MemAvailable: 12 kB") == 12 * 1024); // no line end
    CHECK(base::os::availableIn("") == 0);
    CHECK(base::os::availableIn("MemFree") == 0);
    CHECK(base::os::availableIn("\n\nMemTotal: 5 kB\n") == 0);
}

TEST_CASE("Memory: the calling thread's page faults, not the process's")
{
    constexpr std::int64_t kPages = 96;
    const auto start = threadPageFaults();
    REQUIRE(start.minor >= 0);
    REQUIRE(start.major >= 0);
    REQUIRE(touchFreshPages(kPages));
    const auto mine = threadPageFaults();
    CHECK(mine.minor - start.minor >= kPages);
    CHECK(mine.major >= start.major);

    // Another thread's faults are its own. A reading of the whole process would gain at least the other thread's
    // pages here; this thread's own work meanwhile (starting and joining it, and under qemu-arm the emulator's
    // translation of that code, 120 faults once) stays well under half of them.
    constexpr std::int64_t kOtherPages = 16 * kPages;
    PageFaults otherStart, otherEnd;
    bool otherTouched = false;
    const auto beforeOther = threadPageFaults();
    std::thread other([&] {
        otherStart = threadPageFaults();
        otherTouched = touchFreshPages(kOtherPages);
        otherEnd = threadPageFaults();
    });
    other.join();
    const auto afterOther = threadPageFaults();
    REQUIRE(otherTouched);
    CHECK(otherEnd.minor - otherStart.minor >= kOtherPages);
    CHECK(afterOther.minor - beforeOther.minor < kOtherPages / 2);
}

TEST_CASE("Fpu: flush-to-zero toggles and flushes")
{
    const bool before = denormalsFlushToZero();
    {
        ScopedDenormalsOff off;
        REQUIRE(denormalsFlushToZero());
        volatile float tiny = 1e-39f;
        volatile float r = tiny * 0.5f;
        REQUIRE(r == 0.0f);
    }
    REQUIRE(denormalsFlushToZero() == before);
}

TEST_CASE("Fpu: KeepFpuMode undoes a plug-in's rounding and flush changes")
{
    // A call into third-party DSP that leaves the rounding mode changed would change every later track on the thread.
    const int round = std::fegetround();
    const bool flush = denormalsFlushToZero();
    volatile float one = 1.0f, three = 3.0f;
    const float nearest = one / three;
    {
        const KeepFpuMode keep;
        REQUIRE(std::fesetround(FE_DOWNWARD) == 0); // 1/3 to nearest rounds up, so downward differs
        setDenormalsFlushToZero(! flush);
        REQUIRE(one / three < nearest); // the change took effect inside the guard
    }
    CHECK(std::fegetround() == round);
    CHECK(denormalsFlushToZero() == flush);
    CHECK(one / three == nearest);
}

TEST_CASE("Cpu: counts and features")
{
    REQUIRE(coreCount() >= 1);
    REQUIRE(onlineCoreCount() >= 1);
    REQUIRE(onlineCoreCount() <= coreCount());
    const auto f = cpuFeatures();
#if defined(__x86_64__)
    REQUIRE(f.sse2);
#elif defined(__aarch64__)
    REQUIRE(f.neon);
#endif
    (void) f;
    const auto a = stampNs();
    REQUIRE(stampNs() >= a);
}

TEST_CASE("Process: spawn, exit status, output capture, kill", "[serial]")
{
    auto ok = Child::spawn("/bin/sh", {"-c", "echo hello; exit 3"}, scratch("child.txt").string());
    REQUIRE(ok.ok());
    REQUIRE(ok.value().wait(5'000'000'000) == 3);
    auto out = readFile(scratch("child.txt").string());
    REQUIRE(out.ok());
    REQUIRE(std::string(reinterpret_cast<const char*>(out.value().data()), out.value().size()) == "hello\n");

    auto sleeper = Child::spawn("/bin/sleep", {"10"});
    REQUIRE(sleeper.ok());
    REQUIRE_FALSE(sleeper.value().wait(10'000'000).has_value());
    sleeper.value().kill();
    REQUIRE(sleeper.value().wait(5'000'000'000) == 128 + 9);

    // A failed exec is reported by spawn on newer glibc and by exit status 127 on older (the SP-16's 2.13).
    auto missing = Child::spawn("/nonexistent/program", {});
    if (missing.ok())
        REQUIRE(missing.value().wait(5'000'000'000) == 127);
    else
        REQUIRE_THAT(missing.error().detail, Catch::Matchers::ContainsSubstring("/nonexistent/program"));

    REQUIRE(fs::path(executablePath()).is_absolute());
    REQUIRE(processId() > 0);
}

// With POWER off the launcher has to hear of it whatever happens to the program: a crash or a hang still leaves the
// receipt and ends with the promised status. The report stays. Before exitOnCrash and after cancelExitOnCrash a crash
// keeps the signal's own end.
namespace
{
std::atomic<std::uint64_t> writtenForTest {0};
std::uint64_t slowDisk() noexcept { return writtenForTest.load(); }
std::uint64_t busyDisk() noexcept { return ++writtenForTest; }

struct Ended
{
    int status = 0;
    double seconds = 0;
    std::string report; // what the crash reporter wrote
    std::string receipt, why;
    bool left = false; // the receipt is there
};
// Runs `body` in a child that reports to a pipe and has a receipt to leave.
template <typename Body> Ended endOf(Body&& body)
{
    // Several cases use this, side by side.
    const auto receipt = scratch(("receipt-" + std::to_string(processId())).c_str()).string();
    std::filesystem::remove(receipt);
    std::filesystem::remove(receipt + ".power");
    Ended ended;
    int fds[2];
    REQUIRE(::pipe(fds) == 0);
    const auto started = monotonicNs();
    const pid_t child = ::fork();
    REQUIRE(child >= 0);
    if (child == 0)
    {
        static const char* context = "shut-down";
        installCrashReporter(fds[1], &context);
        body(receipt.c_str());
        ::raise(SIGSEGV);
        ::_exit(1);
    }
    ::close(fds[1]);
    char text[128];
    for (ssize_t n; (n = ::read(fds[0], text, sizeof text)) > 0;)
        ended.report.append(text, static_cast<std::size_t>(n));
    ::close(fds[0]);
    REQUIRE(::waitpid(child, &ended.status, 0) == child);
    ended.seconds = static_cast<double>(monotonicNs() - started) / 1e9;
    const auto content = [](const std::string& path) {
        const auto bytes = readFile(path);
        return bytes ? std::string(reinterpret_cast<const char*>(bytes->data()), bytes->size()) : std::string {};
    };
    ended.left = std::filesystem::is_regular_file(receipt);
    ended.receipt = content(receipt);
    ended.why = content(receipt + ".power");
    std::filesystem::remove(receipt);
    std::filesystem::remove(receipt + ".power");
    return ended;
}
[[noreturn]] void hang()
{
    for (;;)
        ::pause();
}
} // namespace

TEST_CASE("Signals: a crash while switching off ends with the promised status and receipt")
{
    const std::string report = "crash: signal 11\ncontext: shut-down\n";
    auto e = endOf([](const char* receipt) {
        (void) writeFileSynced(receipt, std::as_bytes(std::span("panel-power\n"))); // what was in it no longer holds
        exitOnCrash(76, {60}, receipt);
    });
    REQUIRE(WIFEXITED(e.status));
    CHECK(WEXITSTATUS(e.status) == 76);
    CHECK((e.left && e.receipt.empty()));
    CHECK(e.why == "it crashed\n");
    CHECK(e.report == report);

    e = endOf([](const char*) { exitOnCrash(76, {60}); }); // closing down: the complete receipt stays as it is
    REQUIRE(WIFEXITED(e.status));
    CHECK(WEXITSTATUS(e.status) == 76);
    CHECK_FALSE(e.left);

    for (const bool cancelled : {false, true}) // not switching off, or not any more
    {
        e = endOf([&](const char* receipt) {
            if (! cancelled)
                return;
            exitOnCrash(76, {1}, receipt);
            cancelExitOnCrash();
            extendExitOnCrash(); // cannot bring it back
            ::usleep(1'600'000);
        });
        REQUIRE(WIFSIGNALED(e.status));
        CHECK(WTERMSIG(e.status) == SIGSEGV);
        CHECK_FALSE(e.left);
        CHECK(e.report == report);
    }
}

TEST_CASE("Signals: a hang while switching off is ended, a write that goes on is waited for")
{
    auto e = endOf([](const char* receipt) {
        sigset_t all;
        sigfillset(&all);
        ::pthread_sigmask(SIG_BLOCK, &all, nullptr); // no signal reaches a thread that waits for a dead drive
        exitOnCrash(76, {1, 60, &slowDisk}, receipt);
        hang();
    });
    REQUIRE(WIFEXITED(e.status));
    CHECK(WEXITSTATUS(e.status) == 76);
    CHECK((e.left && e.receipt.empty()));
    CHECK(e.why == "switching off took too long\n");
    CHECK(e.report.empty()); // it goes to the launcher: the log is on the drive
    CHECK(e.seconds < 10);

    e = endOf([](const char* receipt) { // written once more after 0.7 s: the second starts again
        exitOnCrash(76, {1, 60, &slowDisk}, receipt);
        ::usleep(700'000);
        ++writtenForTest;
        hang();
    });
    CHECK((WIFEXITED(e.status) && WEXITSTATUS(e.status) == 76));
    CHECK(e.seconds >= 1.6);

    e = endOf([](const char* receipt) { // extended by the program
        exitOnCrash(76, {1, 60, &slowDisk}, receipt);
        ::usleep(700'000);
        extendExitOnCrash();
        hang();
    });
    CHECK((WIFEXITED(e.status) && WEXITSTATUS(e.status) == 76));
    CHECK(e.seconds >= 1.6);

    e = endOf([](const char* receipt) { // extended while something keeps writing: the longest time starts again too
        exitOnCrash(76, {1, 1, &busyDisk}, receipt);
        ::usleep(700'000);
        extendExitOnCrash();
        hang();
    });
    CHECK((WIFEXITED(e.status) && WEXITSTATUS(e.status) == 76));
    CHECK(e.seconds >= 1.6);
    CHECK(e.seconds < 10);

    e = endOf([](const char* receipt) { // writes that never end
        exitOnCrash(76, {1, 3, &busyDisk}, receipt);
        hang();
    });
    CHECK((WIFEXITED(e.status) && WEXITSTATUS(e.status) == 76));
    CHECK(e.seconds >= 2.9);
    CHECK(e.seconds < 15);

    e = endOf([](const char*) { // nothing to leave: the log says it
        exitOnCrash(76, {1});
        hang();
    });
    CHECK((WIFEXITED(e.status) && WEXITSTATUS(e.status) == 76));
    CHECK(e.report == "switching off took too long\n");
}

TEST_CASE("File: folders are made with those above them, or the reason is said")
{
    namespace fs = std::filesystem;
    const auto top = fs::path(tempDirectory()) / ("os-folders-" + std::to_string(processId()));
    fs::remove_all(top);
    const auto deep = top / "one" / "two" / "three";
    CHECK(makeDirectories(deep.string()));
    CHECK(fs::is_directory(deep));
    CHECK(makeDirectories(deep.string())); // there already
    CHECK_FALSE(makeDirectory(deep.string()));
    CHECK_FALSE(makeDirectory((top / "none" / "below").string()));
    CHECK(makeDirectories((top / "four" / "five").string() + "/"));
    CHECK(fs::is_directory(top / "four" / "five"));
    REQUIRE(writeFileSynced((top / "file").string(), std::as_bytes(std::span("x", 1)))); // an empty one gives way on FAT
    const auto refused = makeDirectories((top / "file" / "below").string());
    REQUIRE_FALSE(refused);
    CHECK(refused.error().message.starts_with("Could not make the folder: "));
    CHECK(refused.error().code == EEXIST);
    CHECK_FALSE(removeDirectory((top / "one").string())); // not empty
    CHECK_FALSE(removeDirectory((top / "file").string()));
    CHECK_FALSE(removeDirectory((top / "none").string()));
    CHECK(fs::is_directory(deep));
    CHECK(fs::exists(top / "file"));
    CHECK(removeDirectory(deep.string()));
    CHECK_FALSE(fs::exists(deep));
    fs::remove_all(top);
}

TEST_CASE("File: the disk traffic adds up what every disk read and wrote")
{
    CHECK(parseDiskTraffic("") == DiskTraffic {});
    CHECK(parseDiskTraffic("   8       0 sda 10 1 200 5 7 3 40 9 0 14 14\n"
                           " 179       1 mmcblk0p1 1 0 8 0 0 0 0 0 0 0 0\n") == DiskTraffic {208, 40});
    CHECK(parseDiskTraffic("   8       0 sda 10 1 200 5 7 3 41 9 0 14 14\n").written == 41);
    CHECK(parseDiskTraffic("   8       1 sda1 3 100\n   8       2 sda2 1 0 5 0 0 0 6 0 0 0 0\n") == DiskTraffic {5, 6}); // a short line
}

// The child starts with the caller's signal mask, as a forked child did: the app blocks the signals its signalfd
// reads, and a helper keeps them blocked. spawn itself blocks every signal while it runs; that must not leak. grep
// runs directly: a shell in between (dash) clears the mask it was given.
TEST_CASE("Process: the child inherits the caller's signal mask, not spawn's own")
{
    sigset_t one, previous;
    sigemptyset(&one);
    sigaddset(&one, SIGUSR1);
    REQUIRE(::pthread_sigmask(SIG_BLOCK, &one, &previous) == 0);
    auto child = Child::spawn("/bin/grep", {"^Sig", "/proc/self/status"}, scratch("sigblk.txt").string());
    REQUIRE(::pthread_sigmask(SIG_SETMASK, &previous, nullptr) == 0);
    REQUIRE(child.ok());
    REQUIRE(child.value().wait(5'000'000'000) == 0);
    std::ifstream in(scratch("sigblk.txt"));
    std::string label, hex;
    while (in >> label >> hex && label != "SigBlk:")
    {
    }
    REQUIRE(label == "SigBlk:");
    const auto mask = std::stoull(hex, nullptr, 16);
    CHECK((mask & (1ULL << (SIGUSR1 - 1))) != 0);
    CHECK((mask & (1ULL << (SIGUSR2 - 1))) == 0);
    CHECK((mask & (1ULL << (SIGTERM - 1))) == 0);
}

// Starting a helper must not write-protect our pages, as fork() does: after it, each private page the parent had
// written faults again on its next write (the audio thread's xrun on the unit). qemu-arm turns a vfork into a fork, so
// the check runs on a native host only (scripts/armel-check.sh sets FREESP16_QEMU).
TEST_CASE("Process: starting a child leaves the parent's pages writable")
{
    if (const char* qemu = std::getenv("FREESP16_QEMU"); qemu != nullptr && *qemu != '\0')
        SKIP("qemu-user starts every vfork as a fork");
    constexpr std::size_t kPages = 1024;
    const std::size_t bytes = kPages * pageSize();
    void* region = ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    REQUIRE(region != MAP_FAILED);
    (void) ::madvise(region, bytes, MADV_NOHUGEPAGE);
    auto* p = static_cast<volatile unsigned char*>(region);
    const auto writeAll = [&](unsigned char v) {
        for (std::size_t i = 0; i < bytes; i += pageSize())
            p[i] = v;
    };
    writeAll(1);
    auto child = Child::spawn("/bin/true", {});
    REQUIRE(child.ok());
    REQUIRE(child.value().wait(5'000'000'000) == 0);
    const auto before = threadPageFaults();
    writeAll(2);
    const auto after = threadPageFaults();
    ::munmap(region, bytes);
    CHECK(after.minor - before.minor < static_cast<std::int64_t>(kPages / 8));
}

TEST_CASE("DynLib: loads a system library and finds a symbol")
{
    auto lib = DynLib::open("libm.so.6");
    REQUIRE(lib.ok());
    using CosFn = double (*)(double);
    auto cosFn = lib.value().function<CosFn>("cos");
    REQUIRE(cosFn != nullptr);
    REQUIRE(cosFn(0.0) == 1.0);
    REQUIRE(lib.value().symbol("no_such_symbol_here") == nullptr);
    REQUIRE_FALSE(DynLib::open("libdoesnotexist.so.42").ok());
}

TEST_CASE("File: synced write, read back, atomic replace, free space, fs type, map")
{
    const auto a = scratch("a.bin").string(), b = scratch("b.bin").string();
    REQUIRE(writeFileSynced(a, bytesOf("first")).ok());
    REQUIRE(writeFileSynced(b, bytesOf("second")).ok());
    REQUIRE(replaceFile(b, a).ok());
    REQUIRE_FALSE(fs::exists(b));
    auto data = readFile(a);
    REQUIRE(data.ok());
    REQUIRE(data.value().size() == 6);
    REQUIRE(syncFile(a).ok());
    REQUIRE(syncDirectory(fs::path(a).parent_path().string()).ok());
    auto freeSpace = freeBytes(a);
    REQUIRE(freeSpace.ok());
    REQUIRE(freeSpace.value() > 0);
    REQUIRE_FALSE(fileSystemType(a).empty());
    REQUIRE(fileSystemType("/proc/self") == "proc");
    auto map = MappedFile::open(a);
    REQUIRE(map.ok());
    REQUIRE(std::memcmp(map.value().bytes().data(), "second", 6) == 0);
    REQUIRE_FALSE(readFile(a, 3).ok()); // over the size limit
    REQUIRE_FALSE(readFile(scratch("missing").string()).ok());
}

TEST_CASE("File: bytes are replaced where they are only in a file of one sector")
{
    const auto path = scratch("in-place.bin").string(), link = scratch("in-place.link").string();
    REQUIRE(writeFileSynced(path, bytesOf("first")).ok());
    struct stat before {}, after {};
    REQUIRE(::stat(path.c_str(), &before) == 0);
    for (const auto& text : {std::string("other"), std::string("a longer one"), std::string(512, 'x'), std::string("other")})
    {
        const auto replaced = overwriteFileSynced(path, bytesOf(text));
        REQUIRE(replaced.ok());
        CHECK(replaced.value());
        REQUIRE(::stat(path.c_str(), &after) == 0);
        CHECK(after.st_ino == before.st_ino);
        CHECK(std::ranges::equal(readFile(path).value(), bytesOf(text)));
    }
    const auto larger = scratch("in-place-larger.bin").string(), empty = scratch("in-place-empty.bin").string();
    REQUIRE(writeFileSynced(larger, bytesOf(std::string(513, 'x'))).ok());
    REQUIRE(writeFileSynced(empty, {}).ok());
    for (const auto& [file, text] : {std::pair(path, std::string()), std::pair(path, std::string(513, 'y')),
                                     std::pair(larger, std::string("x")), std::pair(empty, std::string("x"))})
    {
        const auto kept = overwriteFileSynced(file, bytesOf(text));
        REQUIRE(kept.ok());
        CHECK_FALSE(kept.value());
    }
    CHECK(readFile(larger).value().size() == 513);
    CHECK(readFile(empty).value().empty());
    ::unlink(link.c_str());
    REQUIRE(::symlink(path.c_str(), link.c_str()) == 0);
    for (const auto& none : {link, scratch("missing").string(), fs::path(path).parent_path().string()})
    {
        const auto kept = overwriteFileSynced(none, bytesOf("wrong"));
        REQUIRE(kept.ok());
        CHECK_FALSE(kept.value());
    }
    CHECK(std::ranges::equal(readFile(path).value(), bytesOf("other")));
    CHECK_FALSE(fs::exists(scratch("missing")));
}

TEST_CASE("Fat: how many entries a name takes in a folder")
{
    for (const auto* one : {"A", "KICK01.WAV", "ABCDEFGH.XYZ", "~0123ABC", "A-B_C!#$.1", "NOEXT"})
        CHECK(fatSlots(one) == 1);
    for (const auto* two : {"a", "Kick.wav", ".A", "A.", "A.B.C", "A B", "A+B", "ABCDEFGHI", "A.WAVE", "1234567890123",
                            "\xc3\xa4.WAV"})
        CHECK(fatSlots(two) == 2);
    CHECK(fatSlots("12345678901234") == 3);
    CHECK(fatSlots(std::string(26, 'x')) == 3);
    CHECK(fatSlots(std::string(27, 'x')) == 4);
    std::string wide, pairs;
    for (int i = 0; i < 13; ++i)
    {
        wide += "\xe3\x81\x82"; // one unit of UTF-16
        pairs += "\xf0\x9f\x8e\xb9"; // two
    }
    CHECK(fatSlots(wide) == 2);
    CHECK(fatSlots(pairs) == 3);
}

TEST_CASE("Fat: what a new name needs before it goes to the medium leaves nothing behind")
{
    const auto dir = scratch("fat-steps");
    fs::remove_all(dir);
    fs::create_directories(dir);
    const auto path = (dir / "a new name that is rather long, so that it takes some entries.txt").string();
    CHECK(onFat(dir.string()) == (fileSystemType(dir.string()) == "vfat"));
    roomAhead(dir.string(), 40, 8);
    if (! onFat(dir.string()))
        CHECK(RoomForName::fits(path));
    {
        const RoomForName room(path);
        REQUIRE(writeFileSynced(path, bytesOf("data")).ok());
    }
    CHECK(syncTable(dir.string()).ok());
    CHECK(std::ranges::equal(readFile(path).value(), bytesOf("data")));
    CHECK(std::distance(fs::directory_iterator(dir), fs::directory_iterator()) == 1);

    fs::create_directories(dir / "in");
    const auto moved = (dir / "in" / "a name of its own.txt").string();
    REQUIRE(moveInto(path, moved).ok());
    CHECK(std::ranges::equal(readFile(moved).value(), bytesOf("data")));
    const auto none = moveInto(path, path + "-none");
    REQUIRE_FALSE(none.ok());
    CHECK(none.error().detail.starts_with(path + ": "));
    REQUIRE(moveInto((dir / "in").string(), (dir / "out").string()).ok());
    CHECK(fs::exists(dir / "out" / "a name of its own.txt"));
    CHECK(std::distance(fs::directory_iterator(dir), fs::directory_iterator()) == 1);
}

TEST_CASE("Fat: a deleted file or folder can be held open")
{
    const auto dir = scratch("held");
    fs::remove_all(dir);
    fs::create_directories(dir / "inner");
    REQUIRE(writeFileSynced((dir / "file").string(), bytesOf("data")).ok());
    fs::create_symlink(dir / "file", dir / "link");
    CHECK_FALSE(HeldOpen::open((dir / "none").string()));
    CHECK_FALSE(HeldOpen::open((dir / "link").string()));
    const auto openFiles = [] { return std::distance(fs::directory_iterator("/proc/self/fd"), fs::directory_iterator()); };
    const auto before = openFiles();
    {
        std::vector<HeldOpen> held;
        for (const auto* name : {"file", "inner"})
        {
            auto one = HeldOpen::open((dir / name).string());
            REQUIRE(one);
            held.push_back(std::move(*one));
            fs::remove(dir / name);
        }
        CHECK(openFiles() == before + 2);
    }
    CHECK(openFiles() == before);
}

TEST_CASE("File: all that waits for a disk is written at once on a FAT disk only")
{
    const auto dir = scratch("").string();
    if (fileSystemType(dir) != "vfat")
        CHECK_FALSE(canWriteOut(dir)); // this would write out all of the computer's files
    CHECK_FALSE(canWriteOut("/proc"));
    CHECK_FALSE(canWriteOut(scratch("missing").string()));
    CHECK_FALSE(writeOut(scratch("missing").string()).ok());
    const auto path = scratch("one-file").string();
    REQUIRE(writeFileSynced(path, bytesOf("data")).ok());
    CHECK(writeOutData(path).ok());
    CHECK(std::ranges::equal(readFile(path).value(), bytesOf("data")));
    CHECK_FALSE(writeOutData(scratch("missing").string()).ok());
}

TEST_CASE("File: a new file takes no other file's place, and a renamed file or folder is there to be synced")
{
    const std::string path = scratch("created-new").string(), dir = scratch("").string();
    ::unlink(path.c_str());
    {
        auto file = OutputFile::createNew(path);
        REQUIRE(file.ok());
        REQUIRE(file.value().write(0, std::as_bytes(std::span("one", 3))).ok());
    }
    const auto again = OutputFile::createNew(path);
    REQUIRE_FALSE(again.ok());
    CHECK(again.error().code == EEXIST);
    CHECK(syncRenamed(path).ok());
    CHECK(syncRenamed(dir).ok());
    CHECK_FALSE(syncRenamed(path + "-none").ok());
    CHECK(OutputFile::create(path).ok());
    ::unlink(path.c_str());
}

TEST_CASE("File: readThrough reads a file to its end in pieces, keeping none; the callback paces or stops it")
{
    const auto path = scratch("through.bin").string();
    std::string text(10000, 'x');
    REQUIRE(writeFileSynced(path, bytesOf(text)).ok());
    std::vector<std::uint64_t> seen;
    auto all = readThrough(path, 4096, [&](std::uint64_t done, std::uint64_t total) {
        CHECK(total == 10000);
        seen.push_back(done);
        return true;
    });
    REQUIRE(all.ok());
    CHECK(all.value() == 10000);
    CHECK(seen == std::vector<std::uint64_t> {4096, 8192, 10000});
    auto first = readThrough(path, 4096, [](std::uint64_t, std::uint64_t) { return false; }); // stops after one piece
    REQUIRE(first.ok());
    CHECK(first.value() == 4096);
    CHECK_FALSE(readThrough(scratch("missing").string(), 4096, {}).ok());
}

TEST_CASE("File: a file of more than 2 GB is synced, and read to be copied or sent ahead")
{
    // What a plain open() refuses on a 32-bit system. Without its data: only its length is there.
    const auto path = scratch("large.bin").string();
    {
        std::ofstream(path) << "x";
        std::error_code ec;
        std::filesystem::resize_file(path, (std::uint64_t {1} << 31) + 1, ec);
        if (ec)
            SKIP("no such file here: " << ec.message());
    }
    CHECK(syncFile(path).ok());
    CHECK(syncRenamed(path).ok());
    std::uint64_t length = 0;
    CHECK(readThrough(path, 4096, [&](std::uint64_t, std::uint64_t total) { length = total; return false; }).ok());
    CHECK(length == (std::uint64_t {1} << 31) + 1);
    const auto full = copyFile(path, "/dev/full"); // it could be read: what fails is the writing
    REQUIRE_FALSE(full.ok());
    CHECK(full.error().code == ENOSPC);
    ::unlink(path.c_str());
}

TEST_CASE("Memory: moduleSegments gives a loaded library's segments in whole pages")
{
    auto lib = DynLib::open("libm.so.6");
    REQUIRE(lib.ok());
    const void* cosAddress = lib.value().symbol("cos");
    REQUIRE(cosAddress != nullptr);
    const auto segments = moduleSegments(cosAddress);
    REQUIRE_FALSE(segments.empty());
    bool holdsCos = false;
    for (const auto& seg : segments)
    {
        const auto at = reinterpret_cast<std::uintptr_t>(seg.address);
        CHECK(at % pageSize() == 0);
        CHECK(seg.bytes % pageSize() == 0);
        CHECK(seg.bytes > 0);
        const auto c = reinterpret_cast<std::uintptr_t>(cosAddress);
        holdsCos = holdsCos || (c >= at && c < at + seg.bytes);
    }
    CHECK(holdsCos);
    CHECK(moduleSegments(nullptr).empty());
}

TEST_CASE("InputFile: positional reads beyond two GiB and after moving the handle")
{
    const auto path = scratch("large-input.wav");
    constexpr std::int64_t offset = (std::int64_t{1} << 31) + 24;
    {
        std::ofstream stream(path, std::ios::binary);
        stream.seekp(static_cast<std::streamoff>(offset));
        stream.put('x');
        REQUIRE(stream.good());
    }
    auto opened = base::os::InputFile::open(path.string());
    REQUIRE(opened.ok());
    auto input = std::move(opened.value());
    CHECK(input.size() == offset + 1);
    char bytes[2] = {};
    REQUIRE(input.read(offset, bytes, sizeof(bytes)) == 1);
    CHECK(bytes[0] == 'x');
    CHECK(input.read(-1, bytes, sizeof(bytes)) == 0);
    CHECK(input.read(offset + 1, bytes, sizeof(bytes)) == 0);
    fs::remove(path);
}

TEST_CASE("OpenDirectory: writes stay on the opened directory after its path changes")
{
    const auto dir = fs::path(tempDirectory()) / ("open-directory-" + std::to_string(processId()));
    const auto mount = dir / "mount", original = dir / "original";
    fs::create_directories(mount);
    {
        auto opened = OpenDirectory::open(mount.string());
        REQUIRE(opened);
        const auto identity = opened.value().identity();
        auto directory = std::move(opened.value());
        fs::rename(mount, original);
        fs::create_directory(mount);
        const auto replacement = OpenDirectory::open(mount.string());
        REQUIRE(replacement);
        CHECK(replacement.value().identity() != identity);
        const auto written = fs::path(directory.path()) / "project";
        REQUIRE(writeFileSynced(written.string(), bytesOf("project")));
        CHECK(fs::exists(original / "project"));
        CHECK_FALSE(fs::exists(mount / "project"));
    }
    fs::remove_all(dir);
}

TEST_CASE("FolderLock: one holder at a time, released when it goes; no file is left")
{
    // (In the temporary folder: the build folder may be a host mount without locks.)
    const fs::path dir = fs::path(tempDirectory()) / ("folder-lock-" + std::to_string(processId()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    {
        auto a = FolderLock::acquire(dir.string());
        REQUIRE(a);
        CHECK(a.value().held());
        auto b = FolderLock::acquire(dir.string()); // another open of the folder (another program, or this one)
        REQUIRE_FALSE(b);
        CHECK(b.error().message == "The folder is in use");
        FolderLock moved = std::move(a.value());
        CHECK(moved.held());
        CHECK_FALSE(a.value().held());
        CHECK_FALSE(FolderLock::acquire(dir.string()));
    }
    auto again = FolderLock::acquire(dir.string());
    REQUIRE(again);
    CHECK(fs::is_empty(dir));
    CHECK_FALSE(FolderLock::acquire((dir / "missing").string()));
    again = FolderLock {};
    fs::remove_all(dir);
}

TEST_CASE("Socket: RTP unicast requires no multicast interface")
{
    auto tx = UdpSocket::bind(Ipv4::loopback(), 0, false);
    REQUIRE(tx.ok());
    CHECK(tx.value().configureAudio(Ipv4::loopback(), Ipv4::loopback()));
    // A local loopback subnet broadcast must fail on an RTP socket.
    CHECK_FALSE(tx.value().sendTo({{127, 255, 255, 255}}, 5004, {}));
    CHECK(tx.value().configureAudio({{239, 16, 0, 16}}, Ipv4::any()));
}

TEST_CASE("Socket: UDP over loopback, interfaces listed")
{
    auto rx = UdpSocket::bind(Ipv4::loopback(), 0);
    REQUIRE(rx.ok());
    const auto port = rx.value().localPort();
    REQUIRE(port != 0);
    auto tx = UdpSocket::bind(Ipv4::any(), 0);
    REQUIRE(tx.ok());
    REQUIRE(tx.value().sendTo(Ipv4::loopback(), port, bytesOf("beat")));
    Poller p;
    REQUIRE(p.add(rx.value().nativeHandle(), kReadable, 0));
    PollReady r[1];
    REQUIRE(p.wait(r, 1'000'000'000) == 1);
    std::byte buf[64];
    Datagram d;
    REQUIRE(rx.value().receive(buf, d));
    REQUIRE(d.size == 4);
    REQUIRE(d.from == Ipv4::loopback());
    REQUIRE_FALSE(rx.value().receive(buf, d)); // non-blocking: nothing more

    bool loopbackSeen = false;
    for (const auto& ni : networkInterfaces())
        loopbackSeen |= ni.loopback && ni.running && ni.address == Ipv4::loopback();
    REQUIRE(loopbackSeen);
}

TEST_CASE("Network interfaces: a labelled address has its port's hardware address")
{
    std::vector<NetInterface> n(5);
    n[0].name = "eth0:driftnet"; // the order the system reports them in is not fixed
    n[1].name = "eth0";
    n[1].mac = {0xc8, 0x3d, 0xfc, 1, 2, 3};
    n[2].name = "eth0:link";
    n[3].name = "eth";
    n[3].mac = {9, 9, 9, 9, 9, 9};
    n[4].name = "usb0:1"; // no such port
    shareHardwareAddresses(n);
    CHECK(n[0].mac == n[1].mac);
    CHECK(n[2].mac == n[1].mac);
    CHECK(n[4].mac == decltype(n[4].mac) {});
}

TEST_CASE("Paths: XDG variables are honoured")
{
    ::setenv("XDG_CONFIG_HOME", "/tmp/xdg-config-test", 1);
    REQUIRE(configDirectory() == "/tmp/xdg-config-test");
    ::setenv("XDG_CONFIG_HOME", "relative/ignored", 1); // XDG: relative paths are invalid
    REQUIRE(configDirectory() == homeDirectory() + "/.config");
    ::unsetenv("XDG_CONFIG_HOME");
    REQUIRE(dataDirectory() == (environment("XDG_DATA_HOME") ? *environment("XDG_DATA_HOME")
                                                             : homeDirectory() + "/.local/share"));
    REQUIRE_FALSE(tempDirectory().empty());
}

TEST_CASE("Process: the environment variables with a prefix")
{
    ::setenv("FREESP16TEST_A", "1", 1);
    ::setenv("FREESP16TEST_B", "x=y", 1);
    ::setenv("FREESP16TESTX", "", 1);
    auto vars = environmentWithPrefix("FREESP16TEST_");
    std::sort(vars.begin(), vars.end());
    const std::vector<std::pair<std::string, std::string>> want {{"FREESP16TEST_A", "1"}, {"FREESP16TEST_B", "x=y"}};
    REQUIRE(vars == want);
    ::unsetenv("FREESP16TEST_A");
    ::unsetenv("FREESP16TEST_B");
    ::unsetenv("FREESP16TESTX");
    REQUIRE(environmentWithPrefix("FREESP16TEST_").empty());
}
