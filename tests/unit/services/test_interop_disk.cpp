// Pass 3 of the stock importer: a stock disk's sample URLs (volumes, path aliases, the name search, paths and links
// that leave the disk) and the .wav.dat sidecars, against the generated disk of the "full" fixture.
#include "services/interop/sp16/StockDisk.h"

#include "InteropFixtures.h"

#include <catch_amalgamated.hpp>

#include <fstream>

using namespace services::interop::sp16;

namespace
{
bool reported(const MigrationReport& r, std::string_view pathPart, std::string_view rulePart)
{
    for (const auto& i : r.items())
        if (i.path.find(pathPart) != std::string::npos && i.rule.find(rulePart) != std::string::npos)
            return true;
    return false;
}
} // namespace

TEST_CASE("stock disk: URLs resolve through volumes and aliases; sidecars are read", "[services][interop]")
{
    INTEROP_FIXTURE(g, "full");
    StockDisk disk({g.diskRoot, {}, true, 20000, 8});
    MigrationReport r;

    const auto kick = disk.locate("$Int0/%Tmp/kick.wav", r);
    REQUIRE(kick);
    CHECK(kick->file == g.diskRoot / "Samples" / "kick.wav");
    CHECK_FALSE(kick->byName);
    REQUIRE(kick->sidecar);
    CHECK(kick->sidecar->bar == 0.25);
    CHECK(kick->sidecar->sampleNum == 20671);
    CHECK(r.items().empty());

    CHECK_FALSE(disk.locate("$Int0/%Tmp/missing.wav", r));

    const auto byName = disk.locate("$Int0/%Tmp/elsewhere/kick.wav", r);
    REQUIRE(byName);
    CHECK(byName->byName);
    CHECK(reported(r, "elsewhere/kick.wav", "found by file name only"));

    CHECK_FALSE(disk.locate("$Int0/%Tmp/../../outside.wav", r));
    CHECK(reported(r, "outside.wav", "leaves the disk"));

    CHECK(disk.locate("$Int0/%Other/kick.wav", r));
    CHECK(reported(r, "%Other/kick.wav", "unknown: looked in Samples/"));

    CHECK(disk.locate("$Ext7/%Smp/kick.wav", r));
    CHECK(reported(r, "$Ext7", "read as the project's disk"));

    StockDisk strict({g.diskRoot, {}, false, 20000, 8});
    CHECK_FALSE(strict.locate("$Int0/%Tmp/elsewhere/kick.wav", r)); // no name search
}

TEST_CASE("stock disk: a sample EMBER16 unpacked from a package is found in System/.tmp", "[services][interop][ember16]")
{
    const auto root = interop_test::runDir() / "disk-tmp";
    const std::vector<std::byte> audio(64);
    fs::create_directories(root / "System" / ".tmp");
    fs::create_directories(root / "Samples");
    REQUIRE(base::os::writeFileSynced((root / "System" / ".tmp" / "kick.wav").string(), audio));
    REQUIRE(base::os::writeFileSynced((root / "Samples" / "kick.wav").string(), audio)); // another sample of that name
    StockDisk disk({root, {}, false, 100, 4});
    MigrationReport r;
    const auto kick = disk.locate("$Int0/%Tmp/kick.wav", r);
    REQUIRE(kick);
    CHECK(kick->file == root / "System" / ".tmp" / "kick.wav");
}

TEST_CASE("stock disk: FAT path spelling survives a backup without guessing between duplicates", "[services][interop]")
{
    INTEROP_FIXTURE(g, "full");
    const auto usb = interop_test::runDir() / "mixed-case";
    const auto folder = usb / "SAMPLES" / "Drums";
    fs::create_directories(folder);
    std::ofstream(folder / "KICK.WAV") << "RIFF";
    fs::copy_file(g.diskRoot / "Samples" / "kick.wav.dat", folder / "kick.Wav.DAT");
    StockDisk disk({g.diskRoot, {{"$Ext0", usb}}, true, 20000, 8});
    MigrationReport r;
    const auto hit = disk.locate("$Ext0/%Smp/drums/Kick.wav", r);
    REQUIRE(hit);
    REQUIRE(hit->sidecar);
    CHECK(hit->sidecar->sampleNum == 20671);
    CHECK_FALSE(hit->byName);
    std::ofstream(folder / "kick.wav") << "another";
    if (! fs::equivalent(folder / "KICK.WAV", folder / "kick.wav"))
    {
        CHECK_FALSE(disk.locate("$Ext0/%Smp/drums/Kick.wav", r));
        REQUIRE(disk.locate("$Ext0/%Smp/Drums/KICK.WAV", r));
    }
    fs::create_directories(usb / "Other");
    std::ofstream(usb / "Other" / "kick.wav") << "other";
    StockDisk backup({usb, {}, true, 20000, 8});
    CHECK_FALSE(backup.locate("$Int0/%Smp/Lost/kick.wav", r));
    CHECK(reported(r, "kick.wav", "ambiguous"));
}

TEST_CASE("stock disk: a mapped volume is tried first; a link off the disk is refused", "[services][interop]")
{
    INTEROP_FIXTURE(g, "full");
    const auto usb = interop_test::runDir() / "usb";
    std::filesystem::create_directories(usb / "Samples");
    std::ofstream(usb / "Samples" / "kick.wav") << "RIFF";
    std::ofstream(interop_test::runDir() / "secret.wav") << "RIFF";
    std::error_code ec;
    std::filesystem::create_symlink(interop_test::runDir() / "secret.wav", usb / "Samples" / "link.wav", ec);
    REQUIRE_FALSE(ec);

    StockDisk disk({g.diskRoot, {{"$Ext0", usb}}, true, 20000, 8});
    MigrationReport r;
    StockDisk noUsb({g.diskRoot, {{"$Int0", g.diskRoot}}, true, 20000, 8});
    CHECK_FALSE(noUsb.locate("$Ext0/%Smp/kick.wav", r));
    const auto k = disk.locate("$Ext0/%Smp/kick.wav", r);
    REQUIRE(k);
    CHECK(k->file == usb / "Samples" / "kick.wav");
    CHECK_FALSE(k->sidecar);
    const auto internal = disk.locate("$Int0/%Smp/kick.wav", r); // $Int0 is not mapped: the project's disk
    REQUIRE(internal);
    CHECK(internal->file == g.diskRoot / "Samples" / "kick.wav");

    std::filesystem::remove(usb / "Samples" / "kick.wav");
    CHECK_FALSE(disk.locate("$Ext0/%Smp/kick.wav", r)); // missing on USB, never substitute the internal kick
    CHECK_FALSE(disk.locate("$Ext0/%Smp/link.wav", r));
    CHECK(reported(r, "link.wav", "a link that leaves the disk"));
    CHECK_FALSE(disk.locate("$Ext0/%Smp/nowhere/secret.wav", r)); // the name search does not follow links
}

TEST_CASE("stock disk: the importer through the disk resolver (one pool entry per file)", "[services][interop]")
{
    INTEROP_FIXTURE(g, "full");
    StockDisk disk({g.diskRoot, {}, true, 20000, 8});
    ImportOptions o;
    o.samples = disk.resolver();
    auto im = importPrj(interop_test::bytesOf(g.prj), o);
    REQUIRE(im);
    const auto& p = *im.value().project;
    const auto& c = im.value().report.counts;
    CHECK(c.samples == 5);        // distinct URLs
    CHECK(c.samplesMissing == 2); // missing.wav and the path off the disk
    const auto& t1 = p.scenes[0].tracks[0].playback.sample;
    CHECK(t1 == "sp16:$Int0/%Tmp/kick.wav");
    CHECK(p.scenes[0].tracks[6].playback.sample == t1); // found by name: the same file, the same entry
    CHECK(p.scenes[0].tracks[8].playback.sample == t1);
    CHECK(p.samples.size() == 3);
    REQUIRE(p.sample(t1) != nullptr);
    CHECK(p.sample(t1)->name == "kick.wav");
    CHECK(std::filesystem::path(p.sample(t1)->path).is_absolute());
    CHECK(disk.found().size() == 1);
    CHECK(disk.found().at(t1).sidecar.has_value());
}

TEST_CASE("stock disk: the disk root of a project file; sidecars that are not one", "[services][interop]")
{
    namespace fs = std::filesystem;
    CHECK(inferDiskRoot("/media/u/PIONEER DJ SAMPLER/Projects/a.prj") == fs::path("/media/u/PIONEER DJ SAMPLER"));
    CHECK(inferDiskRoot("/media/u/toraiz/Projects/sub/a.prj") == fs::path("/media/u/toraiz"));
    CHECK(inferDiskRoot("/home/u/backup/Projects/a.prj") == fs::path("/home/u/backup"));
    CHECK(inferDiskRoot("/home/u/backup/Projects/set/A/a.prj") == fs::path("/home/u/backup"));
    CHECK(inferDiskRoot("/home/u/backup/System/data.rsm") == fs::path("/home/u/backup"));
    CHECK(inferDiskRoot("/home/u/a.prj") == fs::path("/home/u"));

    Node n;
    n.type = "ProjectData";
    CHECK_FALSE(parseWavDat(encodeTree(n)));
    n.type = "SampleAdjunctData";
    n.props = {{"bar", Var::ofInt(2)}, {"bpm", Var::ofDouble(120.5)}, {"sampleNum", Var::ofString("x")}};
    const auto w = parseWavDat(encodeTree(n));
    REQUIRE(w);
    CHECK(w.value() == WavDat {2.0, 120.5, 0});
    const auto again = parseWavDat(encodeWavDat({3.5, 97.25, 1234567}));
    REQUIRE(again);
    CHECK(again.value() == WavDat {3.5, 97.25, 1234567});
    CHECK_FALSE(parseWavDat(std::vector<std::byte>(kMaxWavDatBytes + 1)));
}

TEST_CASE("stock disk: the projects and the resume file; hidden staging copies apart", "[services][interop]")
{
    namespace fs = std::filesystem;
    INTEROP_FIXTURE(g, "full");
    const auto disk = interop_test::runDir() / "scan";
    fs::remove_all(disk);
    fs::copy(g.out, disk, fs::copy_options::recursive);
    const auto root = disk / g.diskRoot.filename();
    const auto prj = root / "Projects" / g.prj.filename();
    REQUIRE(fs::exists(prj));
    fs::copy_file(prj, root / "Projects" / ".Old.prj");           // the firmware's staging copy
    std::ofstream(root / "Projects" / "._Full.prj") << "metadata"; // macOS
    fs::create_directories(root / "Projects" / "Old");
    fs::copy_file(prj, root / "Projects" / "Old" / "nested.prj"); // a subfolder of Projects: still reached
    fs::create_directories(root / "Projects" / "Song.sixteen" / "samples");
    // in a DriftOS bundle: not listed
    fs::copy_file(prj, root / "Projects" / "Song.sixteen" / "samples" / "source.prj");
    fs::create_directories(root / "Projects" / "Beat.sixteen" / "source");
    fs::copy_file(prj, root / "Projects" / "Beat.sixteen" / "source" / "original.prj");
    fs::copy_file(prj, disk / "Loose.prj");                       // at the disk's root: listed
    fs::copy_file(prj, root / "Samples" / "stray.prj");           // in the sample library: never entered
    fs::create_directories(root / ".Trashes");
    fs::copy_file(prj, root / ".Trashes" / "gone.prj");
    fs::create_directories(root / "a/b/c/d/e/f");
    fs::copy_file(prj, root / "a/b/c/d/e/f/deep.prj"); // outside Projects/: not listed
    fs::copy_file(prj, root / "a/b/c/d/e/near.prj");  // outside Projects/: not listed either
    std::error_code ec;
    fs::create_directory_symlink(root / "Projects", disk / "link", ec);
    REQUIRE_FALSE(ec);

    const auto found = findStockProjects(disk);
    REQUIRE(found);
    const auto& f = found.value();
    REQUIRE(f.projects.size() == 4);
    CHECK(f.projects[0].filename() == "Loose.prj");
    CHECK(f.projects[1].filename() == g.prj.filename());
    CHECK(f.projects[2].filename() == "nested.prj");
    CHECK(f.projects[3] == root / "System" / "data.rsm");
    REQUIRE(f.hidden.size() == 1);
    CHECK(f.hidden[0].filename() == ".Old.prj");
    CHECK_FALSE(f.truncated);
    CHECK(inferDiskRoot(f.projects[1]) == root);
    CHECK(inferDiskRoot(f.projects[3]) == root);
    CHECK_FALSE(findStockProjects(disk / "nope"));

    // A sample reference check reads every folder, kMaxProjectDepth deep; hidden folders and links stay out.
    const auto all = findStockProjects(disk, StockScan::References);
    REQUIRE(all);
    const auto& a = all.value();
    const auto has = [&](const fs::path& p)
    { return std::find(a.projects.begin(), a.projects.end(), p) != a.projects.end(); };
    CHECK(has(disk / "Loose.prj"));
    CHECK(has(prj));
    CHECK(has(root / "Projects" / "Old" / "nested.prj"));
    CHECK(has(root / "System" / "data.rsm"));
    CHECK(has(root / "Samples" / "stray.prj"));
    CHECK(has(root / "a/b/c/d/e/near.prj"));
    CHECK_FALSE(has(root / "a/b/c/d/e/f/deep.prj")); // its folder is deeper than kMaxProjectDepth
    CHECK_FALSE(has(root / ".Trashes" / "gone.prj"));
    CHECK_FALSE(has(root / "Projects" / "Song.sixteen" / "samples" / "source.prj"));
    CHECK_FALSE(has(root / "Projects" / "Beat.sixteen" / "source" / "original.prj"));
    CHECK(std::none_of(a.projects.begin(), a.projects.end(),
                       [&](const fs::path& p) { return p.string().starts_with((disk / "link").string()); }));
    CHECK(a.hidden == f.hidden);
    CHECK_FALSE(a.truncated);
    CHECK_FALSE(findStockProjects(disk / "nope", StockScan::References));
}

TEST_CASE("stock disk: both generations of project folders are listed together", "[services][interop]")
{
    namespace fs = std::filesystem;
    const auto disk = interop_test::runDir() / "scan-early";
    const auto early = disk / "TORAIZ" / "sp-16 PROJECTS";
    const auto current = disk / "PIONEER DJ SAMPLER" / "Projects";
    fs::remove_all(disk);
    fs::create_directories(early / "sub");
    fs::create_directories(current);
    std::ofstream(early / "sub" / "OLD.PRJ") << "x";
    std::ofstream(early / "._OLD.PRJ") << "metadata";
    std::ofstream(early / "KIT.TPKG") << "x";
    std::ofstream(current / "New.prj") << "x";
    const auto listed = findStockProjects(disk, StockScan::ProjectBrowser);
    REQUIRE(listed);
    CHECK(listed->projects == std::vector<fs::path>{current / "New.prj", early / "KIT.TPKG",
                                                   early / "sub" / "OLD.PRJ"});
    CHECK(inferDiskRoot(early / "sub" / "OLD.PRJ") == disk / "TORAIZ");
    CHECK(inferDiskRoot(disk / "Backup" / "SP-16 Projects" / "Old.prj") == disk / "Backup");
    fs::remove_all(disk);
}

TEST_CASE("stock disk: a TORAIZ folder and a bare backup folder are disks too", "[services][interop]")
{
    namespace fs = std::filesystem;
    const auto disk = interop_test::runDir() / "scan-disks";
    fs::remove_all(disk);
    fs::create_directories(disk / "toraiz" / "Projects");
    fs::create_directories(disk / "toraiz" / "System");
    fs::create_directories(disk / "backup" / "Projects");
    fs::create_directories(disk / "backup" / "System");
    std::ofstream(disk / "toraiz" / "Projects" / "T.prj") << "x";
    std::ofstream(disk / "toraiz" / "System" / "data.rsm") << "x";
    std::ofstream(disk / "backup" / "Projects" / "B.prj") << "x";
    std::ofstream(disk / "backup" / "System" / "data.rsm") << "x";
    std::ofstream(disk / "backup" / "top.prj") << "x";

    const auto toraiz = findStockProjects(disk / "toraiz");
    REQUIRE(toraiz);
    CHECK(toraiz.value().projects.size() == 2);
    const auto backup = findStockProjects(disk / "backup");
    REQUIRE(backup);
    REQUIRE(backup.value().projects.size() == 3);
    CHECK(backup.value().projects[2].filename() == "top.prj");
    const auto whole = findStockProjects(disk);
    REQUIRE(whole);
    CHECK(whole.value().projects.size() == 2); // only the TORAIZ disk: "backup" is not a disk folder
    fs::remove_all(disk);
}
