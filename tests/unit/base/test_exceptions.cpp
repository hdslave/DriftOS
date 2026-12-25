// An exception has to get out of a function with a very large stack frame. Test functions have such frames in the
// sanitizer builds, and Catch2 ends a skipped or failed test with an exception: one that cannot get out ends the whole
// test program (cmake/Flags.cmake, arm64).
#include <catch_amalgamated.hpp>

#include <cstddef>

namespace
{
constexpr std::size_t kFrameBytes = 450'000;

struct CountsItsEnd
{
    int& ended;
    ~CountsItsEnd() { ++ended; }
};

[[gnu::noinline]] void touch(volatile char& byte) { byte = 1; }

[[gnu::noinline]] void throwFromLargeFrame(int value, int& ended)
{
    volatile char frame[kFrameBytes];
    touch(frame[0]);
    const CountsItsEnd local {ended};
    if (value != 0)
        throw value;
    touch(frame[kFrameBytes - 1]);
}
} // namespace

TEST_CASE("exceptions: one gets out of a function with a very large stack frame", "[base][exceptions]")
{
    int ended = 0;
    CHECK_NOTHROW(throwFromLargeFrame(0, ended));
    CHECK_THROWS_AS(throwFromLargeFrame(7, ended), int);
    CHECK(ended == 2);
}
