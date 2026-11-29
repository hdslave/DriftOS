// The boot menu's first-frame receipt (see FirstFrameReceipt.h).
#include "app/FirstFrameReceipt.h"

#include "base/Log.h"

#include <filesystem>
#include <fstream>
#include <utility>

namespace app
{
FirstFrameReceipt::FirstFrameReceipt(std::string path)
    : path_(std::move(path)), wanted_(! path_.empty() && std::filesystem::path(path_).is_absolute())
{
}

bool FirstFrameReceipt::send()
{
    if (! wanted_ || tried_)
        return sent_;
    tried_ = true;
    {
        std::ofstream out(path_, std::ios::binary | std::ios::trunc); // an empty file: its existence is the message
        sent_ = out.is_open() && out.flush();
    }
    if (sent_)
        APP_LOG_INFO("app", "first frame on the screen: told the launcher (%s)", path_.c_str());
    else
        APP_LOG_WARN("app", "first frame: could not create the launcher's receipt %s", path_.c_str());
    return sent_;
}
} // namespace app
