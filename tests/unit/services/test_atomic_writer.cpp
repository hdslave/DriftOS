// AtomicWriter (plan §11.1; v1 FMT-002, PRJ-010/011/014), ported from v1 tests/unit/store/test_atomic_writer: fault
// injection at every commit step (crash, torn FAT rename, failure) never loses both the old and the new bundle;
// failures leave the old bundle and no staging behind; start-up recovery. Plus the fork-and-kill test of the plan
// (RELIABILITY_KILLS=<n>, default 40; the deep run is 1000).
#include "services/store/AtomicWriter.h"

#include "base/os/File.h"
#include "unit/services/FileSizeLimit.h"

#include <catch_amalgamated.hpp>

#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>

using namespace services::store;
namespace fs = std::filesystem;
using Step = AtomicWriter::Step;
using Fault = AtomicWriter::Fault;
using Mode = AtomicWriter::Mode;

namespace
{
constexpr int kFiles = 17; // a manifest + 16 scene chunks, as a bundle has

fs::path scratch(const std::string& name)
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "services" / name;
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

std::string readText(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    std::stringstream s;
    s << in.rdbuf();
    return s.str();
}

void writeText(const fs::path& p, const std::string& text)
{
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << text;
}

std::string chunk(int version, int file, std::size_t size)
{
    std::string s = "v" + std::to_string(version) + " f" + std::to_string(file) + "\n";
    s.resize(size, static_cast<char>('a' + (version + file) % 26));
    return s;
}

// Stages version `v` of a bundle into `w`.
void stage(AtomicWriter& w, int v, std::size_t size = 64)
{
    for (int f = 0; f < kFiles; ++f)
        REQUIRE(w.writeFile("chunk-" + std::to_string(f) + ".cbor", chunk(v, f, size)).ok());
}

// The version a complete bundle holds; −1 when it is missing or any file is from another version or cut.
int versionOf(const fs::path& bundle, std::size_t size = 64)
{
    if (! fs::is_directory(bundle))
        return -1;
    const auto first = readText(bundle / "chunk-0.cbor");
    if (first.size() < 2 || first[0] != 'v')
        return -1;
    const int v = std::atoi(first.c_str() + 1);
    for (int f = 0; f < kFiles; ++f)
        if (readText(bundle / ("chunk-" + std::to_string(f) + ".cbor")) != chunk(v, f, size))
            return -1;
    return v;
}

base::Result<void> saveWithFault(int version, const fs::path& bundle, Mode mode, Step at, Fault f)
{
    AtomicWriter w(bundle, mode);
    stage(w, version);
    REQUIRE(w.writeFile("samples/carried.wav", "RIFF").ok());
    w.setFaultHook([=](Step s) { return s == at ? f : Fault::None; });
    return w.commit();
}

int leftovers(const fs::path& folder, const std::string& bundleName, bool countOrphans)
{
    int n = 0;
    for (const auto& e : fs::directory_iterator(folder))
    {
        const auto name = e.path().filename().string();
        if (name == bundleName || (! countOrphans && name.find(".orphan-") != std::string::npos))
            continue;
        ++n;
    }
    return n;
}
} // namespace

TEST_CASE("store: a fault at any commit step never loses both bundles", "[services][store]")
{
    int cases = 0;
    for (const auto mode : {Mode::Posix, Mode::Fat})
        for (const bool firstSave : {false, true})
            for (const auto step : {Step::Seal, Step::MoveOld, Step::Install, Step::Clean})
                for (const auto fault : {Fault::Crash, Fault::Torn, Fault::Fail})
                {
                    if (fault == Fault::Torn && mode != Mode::Fat)
                        continue; // a POSIX rename is atomic
                    if (firstSave && (step == Step::MoveOld || step == Step::Clean))
                        continue; // steps that only exist when there is an old bundle
                    if (step == Step::Clean && fault == Fault::Torn)
                        continue; // not a rename
                    const auto dir = scratch("fault");
                    const auto bundle = dir / "Song.sixteen";
                    if (! firstSave)
                        REQUIRE(saveWithFault(1, bundle, mode, Step::Seal, Fault::None).ok());
                    const auto r = saveWithFault(2, bundle, mode, step, fault);
                    INFO("mode " << (mode == Mode::Fat ? "fat" : "posix") << ", first save " << firstSave << ", step "
                                 << static_cast<int>(step) << ", fault " << static_cast<int>(fault));
                    // A failed clean-up is not a failed save: the new bundle is in place, B.bak is left for recovery.
                    CHECK(r.ok() == (step == Step::Clean && fault == Fault::Fail));

                    if (fault == Fault::Fail && step != Step::Clean)
                    {
                        // An orderly failure undoes itself at once: old intact, no staging left, the path named.
                        CHECK(r.error().message.find(dir.string()) != std::string::npos);
                        CHECK(leftovers(dir, "Song.sixteen", true) == 0);
                        CHECK(versionOf(bundle) == (firstSave ? -1 : 1));
                        ++cases;
                        continue;
                    }

                    // The process "died" here: start-up recovery.
                    AtomicWriter::recoverLeftovers(dir);
                    const int v = versionOf(bundle);
                    if (firstSave && step == Step::Seal)
                        CHECK(v == -1); // nothing was saved yet, and nothing is invented
                    else
                    {
                        CHECK((v == 2 || (! firstSave && v == 1)));
                        if (step != Step::Seal)
                            CHECK(v == 2); // a sealed bundle always wins: from MoveOld on the new save is in place
                        CHECK(fs::is_regular_file(bundle / "samples/carried.wav"));
                    }
                    CHECK(leftovers(dir, "Song.sixteen", false) == 0);
                    if (fault == Fault::Torn)
                        CHECK(leftovers(dir, "Song.sixteen", true) > 0); // orphans are never deleted
                    ++cases;
                }
    CHECK(cases == 29);
}

TEST_CASE("store: a failed folder sync reports whether the bundle was installed", "[services][store]")
{
    for (const auto mode : {Mode::Posix, Mode::Fat})
        for (const bool firstSave : {false, true})
            for (const auto step : {Step::Seal, Step::MoveOld, Step::Install})
            {
                if (firstSave && step == Step::MoveOld)
                    continue;
                INFO("mode " << (mode == Mode::Fat ? "fat" : "posix") << ", first save " << firstSave << ", step "
                             << static_cast<int>(step));
                const auto dir = scratch("syncfail");
                const auto bundle = dir / "Song.sixteen";
                if (! firstSave)
                    REQUIRE(saveWithFault(1, bundle, mode, Step::Seal, Fault::None).ok());
                {
                    AtomicWriter writer(bundle, mode);
                    stage(writer, 2);
                    CHECK_FALSE(writer.installed());
                    writer.setFaultHook([step](Step current)
                    { return current == step ? Fault::SyncFail : Fault::None; });
                    const auto result = writer.commit();
                    REQUIRE_FALSE(result.ok());
                    CHECK(result.error().message.find("sync") != std::string::npos);
                    CHECK(writer.installed() == (step == Step::Install));
                }
                if (step == Step::Install)
                {
                    // The installed save and any previous bundle are available for recovery.
                    CHECK(versionOf(bundle) == 2);
                    CHECK(versionOf(AtomicWriter::backupOf(bundle)) == (firstSave ? -1 : 1));
                    CHECK(fs::is_regular_file(AtomicWriter::journalOf(bundle)) == (mode == Mode::Fat));
                    AtomicWriter::recoverLeftovers(dir);
                    CHECK(versionOf(bundle) == 2);
                }
                else
                {
                    CHECK(versionOf(bundle) == (firstSave ? -1 : 1));
                    CHECK(leftovers(dir, "Song.sixteen", true) == 0);
                }
                CHECK(saveWithFault(3, bundle, mode, Step::Seal, Fault::None).ok());
                CHECK(versionOf(bundle) == 3);
                CHECK(leftovers(dir, "Song.sixteen", true) == 0);
            }
}

TEST_CASE("store: torn renames are reported as needing a disk check", "[services][store]")
{
    const auto dir = scratch("torn");
    const auto bundle = dir / "Song.sixteen";
    REQUIRE(saveWithFault(1, bundle, Mode::Fat, Step::Seal, Fault::None).ok());
    CHECK_FALSE(saveWithFault(2, bundle, Mode::Fat, Step::MoveOld, Fault::Torn).ok());
    CHECK(fs::is_regular_file(AtomicWriter::journalOf(bundle)));
    const auto recovery = AtomicWriter::recover(bundle);
    CHECK(recovery.needsDiskCheck);
    CHECK_FALSE(fs::exists(AtomicWriter::journalOf(bundle)));
    CHECK(versionOf(bundle) == 2);
    REQUIRE(saveWithFault(3, bundle, Mode::Fat, Step::Seal, Fault::None).ok()); // the next save works normally
    CHECK(versionOf(bundle) == 3);
}

TEST_CASE("store: a hostile journal never moves anything outside the bundle's names", "[services][store]")
{
    const auto dir = scratch("journal");
    const auto bundle = dir / "Song.sixteen";
    REQUIRE(saveWithFault(1, bundle, Mode::Fat, Step::Seal, Fault::None).ok());
    writeText(dir / "precious" / "data.txt", "mine");
    writeText(AtomicWriter::journalOf(bundle), "seal ../precious");
    fs::create_directory(AtomicWriter::sealedOf(bundle));
    AtomicWriter::recover(bundle);
    CHECK(readText(dir / "precious" / "data.txt") == "mine");
}

TEST_CASE("store: saves carry the bundle's other files over", "[services][store]")
{
    const auto dir = scratch("carry");
    const auto bundle = dir / "Keep.sixteen";
    REQUIRE(saveWithFault(1, bundle, Mode::Posix, Step::Seal, Fault::None).ok());
    writeText(bundle / "samples" / "kick.wav", "kick");
    writeText(bundle / "plugins" / "abc.state", "state");
    fs::create_directory_symlink(dir, bundle / "link-out");

    AtomicWriter w(bundle);
    stage(w, 2);
    REQUIRE(w.writeFile("plugins/abc.state", "newer").ok());
    REQUIRE(w.carryOver(bundle, [](const fs::path& rel) { return rel.string().starts_with("chunk-"); }).ok());
    REQUIRE(w.commit().ok());
    CHECK(versionOf(bundle) == 2);
    CHECK(readText(bundle / "samples" / "kick.wav") == "kick");
    CHECK(readText(bundle / "plugins" / "abc.state") == "newer"); // the caller's version wins
    CHECK_FALSE(fs::exists(fs::symlink_status(bundle / "link-out")));  // links are never carried
    CHECK(leftovers(dir, "Keep.sixteen", true) == 0);
}

TEST_CASE("store: a writer that is not committed leaves nothing behind", "[services][store]")
{
    const auto dir = scratch("abandon");
    {
        AtomicWriter w(dir / "Gone.sixteen");
        REQUIRE(w.writeFile("project.cbor", "{}").ok());
        CHECK(fs::is_directory(w.stagingFolder()));
        CHECK_FALSE(w.writeFile("../escape.txt", "x").ok());
    }
    CHECK(leftovers(dir, "-", true) == 0);
    AtomicWriter missingParent(dir / "no/such/folder/X.sixteen");
    const auto r = missingParent.commit();
    REQUIRE_FALSE(r.ok());
    CHECK(r.error().message.find("does not exist") != std::string::npos);
    // A file where the bundle should be is never replaced.
    writeText(dir / "File.sixteen", "not a folder");
    AtomicWriter onFile(dir / "File.sixteen");
    CHECK_FALSE(onFile.commit().ok());
    CHECK(readText(dir / "File.sixteen") == "not a folder");
    // A writer commits once.
    AtomicWriter twice(dir / "Twice.sixteen");
    stage(twice, 1);
    REQUIRE(twice.commit().ok());
    CHECK_FALSE(twice.commit().ok());
}

TEST_CASE("store: a staging folder that cannot be made is refused by name and reason, its path only for the log",
          "[services][store]")
{
    const auto dir = scratch("no-staging");
    const std::string name(240, 'a'); // fits, but not with the staging folder's suffix
    AtomicWriter w(dir / (name + ".sixteen"));
    for (const auto& r : {w.writeFile("project.cbor", "{}"), w.commit()})
    {
        REQUIRE_FALSE(r.ok());
        INFO(r.error().message);
        CHECK(r.error().message.starts_with("Could not save " + name + ": "));
        CHECK(r.error().message.find(dir.string()) == std::string::npos);
        CHECK(r.error().message.find(".tmp-") == std::string::npos);
        CHECK(r.error().detail.find((dir / name).string() + ".sixteen.tmp-") != std::string::npos);
        CHECK(r.error().code == ENAMETOOLONG);
    }
    CHECK(leftovers(dir, "-", true) == 0);

    // The reason of a write that fails later can be told without its path too.
    AtomicWriter later(dir / "Song.sixteen");
    const auto r = later.writeFile(std::string(300, 'b'), "x");
    REQUIRE_FALSE(r.ok());
    CHECK(r.error().code == ENAMETOOLONG);
    CHECK(base::os::systemReason(EROFS) == "the disk is read-only");
    CHECK(base::os::systemReason(ENOSPC) == "the disk is full");
    CHECK(base::os::systemReason(ENOSPC, "the USB stick") == "the USB stick is full");
    CHECK(base::os::systemReason(EIO, "the USB stick") == "the disk could not be read or written"); // perhaps another
}

TEST_CASE("store: a file that cannot be copied keeps the system's reason", "[services][store]")
{
    const auto dir = scratch("copy-reason");
    const std::string sound(65536 + 100, 's');
    writeText(dir / "from" / "samples" / "loop.wav", sound);
    {
        AtomicWriter w(dir / "Song.sixteen");
        const auto full = [&] {
            const FileSizeLimit limit(4096); // the disk fills part-way
            return w.copyOver(dir / "from");
        }();
        REQUIRE_FALSE(full.ok());
        CHECK(full.error().code == EFBIG);
        const auto gone = w.linkIn("kick.wav", dir / "from" / "gone.wav");
        REQUIRE_FALSE(gone.ok());
        CHECK(gone.error().code == ENOENT);
    }
    AtomicWriter w(dir / "Song.sixteen");
    REQUIRE(w.copyOver(dir / "from").ok());
    CHECK(readText(w.stagingFolder() / "samples" / "loop.wav") == sound);
    const auto twice = w.linkIn("samples/loop.wav", dir / "from" / "samples" / "loop.wav");
    REQUIRE_FALSE(twice.ok());
    CHECK(twice.error().code == EEXIST);
    if (::geteuid() == 0)
        return; // folder permissions do not stop root
    fs::permissions(w.stagingFolder(), fs::perms::owner_read | fs::perms::owner_exec);
    const auto noFolder = w.linkIn("source/original.prj", dir / "from" / "samples" / "loop.wav");
    fs::permissions(w.stagingFolder(), fs::perms::owner_all);
    REQUIRE_FALSE(noFolder.ok());
    CHECK(noFolder.error().code == EACCES); // of the folder it needs, not of the file that is then not there
}

TEST_CASE("store: single files are replaced atomically and leftovers are recovered at start-up", "[services][store]")
{
    const auto dir = scratch("single");
    const auto target = dir / "kick.wav.json";
    REQUIRE(AtomicWriter::writeFileAtomically(target, "{\"format\":1}").ok());
    REQUIRE(AtomicWriter::writeFileAtomically(target, "{\"format\":2}").ok());
    CHECK(readText(target) == "{\"format\":2}");
    CHECK(leftovers(dir, "kick.wav.json", true) == 0);

    // Leftovers of a killed single-file write and of a killed bundle save; unrelated names stay.
    writeText(dir / "kick.wav.json.tmp-123-0badf00d", "partial");
    writeText(dir / "user.bak", "the user's own file");
    writeText(dir / "notes.tmp-12-xyz", "not ours");
    fs::create_directory(dir / "Song.sixteen.tmp-77-deadbeef");
    AtomicWriter::recoverLeftovers(dir);
    CHECK_FALSE(fs::exists(dir / "kick.wav.json.tmp-123-0badf00d"));
    CHECK_FALSE(fs::exists(dir / "Song.sixteen.tmp-77-deadbeef"));
    CHECK(fs::is_regular_file(dir / "user.bak"));
    CHECK(fs::is_regular_file(dir / "notes.tmp-12-xyz"));
    CHECK(readText(target) == "{\"format\":2}");
}

TEST_CASE("store: a file written in pieces has its name once it is whole", "[services][store]")
{
    const auto dir = scratch("staged-file");
    const auto count = [&] { return std::distance(fs::directory_iterator(dir), fs::directory_iterator()); };
    const auto bytes = [](std::string_view s) { return std::as_bytes(std::span(s.data(), s.size())); };
    {
        auto staged = StagedFile::create(dir / "a.wav");
        REQUIRE(staged);
        REQUIRE(staged.value().file().write(6, bytes("world")));
        REQUIRE(staged.value().file().write(0, bytes("hello ")));
        std::array<std::byte, 5> back {};
        REQUIRE(staged.value().file().read(6, back));
        CHECK(std::memcmp(back.data(), "world", 5) == 0);
        CHECK_FALSE(staged.value().file().read(8, back)); // past the end
        CHECK_FALSE(fs::exists(dir / "a.wav"));
        CHECK(count() == 1);
        REQUIRE(staged.value().file().truncate(5));
        REQUIRE(staged.value().commit(dir / "b.wav"));
    }
    CHECK(count() == 1);
    CHECK(fs::file_size(dir / "b.wav") == 5);
    {
        auto gone = StagedFile::create(dir / "c.wav");
        REQUIRE(gone);
        CHECK(count() == 2);
    }
    CHECK(count() == 1);
    CHECK_FALSE(StagedFile::create(dir / "nowhere" / "d.wav"));

    // What a power cut left goes, and nothing else.
    for (const char* name : {"song.wav.tmp-12-0123abcd", "song.wav.tmp-12", "x.tmp-12-0123abcd", "notes.txt.tmp-12-0123abcd"})
        std::ofstream(dir / name) << "x";
    fs::create_directories(dir / "folder.wav.tmp-12-0123abcd");
    StagedFile::removeLeftovers(dir, ".wav");
    CHECK_FALSE(fs::exists(dir / "song.wav.tmp-12-0123abcd"));
    CHECK(count() == 5);
}

TEST_CASE("store: recovery finishes a save killed between move-old and install", "[services][store]")
{
    const auto dir = scratch("open");
    const auto bundle = dir / "Song.sixteen";
    REQUIRE(saveWithFault(5, bundle, Mode::Posix, Step::Seal, Fault::None).ok());
    CHECK_FALSE(saveWithFault(6, bundle, Mode::Posix, Step::Install, Fault::Crash).ok());
    CHECK_FALSE(fs::exists(bundle));
    const auto rec = AtomicWriter::recover(bundle);
    CHECK_FALSE(rec.actions.empty());
    CHECK(versionOf(bundle) == 6);
    CHECK(leftovers(dir, "Song.sixteen", true) == 0);
}

TEST_CASE("store: the file system type picks the FAT variant", "[services][store]")
{
    const auto dir = scratch("mode");
    CHECK(AtomicWriter::detectMode(dir) == Mode::Posix); // the build folder is never FAT
    AtomicWriter w(dir / "X.sixteen");
    CHECK(w.mode() == Mode::Posix);
}

TEST_CASE("store: SIGKILL at any moment of a save loop keeps a complete bundle, old or new", "[services][store]")
{
    const char* env = std::getenv("RELIABILITY_KILLS");
    const int kills = env != nullptr ? std::max(1, std::atoi(env)) : 40;
    constexpr std::size_t kSize = 16 * 1024; // 17 × 16 KB a save: long enough to be killed inside
    const auto dir = scratch("kill");
    const auto bundle = dir / "Song.sixteen";
    const auto started = std::chrono::steady_clock::now();
    {
        AtomicWriter w(bundle);
        stage(w, 0, kSize);
        REQUIRE(w.commit().ok());
    }
    // Kill anywhere in the first three saves of each child (one save takes some ms: 17 synced files).
    const auto saveUs = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() -
                                                                              started).count() + 200;
    std::mt19937 random(12345);
    int last = 0, killedInside = 0;
    for (int k = 0; k < kills; ++k)
    {
        const pid_t child = ::fork();
        REQUIRE(child >= 0);
        if (child == 0)
        {
            for (int v = last + 1;; ++v)
            {
                AtomicWriter w(bundle);
                for (int f = 0; f < kFiles; ++f)
                    if (! w.writeFile("chunk-" + std::to_string(f) + ".cbor", chunk(v, f, kSize)).ok())
                        ::_exit(2);
                if (! w.commit().ok())
                    ::_exit(3);
            }
        }
        std::this_thread::sleep_for(std::chrono::microseconds(200 + random() % static_cast<unsigned>(3 * saveUs)));
        ::kill(child, SIGKILL);
        int status = 0;
        ::waitpid(child, &status, 0);
        REQUIRE(WIFSIGNALED(status)); // killed, not failed

        killedInside += fs::exists(AtomicWriter::sealedOf(bundle)) || fs::exists(AtomicWriter::backupOf(bundle)) ||
                        ! fs::exists(bundle);
        AtomicWriter::recoverLeftovers(dir);
        const int v = versionOf(bundle, kSize);
        INFO("kill " << k << ", last version " << last);
        REQUIRE(v >= last); // complete, and never older than a save that finished
        last = v;
        REQUIRE(leftovers(dir, "Song.sixteen", true) == 0);
    }
    INFO("kills inside the rename steps: " << killedInside << ", one save " << saveUs << " us");
    CHECK(last > 0);
}
