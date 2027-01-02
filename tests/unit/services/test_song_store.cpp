// What is kept of a DECK track's song (services/decks/SongStore.h): its picture, beats and cues, by its content.
#include "services/decks/SongStore.h"

#include <catch_amalgamated.hpp>

#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;
using services::decks::SongData;
using services::decks::SongStore;

namespace
{
constexpr const char* kSong = "song:00ab34";

fs::path folder(const char* name)
{
    const auto path = fs::path(APP_ARTIFACT_DIR) / "songs" / name;
    fs::remove_all(path);
    return path;
}
SongData made()
{
    SongData d;
    d.name = "Night\nDrive"; // (one line in the file)
    d.path = "$Lib/Samples/Night Drive.mp3";
    d.frames = 441000;
    d.sampleRate = 44100;
    d.analysed = true;
    d.grid = {21000.0 / 3.0, 123.4567890123};
    d.framesPerColumn = 367;
    d.beatOne = 22222;
    d.cue = 4000;
    d.hotCues[0] = 0;
    d.hotCues[15] = 441000;
    return d;
}
void paint(dsp::SongPeaks& peaks)
{
    for (std::int64_t c = 0; c < peaks.count(); ++c)
        peaks.set(c, {static_cast<std::uint8_t>(c), static_cast<std::uint8_t>(c / 3), 9});
}
} // namespace

TEST_CASE("song store: a song's data comes back", "[services][deck][store]")
{
    SongStore store(folder("round-trip"));
    CHECK_FALSE(store.read(kSong));
    dsp::SongPeaks peaks(441000, 367);
    paint(peaks);
    auto data = made();
    REQUIRE(store.write(kSong, data, &peaks, store.turn()));
    data.name = "Night Drive";
    const auto back = store.read(kSong);
    REQUIRE(back);
    CHECK(*back == data);
    CHECK(back->hasCues());
    dsp::SongPeaks picture(441000, 367);
    REQUIRE(store.readWave(kSong, picture));
    CHECK(picture.known() == picture.count());
    bool same = true;
    for (std::int64_t c = 0; c < peaks.count(); ++c)
        same = same && picture.columns()[c].load() == peaks.columns()[c].load();
    CHECK(same);
    dsp::SongPeaks other(441000, 500);
    CHECK_FALSE(store.readWave(kSong, other)); // made with other columns
    CHECK(other.known() == 0);
}

TEST_CASE("song store: only a song's id names a file, and a damaged one reads as nothing", "[services][deck][store]")
{
    const auto path = folder("damage");
    SongStore store(path);
    for (const auto* id : {"", "song:", "song:../x", "song:AB", "sha256:00ab34", "song:#2"})
    {
        CHECK(store.write(id, made(), nullptr, store.turn()));
        CHECK_FALSE(store.read(id));
    }
    CHECK_FALSE(fs::exists(path));

    dsp::SongPeaks peaks(441000, 367);
    paint(peaks);
    REQUIRE(store.write(kSong, made(), &peaks, store.turn()));
    fs::resize_file(path / "00ab34.wave", 100);
    dsp::SongPeaks picture(441000, 367);
    CHECK_FALSE(store.readWave(kSong, picture));
    REQUIRE(store.write(kSong, made(), &peaks, store.turn())); // … and is written again
    CHECK(store.readWave(kSong, picture));

    const auto put = [&](const std::string& text) { std::ofstream(path / "00ab34.song", std::ios::binary) << text; };
    put("something else\nframes 100\nrate 44100\n");
    CHECK_FALSE(store.read(kSong));
    put("driftos-song 1\nframes 100\nrate nan\n");
    CHECK_FALSE(store.read(kSong));
    // Another version of the analysis: that is done again, the cues stay. A place outside the song is none.
    put("driftos-song 0\nframes 100\nrate 44100\nanalysed 1\nbeats 20000 3\ncolumn 367\ncue 50\nhotcue 2 60\n"
        "hotcue 3 101\nhotcue 99 1\nnew 1 2 3\n");
    const auto old = store.read(kSong);
    REQUIRE(old);
    CHECK_FALSE(old->analysed);
    CHECK_FALSE(old->grid.known());
    CHECK(old->cue == 50);
    CHECK(old->hotCues[2] == 60);
    CHECK(old->hotCues[3] == SongData::kNoCue);
    CHECK(old->beatOne == -1);
    put("driftos-song 1\nframes 100\nrate 44100\nbeat-one 99\n");
    CHECK(store.read(kSong)->beatOne == 99);
    put("driftos-song 1\nframes 100\nrate 44100\nbeat-one 100\n");
    CHECK(store.read(kSong)->beatOne == -1);
}

TEST_CASE("song store: reuse a previous picture while replacing its grid and preserving cues",
          "[services][deck][store]")
{
    const auto path = folder("replace-grid");
    SongStore store(path);
    fs::create_directories(path);
    std::ofstream(path / "00ab34.song") << "driftos-song 1\nframes 441000\nrate 44100\nanalysed 1\n"
                                           "beats 22050 3\ncolumn 367\ncue 50\nhotcue 2 60\nbeat-one 70\n";
    const auto old = store.read(kSong);
    REQUIRE(old);
    CHECK_FALSE(old->analysed);
    CHECK_FALSE(old->grid.known());
    CHECK(old->cue == 50);
    CHECK(old->hotCues[2] == 60);
    CHECK(old->beatOne == 70);

    dsp::SongPeaks peaks(441000, 367), picture(441000, 367);
    const auto wave = path / "00ab34.wave";
    std::ofstream(wave, std::ios::binary) << "DWV1" << std::string(static_cast<std::size_t>(3 * peaks.count()), 'a');
    REQUIRE(store.readWave(kSong, picture));
    CHECK(picture.known() == picture.count());
    fs::resize_file(wave, 4);
    paint(peaks);
    REQUIRE(store.write(kSong, *old, &peaks, store.turn()));
    REQUIRE(store.readWave(kSong, picture));
    CHECK_FALSE(store.read(kSong)->analysed);
    {
        std::fstream damage(wave, std::ios::binary | std::ios::in | std::ios::out);
        damage.seekp(6);
        damage.put('x');
    }
    dsp::SongPeaks blank(441000, 367);
    CHECK_FALSE(store.readWave(kSong, blank));
    CHECK(blank.known() == 0);
    auto updated = *old;
    updated.analysed = true;
    updated.grid = {21000, 12};
    REQUIRE(store.write(kSong, updated, &peaks, store.turn()));
    REQUIRE(store.readWave(kSong, blank));
    CHECK(store.read(kSong) == updated);
}

TEST_CASE("song store: the latest data stays, and the list names and removes songs", "[services][deck][store]")
{
    SongStore store(folder("list"));
    CHECK(store.list().empty());
    const auto first = store.turn(), second = store.turn();
    auto data = made();
    data.cue = 2;
    REQUIRE(store.write(kSong, data, nullptr, second));
    data.cue = 1;
    REQUIRE(store.write(kSong, data, nullptr, first)); // a worker that was slower
    CHECK(store.read(kSong)->cue == 2);

    dsp::SongPeaks peaks(441000, 367);
    paint(peaks);
    data.name = "Aurora";
    REQUIRE(store.write("song:ff", data, &peaks, store.turn()));
    auto list = store.list();
    REQUIRE(list.size() == 2);
    CHECK(list[0].song == "song:ff");
    CHECK(list[0].data.name == "Aurora");
    CHECK(list[0].bytes > static_cast<std::uint64_t>(3 * peaks.count()));
    CHECK(list[1].data.path == "$Lib/Samples/Night Drive.mp3");
    store.remove("song:ff");
    list = store.list();
    REQUIRE(list.size() == 1);
    CHECK(list[0].song == kSong);
}

TEST_CASE("song store: what is known of a song's beats stays when a deck that has not listened to it writes",
          "[services][deck][store]")
{
    SongStore store(folder("two-decks"));
    dsp::SongPeaks peaks(441000, 367), blank(441000, 367);
    paint(peaks);
    const auto whole = made();
    REQUIRE(store.write(kSong, whole, &peaks, store.turn()));
    auto other = made(); // the same song on a second deck, opened before the first had heard it all
    other.analysed = false;
    other.grid = {};
    other.hotCues[4] = 777;
    REQUIRE(store.write(kSong, other, &blank, store.turn()));
    const auto back = store.read(kSong);
    REQUIRE(back);
    CHECK(back->analysed);
    CHECK(back->grid == whole.grid);
    CHECK(back->hotCues[4] == 777);
    dsp::SongPeaks picture(441000, 367);
    REQUIRE(store.readWave(kSong, picture));
    CHECK(picture.columns()[100].load() == peaks.columns()[100].load());

    other.frames = 440000; // another length: what was known is of no use
    REQUIRE(store.write(kSong, other, &blank, store.turn()));
    CHECK_FALSE(store.read(kSong)->analysed);
}

TEST_CASE("song store: files that a power cut left half written go with the first write", "[services][deck][store]")
{
    const auto path = folder("leftovers");
    fs::create_directories(path);
    const auto half = path / "00ab34.wave.tmp-812-0123abcd", mine = path / "notes.txt";
    std::ofstream(half) << "DWV1";
    std::ofstream(mine) << "not DriftOS's";
    SongStore store(path);
    REQUIRE(store.write(kSong, made(), nullptr, store.turn()));
    CHECK_FALSE(fs::exists(half));
    CHECK(fs::exists(mine));
    CHECK(store.read(kSong));
}

TEST_CASE("song store: a write that was on its way does not bring back a removed song", "[services][deck][store]")
{
    SongStore store(folder("removed"));
    REQUIRE(store.write(kSong, made(), nullptr, store.turn()));
    const auto late = store.turn();
    store.remove(kSong);
    REQUIRE(store.write(kSong, made(), nullptr, late));
    CHECK_FALSE(store.read(kSong));
    REQUIRE(store.write(kSong, made(), nullptr, store.turn())); // loaded once more, it is kept again
    CHECK(store.read(kSong));
}
