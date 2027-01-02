// AtomicWriter (plan §11.1; v1 FMT-002, PRJ-010/011/014), ported from v1 tests/unit/store/test_atomic_writer: fault
// injection at every commit step (crash, torn FAT rename, failure) never loses both the old and the new bundle;
// failures leave the old bundle and no staging behind; start-up recovery. Plus the fork-and-kill test of the plan
// (RELIABILITY_KILLS=<n>, default 40; the deep run is 1000).
#include "services/store/AtomicWriter.h"

#include "base/os/Fat.h"
#include "base/os/File.h"
#include "unit/services/FileSizeLimit.h"

#include <catch_amalgamated.hpp>

#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <random>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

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

namespace
{
// A project with samples, saved over itself on FAT: the samples are moved from the old bundle into the new one.
const std::pair<const char*, const char*> kKept[] = {
    {"samples/kick.wav", "kick"}, {"samples/kick.wav.dat", "tempo"}, {"frozen/a/b.wav", "frozen"}, {"note.txt", "mine"}};

fs::path bundleWithSamples(const fs::path& dir)
{
    const auto bundle = dir / "Song.sixteen";
    REQUIRE(saveWithFault(1, bundle, Mode::Fat, Step::Seal, Fault::None).ok());
    for (const auto& [file, text] : kKept)
        writeText(bundle / file, text);
    return bundle;
}

bool isChunk(const fs::path& rel) { return rel.string().starts_with("chunk-"); }

constexpr const char* kNew = "snare.wav";       // a sample more: its folder goes whole, and gets it then
constexpr const char* kAgain = "kick.wav.dat"; // written again: its folder goes file by file

// SAVE: new chunks, a file in samples/, and the rest as it is.
base::Result<void> saveInPlace(int version, const fs::path& bundle, Step at = Step::Seal, Fault f = Fault::None,
                               const std::string& added = {})
{
    AtomicWriter w(bundle, Mode::Fat);
    stage(w, version);
    if (! added.empty())
        REQUIRE(w.writeFile("samples/" + added, added == kAgain ? "tempo" : added).ok());
    if (auto r = w.carryOver(bundle, isChunk); ! r)
        return r;
    w.setFaultHook([=](Step s) { return s == at ? f : Fault::None; });
    return w.commit();
}

void checkWhole(const fs::path& bundle, int version)
{
    CHECK(versionOf(bundle) == version);
    for (const auto& [file, text] : kKept)
    {
        CAPTURE(file);
        CHECK(readText(bundle / file) == text);
    }
    CHECK_FALSE(fs::exists(bundle / AtomicWriter::kMoving));
    CHECK_FALSE(fs::exists(bundle / AtomicWriter::kAdding));
}
} // namespace

TEST_CASE("store: a FAT save of a project over itself moves its samples, without a copy", "[services][store]")
{
    const auto dir = scratch("in-place");
    const auto bundle = bundleWithSamples(dir);
    const auto inode = [&](const char* file) {
        struct stat st {};
        REQUIRE(::stat((bundle / file).c_str(), &st) == 0);
        return st.st_ino;
    };
    const auto kick = inode("samples/kick.wav"), frozen = inode("frozen/a/b.wav");
    {
        AtomicWriter w(bundle, Mode::Fat);
        stage(w, 2);
        REQUIRE(w.carryOver(bundle, isChunk).ok());
        CHECK_FALSE(fs::exists(w.stagingFolder() / "samples"));
        checkWhole(bundle, 1); // nothing has moved yet
        REQUIRE(w.commit().ok());
    }
    checkWhole(bundle, 2);
    CHECK(inode("samples/kick.wav") == kick);
    CHECK(inode("frozen/a/b.wav") == frozen);
    // A folder that gets a new file, one that loses a file, and one whose file the caller wrote.
    REQUIRE(saveInPlace(3, bundle, Step::Seal, Fault::None, "snare.wav").ok());
    checkWhole(bundle, 3);
    CHECK(readText(bundle / "samples" / "snare.wav") == "snare.wav");
    CHECK(inode("samples/kick.wav") == kick);
    {
        AtomicWriter w(bundle, Mode::Fat);
        stage(w, 4);
        REQUIRE(w.writeFile("samples/kick.wav.dat", "newer").ok());
        REQUIRE(w.carryOver(bundle, [](const fs::path& rel) { return isChunk(rel) || rel == "samples/snare.wav"; }).ok());
        REQUIRE(w.commit().ok());
    }
    CHECK(versionOf(bundle) == 4);
    CHECK(inode("samples/kick.wav") == kick);
    CHECK(readText(bundle / "samples" / "kick.wav.dat") == "newer");
    CHECK_FALSE(fs::exists(bundle / "samples" / "snare.wav"));
    CHECK(leftovers(dir, "Song.sixteen", true) == 0);
}

TEST_CASE("store: whoever opens a project's files is told while a save has them away", "[services][store]")
{
    const auto mode = GENERATE(Mode::Posix, Mode::Fat);
    const auto fault = GENERATE(Fault::None, Fault::Fail);
    const auto dir = scratch("while-away");
    const auto bundle = bundleWithSamples(dir);
    int held = 0, calls = 0;
    const auto hold = [&]() -> std::shared_ptr<void> {
        checkWhole(bundle, 1); // up to then
        ++held;
        ++calls;
        return {&held, [&](void*) {
                    checkWhole(bundle, fault == Fault::None ? 2 : 1); // from then on
                    --held;
                }};
    };
    AtomicWriter w(bundle, mode);
    w.whileAway(hold);
    stage(w, 2);
    REQUIRE(w.carryOver(bundle, isChunk).ok());
    w.setFaultHook([&](Step step) {
        if (step == Step::Install || step == Step::Move)
            CHECK(held == 1);
        return step == Step::Install ? fault : Fault::None;
    });
    CHECK(w.commit().ok() == (fault == Fault::None));
    CHECK(held == 0);
    CHECK(calls == 1);

    AtomicWriter first(dir / "New.sixteen", mode); // nothing is there yet
    first.whileAway(hold);
    stage(first, 1);
    REQUIRE(first.commit().ok());
    CHECK(calls == 1);
}

TEST_CASE("store: a fault at any step of a FAT save over itself loses no sample", "[services][store]")
{
    int cases = 0;
    for (const std::string added : {"", kNew, kAgain})
        for (const auto step : {Step::Seal, Step::MoveOld, Step::Install, Step::Move, Step::Clean})
            for (const auto fault : {Fault::Crash, Fault::Torn, Fault::Fail, Fault::SyncFail})
            {
                if (fault == Fault::Torn && (step == Step::Move || step == Step::Clean))
                    continue; // not one rename
                if (fault == Fault::SyncFail && (step == Step::Move || step == Step::Clean))
                    continue; // no fault there
                INFO("added \"" << added << "\", step " << static_cast<int>(step) << ", fault " << static_cast<int>(fault));
                const auto dir = scratch("in-place-fault");
                const auto bundle = bundleWithSamples(dir);
                const auto r = saveInPlace(2, bundle, step, fault, added);
                CHECK(r.ok() == (step == Step::Clean && fault == Fault::Fail));
                const bool undone = step < Step::Install ? fault == Fault::Fail || fault == Fault::SyncFail
                                                         : step == Step::Install && fault == Fault::Fail;
                if (undone)
                {
                    checkWhole(bundle, 1);
                    CHECK(leftovers(dir, "Song.sixteen", true) == 0);
                }
                if (step < Step::Install) // an earlier version of the app deletes what it replaces by a Song.sixteen.new
                    CHECK_FALSE((fs::exists(AtomicWriter::sealedOf(bundle)) && fs::exists(bundle)));
                AtomicWriter::recoverLeftovers(dir);
                const bool older = step < Step::Install || undone;
                checkWhole(bundle, older ? 1 : 2);
                CHECK(readText(bundle / "samples" / kNew) == (added == kNew && ! older ? kNew : ""));
                CHECK(leftovers(dir, "Song.sixteen", false) == 0);
                REQUIRE(saveInPlace(3, bundle).ok());
                checkWhole(bundle, 3);
                ++cases;
            }
    CHECK(cases == 48);
}

TEST_CASE("store: a save cut off while it moves the samples is finished before anything else", "[services][store]")
{
    const auto dir = scratch("in-place-cut");
    const auto bundle = bundleWithSamples(dir);
    const auto previous = AtomicWriter::restOf(bundle);
    const std::string added = GENERATE(kNew, kAgain);
    const int moved = added == kNew ? GENERATE(1, 2, 3) : 1; // the folder, then the new file, then where that waited is gone
    CAPTURE(added, moved);
    REQUIRE_FALSE(saveInPlace(2, bundle, Step::Move, Fault::Crash, added).ok());
    REQUIRE(fs::exists(bundle / AtomicWriter::kMoving));
    REQUIRE_FALSE(fs::exists(AtomicWriter::backupOf(bundle))); // which an earlier version of the app would delete
    REQUIRE(fs::exists(previous / "samples" / "kick.wav"));
    REQUIRE(fs::exists(bundle / AtomicWriter::kAdding / "samples" / kNew) == (added == kNew));
    const auto what = added == kNew ? fs::path("samples") : fs::path("samples") / "kick.wav";
    fs::rename(previous / what, bundle / what);
    if (moved > 1)
        fs::rename(bundle / AtomicWriter::kAdding / "samples" / kNew, bundle / "samples" / kNew);
    if (moved > 2)
        fs::remove_all(bundle / AtomicWriter::kAdding);
    SECTION("the start")
    {
        AtomicWriter::recoverLeftovers(dir);
        checkWhole(bundle, 2);
    }
    SECTION("the next SAVE")
    {
        REQUIRE(saveInPlace(3, bundle).ok());
        checkWhole(bundle, 3);
    }
    SECTION("SAVE AS")
    {
        for (const bool copies : {false, true})
        {
            AtomicWriter w(dir / (copies ? "Copy.sixteen" : "Link.sixteen"), Mode::Fat);
            stage(w, 4);
            REQUIRE((copies ? w.copyOver(bundle, isChunk) : w.carryOver(bundle, isChunk)).ok());
            REQUIRE(w.commit().ok());
            checkWhole(w.bundle(), 4);
            checkWhole(bundle, 2);
        }
    }
    SECTION("one folder of it")
    {
        AtomicWriter w(dir / "Folder.sixteen", Mode::Fat);
        REQUIRE(w.copyFolder(bundle, "samples").ok());
        CHECK(readText(w.stagingFolder() / "samples" / "kick.wav") == "kick");
        CHECK(readText(w.stagingFolder() / "samples" / "kick.wav.dat") == "tempo");
        CHECK(readText(w.stagingFolder() / "samples" / kNew) == (added == kNew ? kNew : ""));
    }
    CHECK_FALSE(fs::exists(previous));
    CHECK(readText(bundle / "samples" / kNew) == (added == kNew ? kNew : ""));
}

TEST_CASE("store: samples that cannot be moved stay in the previous version until they can", "[services][store]")
{
    if (::geteuid() == 0)
        SKIP("folder permissions do not stop root");
    const auto dir = scratch("in-place-refused");
    const auto bundle = bundleWithSamples(dir);
    const auto previous = AtomicWriter::restOf(bundle);
    const std::string added = GENERATE(kNew, kAgain);
    const bool read = GENERATE(true, false);
    CAPTURE(added, read);
    REQUIRE_FALSE(saveInPlace(2, bundle, Step::Move, Fault::Crash, added).ok());
    if (! read)
    {
        fs::permissions(previous / "samples", fs::perms::none); // a file that cannot be asked about is not one that is gone
        AtomicWriter::recoverLeftovers(dir);
        CHECK(fs::exists(bundle / AtomicWriter::kMoving));
        CHECK(fs::exists(previous));
        fs::permissions(previous / "samples", fs::perms::owner_all);
        AtomicWriter::recoverLeftovers(dir);
        checkWhole(bundle, 2);
        CHECK(leftovers(dir, "Song.sixteen", true) == 0);
        return;
    }
    fs::permissions(previous / "samples", fs::perms::owner_read | fs::perms::owner_exec);
    AtomicWriter::recoverLeftovers(dir);
    CHECK(fs::exists(bundle / AtomicWriter::kMoving));
    CHECK(readText(previous / "samples" / "kick.wav") == "kick");
    {
        AtomicWriter w(bundle, Mode::Fat); // nothing is written over a project that is not whole
        CHECK_FALSE(w.writeFile("chunk-0.cbor", "x").ok());
        CHECK_FALSE(w.carryOver(bundle, isChunk).ok());
        CHECK_FALSE(w.commit().ok());
    }
    fs::create_directories(dir / "elsewhere");
    for (const bool folders : {false, true}) // SAVE AS can: it reads the rest from where it is
    {
        AtomicWriter w(dir / "elsewhere" / (folders ? "Folders.sixteen" : "All.sixteen"), Mode::Fat);
        stage(w, 4);
        if (! folders)
            REQUIRE(w.copyOver(bundle, isChunk).ok());
        else
            for (const char* folder : {"samples", "frozen"})
                REQUIRE(w.copyFolder(bundle, folder).ok());
        REQUIRE(w.commit().ok());
        CHECK(versionOf(w.bundle()) == 4);
        for (const auto& [file, text] : kKept)
            CHECK(readText(w.bundle() / file) == (folders && ! fs::path(file).has_parent_path() ? "" : text));
        CHECK(readText(w.bundle() / "samples" / kNew) == (added == kNew ? kNew : ""));
        CHECK_FALSE(fs::exists(w.bundle() / AtomicWriter::kMoving));
        CHECK_FALSE(fs::exists(w.bundle() / AtomicWriter::kAdding));
    }
    CHECK(versionOf(bundle) == 2);
    fs::permissions(previous / "samples", fs::perms::owner_all);
    REQUIRE(saveInPlace(3, bundle).ok());
    checkWhole(bundle, 3);
    fs::remove_all(dir / "elsewhere");
    CHECK(leftovers(dir, "Song.sixteen", true) == 0);
}

TEST_CASE("store: a sample that is nowhere after a cut keeps the previous version", "[services][store]")
{
    const auto dir = scratch("in-place-lost");
    const auto bundle = bundleWithSamples(dir);
    REQUIRE_FALSE(saveInPlace(2, bundle, Step::Move, Fault::Crash, kAgain).ok());
    fs::remove(AtomicWriter::restOf(bundle) / "samples" / "kick.wav"); // as a disk loses a name: its clusters are there
    const auto recovery = AtomicWriter::recover(bundle);
    CHECK(recovery.needsDiskCheck);
    CHECK(versionOf(bundle) == 2);
    CHECK(readText(bundle / "samples" / "kick.wav.dat") == "tempo");
    CHECK_FALSE(fs::exists(bundle / AtomicWriter::kMoving)); // the next SAVE works
    CHECK(leftovers(dir, "Song.sixteen", false) == 0);
    CHECK(leftovers(dir, "Song.sixteen", true) == 1);
}

TEST_CASE("store: an earlier version of the app may save over a project that is not whole", "[services][store]")
{
    const auto dir = scratch("in-place-earlier");
    const auto bundle = bundleWithSamples(dir);
    const std::string added = GENERATE(kNew, kAgain);
    REQUIRE_FALSE(saveInPlace(2, bundle, Step::Move, Fault::Crash, added).ok());
    // That save can be cut off too: with this in its journal, or without a journal.
    const std::string cut = GENERATE("", "none", "seal Song.sixteen.tmp-1-0123abcd", "move-old");
    CAPTURE(added, cut);
    const auto next = cut.empty() ? bundle : AtomicWriter::sealedOf(bundle);
    fs::remove(AtomicWriter::journalOf(bundle)); // its recovery does that before it saves
    if (! cut.empty()) // it copies the files it finds, the list among them
        fs::copy(bundle, next, fs::copy_options::recursive);
    if (! cut.empty() && cut != "none")
        writeText(AtomicWriter::journalOf(bundle), cut);
    for (int f = 0; f < kFiles; ++f)
        writeText(next / ("chunk-" + std::to_string(f) + ".cbor"), chunk(3, f, 64));
    AtomicWriter::recoverLeftovers(dir);
    checkWhole(bundle, 3);
    CHECK(readText(bundle / "samples" / kNew) == (added == kNew ? kNew : ""));
    CHECK(leftovers(dir, "Song.sixteen", false) == 0);
    // The new sample is there twice then, which a torn rename looks like as well: the second one is kept aside.
    CHECK(leftovers(dir, "Song.sixteen", true) == (added == kNew && ! cut.empty() ? 1 : 0));
}

TEST_CASE("store: a sample with both names after a torn move is deleted under neither", "[services][store]")
{
    const auto dir = scratch("in-place-torn");
    const auto bundle = bundleWithSamples(dir);
    const std::string added = GENERATE(kNew, kAgain);
    CAPTURE(added);
    REQUIRE_FALSE(saveInPlace(2, bundle, Step::Move, Fault::Crash, added).ok());
    if (added == kNew) // the new one: the folder has come over, and it
    {
        fs::rename(AtomicWriter::restOf(bundle) / "samples", bundle / "samples");
        fs::copy_file(bundle / AtomicWriter::kAdding / "samples" / kNew, bundle / "samples" / kNew);
    }
    else
        fs::copy_file(AtomicWriter::restOf(bundle) / "samples" / "kick.wav", bundle / "samples" / "kick.wav");
    const auto recovery = AtomicWriter::recover(bundle);
    CHECK(recovery.needsDiskCheck);
    checkWhole(bundle, 2);
    CHECK(readText(bundle / "samples" / kNew) == (added == kNew ? kNew : ""));
    CHECK_FALSE(fs::exists(AtomicWriter::restOf(bundle)));
    CHECK(leftovers(dir, "Song.sixteen", false) == 0);
    CHECK(leftovers(dir, "Song.sixteen", true) == 1); // never deleted
}

TEST_CASE("store: a sample whose new name came without its data is moved again", "[services][store]")
{
    const auto dir = scratch("in-place-empty");
    const auto bundle = bundleWithSamples(dir);
    const std::string added = GENERATE(kNew, kAgain);
    CAPTURE(added);
    REQUIRE_FALSE(saveInPlace(2, bundle, Step::Move, Fault::Crash, added).ok());
    if (added == kNew) // the folder moves whole
        fs::create_directory(bundle / "samples");
    else
        writeText(bundle / "samples" / "kick.wav", "");
    const auto recovery = AtomicWriter::recover(bundle);
    CHECK_FALSE(recovery.needsDiskCheck);
    checkWhole(bundle, 2);
    CHECK(readText(bundle / "samples" / kNew) == (added == kNew ? kNew : ""));
    CHECK(leftovers(dir, "Song.sixteen", false) == 0);
    CHECK(leftovers(dir, "Song.sixteen", true) == 0);
}

TEST_CASE("store: a recovery that is cut off after a torn rename still brings every sample", "[services][store]")
{
    const auto dir = scratch("in-place-torn-twice");
    const auto bundle = bundleWithSamples(dir);
    const auto rest = AtomicWriter::restOf(bundle);
    REQUIRE_FALSE(saveInPlace(2, bundle, Step::MoveOld, Fault::Torn, kNew).ok()); // B has both its names
    REQUIRE((fs::exists(bundle) && fs::exists(rest)));
    // What the recovery does first. Its next steps, up to the power cut:
    // It is written in one sector, with empty lines, then the file gets short: a cut can leave zeros and the old length.
    const std::size_t sector = GENERATE(std::size_t {0}, std::size_t {512});
    const char filler = GENERATE('\n', '\0');
    std::string journal = "move-old\ntorn";
    journal.resize(std::max(journal.size(), sector), filler);
    writeText(AtomicWriter::journalOf(bundle), journal);
    fs::rename(bundle, bundle.string() + ".orphan-1");
    const bool restored = GENERATE(false, true); // the next rename is torn too
    if (restored)
        fs::copy(rest, bundle, fs::copy_options::recursive);
    const auto recovery = AtomicWriter::recover(bundle);
    CHECK(recovery.needsDiskCheck); // the first one had no time to say it
    checkWhole(bundle, 1);
    CHECK(leftovers(dir, "Song.sixteen", false) == 0);
    CHECK(leftovers(dir, "Song.sixteen", true) == (restored ? 2 : 1)); // no other name of what was B is deleted
    REQUIRE(saveInPlace(3, bundle).ok());
    checkWhole(bundle, 3);
}

TEST_CASE("store: a SAVE over a project that is still in its parts puts them together first", "[services][store]")
{
    const auto dir = scratch("in-place-parts");
    const auto bundle = bundleWithSamples(dir);
    const auto step = GENERATE(Step::Seal, Step::Install); // only B.rest there, or B.new with it
    REQUIRE_FALSE(saveInPlace(2, bundle, step, Fault::Crash, kNew).ok());
    REQUIRE_FALSE(fs::exists(bundle));
    REQUIRE(AtomicWriter::finish(bundle).ok());
    checkWhole(bundle, step == Step::Seal ? 1 : 2);
    fs::remove_all(dir);
    fs::create_directories(dir);
    bundleWithSamples(dir);
    REQUIRE_FALSE(saveInPlace(2, bundle, step, Fault::Crash, kNew).ok());
    REQUIRE(saveInPlace(3, bundle).ok()); // it carries over what B has
    checkWhole(bundle, 3);
    CHECK(leftovers(dir, "Song.sixteen", true) == 0);
}

TEST_CASE("store: the previous version comes back whole when its rename back was torn", "[services][store]")
{
    const auto dir = scratch("torn-back");
    const auto bundle = dir / "Song.sixteen";
    REQUIRE(saveWithFault(1, bundle, Mode::Fat, Step::Seal, Fault::None).ok());
    fs::copy(bundle, GENERATE(true, false) ? AtomicWriter::backupOf(bundle) : AtomicWriter::restOf(bundle),
             fs::copy_options::recursive);
    writeText(AtomicWriter::journalOf(bundle), "move-old"); // which a failed save and a recovery write before it
    CHECK(AtomicWriter::recover(bundle).needsDiskCheck);
    CHECK(versionOf(bundle) == 1);
    CHECK(leftovers(dir, "Song.sixteen", false) == 0);
    CHECK(leftovers(dir, "Song.sixteen", true) == 1);
}

TEST_CASE("store: a failed save whose way back was torn deletes nothing that is shared", "[services][store]")
{
    const auto dir = scratch("torn-undo");
    const auto bundle = dir / "Song.sixteen";
    REQUIRE(saveWithFault(1, bundle, Mode::Fat, Step::Seal, Fault::None).ok());
    // Its first rename is torn, and the old version is aside, perhaps under both its names as well.
    const auto staging = dir / "Song.sixteen.tmp-7-0123abcd", previous = AtomicWriter::backupOf(bundle);
    fs::copy(bundle, staging, fs::copy_options::recursive);
    fs::copy(bundle, AtomicWriter::sealedOf(bundle), fs::copy_options::recursive);
    fs::copy(bundle, previous, fs::copy_options::recursive);
    const bool both = GENERATE(false, true);
    if (! both)
        fs::remove_all(bundle);
    writeText(AtomicWriter::journalOf(bundle), "seal Song.sixteen.tmp-7-0123abcd\ntorn");
    CHECK(AtomicWriter::recover(bundle).needsDiskCheck);
    CHECK(versionOf(bundle) == 1);
    CHECK(leftovers(dir, "Song.sixteen", false) == 0);
    CHECK(leftovers(dir, "Song.sixteen", true) == (both ? 3 : 2));
}

TEST_CASE("store: a project's name with spaces is found in the journal of a torn rename", "[services][store]")
{
    const auto dir = scratch("torn-spaces");
    const auto bundle = dir / "My Song 2.sixteen";
    REQUIRE(saveWithFault(1, bundle, Mode::Fat, Step::Seal, Fault::None).ok());
    REQUIRE_FALSE(saveWithFault(2, bundle, Mode::Fat, Step::Seal, Fault::Torn).ok());
    CHECK(AtomicWriter::recoverLeftovers(dir).needsDiskCheck);
    CHECK(versionOf(bundle) == 1);
    CHECK(leftovers(dir, "My Song 2.sixteen", false) == 0);
    CHECK(leftovers(dir, "My Song 2.sixteen", true) == 2);
}

TEST_CASE("store: a new project whose rename was torn keeps its data", "[services][store]")
{
    const auto dir = scratch("torn-new");
    const auto bundle = dir / "A new song.sixteen";
    const auto fault = GENERATE(Fault::None, Fault::Crash, Fault::Torn);
    {
        AtomicWriter w(bundle, Mode::Fat);
        stage(w, 1);
        w.setFaultHook([=](Step) { return fault; });
        CHECK(w.commitNew().ok() == (fault == Fault::None));
    }
    CHECK(fs::exists(AtomicWriter::journalOf(bundle)) == (fault != Fault::None));
    const auto recovery = AtomicWriter::recoverLeftovers(dir);
    CHECK(recovery.needsDiskCheck == (fault == Fault::Torn));
    CHECK(versionOf(bundle) == (fault == Fault::Crash ? -1 : 1));
    CHECK(leftovers(dir, "A new song.sixteen", false) == 0);
    CHECK(leftovers(dir, "A new song.sixteen", true) == (fault == Fault::Torn ? 1 : 0)); // its other name
}

// A sample folder: all its files are made before the first one is filled, and the user has things of their own beside it.
std::vector<std::string> chunkNames()
{
    std::vector<std::string> names;
    for (int f = 0; f < kFiles; ++f)
        names.push_back("chunk-" + std::to_string(f) + ".cbor");
    return names;
}

fs::path scratchWithNeighbours(const std::string& name)
{
    const auto dir = scratch(name);
    for (const char* other : {"Song.bak", "Song.new", "Song.rest", "Other.commit.d"})
        writeText(dir / other / "kick.wav", "RIFF");
    writeText(dir / "Notes.commit", "publish the song");
    writeText(dir / "Take.commit", "stage Song.tmp-12-0123abcd"); // names another one's
    writeText(dir / "Song.tmp-x", "mine");
    return dir; // kNeighbours
}

void checkNeighbours(const fs::path& dir)
{
    for (const char* other : {"Song.bak", "Song.new", "Song.rest", "Other.commit.d"})
        CHECK(readText(dir / other / "kick.wav") == "RIFF");
    CHECK(readText(dir / "Notes.commit") == "publish the song");
    CHECK(readText(dir / "Take.commit") == "stage Song.tmp-12-0123abcd");
    CHECK(readText(dir / "Song.tmp-x") == "mine");
}
constexpr int kNeighbours = 7;

TEST_CASE("store: a new folder that was begun leaves itself or nothing", "[services][store]")
{
    const auto mode = GENERATE(Mode::Posix, Mode::Fat);
    const auto fault = GENERATE(Fault::None, Fault::Crash, Fault::Torn);
    if (mode == Mode::Posix && fault == Fault::Torn)
        return; // a rename is one step there
    const auto dir = scratchWithNeighbours("begun");
    const auto bundle = dir / "Song";
    {
        AtomicWriter w(bundle, mode);
        REQUIRE(w.beginNew(chunkNames()));
        CHECK_FALSE(w.beginNew(chunkNames())); // once
        stage(w, 1);
        CHECK(AtomicWriter::tidyNew(dir, mode).actions.empty()); // it is at work
        CHECK(readText(AtomicWriter::journalOf(bundle)).starts_with("stage Song.tmp-") == (mode == Mode::Fat));
        w.setFaultHook([=](Step) { return fault; });
        CHECK(w.commitNew().ok() == (fault == Fault::None));
    }
    CHECK(fs::exists(AtomicWriter::journalOf(bundle)) == (mode == Mode::Fat && fault != Fault::None));
    const auto tidied = AtomicWriter::tidyNew(dir, mode);
    CHECK(tidied.needsDiskCheck == (fault == Fault::Torn));
    CHECK(tidied.actions.size() == (fault == Fault::None ? 0 : 1));
    CHECK(versionOf(bundle) == (fault == Fault::Crash ? -1 : 1));
    CHECK(fs::exists(bundle) == (fault != Fault::Crash));
    CHECK(leftovers(dir, "Song", true) == kNeighbours + (fault == Fault::Torn ? 1 : 0)); // its other name
    checkNeighbours(dir);
    CHECK(AtomicWriter::tidyNew(dir, mode).actions.empty());
}

TEST_CASE("store: a new folder that was begun and given up is gone at once", "[services][store]")
{
    const auto mode = GENERATE(Mode::Posix, Mode::Fat);
    const auto dir = scratchWithNeighbours("begun-given-up");
    {
        AtomicWriter w(dir / "Song", mode);
        REQUIRE(w.beginNew(chunkNames()));
        REQUIRE(w.writeFile("chunk-0.cbor", "a part"));
    }
    CHECK(leftovers(dir, "", true) == kNeighbours);
    {
        AtomicWriter w(dir / "Song", mode);
        CHECK_FALSE(w.beginNew({"in/a folder.wav"}));
        CHECK_FALSE(w.beginNew({""}));
        REQUIRE(w.beginNew(chunkNames()));
        stage(w, 1);
        writeText(dir / "Song" / "new.wav", "mine"); // the user puts it there meanwhile
        CHECK_FALSE(w.commitNew());
    }
    CHECK(readText(dir / "Song" / "new.wav") == "mine");
    CHECK(leftovers(dir, "Song", true) == kNeighbours);
    checkNeighbours(dir);
}

TEST_CASE("store: a new folder takes no file of the user's for its journal", "[services][store]")
{
    const auto dir = scratch("begun-foreign");
    const auto text = GENERATE(as<std::string> {}, "", "git commit", "stage Song.tmp-12-0123abcd");
    writeText(dir / "Song.commit", text);
    {
        AtomicWriter w(dir / "Song", Mode::Fat);
        CHECK_FALSE(w.beginNew(chunkNames()));
    }
    CHECK(readText(dir / "Song.commit") == text);
    CHECK(leftovers(dir, "Song.commit", true) == 0);
}

TEST_CASE("store: what a power cut left of a new folder is cleared", "[services][store]")
{
    const std::string part = "Song.tmp-12-0123abcd";
    const auto dir = scratchWithNeighbours("begun-cut");
    const auto journal = dir / "Song.commit", staging = dir / part, bundle = dir / "Song";
    const auto sector = [&](const std::string& step)
    {
        auto text = step + " " + part;
        text.resize(512, '\n');
        writeText(journal, text);
    };
    bool kept = false, check = false;
    int actions = 1;
    SECTION("the journal is made")
    {
        writeText(journal, "");
        actions = 0;
    }
    SECTION("the name is taken, by a file")
    {
        writeText(journal, "");
        writeText(staging, "");
        actions = 0;
    }
    SECTION("the folder is made")
    {
        writeText(journal, GENERATE(as<std::string> {}, std::string(), std::string(512, 'x'))); // what its cluster held before
        fs::create_directory(staging);
    }
    SECTION("its files are made, and it is not said yet: they can be what a cluster held before")
    {
        writeText(journal, "");
        writeText(staging / "kick.wav", "");
        check = true;
    }
    SECTION("only the folder is left")
    {
        fs::create_directory(staging);
    }
    SECTION("the files are written")
    {
        sector("stage");
        writeText(staging / "kick.wav", "RI");
    }
    SECTION("the files are deleted")
    {
        sector("stage");
        actions = 0;
    }
    SECTION("the name is taken, by a file")
    {
        sector("stage");
        writeText(staging / "kick.wav", "RIFF");
        writeText(bundle, "");
    }
    SECTION("the name is taken, by a folder")
    {
        sector("stage");
        writeText(staging / "kick.wav", "RIFF");
        fs::create_directory(bundle);
    }
    SECTION("the files are deleted, and the name is taken still")
    {
        sector("stage");
        fs::create_directory(bundle);
        actions = 0;
    }
    SECTION("it is published from now on")
    {
        sector("publish");
        writeText(staging / "kick.wav", "RIFF");
        fs::create_directory(bundle);
    }
    SECTION("it is published, by both names")
    {
        sector("publish");
        writeText(staging / "kick.wav", "RIFF");
        writeText(bundle / "kick.wav", "RIFF");
        kept = check = true;
    }
    // On a computer since: the first name still leads to the same clusters, or to what is there now.
    SECTION("it is published, by both names, and the user moved it")
    {
        sector("publish");
        writeText(staging / "kick.wav", "RIFF");
        check = true;
    }
    SECTION("it is published, by both names, and the user has another one there now")
    {
        sector("publish");
        writeText(staging / "kick.wav", "RIFF");
        writeText(bundle / "snare.wav", "RIFF");
        kept = check = true;
    }
    SECTION("it is published, by both names, and the user moved its files")
    {
        sector("publish");
        fs::create_directory(staging);
        fs::create_directory(bundle);
        kept = check = true;
    }
    SECTION("it is published")
    {
        sector("publish");
        writeText(bundle / "kick.wav", "RIFF");
        kept = true;
        actions = 0;
    }
    const auto tidied = AtomicWriter::tidyNew(dir, Mode::Fat);
    CHECK(tidied.needsDiskCheck == check);
    CHECK(static_cast<int>(tidied.actions.size()) == actions);
    CHECK(fs::exists(bundle) == kept);
    CHECK_FALSE(fs::exists(journal));
    CHECK_FALSE(fs::exists(staging));
    CHECK(leftovers(dir, "Song", false) == kNeighbours);
    CHECK(leftovers(dir, "Song", true) == kNeighbours + (check ? 1 : 0));
    checkNeighbours(dir);
    writeText(journal, "mine"); // beside a folder of such a name
    fs::create_directory(staging);
    CHECK_FALSE(AtomicWriter::tidyNew(dir, Mode::Fat).needsDiskCheck);
    CHECK(readText(journal) == "mine");
    CHECK_FALSE(fs::exists(staging));
    CHECK(AtomicWriter::tidyNew(dir, Mode::Fat).actions.empty());
}

TEST_CASE("store: a leftover that can be a finished file under its first name is not deleted", "[services][store]")
{
    const auto dir = scratch("torn-file");
    const std::string audio = std::string(100'000, 'a') + "b" + std::string(100'000, 'c');
    const auto file = dir / "song.driftos", partial = dir / "song.driftos.tmp-12-0123abcd";
    writeText(file, audio);
    writeText(partial, audio);
    CHECK_FALSE(AtomicWriter::recoverLeftovers(dir, Mode::Posix).needsDiskCheck); // a rename is one step there
    CHECK_FALSE(fs::exists(partial));
    for (const auto& other : {audio.substr(0, 150'000), std::string("x") + audio.substr(1), audio.substr(1) + "x", std::string()})
    {
        writeText(partial, other);
        CHECK_FALSE(AtomicWriter::recoverLeftovers(dir, Mode::Fat).needsDiskCheck);
        CHECK_FALSE(fs::exists(partial));
    }
    writeText(partial, audio);
    CHECK(AtomicWriter::recoverLeftovers(dir, Mode::Fat).needsDiskCheck);
    CHECK_FALSE(fs::exists(partial));
    CHECK(readText(dir / "song.driftos.orphan-1") == audio);
    CHECK(readText(file) == audio);
    CHECK_FALSE(AtomicWriter::recoverLeftovers(dir, Mode::Fat).needsDiskCheck); // said once
    CHECK(AtomicWriter::isOrphan("song.driftos.orphan-1"));
    CHECK(AtomicWriter::isOrphan("My Song.sixteen.orphan-12"));
    for (const char* name : {"song.driftos", "x.orphan-", "x.orphan-1.wav", "orphan-1", ".orphan-x1"})
        CHECK_FALSE(AtomicWriter::isOrphan(name));
}

TEST_CASE("store: a FAT save that adds more samples than there are, or some in a folder of the samples", "[services][store]")
{
    const auto dir = scratch("in-place-more");
    const auto bundle = bundleWithSamples(dir);
    writeText(bundle / "samples" / "Pack" / "one.wav", "one");
    writeText(bundle / "samples" / "Pack" / "two.wav", "two");
    const bool more = GENERATE(false, true);
    std::vector<std::string> added {"samples/Pack/new.wav", "samples/Other/new.wav", "samples/new.wav"};
    for (int i = 0; more && i < 10; ++i)
        added.push_back("samples/" + std::to_string(i) + ".wav");
    AtomicWriter w(bundle, Mode::Fat);
    stage(w, 2);
    for (const auto& file : added)
        REQUIRE(w.writeFile(file, file).ok());
    REQUIRE(w.carryOver(bundle, isChunk).ok());
    REQUIRE(w.commit().ok());
    checkWhole(bundle, 2);
    for (const auto& file : added)
        CHECK(readText(bundle / file) == file);
    CHECK(readText(bundle / "samples" / "Pack" / "one.wav") == "one");
    CHECK(readText(bundle / "samples" / "Pack" / "two.wav") == "two");
    CHECK(leftovers(dir, "Song.sixteen", true) == 0);
}

TEST_CASE("store: reservation cleanup is confined to FAT", "[services][store]")
{
    const auto dir = scratch("not-fat-reservations");
    if (base::os::onFat(dir.string()))
        SKIP("needs a non-FAT directory");
    const auto other = dir / "~DR12345.F16";
    writeText(other, "");
    AtomicWriter::recoverLeftovers(dir);
    AtomicWriter::tidyNew(dir);
    CHECK(fs::is_regular_file(other));
}

// By hand, as root:  mkfs.vfat an image, mount it, APP_FAT_DIR=<there> tests_services "[.fat]"
TEST_CASE("store: FAT recovery removes only its own empty reservations", "[.fat]")
{
    const char* disk = std::getenv("APP_FAT_DIR");
    if (disk == nullptr)
        SKIP("APP_FAT_DIR is not set");
    const auto dir = fs::path(disk) / "driftos-test-reservations";
    REQUIRE(fs::create_directory(dir));
    fs::create_directories(dir / "~DR00000.F16");
    REQUIRE(base::os::onFat(dir.string()));
    const auto longName = "~DRABCDE" + std::string(14, 'x') + ".F16";
    writeText(dir / "~DR01234.F16", "");
    writeText(dir / "~DR12345x.F16", "");
    writeText(dir / longName, "");
    writeText(dir / "~DRABCDEx.F16", "keep");
    writeText(dir / "~DR00000.tmp", "");
    writeText(dir / "~DRABCDExx.F16", "");
    writeText(dir / "~DRZZZZZ.F16", "");
    writeText(dir / "~1234567", "");
    if (GENERATE(true, false))
        AtomicWriter::recoverLeftovers(dir);
    else
        AtomicWriter::tidyNew(dir);
    CHECK_FALSE(fs::exists(dir / "~DR01234.F16"));
    CHECK_FALSE(fs::exists(dir / "~DR12345x.F16"));
    CHECK_FALSE(fs::exists(dir / longName));
    CHECK(fs::is_directory(dir / "~DR00000.F16"));
    CHECK(readText(dir / "~DRABCDEx.F16") == "keep");
    for (const char* name : {"~DR00000.tmp", "~DRABCDExx.F16", "~DRZZZZZ.F16", "~1234567"})
        CHECK(fs::is_regular_file(dir / name));

    // Two dot entries and 13 short names put the next long name across a sector boundary.
    const auto live = dir / "live";
    for (int i = 0; i < 13; ++i)
        writeText(live / ("A" + std::to_string(i)), "");
    {
        base::os::RoomForName hold((live / "MixedName").string());
        REQUIRE(leftovers(live, "", true) == 14);
        AtomicWriter::recoverLeftovers(live / ".");
        CHECK(leftovers(live, "", true) == 14);
    }
    CHECK(leftovers(live, "", true) == 13);
    fs::remove_all(dir);
}

TEST_CASE("store: a FAT disk mixes up no two samples by a short name", "[.fat]")
{
    const char* disk = std::getenv("APP_FAT_DIR");
    if (disk == nullptr)
        SKIP("APP_FAT_DIR is not set");
    const auto dir = fs::path(disk) / "short-names";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const std::string real = "KICKDR~1.WAV", longer = "Kickdrum one.wav";
    {
        writeText(dir / "alias" / longer, "x");
        REQUIRE(fs::exists(dir / "alias" / real)); // else this disk makes up no such names
    }
    SECTION("SAVE AS: the one that is really called so comes first")
    {
        const auto from = scratch("short-names") / "Song.sixteen"; // where both can be
        const bool copies = GENERATE(false, true), longerFirst = GENERATE(false, true); // some disks list the last one first
        CAPTURE(copies, longerFirst);
        for (const bool isLonger : {longerFirst, ! longerFirst})
            writeText(from / "samples" / (isLonger ? longer : real), isLonger ? "long" : "short");
        AtomicWriter w(dir / "Copy.sixteen", Mode::Fat);
        stage(w, 1);
        REQUIRE((copies ? w.copyOver(from, isChunk) : w.carryOver(from, isChunk)).ok());
        REQUIRE(w.commit().ok());
        CHECK(readText(w.bundle() / "samples" / longer) == "long");
        CHECK(readText(w.bundle() / "samples" / real) == "short");
    }
    SECTION("SAVE AS: two whose names differ in letters only are not made one")
    {
        const auto from = scratch("short-names") / "Song.sixteen";
        writeText(from / "samples" / "a.wav", "small");
        writeText(from / "samples" / "A.wav", "large");
        REQUIRE(readText(from / "samples" / "a.wav") == "small"); // else the test's own folder has one file for both
        AtomicWriter w(dir / "Copy.sixteen", Mode::Fat);
        stage(w, 1);
        const auto r = w.copyOver(from, isChunk);
        REQUIRE_FALSE(r.ok());
        CHECK(r.error().message.starts_with("Could not save: this disk cannot tell "));
    }
    SECTION("SAVE AS: two whose names differ in letters only and that hold the same become one")
    {
        const auto from = scratch("short-names") / "Song.sixteen";
        writeText(from / "samples" / "a.wav", "the same");
        writeText(from / "samples" / "A.wav", "the same");
        AtomicWriter w(dir / "Copy.sixteen", Mode::Fat);
        stage(w, 1);
        REQUIRE(w.copyOver(from, isChunk).ok());
        REQUIRE(w.commit().ok());
        CHECK(readText(w.bundle() / "samples" / "a.wav") == "the same");
        CHECK(readText(w.bundle() / "samples" / "A.wav") == "the same");
    }
    fs::remove_all(dir);
}

TEST_CASE("store: many samples are moved, their folder or one by one", "[services][store]")
{
    const auto dir = scratch("in-place-many");
    const auto bundle = bundleWithSamples(dir);
    for (int i = 0; i < 50; ++i)
        writeText(bundle / "samples" / (std::to_string(i) + ".wav"), std::to_string(i));
    const std::string added = GENERATE(kNew, kAgain);
    REQUIRE(saveInPlace(2, bundle, Step::Seal, Fault::None, added).ok());
    CHECK(readText(bundle / "samples" / kNew) == (added == kNew ? kNew : ""));
    checkWhole(bundle, 2);
    for (int i = 0; i < 50; ++i)
        CHECK(readText(bundle / "samples" / (std::to_string(i) + ".wav")) == std::to_string(i));
    CHECK(leftovers(dir, "Song.sixteen", true) == 0);
}

TEST_CASE("store: the previous version with two names after a torn rename is not deleted under either", "[services][store]")
{
    const auto dir = scratch("in-place-torn-rest");
    const auto bundle = bundleWithSamples(dir);
    REQUIRE_FALSE(saveInPlace(2, bundle, Step::Move, Fault::Crash, kNew).ok());
    fs::copy(AtomicWriter::restOf(bundle), AtomicWriter::backupOf(bundle), fs::copy_options::recursive);
    const auto recovery = AtomicWriter::recover(bundle);
    CHECK(recovery.needsDiskCheck);
    checkWhole(bundle, 2);
    CHECK(leftovers(dir, "Song.sixteen", false) == 0);
    CHECK(leftovers(dir, "Song.sixteen", true) == 2);
}

TEST_CASE("store: what is left of a new version that was given up is never taken for a whole one", "[services][store]")
{
    if (::geteuid() == 0)
        SKIP("folder permissions do not stop root");
    const auto dir = scratch("half-deleted");
    const auto bundle = dir / "Song.sixteen";
    REQUIRE(saveWithFault(1, bundle, Mode::Fat, Step::Seal, Fault::None).ok());
    fs::path stuck;
    {
        AtomicWriter w(bundle, Mode::Fat);
        stage(w, 2);
        REQUIRE(w.writeFile("samples/carried.wav", "RIFF").ok());
        stuck = w.stagingFolder() / "samples";
        fs::permissions(stuck, fs::perms::owner_read | fs::perms::owner_exec); // its deletion stops here, as at a power cut
        w.setFaultHook([](Step s) { return s == Step::Seal ? Fault::SyncFail : Fault::None; });
        REQUIRE_FALSE(w.commit().ok());
    }
    CHECK_FALSE(fs::exists(AtomicWriter::sealedOf(bundle)));
    REQUIRE(fs::exists(stuck));
    fs::permissions(stuck, fs::perms::owner_all);
    AtomicWriter::recoverLeftovers(dir);
    CHECK(versionOf(bundle) == 1);
    CHECK(leftovers(dir, "Song.sixteen", true) == 0);
}

TEST_CASE("store: another copy of a file does not take the place of the bundle's own", "[services][store]")
{
    const auto dir = scratch("in-place-own-first");
    const auto bundle = bundleWithSamples(dir);
    writeText(dir / "copy" / "frozen" / "a" / "b.wav", "damaged");
    writeText(dir / "copy" / "frozen" / "a" / "c.wav", "only there");
    {
        AtomicWriter w(bundle, Mode::Fat);
        REQUIRE(w.ready().ok());
        stage(w, 2);
        CHECK(w.has("samples/kick.wav", 4));
        CHECK_FALSE(w.has("samples/kick.wav", 5));
        CHECK_FALSE(w.has("samples", 4));
        CHECK_FALSE(w.has("samples/none.wav", 0));
        REQUIRE(w.carryOver(bundle, isChunk).ok());
        REQUIRE(w.copyOver(dir / "copy").ok());
        REQUIRE(w.commit().ok());
    }
    checkWhole(bundle, 2);
    CHECK(readText(bundle / "frozen" / "a" / "c.wav") == "only there");
}

TEST_CASE("store: a hostile list of files to move leads nowhere outside the project", "[services][store]")
{
    const auto dir = scratch("in-place-hostile");
    const auto bundle = bundleWithSamples(dir);
    const auto previous = AtomicWriter::backupOf(bundle);
    writeText(dir / "precious" / "data.txt", "mine");
    writeText(previous / "samples" / "extra.wav", "extra");
    writeText(bundle / AtomicWriter::kMoving, "../precious\n" + (dir / "precious").string() +
                                                  "\nsamples/../../precious/data.txt\n\n.\nnot-there\nsamples/extra.wav");
    AtomicWriter::recover(bundle);
    CHECK(readText(dir / "precious" / "data.txt") == "mine");
    CHECK(readText(bundle / "samples" / "extra.wav") == "extra");
    checkWhole(bundle, 1);
    CHECK(leftovers(dir, "Song.sixteen", false) == 1); // "precious"
    // A list without the folder it is about does nothing, and does not go into the next save. Nor does a folder.
    writeText(bundle / AtomicWriter::kMoving, "samples\n");
    REQUIRE(saveInPlace(2, bundle).ok());
    checkWhole(bundle, 2);
    writeText(bundle / AtomicWriter::kMoving / "x", "x");
    REQUIRE(saveInPlace(2, bundle).ok());
    checkWhole(bundle, 2);
    CHECK_FALSE(fs::exists(bundle / AtomicWriter::kMoving));
    // An empty list, and then the next save's first rename is torn.
    writeText(bundle / AtomicWriter::kMoving, "");
    REQUIRE_FALSE(saveInPlace(3, bundle, Step::MoveOld, Fault::Torn).ok());
    AtomicWriter::recover(bundle);
    checkWhole(bundle, 2);
    CHECK(leftovers(dir, "Song.sixteen", true) == 3); // and one more: no name of what was torn is deleted
    fs::remove_all(bundle.string() + ".orphan-2");
    CHECK(leftovers(dir, "Song.sixteen", false) == 1);
    CHECK(leftovers(dir, "Song.sixteen", true) == 2); // what had the folder of the list: one of its files was nowhere
}

TEST_CASE("store: the previous version is deleted only when the project has all its samples", "[services][store]")
{
    const auto dir = scratch("in-place-rest-goes");
    const auto bundle = bundleWithSamples(dir), rest = AtomicWriter::restOf(bundle);
    REQUIRE_FALSE(saveInPlace(2, bundle, Step::Move, Fault::Crash, kNew).ok());
    REQUIRE(fs::exists(rest));
    SECTION("a cut came while it was being deleted")
    {
        // All was moved, and the list stays until the last of it is gone.
        const auto list = readText(bundle / AtomicWriter::kMoving);
        REQUIRE_FALSE(list.empty());
        AtomicWriter::recover(bundle);
        checkWhole(bundle, 2);
        writeText(bundle / AtomicWriter::kMoving, list);
        SECTION("some is left")
        {
            writeText(rest / "chunk-3.cbor", chunk(1, 3, 64));
        }
        SECTION("nothing is left, and the next save drops the list")
        {
            CHECK_FALSE(AtomicWriter::recover(bundle).needsDiskCheck);
            REQUIRE(saveInPlace(2, bundle).ok());
        }
        CHECK_FALSE(AtomicWriter::recover(bundle).needsDiskCheck);
    }
    SECTION("it has hundreds of files in folders of its own")
    {
        for (int i = 0; i < 300; ++i)
            writeText(rest / "old" / std::to_string(i % 7) / (std::to_string(i) + ".wav"), "x");
        AtomicWriter::recover(bundle);
    }
    checkWhole(bundle, 2);
    CHECK_FALSE(fs::exists(bundle / AtomicWriter::kMoving));
    CHECK(leftovers(dir, "Song.sixteen", true) == 0);
}

// In its own case: skipping a section can leave the outer assertions running without any section's recovery.
TEST_CASE("store: an undeletable previous version becomes a backup until recovery can remove it", "[services][store]")
{
    if (::geteuid() == 0)
        SKIP("folder permissions do not stop root");
    const auto dir = scratch("in-place-rest-locked");
    const auto bundle = bundleWithSamples(dir), rest = AtomicWriter::restOf(bundle);
    REQUIRE_FALSE(saveInPlace(2, bundle, Step::Move, Fault::Crash, kNew).ok());
    REQUIRE(fs::exists(rest));
    const auto backup = AtomicWriter::backupOf(bundle);
    writeText(rest / "old" / "x.wav", "x");
    fs::permissions(rest / "old", fs::perms::owner_read | fs::perms::owner_exec);
    AtomicWriter::recover(bundle);
    checkWhole(bundle, 2);
    CHECK_FALSE(fs::exists(rest));
    CHECK_FALSE(fs::exists(bundle / AtomicWriter::kMoving));
    REQUIRE(fs::exists(backup / "old" / "x.wav"));
    fs::permissions(backup / "old", fs::perms::owner_all);
    AtomicWriter::recover(bundle);
    checkWhole(bundle, 2);
    CHECK_FALSE(fs::exists(bundle / AtomicWriter::kMoving));
    CHECK(leftovers(dir, "Song.sixteen", true) == 0);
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
    CHECK_FALSE(missingParent.ready().ok());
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
    writeText(dir / AtomicWriter::kPackageWork / "project.sixteen" / "samples" / "kick.wav", "of a package cut off");
    {
        const auto writing = base::os::FolderLock::acquire(dir.string());
        AtomicWriter::recoverLeftovers(dir);
        CHECK(fs::exists(dir / AtomicWriter::kPackageWork) == (writing.ok() && writing.value().held()));
    }
    AtomicWriter::recoverLeftovers(dir);
    CHECK_FALSE(fs::exists(dir / AtomicWriter::kPackageWork));
    CHECK_FALSE(fs::exists(dir / "kick.wav.json.tmp-123-0badf00d"));
    CHECK_FALSE(fs::exists(dir / "Song.sixteen.tmp-77-deadbeef"));
    CHECK(fs::is_regular_file(dir / "user.bak"));
    CHECK(fs::is_regular_file(dir / "notes.tmp-12-xyz"));
    CHECK(readText(target) == "{\"format\":2}");
}

TEST_CASE("store: beside a new folder or file that is no project, names like its leftovers are the user's", "[services][store]")
{
    const auto dir = scratch("own-names");
    for (const std::string name : {"Take chops", "Take.wav"})
        for (const std::string end : {".bak", ".new", ".rest"})
            writeText(dir / (name + end) / "original.txt", "keep");
    {
        AtomicWriter folder(dir / "Take chops");
        REQUIRE(folder.writeFile("Take 001.wav", "slice").ok());
        REQUIRE(folder.commitNew().ok());
        AtomicWriter file(dir / "Take.wav");
        REQUIRE(file.writeFile("Take.wav", "sound").ok());
        REQUIRE(file.commitNewFile("Take.wav").ok());
    }
    CHECK(readText(dir / "Take chops" / "Take 001.wav") == "slice");
    CHECK(readText(dir / "Take.wav") == "sound");
    for (const std::string name : {"Take chops", "Take.wav"})
        for (const std::string end : {".bak", ".new", ".rest"})
            CHECK(readText(dir / (name + end) / "original.txt") == "keep");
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

TEST_CASE("store: the list of files to move is known by its name in any letters", "[services][store]")
{
    CHECK(AtomicWriter::isMoving(".moving"));
    CHECK(AtomicWriter::isMoving(".Moving/x"));
    CHECK_FALSE(AtomicWriter::isMoving("samples/.moving"));
    CHECK_FALSE(AtomicWriter::isMoving(""));
}

TEST_CASE("store: the steps of a FAT save are noted in one sector", "[services][store]")
{
    const auto dir = scratch("one-sector");
    const auto bundle = dir / "Song.sixteen", journal = AtomicWriter::journalOf(bundle);
    for (int v : {1, 2})
    {
        AtomicWriter w(bundle, Mode::Fat);
        stage(w, v);
        std::vector<std::string> steps;
        w.setFaultHook([&](Step s) {
            if (s != Step::Clean && fs::exists(journal))
            {
                const auto text = readText(journal);
                CHECK(text.size() == 512);
                CHECK(text.find_first_not_of('\n', text.find('\n')) == std::string::npos);
                steps.push_back(text.substr(0, text.find_first_of(" \n")));
            }
            return Fault::None;
        });
        REQUIRE(w.commit().ok());
        CHECK(steps == (v == 1 ? std::vector<std::string> {"seal", "install"}
                               : std::vector<std::string> {"seal", "move-old", "install"}));
        CHECK(versionOf(bundle) == v);
        CHECK_FALSE(fs::exists(journal));
    }
    // One that an earlier version of the app has left is shorter: recovery finishes that save too.
    CHECK_FALSE(saveWithFault(3, bundle, Mode::Fat, Step::Install, Fault::Crash).ok());
    REQUIRE(fs::exists(journal));
    writeText(journal, "install");
    AtomicWriter::recover(bundle);
    CHECK(versionOf(bundle) == 3);
    CHECK_FALSE(fs::exists(journal));
    CHECK(leftovers(dir, "Song.sixteen", true) == 0);
}

TEST_CASE("store: a journal that says no step yet stands for nothing", "[services][store]")
{
    // A FAT save makes it before the staged files are on the medium, and a cut can come then.
    const auto dir = scratch("no-step");
    const auto bundle = dir / "Song.sixteen", journal = AtomicWriter::journalOf(bundle);
    REQUIRE(saveWithFault(1, bundle, Mode::Fat, Step::Seal, Fault::None).ok());
    const auto text = GENERATE(std::string(512, '\n'), std::string());
    writeText(journal, text);
    writeText(dir / "Song.sixteen.tmp-12-0123abcd" / "chunk-0.cbor", "");
    const auto recovery = AtomicWriter::recover(bundle);
    CHECK_FALSE(recovery.needsDiskCheck);
    CHECK(versionOf(bundle) == 1);
    CHECK(leftovers(dir, "Song.sixteen", true) == 0);
    writeText(journal, text);
    REQUIRE(saveWithFault(2, bundle, Mode::Fat, Step::Seal, Fault::None).ok());
    CHECK(versionOf(bundle) == 2);
    CHECK(leftovers(dir, "Song.sixteen", true) == 0);
}

TEST_CASE("store: one file is picked from each sector of a new FAT folder", "[services][store]")
{
    using base::os::FatEntry;
    CHECK(services::store::oneInEachSector({}).empty());
    CHECK(services::store::oneInEachSector(std::vector<FatEntry> {{"samples", true, 0}}).empty());
    std::mt19937 rng(7);
    for (int round = 0; round < 2000; ++round)
    {
        std::vector<FatEntry> entries;
        std::set<std::int64_t> all, sectors;
        for (auto n = 1 + rng() % 40; n > 0; --n)
        {
            entries.push_back({"x", rng() % 5 == 0, static_cast<std::int64_t>(rng() % 12)});
            all.insert(entries.back().sector);
            if (entries.back().folder) // synced itself
                sectors.insert(entries.back().sector);
        }
        for (const auto i : services::store::oneInEachSector(entries))
        {
            REQUIRE(i < entries.size());
            CHECK_FALSE(entries[i].folder);
            CHECK(sectors.insert(entries[i].sector).second); // none twice
        }
        CHECK(sectors == all);
    }
}

TEST_CASE("store: a file staged twice for a FAT save has the later contents", "[services][store]")
{
    const auto bundle = scratch("twice") / "Song.sixteen";
    AtomicWriter w(bundle, Mode::Fat);
    stage(w, 1);
    stage(w, 2);
    REQUIRE(w.commit().ok());
    CHECK(versionOf(bundle) == 2);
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

TEST_CASE("store: SIGKILL at any moment of a save loop keeps a complete bundle, old or new",
          "[services][store][serial]")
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
