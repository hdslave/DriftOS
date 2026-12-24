#include "app/PackagedFile.h"

#include "base/PackageFolder.h"
#include "base/Sha256.h"
#include "base/os/File.h"

#include <algorithm>
#include <array>
#include <string_view>
#include <system_error>

namespace app
{
namespace fs = std::filesystem;

namespace
{
// What the ZIPs from 0.0.5-alpha to 0.0.7 put in the library. Later ones put nothing there, so this list is complete.
constexpr std::array<std::string_view, 2> kInstalledCopies {
    "sha256:bf4b828f52e0b937ecdbd54b39505cd6b56ed8d6d1c32418b1ab8253e34c12ba",  // MIDI/presets.tsv
    "sha256:c6419af332f5b4b49dc1083a51a600ae63df6532fbe32a8eab2f1fa47f3c03fc"}; // Chords/MIDI.tsv

bool installedCopy(const fs::path& file)
{
    const auto bytes = base::os::readFile(file.string());
    return bytes && std::ranges::find(kInstalledCopies, base::Sha256::contentId(bytes.value())) != kInstalledCopies.end();
}
} // namespace

fs::path packagedFile(const fs::path& library, const fs::path& stick, const fs::path& name)
{
    std::array<fs::path, 2> own;
    if (! library.empty())
        own[0] = library / name;
    if (! stick.empty())
        own[1] = stick / "driftos-data" / "driftos" / name; // beside an hdslaveOS-SP16 library still in use
    fs::path earlier;
    for (const auto& file : own)
    {
        std::error_code ec;
        if (file.empty() || ! fs::is_regular_file(file, ec))
            continue;
        if (! installedCopy(file))
            return file;
        if (earlier.empty())
            earlier = file;
    }
    if (! stick.empty())
    {
        std::error_code ec;
        if (auto file = stick / base::kPackageFolder / name; fs::is_regular_file(file, ec))
            return file;
    }
    return earlier;
}
} // namespace app
