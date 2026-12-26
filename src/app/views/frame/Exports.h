// What leaves on a USB stick (SAVE TO USB, SAVE AS PACKAGE, RENDER AUDIO's EXTERNAL): the sticks the user can choose
// from, and the recovery copy an export writes before the screen says that it is done.
#pragma once

#include "base/Result.h"
#include "base/os/File.h"
#include "hal/System.h"

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace app
{
struct AppContext;
class SavePlace;

namespace frame
{
struct UsbStick
{
    std::filesystem::path root; // its mount point
    std::string badge;          // its name on the screen
    base::os::OpenDirectory::Identity identity;
    bool readOnly = false;
};
// The removable volumes that can be opened, each stick once.
std::vector<UsbStick> usbSticks(std::span<const hal::Volume> volumes);
// The stick's folder. What is written through its path() stays on this stick if another one is mounted in its place.
// Fails when the stick is gone or another one is there already.
base::Result<base::os::OpenDirectory> openStick(const UsbStick&);
// The stick that SAVE TO means, when it can come out while DriftOS runs: new files are written to it as an export is.
// Nothing: they go to SavePlace::root(). A failure: that stick is not in, or cannot be written.
base::Result<std::optional<UsbStick>> savingStick(const SavePlace&);

// An export is often carried to a computer at once, on the stick this project is on too. So its unsaved changes are in
// the recovery copy before `done` tells the user that the export is ready. A copy that could not be written has a box of
// its own. `owner`: whose `done` it is; without it there is no box.
void backUpExported(AppContext&, std::weak_ptr<const void> owner, std::function<void()> done);
} // namespace frame
} // namespace app
