#include "app/views/track/TrackShared.h"

#include "app/Document.h"
#include "base/os/File.h"
#include "domain/Projects.h"
#include "gui/core/ScreenHost.h"
#include "hal/Platform.h"
#include "midi/Guides.h"

#include <algorithm>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace app::track
{
namespace
{
namespace fs = std::filesystem;
constexpr std::size_t kMaxGuideBytes = 1u << 20;

struct GuideFile
{
    fs::path path;
    std::string maker, name;
};
using Apply = std::function<void(const midi::GuideControl&)>;

void controls(gui::ScreenHost& host, const fs::path& file, bool extended, const Apply& apply)
{
    auto bytes = base::os::readFile(file.string(), kMaxGuideBytes);
    if (! bytes)
        return host.showToast(bytes.error().message);
    const auto csv = std::string_view(reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size());
    auto parsed = midi::readGuide(csv);
    if (! parsed)
        return host.showToast(parsed.error().message);
    auto list = std::make_shared<std::vector<midi::GuideControl>>(std::move(parsed.value()));
    gui::ListRequest request;
    request.title = "INSTRUMENT CONTROLS";
    for (std::size_t i = 0; i < list->size(); ++i)
        if (extended || (*list)[i].type == midi::GuideControl::Type::Cc7)
            request.items.push_back({(*list)[i].name, (*list)[i].section, {}, static_cast<int>(i)});
    if (request.items.empty())
        return host.showToast("This guide has no 7-bit controls. Use CC3 or CC4.");
    request.grouped = true;
    request.onChoose = [list, apply](int, const gui::ListItem& item) {
        apply((*list)[static_cast<std::size_t>(item.value)]);
    };
    host.showList(std::move(request));
}

void addFiles(std::vector<GuideFile>& out, const fs::path& root, std::string maker = {})
{
    constexpr std::size_t kMaxGuideFiles = 2048;
    std::error_code ec;
    for (auto it = fs::directory_iterator(root, fs::directory_options::skip_permission_denied, ec);
         ! ec && it != fs::directory_iterator() && out.size() < kMaxGuideFiles; it.increment(ec))
    {
        std::error_code e;
        const auto status = it->symlink_status(e);
        const auto path = it->path();
        const auto leaf = path.filename().string();
        if (e || leaf.empty() || leaf.front() == '.')
            continue;
        if (fs::is_regular_file(status) && domain::projects::extensionIs(path, ".csv"))
            out.push_back({path, maker, path.stem().string()});
        else if (maker.empty() && fs::is_directory(status))
            addFiles(out, path, leaf);
    }
}
} // namespace

void registerMidiGuides(UiRouter& router, Shared& sh)
{
    router.addCommand("midi.guide", [&sh](const gui::UiCommand& command) {
        auto* host = sh.ctx.host;
        if (host == nullptr || sh.ctx.document == nullptr || command.a < 1 || command.a > 4 ||
            command.b < 0 || command.b >= base::kKnobs || (command.a == 1 && command.b < 2))
            return false;

        auto guides = std::make_shared<std::vector<GuideFile>>();
        addFiles(*guides, sh.ctx.document->projectsDir().parent_path() / "MIDI" / "Guides");
        if (sh.ctx.platform != nullptr)
            for (const auto& volume : sh.ctx.platform->storage().volumes())
                if (volume.removable && ! volume.mountPoint.empty())
                {
                    const fs::path mount(volume.mountPoint);
                    addFiles(*guides, mount / "MIDI" / "Guides");
                    addFiles(*guides, mount / "PIONEER DJ SAMPLER" / "MIDI" / "Guides");
                }
        if (guides->empty())
        {
            host->showToast("Add a MIDI guide CSV to MIDI/Guides");
            return true;
        }
        std::sort(guides->begin(), guides->end(), [](const auto& a, const auto& b) {
            return std::tie(a.maker, a.name, a.path) < std::tie(b.maker, b.name, b.path);
        });
        gui::ListRequest request;
        request.title = "INSTRUMENT GUIDE";
        request.grouped = true;
        for (std::size_t i = 0; i < guides->size(); ++i)
            request.items.push_back({(*guides)[i].name, (*guides)[i].maker, {}, static_cast<int>(i)});
        const auto scope = host->state().trackScope();
        const bool extended = command.a >= 3;
        const auto key = "midi.cc" + std::to_string(command.a) + ".p" + std::to_string(command.b + 1);
        request.onChoose = [host, guides, scope, key, extended](int, const gui::ListItem& item) {
            controls(*host, (*guides)[static_cast<std::size_t>(item.value)].path, extended,
                     [host, scope, key, extended](const auto& control) {
                auto& values = host->values();
                if (extended)
                    values.set(key + ".mode", scope, static_cast<float>(control.type));
                values.set(key + ".cc", scope, static_cast<float>(control.number));
            });
        };
        host->showList(std::move(request));
        return true;
    });
}
} // namespace app::track
