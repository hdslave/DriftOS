// A file read as memory (base/os/PagedFile.h): its bytes, a file that gets shorter while it is open, and that locking the
// program's memory leaves it out.
#include "base/os/File.h"
#include "base/os/Memory.h"
#include "base/os/PagedFile.h"
#include "base/os/Process.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;
using base::os::PagedFile;

namespace
{
struct TestFile
{
    explicit TestFile(std::size_t size)
        : path(fs::path(APP_ARTIFACT_DIR) / ("paged-" + std::to_string(base::os::processId()))), bytes(size)
    {
        for (std::size_t i = 0; i < size; ++i)
            bytes[i] = static_cast<std::byte>(i * 7 + i / 4096 + 1);
        REQUIRE(base::os::writeFileSynced(path.string(), bytes).ok());
    }
    ~TestFile()
    {
        std::error_code ec;
        fs::remove(path, ec);
    }
    fs::path path;
    std::vector<std::byte> bytes;
};
} // namespace

TEST_CASE("os.paged: a file's bytes, held and let go", "[os][paged]")
{
    const TestFile file(200000);
    auto opened = PagedFile::open(file.path.string());
    REQUIRE(opened.ok());
    auto paged = std::move(opened.value());
    REQUIRE(paged.bytes().size() == file.bytes.size());
    CHECK(paged.hold(0, 65536));
    CHECK(paged.hold(196608, 32768)); // past the end: what there is
    CHECK(std::equal(file.bytes.begin(), file.bytes.end(), paged.bytes().begin()));
    paged.letGo(0, 65536);
    CHECK(std::equal(file.bytes.begin(), file.bytes.end(), paged.bytes().begin()));
    CHECK_FALSE(paged.failed());
    const auto at = reinterpret_cast<std::uintptr_t>(paged.bytes().data());
    CHECK(PagedFile::contains(at));
    CHECK(PagedFile::contains(at + 199999));
    CHECK_FALSE(PagedFile::contains(reinterpret_cast<std::uintptr_t>(&file)));
    paged = PagedFile {};
    CHECK_FALSE(PagedFile::contains(at));

    CHECK_FALSE(PagedFile::open("/nowhere/at/all").ok());
    CHECK_FALSE(PagedFile::open(APP_ARTIFACT_DIR).ok());
}

TEST_CASE("os.paged: all open files together have a largest length", "[os][paged]")
{
    const TestFile file(100000);
    CHECK(PagedFile::openBytes() == 0);
    auto first = PagedFile::open(file.path.string(), 200000);
    auto second = PagedFile::open(file.path.string(), 200000);
    REQUIRE((first.ok() && second.ok()));
    CHECK(PagedFile::openBytes() == 200000);
    const auto third = PagedFile::open(file.path.string(), 299999);
    REQUIRE_FALSE(third.ok());
    CHECK(third.error().code == ENOMEM);
    first.value() = PagedFile {};
    CHECK(PagedFile::openBytes() == 100000);
    CHECK(PagedFile::open(file.path.string(), 200000).ok());
}

TEST_CASE("os.paged: what the storage cannot give any more reads as zeros", "[os][paged]")
{
    if (const char* qemu = std::getenv("FREESP16_QEMU"); qemu != nullptr && *qemu != '\0')
        SKIP("qemu-user tells the handler of a bus error a wrong address");
    const TestFile file(400000);
    auto paged = std::move(PagedFile::open(file.path.string()).value());
    CHECK(paged.bytes()[1000] == file.bytes[1000]);
    fs::resize_file(file.path, 100000);
    CHECK(paged.bytes()[300000] == std::byte {0});
    CHECK(paged.bytes()[390000] == std::byte {0});
    CHECK(paged.failed());
    CHECK(paged.bytes()[50000] == file.bytes[50000]);
}

TEST_CASE("os.paged: a page that stays unreadable ends the program instead of holding it up", "[os][paged]")
{
    const TestFile file(100000);
    const auto paged = std::move(PagedFile::open(file.path.string()).value());
    siginfo_t error {}; // as the kernel tells it, again and again for one page
    error.si_signo = SIGBUS;
    error.si_code = BUS_ADRERR;
    error.si_addr = const_cast<std::byte*>(paged.bytes().data()) + 50000;
    const auto child = ::fork();
    REQUIRE(child >= 0);
    if (child == 0)
    {
        for (int i = 0; i < 1000; ++i)
            (void) ::syscall(SYS_rt_sigqueueinfo, ::getpid(), SIGBUS, &error);
        ::_exit(0);
    }
    int status = 0;
    REQUIRE(::waitpid(child, &status, 0) == child);
    CHECK_FALSE((WIFEXITED(status) && WEXITSTATUS(status) == 0));
}

namespace
{
struct Locked
{
    long file = -1, others = 0; // kB: the mapping at `at`, all others together
};
// /proc/self/smaps: a line with the range of each mapping, then its numbers.
Locked lockedNow(std::uintptr_t at)
{
    std::ifstream maps("/proc/self/smaps");
    std::string line;
    bool mine = false;
    Locked out;
    while (std::getline(maps, line))
    {
        unsigned long long begin = 0, end = 0;
        long kb = 0;
        if (std::sscanf(line.c_str(), "%llx-%llx ", &begin, &end) == 2)
            mine = at >= begin && at < end;
        else if (std::sscanf(line.c_str(), "Locked: %ld kB", &kb) == 1)
        {
            if (mine)
                out.file = std::max(out.file, 0L) + kb;
            else
                out.others += kb;
        }
    }
    return out;
}
} // namespace

TEST_CASE("os.paged: locking the program's memory with a file open", "[os][paged]")
{
    const TestFile file(100000);
    const auto paged = std::move(PagedFile::open(file.path.string()).value());
    const auto at = reinterpret_cast<std::uintptr_t>(paged.bytes().data());
    if (! base::os::lockMemory(file.bytes.data(), file.bytes.size()) || lockedNow(at).others == 0)
        SKIP("this system does not let a program lock its memory (the sanitizers do not either)");
    REQUIRE(base::os::lockCurrentMemory());
    const auto now = lockedNow(at);
    CHECK(now.file == 0);
    CHECK(now.others > 100);
}
