#include "app/PackagedFile.h"

#include "base/Sha256.h"
#include "base/StickFolders.h"
#include "base/os/File.h"
#include "base/os/Process.h"

#include <algorithm>
#include <array>
#include <string_view>
#include <system_error>
#include <vector>

namespace app
{
namespace fs = std::filesystem;

namespace
{
// What the ZIPs from 0.0.5-alpha to 0.0.7 put in the library. Later ones put nothing there, so this list is complete.
constexpr std::array<std::string_view, 2> kInstalledCopies{
    "sha256:bf4b828f52e0b937ecdbd54b39505cd6b56ed8d6d1c32418b1ab8253e34c12ba",  // MIDI/presets.tsv
    "sha256:c6419af332f5b4b49dc1083a51a600ae63df6532fbe32a8eab2f1fa47f3c03fc"}; // Chords/MIDI.tsv

bool installedCopy(const fs::path& file)
{
    const auto bytes = base::os::readFile(file.string());
    return bytes &&
           std::ranges::find(kInstalledCopies, base::Sha256::contentId(bytes.value())) != kInstalledCopies.end();
}
} // namespace

fs::path packageFolder(const fs::path& stick)
{
    if (stick.empty())
        return {};
    const auto started = base::os::environment("BOOTMENU_APP_DIR").value_or("");
    const fs::path folder = started.empty() ? stick / "apps" / "driftos" : fs::path(started);
    // The list of its files, which DriftOS's own launcher puts there, makes it that folder, and not one of the user's
    // that holds the program. One that was copied by hand, for another launcher, has app.ini instead.
    std::error_code ec;
    return fs::is_regular_file(folder / "package.txt", ec) || fs::is_regular_file(folder / "app.ini", ec) ? folder
                                                                                                          : fs::path{};
}

fs::path packagedFile(const fs::path& library, const fs::path& stick, const fs::path& name)
{
    std::vector<fs::path> own;
    if (! library.empty())
        own.push_back(library / name);
    if (! stick.empty()) // DriftOS's own data, beside an hdslaveOS-SP16 library still in use
        for (const auto data : {base::stick::kData, base::stick::kDataOld})
            own.push_back(stick / data / "driftos" / name);
    fs::path earlier;
    for (const auto& file : own)
    {
        std::error_code ec;
        if (! fs::is_regular_file(file, ec))
            continue;
        if (! installedCopy(file))
            return file;
        if (earlier.empty())
            earlier = file;
    }
    if (const auto folder = packageFolder(stick); ! folder.empty())
    {
        std::error_code ec;
        if (auto file = folder / name; fs::is_regular_file(file, ec))
            return file;
    }
    return earlier;
}

fs::path packagedResource(const fs::path& stick, const fs::path& resources, const fs::path& name)
{
    std::error_code ec;
    for (const auto& folder : {packageFolder(stick), resources})
        if (auto file = folder / name; ! folder.empty() && fs::is_regular_file(file, ec))
            return file;
    return {};
}
} // namespace app
