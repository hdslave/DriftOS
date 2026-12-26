#include "base/os/File.h"
#include "base/os/Memory.h"
#include "services/interop/sp16/StockPackage.h"
#include "services/interop/sp16/StockZip.h"
#include "services/library/SamplePool.h"
#include "services/store/AtomicWriter.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <vector>

namespace fs = std::filesystem;
using namespace services::interop::sp16;

namespace
{
fs::path tempRoot(const char* name)
{
    const auto dir = fs::temp_directory_path() / "driftos-stream-pkg-test" / name;
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}
} // namespace

TEST_CASE("ZipFileWriter and ZipFileReader: round-trip, no data descriptor, CRC check, and equality", "[services][package][stream]")
{
    const auto dir = tempRoot("zip-roundtrip");
    const auto zipPath = dir / "test.tpkg";
    const auto rawPath = dir / "sample.bin";

    std::vector<std::byte> storedData(128);
    std::vector<std::byte> bigData(300 * 1024);
    for (std::size_t i = 0; i < storedData.size(); ++i)
        storedData[i] = static_cast<std::byte>((i * 17u) & 0xFFu);
    for (std::size_t i = 0; i < bigData.size(); ++i)
        bigData[i] = static_cast<std::byte>((i * 31u + (i >> 8)) & 0xFFu);
    REQUIRE(base::os::writeFileSynced(rawPath.string(), bigData));

    {
        auto staged = services::store::StagedFile::create(zipPath);
        REQUIRE(staged);
        ZipFileWriter writer(staged->file());
        REQUIRE(writer.addBytes("song.prj", storedData, 0));
        REQUIRE(writer.addBytes("kick.wav", bigData, kSampleLevel));
        REQUIRE(writer.finish());
        REQUIRE(staged->commit(zipPath));
    }

    // Verify local headers do NOT set bit 3 (data descriptor), required for stock SP-16 1.60.
    const auto rawZip = base::os::readFile(zipPath.string(), 4 << 20);
    REQUIRE(rawZip);
    REQUIRE(rawZip->size() >= 30);
    const auto flags = static_cast<unsigned>(rawZip.value()[6]) | (static_cast<unsigned>(rawZip.value()[7]) << 8);
    CHECK((flags & (1u << 3)) == 0);

    // Existing in-memory readZip() must read the streamed archive identically.
    const auto memEntries = readZip(rawZip.value(), 4 << 20);
    REQUIRE(memEntries);
    REQUIRE(memEntries->size() == 2);
    CHECK(memEntries.value()[0].data == storedData);
    CHECK(memEntries.value()[1].data == bigData);

    // Streaming ZipFileReader round-trips and verifies file equality.
    auto reader = ZipFileReader::open(zipPath, 4 << 20);
    REQUIRE(reader);
    REQUIRE(reader->entries().size() == 2);
    const auto prj = reader->readEntry(0, 1024);
    REQUIRE(prj);
    CHECK(prj.value() == storedData);

    const auto eq = reader->entryEqualsFile(1, rawPath);
    REQUIRE(eq);
    CHECK(eq.value());

    const auto outPath = dir / "extracted.wav";
    {
        auto out = base::os::OutputFile::create(outPath.string());
        REQUIRE(out);
        REQUIRE(reader->extractEntry(1, out.value()));
        REQUIRE(out->sync());
    }
    const auto got = base::os::readFile(outPath.string(), 4 << 20);
    REQUIRE(got);
    CHECK(got.value() == bigData);

    fs::remove_all(dir);
}

TEST_CASE("SamplePool: OS availableMemory reserve caps availableBytes", "[services][memory]")
{
    struct Guard
    {
        ~Guard() { base::os::assumeAvailableMemory(0); }
    } reset;

    services::library::Workers workers(base::threads::ThreadMap {}, 1);
    services::library::SamplePool::Config cfg;
    cfg.limitBytes = 512ll << 20;
    cfg.keepSystemBytes = 96ll << 20;
    services::library::SamplePool pool(workers, cfg);

    base::os::assumeAvailableMemory(128ull << 20);
    CHECK(pool.availableBytes() == (32ll << 20));

    base::os::assumeAvailableMemory(64ull << 20);
    CHECK(pool.availableBytes() == 0);

    base::os::assumeAvailableMemory(1024ull << 20);
    CHECK(pool.availableBytes() == (512ll << 20));
}
