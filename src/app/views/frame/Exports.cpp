#include "app/views/frame/Exports.h"

#include "app/Document.h"
#include "app/SampleVolumes.h"
#include "app/UiRouter.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"

#include <algorithm>
#include <utility>

namespace app::frame
{
std::vector<UsbStick> usbSticks(std::span<const hal::Volume> volumes)
{
    std::vector<UsbStick> out;
    for (const auto& v : volumes)
    {
        if (! v.removable)
            continue;
        const auto directory = base::os::OpenDirectory::open(v.mountPoint);
        if (! directory)
            continue;
        const auto identity = directory->identity();
        if (std::any_of(out.begin(), out.end(), [&](const auto& s) { return s.identity.device == identity.device; }))
            continue;
        out.push_back({v.mountPoint, volumeDisplayLabel(v), identity, v.readOnly});
    }
    return out;
}

base::Result<base::os::OpenDirectory> openStick(const UsbStick& stick)
{
    auto directory = base::os::OpenDirectory::open(stick.root.string());
    if (! directory || directory->identity() != stick.identity)
        return base::Result<base::os::OpenDirectory>::failure("The selected USB stick is no longer available",
                                                              stick.root.string());
    return directory;
}

void backUpExported(AppContext& context, std::weak_ptr<const void> owner, std::function<void()> done)
{
    if (context.samples == nullptr || context.document == nullptr)
        return done(); // offline: no frames to finish a write in the background
    context.document->writeRecovery(
        [&context, owner = std::move(owner), done = std::move(done)](const base::Result<void>& kept) {
            done();
            if (kept || owner.expired() || context.host == nullptr)
                return;
            gui::MessageRequest request;
            request.icon = gui::glyph::Kind::Caution;
            request.title = "PROJECT NOT BACKED UP";
            request.lines = {"The export is done, but the open project's unsaved changes could not be backed up.",
                             "SAVE the project before you take the stick out."};
            request.buttons = {{"OK", gui::ButtonStyle::Primary}};
            context.host->showMessage(std::move(request));
        });
}
} // namespace app::frame
