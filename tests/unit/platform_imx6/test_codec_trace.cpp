#include "base/os/File.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"
#include "platform/imx6/io/CodecTrace.h"

#include <catch_amalgamated.hpp>

#include <filesystem>

namespace
{
namespace fs = std::filesystem;
using platform::imx6::CodecRoute;
using platform::imx6::CodecTrace;

std::string readFile(const fs::path& path)
{
    const auto bytes = base::os::readFile(path.string(), 1 << 20);
    REQUIRE(bytes);
    return {reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size()};
}

struct Folder
{
    fs::path path = fs::path(base::os::tempDirectory()) / ("codec-trace-" + std::to_string(base::os::processId()));
    Folder() { REQUIRE(fs::create_directory(path)); }
    ~Folder()
    {
        std::error_code err;
        fs::remove_all(path, err);
    }
};
} // namespace

TEST_CASE("imx6 codec: trace preserves accepted PCM fragments, primes and retries", "[codec-trace]")
{
    Folder parent;
    CodecTrace trace(64, true);
    auto map = platform::imx6::boards::kTdmMap;
    map[0].left = 1;
    map[0].right = 15;
    std::array<std::int16_t, 16> frame{};
    frame[1] = 0x1234;
    frame[15] = -2;
    trace.accepted(CodecRoute::Main, frame.data(), 1, true);
    trace.fault(CodecRoute::Main);
    trace.retry = true;
    trace.accepted(CodecRoute::Main, frame.data(), 1);
    trace.retry = false;
    const std::int32_t aux[]{0x5a800000, 0x007fffff, -1, 0};
    trace.accepted(CodecRoute::Return, aux, 1);
    trace.accepted(CodecRoute::Return, aux + 2, 1);
    trace.finishPeriod();
    for (int i = 0; i < 10; ++i)
    {
        trace.accepted(CodecRoute::Send, aux, 1);
        trace.finishPeriod();
    }
    REQUIRE(trace.save(parent.path.string(), map));
    const auto dir = fs::directory_iterator(parent.path)->path();
    const auto main = readFile(dir / "MAIN.wav");
    REQUIRE(main.size() == 44 + 16);
    CHECK(main[20] == 1); // integer PCM
    CHECK(main[34] == 32);
    CHECK(main.substr(44) == std::string("\0\0\x34\x12\0\0\xfe\xff\0\0\x34\x12\0\0\xfe\xff", 16));
    const auto ret = readFile(dir / "FILTER-RETURN.wav");
    REQUIRE(ret.size() == 44 + 12);
    CHECK(ret.substr(44) == std::string("\0\0\x80\xff\xff\x7f\xff\xff\xff\0\0\0", 12));
    CHECK(fs::file_size(dir / "FILTER-SEND.wav") == 44 + 8 * 6);
    const auto manifest = readFile(dir / "periods.tsv");
    CHECK(manifest.find("0\tMAIN\t0\t1\t1\t0\n0\tMAIN\t1\t1\t0\t1\n") != std::string::npos);
    CHECK(manifest.find("# first_fault MAIN 0\n") != std::string::npos);
}

TEST_CASE("imx6 codec: trace retains pre-fault samples even when fragmented writes fill the recorder", "[codec-trace]")
{
    Folder parent;
    CodecTrace trace(2048, true); // 32 chunks
    const std::int32_t stereo[]{1, -1};
    for (int i = 0; i < 48; ++i)
    {
        trace.accepted(CodecRoute::Phones, stereo, 1);
        trace.finishPeriod();
    }
    trace.fault(CodecRoute::Phones);
    for (int i = 0; i < 60; ++i)
        trace.accepted(CodecRoute::Phones, stereo, 1);
    trace.finishPeriod();
    REQUIRE(trace.save(parent.path.string(), platform::imx6::boards::kTdmMap));
    const auto dir = fs::directory_iterator(parent.path)->path();
    const auto manifest = readFile(dir / "periods.tsv");
    CHECK(manifest.find("32\tPHONES\t0\t1") != std::string::npos);
    CHECK(manifest.find("trigger_period=48 history_chunks_evicted=32 recorder_overflow_frames=44") !=
          std::string::npos);
    CHECK(fs::file_size(dir / "PHONES.wav") == 44 + 32 * 6);
}

TEST_CASE("imx6 codec: MAIN WAV retains both halves of the accepted DAC words", "[codec-trace]")
{
    Folder parent;
    CodecTrace trace(64, true);
    auto map = platform::imx6::boards::kTdmMap;
    map[0].left = 4;
    map[0].right = 6;
    map[1].left = 7; // an explicit odd-slot override is part of the physical right DAC word
    std::array<std::uint16_t, 2 * platform::imx6::boards::kMainPcmChannels> frames{};
    frames[5] = 0x4000;
    frames[6] = 0x8000;
    frames[7] = 1;
    frames[20] = 0x7fff;
    frames[21] = 0xffff;
    frames[22] = 0xffff;
    frames[23] = 0xffff;
    trace.accepted(CodecRoute::Main, frames.data(), 2);
    REQUIRE(trace.save(parent.path.string(), map));
    const auto wav = readFile(fs::directory_iterator(parent.path)->path() / "MAIN.wav");
    REQUIRE(wav.size() == 60);
    CHECK(wav.substr(44) == std::string("\0\x40\0\0\x01\0\0\x80\xff\xff\xff\x7f\xff\xff\xff\xff", 16));
}

TEST_CASE("imx6 codec: keep first and recent nonoverlapping incidents independently per route", "[codec-trace]")
{
    Folder parent;
    CodecTrace trace(64, true);
    for (int i = 0; i <= 96; ++i)
    {
        if (i % 16 == 0 || i == 1)
            trace.fault(CodecRoute::Main);
        if (i == 1 || i == 17)
            trace.fault(CodecRoute::Phones);
        trace.finishPeriod();
    }
    REQUIRE(trace.save(parent.path.string(), platform::imx6::boards::kTdmMap));
    const auto manifest = readFile(fs::directory_iterator(parent.path)->path() / "periods.tsv");
    CHECK(manifest.find(
              "# first_fault MAIN 0\n# repeat_fault MAIN 64\n# repeat_fault MAIN 80\n# repeat_fault MAIN 96\n") !=
          std::string::npos);
    CHECK(manifest.find("# fault_windows MAIN suppressed=1 overwritten=3\n") != std::string::npos);
    CHECK(manifest.find("# first_fault PHONES 1\n# repeat_fault PHONES 17\n") != std::string::npos);
    CHECK(manifest.find("# fault_windows PHONES suppressed=0 overwritten=0\n") != std::string::npos);
    CHECK(manifest.find("trigger_period=0 ") != std::string::npos);
}
