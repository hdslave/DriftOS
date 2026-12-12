// Frozen recordings' working copies: under the root the application chooses (on the unit, its data volume rather
// than the RAM disk at /tmp), in one folder per run that the run holds. A start removes the folders of runs
// that ended (a crash or a power-off leaves them) and keeps the ones another run still holds.
#include "services/store/FreezeFiles.h"

#include "base/os/File.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"

#include <catch_amalgamated.hpp>

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

namespace fs = std::filesystem;
namespace freeze = services::store::freeze;

namespace
{
// (In the temporary folder: the build folder may be a host mount without locks.)
fs::path scratch(const std::string& name)
{
    const auto dir =
        fs::path(base::os::tempDirectory()) / ("freeze-files-" + name + "-" + std::to_string(base::os::processId()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

void touch(const fs::path& file)
{
    fs::create_directories(file.parent_path());
    std::ofstream(file) << "x";
}

std::vector<std::byte> bytes(const std::string& s)
{
    std::vector<std::byte> out;
    for (const char c : s)
        out.push_back(static_cast<std::byte>(c));
    return out;
}

bool heldElsewhere(const fs::path& dir)
{
    const auto lock = base::os::FolderLock::acquire(dir.string());
    return ! lock && lock.error().message == "The folder is in use";
}

struct DefaultRoot
{
    ~DefaultRoot() { freeze::setWorkingRoot({}); }
};
} // namespace

TEST_CASE("freeze files: working copies under the chosen root, in a folder this run holds; ended runs' folders go",
          "[services][freeze]")
{
    const auto root = scratch("root");
    DefaultRoot restore;
    // Left by earlier runs: one that ended, one another run still holds; and things that are not run folders.
    touch(root / "sp16-freeze-4242-0" / "7" / "ab.wav");
    touch(root / "sp16-freeze-4343-1" / "3" / "cd.wav");
    touch(root / "sp16-freeze-note.txt");
    fs::create_directories(root / "other");
    auto other = base::os::FolderLock::acquire((root / "sp16-freeze-4343-1").string());
    REQUIRE(other);
    REQUIRE(other.value().held());

    CHECK(freeze::setWorkingRoot(root) == 1);
    CHECK_FALSE(fs::exists(root / "sp16-freeze-4242-0"));
    CHECK(fs::is_regular_file(root / "sp16-freeze-4343-1" / "3" / "cd.wav"));
    CHECK(fs::is_regular_file(root / "sp16-freeze-note.txt"));
    CHECK(fs::is_directory(root / "other"));

    const auto wav = bytes("a frozen recording");
    std::optional<model::FreezeAudio> made;
    {
        auto r = freeze::create(wav);
        REQUIRE(r);
        made = r.value();
    }
    const fs::path file = *made->file;
    const fs::path run = file.parent_path().parent_path();
    CHECK(run.parent_path() == root);
    CHECK(run.filename().string().starts_with("sp16-freeze-"));
    CHECK(fs::is_regular_file(file));
    CHECK(heldElsewhere(run));

    SECTION("another start while this run lasts keeps its folder; a copy opened from a bundle joins it")
    {
        CHECK(freeze::setWorkingRoot(root) == 0);
        CHECK(fs::is_regular_file(file));
        const auto bundle = scratch("bundle");
        REQUIRE(freeze::stage(*made, bundle));
        auto opened = freeze::open(bundle, made->id);
        REQUIRE(opened);
        const fs::path copy = *opened.value().file;
        CHECK(copy.parent_path().parent_path() == run);
        CHECK(copy != file);
        // The last reference gone: its file and its own folder go; the run's folder stays, held.
        made.reset();
        CHECK_FALSE(fs::exists(file));
        CHECK_FALSE(fs::exists(file.parent_path()));
        CHECK(fs::is_directory(run));
        CHECK(heldElsewhere(run));
        CHECK(fs::is_regular_file(copy));
    }
    SECTION("its folder removed under it (a cleaned temp folder): the next recording gets a new one")
    {
        fs::remove_all(run);
        auto again = freeze::create(wav);
        REQUIRE(again);
        const fs::path next = fs::path(*again.value().file).parent_path().parent_path();
        CHECK(next.parent_path() == root);
        CHECK(next != run);
        CHECK(fs::is_regular_file(*again.value().file));
        CHECK(heldElsewhere(next));
    }
    SECTION("a new root: later recordings go there, the earlier folder stays held while its recordings live")
    {
        const auto root2 = scratch("root2");
        CHECK(freeze::setWorkingRoot(root2) == 0);
        auto moved = freeze::create(wav);
        REQUIRE(moved);
        CHECK(fs::path(*moved.value().file).parent_path().parent_path().parent_path() == root2);
        CHECK(fs::is_regular_file(file));
        CHECK(heldElsewhere(run));
        CHECK(freeze::setWorkingRoot(root) == 0); // the earlier run folder is still this run's: kept
        CHECK(fs::is_regular_file(file));
    }
}

TEST_CASE("freeze files: a link or a special file in a bundle in place of a recording is not opened",
          "[services][freeze]")
{
    DefaultRoot restore;
    const auto root = scratch("links");
    freeze::setWorkingRoot(root / "work");
    const auto wav = bytes("a recording");
    auto made = freeze::create(wav);
    REQUIRE(made);
    const auto id = made.value().id;
    const auto bundle = root / "Song.sixteen";
    fs::create_directories(bundle / "frozen");
    const auto elsewhere = root / "elsewhere.wav";
    fs::copy_file(*made.value().file, elsewhere);
    // A link to the same bytes outside the bundle.
    fs::create_symlink(elsewhere, bundle / "frozen" / (id + ".wav"));
    CHECK_FALSE(freeze::stage(made.value(), bundle));
    auto linked = freeze::open(bundle, id);
    REQUIRE_FALSE(linked);
    CHECK(linked.error().message == freeze::kRecordingLost);
    // The same bytes held in the bundle open.
    fs::remove(bundle / "frozen" / (id + ".wav"));
    fs::copy_file(elsewhere, bundle / "frozen" / (id + ".wav"));
    CHECK(freeze::open(bundle, id));
}

TEST_CASE("freeze files: cleanup leaves unrelated folders and links with the same prefix alone", "[services][freeze]")
{
    DefaultRoot restore;
    const auto root = scratch("sweep");
    const auto target = root / "other";
    touch(target / "keep.wav");
    const auto link = root / "sp16-freeze-1234-2";
    fs::create_directory_symlink(target, link);
    constexpr const char* keep[] = {"sp16-freeze-backup", "sp16-freeze-1234-1-old", "sp16-freeze-42-", "sp16-freeze--0"};
    for (const auto* name : keep)
        touch(root / name / "keep.wav");
    touch(root / "sp16-freeze-1234-10" / "0" / "stale.wav");
    CHECK(freeze::setWorkingRoot(root) == 1);
    CHECK_FALSE(fs::exists(root / "sp16-freeze-1234-10"));
    CHECK(fs::is_symlink(link));
    CHECK(fs::is_regular_file(target / "keep.wav"));
    for (const auto* name : keep)
        CHECK(fs::is_regular_file(root / name / "keep.wav"));
}

TEST_CASE("freeze files: a linked recording folder is not part of the project", "[services][freeze]")
{
    DefaultRoot restore;
    const auto root = scratch("folder-link");
    freeze::setWorkingRoot(root / "work");
    const auto wav = bytes("a recording");
    auto made = freeze::create(wav);
    REQUIRE(made);
    const auto other = root / "Other.sixteen";
    const auto bundle = root / "Song.sixteen";
    REQUIRE(freeze::stage(made.value(), other));
    fs::create_directories(bundle);
    fs::create_directory_symlink(other / "frozen", bundle / "frozen");
    CHECK_FALSE(freeze::stage(made.value(), bundle));
    const auto opened = freeze::open(bundle, made.value().id);
    REQUIRE_FALSE(opened);
    CHECK(opened.error().message == freeze::kRecordingLost);
}
