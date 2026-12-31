// COPY SAMPLES INTO PROJECT (domain/ProjectSamples.h): what a save puts into the project's samples/ folder, under which
// names, from the file or from memory, and what it says of the samples it could not take. And CommandBus::
// adoptSamplePaths, with which the open project follows them.
#include "domain/ProjectSamples.h"
#include "domain/SampleEdits.h"
#include "edit/CommandBus.h"
#include "model/Project.h"
#include "services/decks/SongReader.h"
#include "services/interop/sp16/StockDisk.h"
#include "services/library/AudioFile.h"
#include "services/library/Workers.h"
#include "services/store/AtomicWriter.h"
#include "unit/services/LibraryTestAudio.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
namespace lib = services::library;
using domain::projectSamples::collect;
using domain::projectSamples::Sources;

namespace
{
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

struct Rig
{
    Rig()
    {
        sources.roots.library = tmp.dir() / "Lib";
        fs::create_directories(staging);
    }
    fs::path library(const std::string& name) const { return tmp.dir() / "Lib" / name; }
    fs::path copy(const std::string& name) const { return staging / "samples" / name; }
    // The pool entry of a sample, and a SAMPLE track that plays it.
    void use(int track, const std::string& id, const std::string& path, model::Project* p = nullptr)
    {
        auto& to = p != nullptr ? *p : *project;
        to.samples.push_back({id, path, fs::path(path).stem().string(), {}});
        to.scenes[0].tracks[static_cast<std::size_t>(track)].playback.sample = id;
    }
    // As SampleHost has it once the sample `id` is loaded.
    lib::SampleHandle load(const fs::path& file, const std::string& id)
    {
        lib::SampleHandle loaded;
        pool.request({file, base::kEngineRate}, [&](base::Result<lib::SampleHandle> r, const lib::LoadInfo& info) {
            REQUIRE(r.ok());
            loaded = r.value();
            sources.loaded[id] = {loaded, {info.sidecarBpm, info.sidecarBars},
                                  pool.stamp(file, base::kEngineRate, loaded.get())};
        });
        workers.drain();
        REQUIRE(loaded);
        return loaded;
    }
    std::vector<std::string> copies() const
    {
        std::vector<std::string> names;
        if (fs::exists(staging / "samples"))
            for (const auto& e : fs::directory_iterator(staging / "samples"))
                names.push_back(e.path().filename().string());
        std::sort(names.begin(), names.end());
        return names;
    }
    domain::projectSamples::Collected run() const { return collect(*project, sources, staging, kept); }

    libtest::TempDir tmp {"project-samples"};
    fs::path staging = tmp.dir() / "Song.sixteen.tmp", kept {};
    lib::Workers workers {1};
    lib::SamplePool pool {workers, {}};
    Sources sources;
    std::unique_ptr<model::Project> project = model::newProject();
};

// Where the sample at this model path is now, "" if it was not copied.
std::string copyOf(const domain::projectSamples::Collected& out, const std::string& path)
{
    for (const auto& [sample, copy] : out.paths)
        if (sample.second == path)
            return copy;
    return {};
}

fs::path writeSine(const fs::path& file, lib::PcmEncoding encoding, int channels, std::int64_t frames = 4410,
                   double hz = 440)
{
    libtest::Spec s;
    s.encoding = encoding;
    s.channels = channels;
    std::vector<std::vector<float>> audio;
    for (int c = 0; c < channels; ++c)
        audio.push_back(libtest::sine(frames, hz * (c + 1), s.rate));
    fs::create_directories(file.parent_path());
    REQUIRE(libtest::writeFile(file, libtest::encode(s, audio)));
    return file;
}
} // namespace

TEST_CASE("project samples: what the tracks play is copied, with its tempo file, and the pool names the copies",
          "[project-samples]")
{
    Rig rig;
    writeText(rig.library("Drums/kick.wav"), "kick");
    writeText(rig.library("Drums/kick.wav.dat"), "tempo");
    writeText(rig.library("song.wav"), "song");
    writeText(rig.library("old.wav"), "old");
    rig.use(0, "kick", "$Lib/Drums/kick.wav");
    rig.use(3, "gone-before", "$Lib/old.wav");
    rig.use(3, "song", "$Lib/song.wav"); // took the place of the one before, which stays in the pool for undo
    rig.project->scenes[0].tracks[3].type = model::TrackType::Deck;
    rig.project->scenes[0].tracks[3].playback.sample.clear();
    rig.project->scenes[0].tracks[3].deck.song = "song";
    rig.project->scenes[7].tracks[2].playback.sample = "kick"; // copied once

    const auto out = rig.run();
    CHECK(rig.copies() == std::vector<std::string> {"kick.wav", "kick.wav.dat", "song.wav"});
    CHECK(readText(rig.copy("kick.wav")) == "kick");
    CHECK(readText(rig.copy("kick.wav.dat")) == "tempo");
    CHECK(readText(rig.copy("song.wav")) == "song");
    CHECK(out.missing.empty());
    CHECK(out.noRoom == 0);
    REQUIRE(out.samples.size() == 3);
    CHECK(out.samples[0].path == "$Bundle/kick.wav");
    CHECK(out.samples[1].path == "$Lib/old.wav");
    CHECK(out.samples[2].path == "$Bundle/song.wav");
    for (std::size_t i = 0; i < 3; ++i)
    {
        CHECK(out.samples[i].id == rig.project->samples[i].id);
        CHECK(out.samples[i].name == rig.project->samples[i].name);
    }
    CHECK(out.paths.size() == 2);
    CHECK(rig.project->samples[0].path == "$Lib/Drums/kick.wav"); // the open project is not touched here
}

TEST_CASE("project samples: a name that is taken gets a number, and the same recording is there once", "[project-samples]")
{
    Rig rig;
    writeText(rig.library("a/kick.wav"), "one");
    writeText(rig.library("b/KICK.wav"), "two"); // FAT does not tell the two names apart
    writeText(rig.library("c/kick.wav"), "one");
    writeText(rig.library("d/kick.wav"), "one");
    writeText(rig.library("d/kick.wav.dat"), "its own tempo");
    rig.use(0, "a", "$Lib/a/kick.wav");
    rig.use(1, "b", "$Lib/b/KICK.wav");
    rig.use(2, "c", "$Lib/c/kick.wav");
    rig.use(4, "d", "$Lib/d/kick.wav");
    auto out = rig.run();
    CHECK(copyOf(out, "$Lib/a/kick.wav") == "$Bundle/kick.wav");
    CHECK(copyOf(out, "$Lib/b/KICK.wav") == "$Bundle/KICK 2.wav");
    CHECK(copyOf(out, "$Lib/c/kick.wav") == "$Bundle/kick.wav");
    CHECK(copyOf(out, "$Lib/d/kick.wav") == "$Bundle/kick 3.wav");
    CHECK(readText(rig.copy("KICK 2.wav")) == "two");
    CHECK(readText(rig.copy("kick 3.wav.dat")) == "its own tempo");
    CHECK(rig.copies().size() == 4);
}

TEST_CASE("project samples: the names of the bundle that is saved over count too", "[project-samples]")
{
    Rig rig;
    rig.kept = rig.tmp.dir() / "Song.sixteen";
    writeText(rig.kept / "samples" / "kick.wav", "other");
    writeText(rig.kept / "samples" / "snare.wav", "snare");
    writeText(rig.library("kick.wav"), "kick");
    writeText(rig.library("snare.wav"), "snare");
    rig.use(0, "in", "$Bundle/kick.wav"); // there already
    rig.use(1, "kick", "$Lib/kick.wav");
    rig.use(2, "snare", "$Lib/snare.wav");
    auto out = rig.run();
    CHECK(rig.copies() == std::vector<std::string> {"kick 2.wav"}); // the save carries the others over
    CHECK(copyOf(out, "$Lib/kick.wav") == "$Bundle/kick 2.wav");
    CHECK(copyOf(out, "$Lib/snare.wav") == "$Bundle/snare.wav");
    CHECK(copyOf(out, "$Bundle/kick.wav").empty());
    CHECK(out.missing.empty());
}

TEST_CASE("project samples: a sample whose file is gone is written from memory, value for value", "[project-samples]")
{
    using lib::PcmEncoding;
    const auto encoding = GENERATE(PcmEncoding::S16, PcmEncoding::S24, PcmEncoding::F32);
    const int channels = GENERATE(1, 2);
    CAPTURE(static_cast<int>(encoding), channels);
    Rig rig;
    const auto file = writeSine(rig.library("loop.wav"), encoding, channels, 20000); // more than one piece
    const auto tempo = services::interop::sp16::encodeWavDat({2.0, 97.5, 20000});
    writeText(file.string() + ".dat", std::string(reinterpret_cast<const char*>(tempo.data()), tempo.size()));
    rig.use(0, "loop", "$Lib/loop.wav");
    const auto before = rig.load(file, "loop");
    fs::remove(file);
    fs::remove(file.string() + ".dat");

    auto out = rig.run();
    CHECK(out.missing.empty());
    REQUIRE(copyOf(out, "$Lib/loop.wav") == "$Bundle/loop.wav");
    lib::SampleHandle after;
    lib::LoadInfo told;
    lib::SamplePool fresh {rig.workers, {}}; // it does not have the audio yet
    fresh.request({rig.copy("loop.wav"), base::kEngineRate}, [&](base::Result<lib::SampleHandle> r, const lib::LoadInfo& i) {
        REQUIRE(r.ok());
        after = r.value();
        told = i;
    });
    rig.workers.drain();
    REQUIRE(after);
    CHECK(after->frames == before->frames);
    CHECK(after->channels == before->channels);
    CHECK(after->format == before->format);
    CHECK_FALSE(told.resampled);
    CHECK(told.sidecarBpm == 97.5);
    CHECK(told.sidecarBars == 2.0);
    const auto frames = static_cast<int>(before->frames);
    std::vector<float> a(static_cast<std::size_t>(frames)), b(a.size());
    for (int c = 0; c < channels; ++c)
    {
        dsp::readFrames(*before.get(), c, 0, frames, a.data());
        dsp::readFrames(*after.get(), c, 0, frames, b.data());
        CHECK(a == b);
    }

    // The next save finds the copy it wrote, not a reason for a second one.
    const auto first = rig.copies();
    CHECK(copyOf(rig.run(), "$Lib/loop.wav") == "$Bundle/loop.wav");
    CHECK(rig.copies() == first);
    after.reset();
}

TEST_CASE("project samples: one that is nowhere is named, and does not keep the others out", "[project-samples]")
{
    Rig rig;
    writeText(rig.library("here.wav"), "here");
    rig.use(0, "gone", "$Lib/gone.wav");
    rig.use(1, "here", "$Lib/here.wav");
    rig.use(2, "lost", "$Bundle/lost.wav"); // of the project itself
    rig.use(4, "unmounted", "$Ext:STICK/far.wav");
    rig.use(5, "hostile", "$Lib/../../etc/passwd");
    auto out = rig.run();
    CHECK(out.missing == std::vector<std::string> {"gone", "lost", "far", "passwd"});
    CHECK(out.paths.size() == 1);
    REQUIRE(out.samples.size() == 5);
    CHECK(out.samples[0].path == "$Lib/gone.wav"); // it is looked for there the next time
    CHECK(out.samples[1].path == "$Bundle/here.wav");

    // Nothing to copy at all: the pool stays as it is.
    fs::remove_all(rig.staging / "samples");
    fs::remove(rig.library("here.wav"));
    out = rig.run();
    CHECK(out.samples.empty());
    CHECK(out.missing.size() == 5);
    CHECK_FALSE(fs::exists(rig.staging / "samples"));
}

TEST_CASE("project samples: another recording of the same name is not taken for the project's", "[project-samples]")
{
    Rig rig;
    const auto file = writeSine(rig.library("kick.wav"), lib::PcmEncoding::S16, 1);
    const auto id = lib::contentIdOfFile(file);
    REQUIRE(id);
    const auto original = readText(file);
    const auto sample = id.value() + "#2"; // a copy's number is not part of it
    rig.use(0, sample, "$Lib/kick.wav");
    const bool verify = GENERATE(true, false); // the project is not on the stick that the sample was on
    if (verify)
        rig.sources.verify.insert(sample);
    SECTION("it is the one")
    {
        CHECK(copyOf(rig.run(), "$Lib/kick.wav") == "$Bundle/kick.wav");
        CHECK(readText(rig.copy("kick.wav")) == original);
    }
    SECTION("another one, and the project's is loaded")
    {
        const auto loaded = rig.load(file, sample);
        writeText(file, "another stick's");
        CHECK(copyOf(rig.run(), "$Lib/kick.wav") == "$Bundle/kick.wav");
        CHECK(readText(rig.copy("kick.wav")) != "another stick's");
        CHECK(fs::file_size(rig.copy("kick.wav")) > static_cast<std::uintmax_t>(loaded->frames));
        CHECK(rig.copies() == std::vector<std::string> {"kick.wav"}); // the wrong one is not left there
    }
    SECTION("another one of the same length, and the project's is loaded")
    {
        rig.load(file, sample);
        writeSine(file, lib::PcmEncoding::S16, 1, 4410, 880);
        fs::last_write_time(file, fs::last_write_time(file) + std::chrono::hours(1));
        const auto other = readText(file);
        CHECK(copyOf(rig.run(), "$Lib/kick.wav") == "$Bundle/kick.wav");
        CHECK(readText(rig.copy("kick.wav")) != other);
    }
    SECTION("the player's own new version, which is what is loaded")
    {
        writeSine(file, lib::PcmEncoding::S24, 2, 9000);
        rig.load(file, sample);
        const auto changed = readText(file);
        CHECK(copyOf(rig.run(), "$Lib/kick.wav") == "$Bundle/kick.wav");
        CHECK(readText(rig.copy("kick.wav")) == changed); // the file itself, not what memory has of it
    }
    SECTION("another one, and the project's is nowhere")
    {
        writeText(file, "another stick's");
        const auto out = rig.run();
        if (verify)
        {
            CHECK(out.paths.empty());
            CHECK(out.missing == std::vector<std::string> {"kick"});
            CHECK(rig.copies().empty());
        }
        else // the project is where the file is: the player put it there
            CHECK(readText(rig.copy("kick.wav")) == "another stick's");
    }
}

TEST_CASE("project samples: another song of the same name is not taken for the DECK track's", "[project-samples]")
{
    Rig rig;
    const auto file = writeSine(rig.library("song.wav"), lib::PcmEncoding::S16, 1);
    const auto source = lib::FileSource::open(file);
    REQUIRE(source);
    const auto id = services::decks::songIdOf(*source.value());
    REQUIRE(id);
    rig.project->samples.push_back({id.value(), "$Lib/song.wav", "song", {}});
    auto& track = rig.project->scenes[0].tracks[3];
    track.type = model::TrackType::Deck;
    track.deck.song = id.value();
    rig.sources.verify.insert(id.value()); // the project is not where the file is
    const bool other = GENERATE(false, true);
    if (other)
        writeSine(file, lib::PcmEncoding::S16, 1, 4410, 300);
    const auto out = rig.run();
    CHECK(out.missing == (other ? std::vector<std::string> {"song"} : std::vector<std::string> {}));
    CHECK(copyOf(out, "$Lib/song.wav") == (other ? "" : "$Bundle/song.wav"));
    CHECK(rig.copies().size() == (other ? 0u : 1u));
}

TEST_CASE("project samples: a file with a short name goes first, before FAT gives that name to another", "[project-samples]")
{
    Rig rig;
    rig.kept = rig.tmp.dir() / "Song.sixteen";
    for (const char* name : {"KICKDR~1.WAV", "a~12.wav", "Kick~1 long.wav", "KICKDR~1.WAV.dat", "KICK~DR.WAV", "~.wav", "hat.wav"})
        writeText(rig.kept / "samples" / name, name);
    rig.use(0, "own", "$Bundle/hat.wav");
    CHECK(rig.run().paths.empty());
    CHECK(rig.copies().empty()); // nothing new, nothing to do
    writeText(rig.library("Kick Drum Long.wav"), "new");
    rig.use(1, "new", "$Lib/Kick Drum Long.wav");
    CHECK(copyOf(rig.run(), "$Lib/Kick Drum Long.wav") == "$Bundle/Kick Drum Long.wav");
    CHECK(rig.copies() == std::vector<std::string> {"KICKDR~1.WAV", "Kick Drum Long.wav", "a~12.wav"});
    CHECK(readText(rig.copy("KICKDR~1.WAV")) == "KICKDR~1.WAV");
}

// By hand, as root:  mkfs.vfat an image, mount it, APP_FAT_DIR=<there> tests_domain "[.fat]"
TEST_CASE("project samples: on a FAT disk a short name is one file's, the one that is called so", "[.fat]")
{
    const char* disk = std::getenv("APP_FAT_DIR");
    if (disk == nullptr)
        SKIP("APP_FAT_DIR is not set");
    const auto dir = fs::path(disk) / "project-samples";
    const std::string real = "KICKDR~1.WAV", longer = "Kickdrum one.wav";
    const bool realFirst = GENERATE(true, false);
    const auto &first = realFirst ? real : longer, &second = realFirst ? longer : real;
    const bool same = GENERATE(false, true);
    CAPTURE(first, same);
    const std::string text = same ? first : second;
    fs::remove_all(dir);
    Rig rig;
    rig.kept = dir / "Song.sixteen";
    writeText(rig.kept / "samples" / first, first);
    REQUIRE(fs::exists(rig.kept / "samples" / real));
    services::store::AtomicWriter writer(rig.kept, services::store::AtomicWriter::Mode::Fat);
    rig.staging = writer.stagingFolder();
    fs::create_directories(rig.staging);
    rig.use(0, "first", "$Bundle/" + first);
    writeText(rig.library(second), text);
    rig.use(1, "second", "$Lib/" + second);
    const auto copy = copyOf(rig.run(), "$Lib/" + second);
    REQUIRE(copy.starts_with("$Bundle/"));
    CHECK((copy == "$Bundle/" + second) == realFirst); // else the longer one has that name as well
    const auto r = writer.carryOver(rig.kept);
    INFO((r ? "" : r.error().message));
    REQUIRE(r.ok());
    REQUIRE(writer.commit().ok());
    CHECK(readText(rig.kept / "samples" / first) == first);
    CHECK(readText(rig.kept / "samples" / copy.substr(8)) == text);
    fs::remove_all(dir);
}

TEST_CASE("project samples: what stays on another disk is marked, copied or not", "[project-samples]")
{
    Rig rig;
    writeText(rig.library("a.wav"), "a");
    rig.use(0, "a", "$Lib/a.wav");
    rig.use(1, "gone", "$Lib/gone.wav");
    rig.use(2, "near", "$Lib/near.wav");
    rig.use(3, "in", "$Bundle/in.wav");
    rig.sources.elsewhere = {"a", "gone", "in"};
    const auto marked = [](const domain::projectSamples::Collected& out) {
        std::vector<std::string> ids;
        for (const auto& ref : out.samples)
            if (ref.elsewhere)
                ids.push_back(ref.id);
        return ids;
    };
    rig.sources.copy = false;
    auto out = rig.run();
    CHECK(marked(out) == std::vector<std::string> {"a", "gone"});
    CHECK(out.paths.empty());
    CHECK(out.missing.empty()); // nobody looked
    CHECK(rig.copies().empty());
    rig.sources.copy = true;
    out = rig.run();
    CHECK(marked(out) == std::vector<std::string> {"gone"}); // the other one is in the project now
    CHECK(copyOf(out, "$Lib/a.wav") == "$Bundle/a.wav");
    for (auto& ref : rig.project->samples)
        ref.elsewhere = ref.id == "a" || ref.id == "gone";
    rig.sources.copy = false;
    CHECK(rig.run().samples.empty()); // as it was: no reason to write the project again
}

TEST_CASE("project samples: a save that is cut short leaves the samples where they are, and names none", "[project-samples]")
{
    Rig rig;
    writeText(rig.library("kick.wav"), "kick");
    rig.use(0, "kick", "$Lib/kick.wav");
    const std::atomic<bool> stop {true};
    const auto out = collect(*rig.project, rig.sources, rig.staging, rig.kept, &stop);
    CHECK(out.samples.empty());
    CHECK(out.paths.empty());
    CHECK(out.missing.empty());
    CHECK(rig.copies().empty());
    CHECK(rig.run().paths.size() == 1); // the next one
}

TEST_CASE("project samples: two recordings that had one path become two files", "[project-samples]")
{
    Rig rig;
    const auto file = writeSine(rig.library("take 1.wav"), lib::PcmEncoding::S16, 1);
    const auto first = lib::contentIdOfFile(file);
    REQUIRE(first);
    const auto before = readText(file);
    rig.use(0, first.value(), "$Lib/take 1.wav");
    rig.load(file, first.value());
    writeSine(file, lib::PcmEncoding::S16, 1, 5000, 300); // recorded over
    const auto second = lib::contentIdOfFile(file);
    REQUIRE(second);
    rig.use(1, second.value(), "$Lib/take 1.wav");
    rig.use(1, "undone", "$Lib/take 1.wav"); // and one that no track plays
    rig.project->scenes[0].tracks[1].playback.sample = second.value();

    const auto out = rig.run();
    CHECK(out.missing.empty());
    REQUIRE(out.samples.size() == 3);
    CHECK(out.samples[0].path == "$Bundle/take 1.wav");
    CHECK(out.samples[1].path == "$Bundle/take 1 2.wav");
    CHECK(out.samples[2].path == "$Lib/take 1.wav");
    CHECK(readText(rig.copy("take 1 2.wav")) == readText(file));
    CHECK(readText(rig.copy("take 1.wav")) != readText(file));
    CHECK(fs::file_size(rig.copy("take 1.wav")) >= before.size() - 44); // the first one's length
    CHECK(rig.copies().size() == 2);
}

TEST_CASE("project samples: without room for all of them none is copied", "[project-samples]")
{
    Rig rig;
    writeText(rig.library("small.wav"), "small");
    writeText(rig.library("huge.wav"), "huge");
    std::error_code ec;
    fs::resize_file(rig.library("huge.wav"), std::uintmax_t {4} << 40, ec); // no blocks behind it
    if (ec)
        SKIP("no file of that size here: " << ec.message());
    rig.use(0, "small", "$Lib/small.wav");
    rig.use(1, "huge", "$Lib/huge.wav");
    rig.use(2, "gone", "$Lib/gone.wav");
    const auto out = rig.run();
    CHECK(out.noRoom == 2);
    CHECK(out.samples.empty());
    CHECK(out.paths.empty());
    CHECK(out.missing == std::vector<std::string> {"gone"});
    CHECK_FALSE(fs::exists(rig.staging / "samples"));
}

TEST_CASE("project samples: the open project follows the copies through undo and redo", "[project-samples][edit]")
{
    edit::CommandBus bus;
    const auto use = [&](int track, const std::string& id, const std::string& path) {
        REQUIRE(domain::assignSample(bus, 0, track, {{id, path, id, {}}, 100, {}}));
    };
    const auto pathOf = [&](const char* id) {
        const auto* ref = bus.project().sample(id);
        return ref != nullptr ? ref->path : std::string("none");
    };
    const auto save = [&](const std::string& from, const std::string& to) { // as a save does, from the pool it wrote
        const auto before = bus.project().samples;
        auto saved = before;
        for (auto& ref : saved)
            if (ref.path == from)
                ref.path = to;
        bus.checkpoint();
        (void) bus.takeDirtyChunks();
        bus.adoptSamplePaths(before, saved);
    };
    use(0, "a", "$Lib/a.wav");
    use(1, "b", "$Lib/b.wav");
    bus.flush();
    int told = 0;
    const auto observer = bus.subscribe([&](const edit::ChangeSet& c) { told += c.touches(edit::Structure::Sample); });
    int applied = 0;
    bus.setApplyHook([&](const edit::ChangeSet&, const model::Project&) { ++applied; });
    const auto changes = bus.changes();
    save("$Lib/a.wav", "$Bundle/a.wav");
    bus.flush();
    CHECK(told == 1);
    CHECK(applied == 0); // the engine keeps what it plays
    CHECK(bus.changes() != changes);
    CHECK(pathOf("a") == "$Bundle/a.wav");
    CHECK(pathOf("b") == "$Lib/b.wav");
    CHECK_FALSE(bus.dirty());
    CHECK_FALSE(bus.dirtyChunks().project);

    REQUIRE(bus.undo()); // b
    REQUIRE(bus.undo()); // a
    CHECK(pathOf("a") == "none");
    REQUIRE(bus.redo());
    CHECK(pathOf("a") == "$Bundle/a.wav"); // not where it was when the step was made
    REQUIRE(bus.redo());
    CHECK(pathOf("b") == "$Lib/b.wav");

    // A later save puts the copy under another name: the older steps go there too.
    save("$Bundle/a.wav", "$Bundle/a 2.wav");
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    REQUIRE(bus.redo());
    CHECK(pathOf("a") == "$Bundle/a 2.wav");
    REQUIRE(bus.adoptedFrom(*bus.project().sample("a")) != nullptr);
    CHECK(*bus.adoptedFrom(*bus.project().sample("a")) == "$Lib/a.wav");

    // A save marks one that stays on another disk. That too holds for each step.
    const auto elsewhere = [&](const char* id) { return bus.project().sample(id) != nullptr && bus.project().sample(id)->elsewhere; };
    REQUIRE(bus.redo());
    {
        auto saved = bus.project().samples;
        for (auto& ref : saved)
            ref.elsewhere = ref.id == "b";
        bus.adoptSamplePaths(bus.project().samples, saved);
    }
    CHECK(elsewhere("b"));
    CHECK_FALSE(elsewhere("a"));
    REQUIRE(bus.undo());
    CHECK(pathOf("b") == "none");
    REQUIRE(bus.redo());
    CHECK(elsewhere("b"));

    // Another project's sample of that id and path is its own.
    bus.replaceProject(model::newProject());
    use(0, "a", "$Lib/a.wav");
    CHECK(pathOf("a") == "$Lib/a.wav");
    CHECK(bus.adoptedFrom(*bus.project().sample("a")) == nullptr);
    use(1, "b", "$Lib/b.wav");
    CHECK_FALSE(elsewhere("b"));
}
