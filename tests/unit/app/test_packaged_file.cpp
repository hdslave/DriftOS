// The tables that come with DriftOS: the user's own copy, the one in its own folder, and copies from earlier ZIPs.
#include "app/PackagedFile.h"
#include "unit/services/LibraryTestAudio.h"

#include <catch_amalgamated.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

TEST_CASE("a table in the library wins only when the user made or edited it", "[app][package]")
{
    libtest::TempDir temp("packaged-file");
    const fs::path stick = temp / "stick";
    const auto library = stick / "data" / "driftos";
    const auto older = stick / "hdslaveos-sp16-data" / "hdslaveos-sp16";
    const auto put = [](const fs::path& path, const fs::path& source, const char* extra = "")
    {
        fs::create_directories(path.parent_path());
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (! source.empty())
            out << std::ifstream(source, std::ios::binary).rdbuf();
        out << extra;
    };
    const fs::path resources = APP_SOURCE_DIR "/resources";
    // Both files are the ones that ZIPs up to 0.0.7 put in the library.
    for (const auto& [name, source] : {std::pair{"MIDI/presets.tsv", resources / "midi-guide/presets.tsv"},
                                       std::pair{"Chords/MIDI.tsv", resources / "chords/Reverie.tsv"}})
    {
        CAPTURE(name);
        fs::remove_all(stick);
        const auto packaged = stick / "apps/driftos" / name;
        CHECK(app::packagedFile(library, stick, name).empty());
        CHECK(app::packagedFile({}, {}, name).empty());

        // A stick of 0.0.7: its copy is read until there is an apps/driftos, also beside an older app's library.
        put(library / name, source);
        CHECK(app::packagedFile(library, stick, name) == library / name);
        CHECK(app::packagedFile(older, stick, name) == library / name);
        put(packaged, {}, "newer table");
        CHECK(app::packagedFile(library, stick, name) == library / name); // a folder without its list is not DriftOS's
        // DriftOS's own launcher puts the list there. A folder copied by hand has the other launchers' app.ini.
        for (const auto* marker : {"apps/driftos/app.ini", "apps/driftos/package.txt"})
        {
            CAPTURE(marker);
            put(stick / marker, {}, "end\n");
            CHECK(app::packagedFile(library, stick, name) == packaged);
            fs::remove(stick / marker);
            CHECK(app::packagedFile(library, stick, name) == library / name);
        }
        put(stick / "apps/driftos/package.txt", {}, "end\n");
        CHECK(app::packagedFile(older, stick, name) == packaged);

        // An older launcher's data folder is read too, after the new one.
        const auto before = stick / "driftos-data" / "driftos";
        put(before / name, source, "older line\n");
        CHECK(app::packagedFile(before, stick, name) == before / name);
        CHECK(app::packagedFile(older, stick, name) == before / name);
        fs::remove_all(before);

        // Edited by the user: it stays in use, wherever it is.
        put(library / name, source, "own line\n");
        CHECK(app::packagedFile(library, stick, name) == library / name);
        CHECK(app::packagedFile(older, stick, name) == library / name);
        put(older / name, {}, "own table");
        CHECK(app::packagedFile(older, stick, name) == older / name);

        // Off the SP-16 there is only the library.
        CHECK(app::packagedFile(library, {}, name) == library / name);
        fs::remove_all(library);
        CHECK(app::packagedFile(library, {}, name).empty());
        CHECK(app::packagedFile(library, stick, name) == packaged);

        // The launcher says where it started the program, also when that is a folder of another name.
        ::setenv("BOOTMENU_APP_DIR", (stick / "apps/driftos-test").c_str(), 1);
        CHECK(app::packagedFile(library, stick, name).empty());
        put(stick / "apps/driftos-test/package.txt", {}, "end\n");
        put(stick / "apps/driftos-test" / name, {}, "newest table");
        CHECK(app::packagedFile(library, stick, name) == stick / "apps/driftos-test" / name);
        CHECK(app::packagedFile(library, {}, name).empty());
        ::unsetenv("BOOTMENU_APP_DIR");
    }
}
