#include "app/SampleVolumes.h"

#include "base/StickFolders.h"
#include "services/library/Locations.h"

#include <algorithm>
#include <string>
#include <system_error>

namespace app
{
namespace fs = std::filesystem;
namespace lib = services::library;
namespace stick = base::stick;

namespace
{
bool isDir(const fs::path& p)
{
    std::error_code ec;
    return fs::is_directory(p, ec);
}

// `inner` is `outer` or below it (lexically, after normalising).
bool within(const fs::path& outer, const fs::path& inner)
{
    if (outer.empty() || inner.empty())
        return false;
    const auto o = outer.lexically_normal(), i = inner.lexically_normal();
    auto oi = o.begin(), ii = i.begin();
    for (; oi != o.end(); ++oi, ++ii)
    {
        if (oi->empty()) // a trailing '/'
            continue;
        if (ii == i.end() || *oi != *ii)
            return false;
    }
    return true;
}

// The folders of a removable volume that can be its root, the first one is: a sampler's Samples folder, else the whole
// volume. TORAIZ also counts beside a new folder without samples, which a project saved for the stock app makes.
std::vector<fs::path> removableRoots(const fs::path& mount)
{
    std::vector<fs::path> roots;
    for (const auto name : {stick::kPlayer, stick::kPlayerOld})
        if (auto samples = mount / name / stick::kSamples; isDir(samples))
            roots.push_back(std::move(samples));
    roots.push_back(mount);
    return roots;
}

fs::path internalRoot(const fs::path& mount)
{
    const auto stock = mount / stick::kPlayer;
    if (isDir(stock / stick::kSamples))
        return stock / stick::kSamples;
    return isDir(stock) ? stock : mount;
}
} // namespace

std::string volumeDisplayLabel(const hal::Volume& volume)
{
    const auto& label = volume.label;
    if (! volume.removable)
        return label.empty() ? "INTERNAL" : label;
    if (label.empty())
        return "USB";
    // Linux uses the mount directory as the label. Keep named sticks intact and additional drives distinct.
    if (! label.starts_with("sd") || label.size() < 4 || label[2] < 'a' || label[2] > 'z' ||
        label.find_first_not_of("0123456789", 3) != std::string::npos)
        return label;
    if (label == "sda1")
        return "USB";
    auto name = "USB " + std::to_string(label[2] - 'a' + 1);
    if (label.substr(3) != "1")
        name += "." + label.substr(3);
    return name;
}

fs::path filesDriveRoot(const hal::Volume& volume)
{
    const fs::path mount(volume.mountPoint);
    if (! mount.is_absolute() || mount == mount.root_path())
        return {};
    if (volume.removable)
        return mount;
    if (volume.id != "internal")
        return {};
    for (const auto name : {stick::kPlayer, stick::kPlayerOld})
    {
        const auto path = mount.filename() == name ? mount : mount / name;
        std::error_code ec;
        if (fs::is_directory(fs::symlink_status(path, ec)))
            return path;
    }
    return {};
}

std::vector<lib::Location> sampleLocations(std::span<const hal::Volume> volumes, const fs::path& dataDir,
                                           const fs::path& bootUsbRoot)
{
    std::vector<lib::Location> out;
    std::vector<std::size_t> samplers; // indexes of removable volumes shown as "Samples"
    std::vector<std::string> labels;
    for (const auto& v : volumes)
    {
        if (v.mountPoint.empty() || v.id == "data")
            continue;
        lib::Location l;
        bool sampler = false, boot = false;
        std::string label;
        l.readOnly = true;
        l.removable = true;
        if (v.id == "internal")
        {
            l.alias = kInternalAlias;
            l.root = internalRoot(v.mountPoint);
            l.name = "Samples";
        }
        else
        {
            if (! v.removable)
                continue;
            label = v.label.empty() ? fs::path(v.mountPoint).filename().string() : v.label;
            auto roots = removableRoots(v.mountPoint);
            boot = ! bootUsbRoot.empty() && roots.back().lexically_normal() == bootUsbRoot.lexically_normal();
            if (boot)
            {
                std::ranges::rotate(roots, roots.end() - 1);
                // The programs and their settings, on a start menu's stick. DriftOS's own samples there are $Lib's.
                if (std::error_code ec; fs::is_directory(fs::path(v.mountPoint) / "apps", ec))
                    l.notSearched = {"apps", stick::kData, stick::kDataOld, "hdslaveos-sp16-data", "kernel", "updates"};
            }
            sampler = ! boot && roots.size() > 1;
            l.alias = std::string(lib::kExtPrefix) + lib::safeFileName(label);
            l.root = roots.front();
            l.olderRoots.assign(roots.begin() + 1, roots.end());
            l.name = sampler ? "Samples" : volumeDisplayLabel(v);
        }
        if (! boot && within(l.root, dataDir))
            continue;
        bool taken = false; // two sticks with one label: the second gets its mount's name
        for (const auto& o : out)
            taken = taken || o.alias == l.alias;
        if (taken)
            l.alias = std::string(lib::kExtPrefix) + lib::safeFileName(fs::path(v.mountPoint).filename().string() +
                                                                       "-" + std::to_string(out.size()));
        if (sampler)
        {
            samplers.push_back(out.size());
            labels.push_back(volumeDisplayLabel(v));
        }
        out.push_back(std::move(l));
    }
    if (samplers.size() > 1) // "Samples (USB)", "Samples (USB 2)"
        for (std::size_t i = 0; i < samplers.size(); ++i)
            out[samplers[i]].name = "Samples (" + labels[i] + ")";
    return out;
}
} // namespace app
